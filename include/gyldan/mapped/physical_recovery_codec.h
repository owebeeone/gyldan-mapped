// Physical-control recovery does not create a logical working-set successor.
#pragma once
#include <gyldan/mapped/checkpoint_origin.h>

namespace gyldan::mapped {
inline constexpr std::size_t physical_recovery_bytes = 512;
inline constexpr std::array<std::size_t, 2> physical_recovery_offsets{6144, 6656};

namespace detail {
inline constexpr std::uint64_t physical_recovery_magic = 0x67796c7068793031ULL;

inline void validate_physical_recovery(const PhysicalRecoveryRecord &record) {
    if (record.nonce.is_nil() || record.source_certificate.uuid().is_nil() ||
        record.checkpoint.address() != record.head.address ||
        record.checkpoint.generation() != record.head.generation ||
        (record.phase != PhysicalRecoveryPhase::retiring &&
         record.phase != PhysicalRecoveryPhase::ready)) {
        throw DatabaseRefused(Refusal::damaged);
    }
}

inline std::size_t physical_recovery_index(PhysicalRecoveryRevision revision) noexcept {
    return static_cast<std::size_t>((raw(revision) - 1) & 1);
}
} // namespace detail

inline std::array<std::uint8_t, physical_recovery_bytes>
encode_physical_recovery(const PhysicalRecoveryRecord &record, catalog::FileId owner) {
    detail::validate_physical_recovery(record);
    if (owner.uuid().is_nil()) {
        throw DatabaseRefused(Refusal::damaged);
    }
    std::array<std::uint8_t, physical_recovery_bytes> bytes{};
    detail::root_put(bytes, 0, detail::raw(record.revision));
    detail::root_put(bytes, 8, detail::physical_recovery_magic);
    detail::root_put(bytes, 16, static_cast<std::uint64_t>(record.phase));
    detail::root_uuid(bytes, 24, record.nonce);
    detail::root_uuid(bytes, 40, record.source_certificate.uuid());
    const auto checkpoint = record.checkpoint.encode();
    std::copy(checkpoint.begin(), checkpoint.end(), bytes.begin() + 56);
    const auto head = detail::encode_head(record.head, owner);
    std::copy(head.begin(), head.end(), bytes.begin() + 248);
    detail::root_put(bytes, 504, detail::raw(base::Crc32c::of(base::ByteView(bytes).first(504))),
                     4);
    return bytes;
}

inline std::optional<PhysicalRecoveryRecord> decode_physical_recovery(base::ByteView bytes,
                                                                      catalog::FileId owner) {
    if (bytes.size() != physical_recovery_bytes || detail::root_get(bytes, 0) == 0 ||
        detail::root_get(bytes, 504, 4) != detail::raw(base::Crc32c::of(bytes.first(504)))) {
        return {};
    }
    if (detail::root_get(bytes, 8) != detail::physical_recovery_magic ||
        !detail::root_zero(bytes, 508, 512) || detail::root_get(bytes, 16) > 1) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto head = detail::decode_head(bytes.subspan(248, 256), owner);
    if (!head) {
        throw DatabaseRefused(Refusal::damaged);
    }
    try {
        PhysicalRecoveryRecord record{
            base::NumberAccess::make<PhysicalRecoveryRevision>(detail::root_get(bytes, 0)),
            static_cast<PhysicalRecoveryPhase>(detail::root_get(bytes, 16)),
            detail::root_uuid_at(bytes, 24),
            catalog::FileId::from_uuid(detail::root_uuid_at(bytes, 40)),
            generations::Checkpoint::decode(bytes.subspan(56, 192)),
            *head};
        detail::validate_physical_recovery(record);
        return record;
    } catch (const base::Damaged &) {
        throw DatabaseRefused(Refusal::damaged);
    }
}

inline std::optional<PhysicalRecoveryRecord>
select_physical_recovery(const std::optional<PhysicalRecoveryRecord> &first,
                         const std::optional<PhysicalRecoveryRecord> &second) {
    if (first && second && first->revision == second->revision && *first != *second) {
        throw DatabaseRefused(Refusal::damaged);
    }
    return !first ? second : (!second || first->revision >= second->revision ? first : second);
}
} // namespace gyldan::mapped
