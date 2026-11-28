#pragma once
#include <gyldan/mapped/physical_recovery_codec.h>

namespace gyldan::mapped {
namespace detail {
inline std::uint64_t get(base::ByteView bytes, std::size_t at, std::size_t width = 8) {
    if (at > bytes.size() || width > bytes.size() - at) {
        throw DatabaseRefused(Refusal::damaged);
    }
    std::uint64_t result = 0;
    for (std::size_t i = 0; i < width; ++i) {
        result = (result << 8) | bytes[at + i];
    }
    return result;
}

inline void put(base::Bytes &bytes, std::size_t at, std::uint64_t value, std::size_t width = 8) {
    for (std::size_t i = width; i != 0; --i) {
        bytes.at(at + i - 1) = static_cast<std::uint8_t>(value & 255);
        value >>= 8;
    }
}

inline bool checksum_good(base::ByteView bytes, std::size_t payload) {
    return raw(base::Crc32c::of(bytes.first(payload))) == get(bytes, payload, 4);
}

inline void checksum(base::Bytes &bytes, std::size_t payload) {
    put(bytes, payload, raw(base::Crc32c::of(base::ByteView(bytes).first(payload))), 4);
}

inline constexpr std::uint64_t segment_magic = 0x67796c7365673031ULL;
inline constexpr std::uint64_t segment_magic_v2 = 0x67796c7365673032ULL;
inline constexpr std::uint64_t root_magic = 0x67796c726f6f7434ULL;
inline constexpr catalog::FormatVersion root_format_version{catalog::MajorVersion::of(4),
                                                            catalog::MinorVersion::of(0)};
inline constexpr std::uint64_t seal_magic = 0x67796c7365616c31ULL;
} // namespace detail

inline constexpr catalog::FormatVersion segment_format_version{catalog::MajorVersion::of(2),
                                                               catalog::MinorVersion::of(0)};

struct SegmentHeader {
    SegmentNumber number;
    Tier tier;
    SegmentSize capacity;
    std::optional<SealRecord> seal;
    bool restart_capable = false;
};

inline base::Bytes encode_seal(const SealRecord &seal) {
    if (detail::raw(seal.used_end) < detail::first_object ||
        detail::raw(seal.used_end) > detail::address_end) {
        throw DatabaseRefused(Refusal::damaged);
    }
    base::Bytes bytes(detail::seal_bytes, 0);
    detail::put(bytes, 0, detail::seal_magic);
    detail::put(bytes, 8, detail::raw(seal.used_end) - detail::first_object);
    detail::put(bytes, 16, detail::raw(seal.checksum), 4);
    detail::put(bytes, 24, detail::raw(seal.generation));
    detail::checksum(bytes, 40);
    return bytes;
}

inline std::optional<SealRecord> read_seal(base::ByteView bytes, SegmentSize capacity) {
    if (bytes.size() != detail::seal_bytes || !detail::checksum_good(bytes, 40)) {
        return {};
    }
    if (detail::get(bytes, 0) != detail::seal_magic) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto length = detail::get(bytes, 8);
    const auto generation = detail::get(bytes, 24);
    if (length > detail::raw(capacity) - detail::first_object || generation == 0 ||
        detail::get(bytes, 20, 4) != 0 || detail::get(bytes, 32) != 0 ||
        detail::get(bytes, 44, 4) != 0) {
        throw DatabaseRefused(Refusal::damaged);
    }
    return SealRecord{base::ByteOffset::at(detail::first_object + length),
                      base::NumberAccess::make<base::Checksum32>(
                          static_cast<std::uint32_t>(detail::get(bytes, 16, 4))),
                      base::NumberAccess::make<GenerationNumber>(generation)};
}

inline base::Bytes encode_segment_header(SegmentNumber number, Tier tier, SegmentSize capacity) {
    base::Bytes bytes(detail::segment_header_bytes, 0);
    detail::put(bytes, 0, detail::segment_magic);
    detail::put(bytes, 8, detail::raw(capacity));
    detail::put(bytes, 16, detail::raw(number), 2);
    detail::put(bytes, 18, detail::raw(tier), 2);
    detail::checksum(bytes, 24);
    return bytes;
}

inline base::Bytes encode_segment_header_v2(SegmentNumber number, Tier tier, SegmentSize capacity) {
    auto bytes = encode_segment_header(number, tier, capacity);
    bytes.resize(segment_v2_header_bytes, 0);
    detail::put(bytes, 0, detail::segment_magic_v2);
    detail::checksum(bytes, 24);
    return bytes;
}

inline SegmentHeader read_segment_header(base::ByteView bytes) {
    const auto current = bytes.size() == segment_v2_header_bytes;
    if ((!current && bytes.size() != detail::segment_header_bytes) ||
        detail::get(bytes, 0) != (current ? detail::segment_magic_v2 : detail::segment_magic) ||
        !detail::checksum_good(bytes, 24) || detail::get(bytes, 20, 4) != 0 ||
        detail::get(bytes, 28, 4) != 0) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto size = base::ByteCount::bytes(detail::get(bytes, 8));
    if (!SegmentSize::allows(size)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto capacity = SegmentSize::of(size);
    return {SegmentNumber::at(static_cast<std::uint16_t>(detail::get(bytes, 16, 2))),
            Tier::of(static_cast<std::uint16_t>(detail::get(bytes, 18, 2))), capacity,
            read_seal(bytes.subspan(detail::seal_offset, detail::seal_bytes), capacity), current};
}

inline base::Bytes encode_root_header(Tier tier, SegmentSize capacity, std::size_t common = 120,
                                     base::TreeLayout tree_layout = {}) {
    if (!tree_layout_fits_segment(tree_layout, capacity)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    base::Bytes bytes(detail::root_header_bytes, 0);
    detail::put(bytes, 0, detail::root_magic);
    detail::put(bytes, 8, detail::raw(capacity));
    detail::put(bytes, 16, detail::raw(tier), 2);
    detail::put(bytes, 18, common, 2);
    detail::checksum(bytes, 24);
    detail::put(bytes, detail::ready_offset, 1);
    const auto layout_at = detail::root_tree_layout_offset;
    detail::put(bytes, layout_at, tree_layout.bplus_node_size);
    detail::put(bytes, layout_at + 8, tree_layout.radix_node_size);
    const auto layout_bytes = base::ByteView(bytes).subspan(layout_at, detail::root_tree_layout_values);
    detail::put(bytes, layout_at + detail::root_tree_layout_values,
                detail::raw(base::Crc32c::of(layout_bytes)), 4);
    return bytes;
}

inline base::TreeLayout validate_root_header(base::ByteView bytes, Tier tier, SegmentSize capacity) {
    if (bytes.size() < detail::root_header_bytes || detail::get(bytes, 0) != detail::root_magic ||
        !detail::checksum_good(bytes, 24) || detail::get(bytes, 8) != detail::raw(capacity) ||
        detail::get(bytes, 16, 2) != detail::raw(tier) ||
        detail::get(bytes, 18, 2) > detail::root_common_limit ||
        detail::get(bytes, 20, 4) != 0 || detail::get(bytes, 28, 4) != 0) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto layout_bytes = bytes.subspan(detail::root_tree_layout_offset,
                                            detail::root_tree_layout_bytes);
    const base::TreeLayout layout{.bplus_node_size = detail::get(layout_bytes, 0),
                                  .radix_node_size = detail::get(layout_bytes, 8)};
    if (!detail::checksum_good(layout_bytes, detail::root_tree_layout_values) ||
        detail::get(layout_bytes, 20, 4) != 0 || !tree_layout_fits_segment(layout, capacity)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    return layout;
}

inline RootSnapshot read_root_kind(const catalog::CommonHeader &common, base::ByteView bytes) {
    if (common.version.major != detail::root_format_version.major) {
        throw DatabaseRefused(Refusal::unsupported_format);
    }
    const auto owner = detail::root_identity(common);
    if (bytes.size() < detail::root_header_bytes) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto common_size = static_cast<std::size_t>(detail::get(bytes, 18, 2));
    if (common_size < detail::raw(catalog::smallest_common_header()) ||
        common_size > detail::root_common_limit ||
        common_size + bytes.size() != detail::root_first_object || common_size % 8 != 0 ||
        !SegmentSize::allows(base::ByteCount::bytes(detail::get(bytes, 8)))) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto capacity = SegmentSize::of(base::ByteCount::bytes(detail::get(bytes, 8)));
    const auto tier = Tier::of(static_cast<std::uint16_t>(detail::get(bytes, 16, 2)));
    const auto tree_layout = validate_root_header(bytes, tier, capacity);
    const auto at = [&](std::size_t offset, std::size_t count) {
        return bytes.subspan(offset - common_size, count);
    };
    auto head = detail::select_heads(
        detail::decode_head(at(detail::head_offsets[0], detail::head_bytes), owner.file),
        detail::decode_head(at(detail::head_offsets[1], detail::head_bytes), owner.file));
    auto lineage = detail::select_lineage(
        detail::decode_lineage(at(detail::lineage_offsets[0], detail::lineage_bytes), owner),
        detail::decode_lineage(at(detail::lineage_offsets[1], detail::lineage_bytes), owner));
    const auto physical_first = at(physical_recovery_offsets[0], physical_recovery_bytes);
    const auto physical_second = at(physical_recovery_offsets[1], physical_recovery_bytes);
    auto physical = select_physical_recovery(decode_physical_recovery(physical_first, owner.file),
                                             decode_physical_recovery(physical_second, owner.file));
    if (!physical && (!detail::root_zero(physical_first, 0, physical_first.size()) ||
                      !detail::root_zero(physical_second, 0, physical_second.size()))) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto ready = detail::get(bytes, detail::ready_offset),
               replaced = detail::get(bytes, detail::replaced_offset);
    if (ready > 1 || replaced > 1 || (ready && (replaced || lineage.phase != RootPhase::active)) ||
        (lineage.intent && lineage.intent->sequence > head.sequence)) {
        throw DatabaseRefused(Refusal::invalid_lineage);
    }
    auto boot = files::BootIdentity::none();
    const auto boot_bytes = bytes.subspan(detail::boot_offset, detail::boot_bytes);
    const auto length = detail::get(boot_bytes, 0);
    if (length > 0 && length <= 64 && detail::checksum_good(boot_bytes, 72)) {
        boot = files::BootIdentity::from_bytes(
            boot_bytes.subspan(8, static_cast<std::size_t>(length)));
    }
    const auto retiring = physical && physical->phase == PhysicalRecoveryPhase::retiring;
    return {common,
            std::move(lineage),
            std::move(head),
            ready && !retiring ? Availability::ready : Availability::rebuilding,
            retiring || replaced || lineage.phase == RootPhase::replaced ? Standing::replaced
                                                                         : Standing::current,
            boot,
            tier,
            capacity,
            std::move(physical),
            tree_layout};
}

inline catalog::KindReaders kind_readers() {
    catalog::KindReaders readers;
    const auto add = [&](catalog::FileKind kind, std::size_t size, catalog::FileRole role,
                         auto reader) {
        readers.add({kind,
                     catalog::MajorVersion::of(1),
                     base::ByteCount::bytes(size),
                     base::ByteCount::bytes(size),
                     {role}},
                    reader);
    };
    add(catalog::FileKind::segment(), detail::segment_header_bytes, catalog::FileRole::unit_segment,
        [](const auto &, base::ByteView bytes) -> catalog::KindMetadata {
            try {
                auto header = read_segment_header(bytes);
                return {catalog::KindCheck::good,
                        {},
                        header.seal ? catalog::Lifetime::closed : catalog::Lifetime::written,
                        header.seal ? std::optional(header.seal->checksum) : std::nullopt};
            } catch (const DatabaseRefused &) {
                return {catalog::KindCheck::damaged,
                        catalog::KindProblem{catalog::KindIssue::invalid_value, {}, {}},
                        {},
                        {}};
            }
        });
    readers.add({catalog::FileKind::segment(),
                 segment_format_version.major,
                 base::ByteCount::bytes(segment_v2_header_bytes),
                 base::ByteCount::bytes(segment_v2_header_bytes),
                 {catalog::FileRole::unit_segment}},
                [](const auto &, base::ByteView bytes) -> catalog::KindMetadata {
                    try {
                        const auto header = read_segment_header(bytes);
                        return {catalog::KindCheck::good,
                                {},
                                header.seal ? catalog::Lifetime::closed
                                            : catalog::Lifetime::written,
                                header.seal ? std::optional(header.seal->checksum) : std::nullopt};
                    } catch (const DatabaseRefused &) {
                        return {catalog::KindCheck::damaged,
                                catalog::KindProblem{catalog::KindIssue::invalid_value, {}, {}},
                                {},
                                {}};
                    }
                });
    readers.add({catalog::FileKind::root(),
                 detail::root_format_version.major,
                 base::ByteCount::bytes(detail::root_first_object - detail::root_common_limit),
                 base::ByteCount::bytes(detail::root_first_object),
                 {catalog::FileRole::unit_root}},
                [](const auto &common, base::ByteView bytes) -> catalog::KindMetadata {
                    try {
                        static_cast<void>(read_root_kind(common, bytes));
                    } catch (const DatabaseRefused &) {
                        return {catalog::KindCheck::damaged,
                                catalog::KindProblem{catalog::KindIssue::bad_checksum, {}, {}},
                                {},
                                {}};
                    }
                    return {catalog::KindCheck::good, {}, catalog::Lifetime::written, {}};
                });
    return readers;
}

template <class Mapping = files::Mapping, files::File File>
RootSnapshot inspect_root(File &file, const catalog::KnownFile &observed) {
    if (file.physical() != observed.physical) {
        throw DatabaseRefused(Refusal::damaged);
    }
    if (file.length() != base::ByteCount::bytes(65536)) {
        throw DatabaseRefused(Refusal::wrong_length);
    }
    const auto readers = kind_readers();
    const auto prefix = catalog::probe_header(
        file.read(base::ByteOffset::zero(), catalog::fixed_prefix_size()), readers.registry());
    if (prefix.result.check != catalog::HeaderCheck::good) {
        throw DatabaseRefused(Refusal::unsupported_format);
    }
    auto bytes = file.read(base::ByteOffset::zero(), *prefix.required);
    const auto decoded = catalog::read_header(bytes, readers.registry());
    if (decoded.check != catalog::HeaderCheck::good || *decoded.header != observed.header ||
        detail::raw(decoded.layout->body) != detail::root_first_object ||
        detail::raw(decoded.layout->kind.from) != detail::raw(observed.layout.kind.from) ||
        observed.common_bytes !=
            base::Bytes(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(detail::raw(
                                                           decoded.layout->kind.from)))) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto start = static_cast<std::size_t>(detail::raw(decoded.layout->kind.from));
    // Live heads/readiness are mapping operations. ReadFile/pread and a mapped
    // view are not assumed to provide a coherent live publication interface.
    auto mapping =
        Mapping::map(file, base::Alignment::bytes(65536), files::MappingAccess::read_only);
    const auto owner = detail::root_identity(*decoded.header);
    const auto head =
        detail::load_live_head(mapping.base(), owner.file, start + detail::publication_offset);
    const auto encoded = detail::encode_head(head, owner.file);
    for (const auto offset : detail::head_offsets) {
        std::copy(encoded.begin(), encoded.end(),
                  bytes.begin() + static_cast<std::ptrdiff_t>(offset));
    }
    for (const auto offset : {detail::ready_offset, detail::replaced_offset}) {
        auto *word = reinterpret_cast<std::uint64_t *>(mapping.base() + start + offset);
        std::uint64_t value = std::atomic_ref<std::uint64_t>(*word).load(std::memory_order_acquire);
        std::memcpy(bytes.data() + start + offset, &value, sizeof(value));
    }
    auto result = read_root_kind(*decoded.header, base::ByteView(bytes).subspan(start));
    if (detail::get(base::ByteView(bytes).subspan(start), 18, 2) != start) {
        throw DatabaseRefused(Refusal::damaged);
    }
    return result;
}
} // namespace gyldan::mapped
