#pragma once
#include <gyldan/mapped/types.h>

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
inline constexpr std::uint64_t root_magic = 0x67796c726f6f7431ULL;
inline constexpr std::uint64_t seal_magic = 0x67796c7365616c31ULL;
} // namespace detail
struct SegmentHeader {
    SegmentNumber number;
    Tier tier;
    SegmentSize capacity;
    std::optional<SealRecord> seal;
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
inline SegmentHeader read_segment_header(base::ByteView bytes) {
    if (bytes.size() != detail::segment_header_bytes ||
        detail::get(bytes, 0) != detail::segment_magic || !detail::checksum_good(bytes, 24) ||
        detail::get(bytes, 20, 4) != 0 || detail::get(bytes, 28, 4) != 0) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto size = base::ByteCount::bytes(detail::get(bytes, 8));
    if (!SegmentSize::allows(size)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto capacity = SegmentSize::of(size);
    return {SegmentNumber::at(static_cast<std::uint16_t>(detail::get(bytes, 16, 2))),
            Tier::of(static_cast<std::uint16_t>(detail::get(bytes, 18, 2))), capacity,
            read_seal(bytes.subspan(detail::seal_offset), capacity)};
}
inline base::Bytes encode_root_header(Tier tier, SegmentSize capacity) {
    base::Bytes bytes(detail::root_header_bytes, 0);
    detail::put(bytes, 0, detail::root_magic);
    detail::put(bytes, 8, detail::raw(capacity));
    detail::put(bytes, 16, detail::raw(tier), 2);
    detail::checksum(bytes, 24);
    detail::put(bytes, detail::ready_offset, 1);
    return bytes;
}
inline void validate_root_header(base::ByteView bytes, Tier tier, SegmentSize capacity) {
    if (bytes.size() != detail::root_header_bytes || detail::get(bytes, 0) != detail::root_magic ||
        !detail::checksum_good(bytes, 24) || detail::get(bytes, 8) != detail::raw(capacity) ||
        detail::get(bytes, 16, 2) != detail::raw(tier) || detail::get(bytes, 18, 6) != 0 ||
        detail::get(bytes, 28, 4) != 0) {
        throw DatabaseRefused(Refusal::damaged);
    }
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
    add(catalog::FileKind::root(), detail::root_header_bytes, catalog::FileRole::unit_root,
        [](const auto &, base::ByteView bytes) -> catalog::KindMetadata {
            if (bytes.size() != detail::root_header_bytes ||
                detail::get(bytes, 0) != detail::root_magic || !detail::checksum_good(bytes, 24)) {
                return {catalog::KindCheck::damaged,
                        catalog::KindProblem{catalog::KindIssue::bad_checksum, {}, {}},
                        {},
                        {}};
            }
            return {catalog::KindCheck::good, {}, catalog::Lifetime::written, {}};
        });
    return readers;
}
} // namespace gyldan::mapped
