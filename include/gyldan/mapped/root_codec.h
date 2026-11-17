#pragma once
#include <atomic>
#include <bit>
#include <cstring>
#include <gyldan/mapped/types.h>

namespace gyldan::mapped::detail {
template <std::size_t N> using RootBytes = std::array<std::uint8_t, N>;
inline constexpr std::uint64_t head_magic = 0x67796c6865616432ULL;
inline constexpr std::uint64_t lineage_magic = 0x67796c726f6f7432ULL;

inline void root_put(std::span<std::uint8_t> bytes, std::size_t at, std::uint64_t value,
                     std::size_t width = 8) noexcept {
    for (std::size_t i = width; i != 0; --i) {
        bytes[at + i - 1] = static_cast<std::uint8_t>(value & 255);
        value >>= 8;
    }
}

inline std::uint64_t root_get(base::ByteView bytes, std::size_t at,
                              std::size_t width = 8) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < width; ++i) {
        value = (value << 8) | bytes[at + i];
    }
    return value;
}

inline bool root_zero(base::ByteView bytes, std::size_t first, std::size_t last) noexcept {
    for (auto i = first; i < last; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

inline void root_uuid(std::span<std::uint8_t> bytes, std::size_t at, base::Uuid id) noexcept {
    std::copy(id.bytes().begin(), id.bytes().end(),
              bytes.begin() + static_cast<std::ptrdiff_t>(at));
}

inline base::Uuid root_uuid_at(base::ByteView bytes, std::size_t at) noexcept {
    base::Uuid::Bytes id{};
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(at), 16, id.begin());
    return base::Uuid::from_bytes(id);
}

inline RootIdentity root_identity(const catalog::CommonHeader &common) {
    if (common.role != catalog::FileRole::unit_root || !common.coordinates.working_set()) {
        throw DatabaseRefused(Refusal::damaged);
    }
    return {common.database, common.unit, *common.coordinates.working_set(), common.file};
}

inline void identity_into(std::span<std::uint8_t> bytes, std::size_t at,
                          const RootIdentity &id) noexcept {
    root_uuid(bytes, at, id.database.uuid());
    root_uuid(bytes, at + 16, id.unit.uuid());
    root_uuid(bytes, at + 32, id.set.uuid());
    root_uuid(bytes, at + 48, id.file.uuid());
}

inline RootIdentity identity_at(base::ByteView bytes, std::size_t at) {
    auto db = root_uuid_at(bytes, at), unit = root_uuid_at(bytes, at + 16),
         set = root_uuid_at(bytes, at + 32), file = root_uuid_at(bytes, at + 48);
    if (db.is_nil() || unit.is_nil() || set.is_nil() || file.is_nil()) {
        throw DatabaseRefused(Refusal::damaged);
    }
    return {catalog::DatabaseId::from_uuid(db), catalog::UnitId::from_uuid(unit),
            catalog::WorkingSetId::from_uuid(set), catalog::FileId::from_uuid(file)};
}

inline RootBytes<head_bytes> encode_head(const RootHead &head, catalog::FileId owner) noexcept {
    RootBytes<head_bytes> bytes{};
    root_put(bytes, 0, raw(head.sequence));
    root_put(bytes, 8, head_magic);
    root_put(bytes, 16, raw(head.generation));
    std::copy(head.address.bytes().begin(), head.address.bytes().end(), bytes.begin() + 24);
    if (head.anchor) {
        root_put(bytes, 32, 1);
        std::copy(head.anchor->before().begin(), head.anchor->before().end(), bytes.begin() + 40);
        root_uuid(bytes, 104, head.anchor->own());
        if (head.anchor->previous()) {
            root_uuid(bytes, 120, *head.anchor->previous());
        }
    }
    root_uuid(bytes, 136, owner.uuid());
    root_put(bytes, 248, raw(base::Crc32c::of(base::ByteView(bytes).first(248))), 4);
    return bytes;
}

inline std::optional<RootHead> decode_head(base::ByteView bytes, catalog::FileId owner) {
    if (bytes.size() != head_bytes || root_get(bytes, 0) == 0 ||
        root_get(bytes, 248, 4) != raw(base::Crc32c::of(bytes.first(248)))) {
        return {};
    }
    if (root_get(bytes, 8) != head_magic || root_uuid_at(bytes, 136) != owner.uuid() ||
        !root_zero(bytes, 152, 248) || !root_zero(bytes, 252, 256) || root_get(bytes, 16) == 0 ||
        root_get(bytes, 32) > 1) {
        throw DatabaseRefused(Refusal::damaged);
    }
    std::array<std::uint8_t, 8> address{};
    std::copy_n(bytes.begin() + 24, 8, address.begin());
    auto descriptor = generations::PublicationAddress::from_bytes(address);
    if (descriptor.is_null()) {
        throw DatabaseRefused(Refusal::damaged);
    }
    std::optional<ReplayAnchor> anchor;
    if (root_get(bytes, 32) != 0) {
        auto previous = root_uuid_at(bytes, 120);
        anchor =
            ReplayAnchor::from_bytes(bytes.subspan(40, 64), root_uuid_at(bytes, 104),
                                     previous.is_nil() ? std::nullopt : std::optional(previous));
    } else if (!root_zero(bytes, 40, 136)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    return RootHead{base::NumberAccess::make<HeadSequence>(root_get(bytes, 0)), descriptor,
                    base::NumberAccess::make<GenerationNumber>(root_get(bytes, 16)), anchor};
}

inline RootHead select_heads(const std::optional<RootHead> &first,
                             const std::optional<RootHead> &second) {
    if (!first && !second) {
        throw DatabaseRefused(Refusal::damaged);
    }
    if (first && second && first->sequence == second->sequence && *first != *second) {
        throw DatabaseRefused(Refusal::damaged);
    }
    return !first ? *second : (!second || first->sequence >= second->sequence ? *first : *second);
}

inline RootBytes<lineage_bytes> encode_lineage(const RootLineage &lineage,
                                               const RootIdentity &owner) noexcept {
    RootBytes<lineage_bytes> bytes{};
    root_put(bytes, 0, raw(lineage.revision));
    root_put(bytes, 8, lineage_magic);
    root_put(bytes, 16, raw(lineage.incarnation));
    root_put(bytes, 24, static_cast<std::uint64_t>(lineage.phase));
    const auto flags = (lineage.predecessor ? 1U : 0U) | (lineage.successor ? 2U : 0U) |
                       (lineage.intent ? 4U : 0U);
    root_put(bytes, 32, flags);
    if (lineage.predecessor) {
        identity_into(bytes, 40, *lineage.predecessor);
    }
    if (lineage.intent) {
        auto head = encode_head(*lineage.intent, owner.file);
        std::copy(head.begin(), head.end(), bytes.begin() + 176);
    }
    if (lineage.successor) {
        identity_into(bytes, 104, lineage.successor->identity);
        root_put(bytes, 168, raw(lineage.successor->incarnation));
        auto head = encode_head(lineage.successor->intent, lineage.successor->identity.file);
        std::copy(head.begin(), head.end(), bytes.begin() + 432);
    }
    root_uuid(bytes, 688, owner.file.uuid());
    root_put(bytes, 760, raw(base::Crc32c::of(base::ByteView(bytes).first(760))), 4);
    return bytes;
}

inline std::optional<RootLineage> decode_lineage(base::ByteView bytes, const RootIdentity &owner) {
    if (bytes.size() != lineage_bytes || root_get(bytes, 0) == 0 ||
        root_get(bytes, 760, 4) != raw(base::Crc32c::of(bytes.first(760)))) {
        return {};
    }
    const auto flags = root_get(bytes, 32), phase = root_get(bytes, 24);
    if (root_get(bytes, 8) != lineage_magic || root_uuid_at(bytes, 688) != owner.file.uuid() ||
        phase > 2 || flags > 7 || !root_zero(bytes, 704, 760) || !root_zero(bytes, 764, 768)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    RootLineage lineage;
    lineage.revision = base::NumberAccess::make<RootRevision>(root_get(bytes, 0));
    lineage.incarnation = base::NumberAccess::make<Incarnation>(root_get(bytes, 16));
    lineage.phase = static_cast<RootPhase>(phase);
    if ((flags & 1) != 0) {
        lineage.predecessor = identity_at(bytes, 40);
    } else if (!root_zero(bytes, 40, 104)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    if ((flags & 4) != 0) {
        lineage.intent = decode_head(bytes.subspan(176, head_bytes), owner.file);
        if (!lineage.intent) {
            throw DatabaseRefused(Refusal::damaged);
        }
    } else if (!root_zero(bytes, 176, 432)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    if ((flags & 2) != 0) {
        auto successor = identity_at(bytes, 104);
        auto intent = decode_head(bytes.subspan(432, head_bytes), successor.file);
        if (!intent) {
            throw DatabaseRefused(Refusal::damaged);
        }
        lineage.successor = SuccessorEvidence{
            successor, base::NumberAccess::make<Incarnation>(root_get(bytes, 168)), *intent};
    } else if (!root_zero(bytes, 104, 176) || !root_zero(bytes, 432, 688)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    if ((lineage.incarnation == Incarnation::first()) != !lineage.predecessor ||
        (lineage.phase != RootPhase::prepared && !lineage.intent) ||
        (lineage.phase == RootPhase::replaced) != lineage.successor.has_value()) {
        throw DatabaseRefused(Refusal::invalid_lineage);
    }
    const auto same_owner = [&](const RootIdentity &other) {
        return other.database == owner.database && other.unit == owner.unit &&
               other.file != owner.file && other.set != owner.set;
    };
    if ((lineage.predecessor && !same_owner(*lineage.predecessor)) ||
        (lineage.successor && (!same_owner(lineage.successor->identity) ||
                               lineage.successor->incarnation != lineage.incarnation.next()))) {
        throw DatabaseRefused(Refusal::invalid_lineage);
    }
    return lineage;
}

inline RootLineage select_lineage(const std::optional<RootLineage> &first,
                                  const std::optional<RootLineage> &second) {
    if (!first && !second) {
        throw DatabaseRefused(Refusal::damaged);
    }
    if (first && second && first->revision == second->revision && *first != *second) {
        throw DatabaseRefused(Refusal::invalid_lineage);
    }
    return !first ? *second : (!second || first->revision >= second->revision ? *first : *second);
}

inline RootBytes<head_bytes> load_head_words(const std::byte *source) noexcept {
    RootBytes<head_bytes> bytes{};
    auto *words = reinterpret_cast<std::uint64_t *>(const_cast<std::byte *>(source));
    const auto first = std::atomic_ref<std::uint64_t>(words[0]).load(std::memory_order_acquire);
    if (first == 0) {
        return bytes;
    }
    std::memcpy(bytes.data(), &first, 8);
    for (std::size_t i = 1; i < head_bytes / 8; ++i) {
        auto word = std::atomic_ref<std::uint64_t>(words[i]).load(std::memory_order_relaxed);
        std::memcpy(bytes.data() + i * 8, &word, 8);
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    if (std::atomic_ref<std::uint64_t>(words[0]).load(std::memory_order_acquire) != first) {
        bytes.fill(0);
    }
    return bytes;
}

inline void store_head_words(std::byte *target, const RootBytes<head_bytes> &bytes) noexcept {
    auto *words = reinterpret_cast<std::uint64_t *>(target);
    std::atomic_ref<std::uint64_t>(words[0]).store(0, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_release);
    for (std::size_t i = 1; i < head_bytes / 8; ++i) {
        std::uint64_t word;
        std::memcpy(&word, bytes.data() + i * 8, 8);
        std::atomic_ref<std::uint64_t>(words[i]).store(word, std::memory_order_relaxed);
    }
    std::uint64_t guard;
    std::memcpy(&guard, bytes.data(), 8);
    std::atomic_ref<std::uint64_t>(words[0]).store(guard, std::memory_order_release);
}

inline RootHead load_live_head(std::byte *base, catalog::FileId owner, std::size_t epoch_offset) {
    auto epoch =
        std::atomic_ref<std::uint64_t>(*reinterpret_cast<std::uint64_t *>(base + epoch_offset));
    for (;;) {
        const auto before = epoch.load(std::memory_order_acquire);
        const auto first = decode_head(load_head_words(base + head_offsets[0]), owner);
        const auto second = decode_head(load_head_words(base + head_offsets[1]), owner);
        if (first || second) {
            return select_heads(first, second);
        }
        if (epoch.load(std::memory_order_acquire) == before) {
            throw DatabaseRefused(Refusal::damaged);
        }
    }
}

inline constexpr std::size_t head_index(HeadSequence sequence) noexcept {
    return static_cast<std::size_t>((raw(sequence) - 1) & 1);
}

inline constexpr std::size_t lineage_index(RootRevision revision) noexcept {
    return static_cast<std::size_t>((raw(revision) - 1) & 1);
}
} // namespace gyldan::mapped::detail
