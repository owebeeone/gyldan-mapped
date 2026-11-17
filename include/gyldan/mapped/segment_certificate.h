#pragma once
#include <gyldan/mapped/checkpoint_origin.h>
#include <gyldan/mapped/segment_header.h>

namespace gyldan::mapped {
struct SegmentCertificate {
    catalog::CommonHeader common;
    SegmentNumber number;
    Tier tier;
    SegmentSize capacity;
    SealRecord seal;
    CheckpointOrigin opened;
    CheckpointOrigin sealing;
};

inline void validate_certificate(const SegmentCertificate &certificate) {
    detail::validate_origin(certificate.opened);
    detail::validate_origin(certificate.sealing);
    const auto &common = certificate.common;
    if (common.role != catalog::FileRole::unit_segment ||
        common.kind != catalog::FileKind::segment() ||
        common.version.major != catalog::MajorVersion::of(2) ||
        common.database != certificate.opened.root.database ||
        common.unit != certificate.opened.root.unit ||
        common.coordinates.working_set() != certificate.opened.root.set ||
        common.coordinates.segment_number() !=
            catalog::SegmentNumber::of(detail::raw(certificate.number)) ||
        certificate.opened.root != certificate.sealing.root ||
        certificate.opened.incarnation != certificate.sealing.incarnation ||
        certificate.opened.publication_generation > certificate.sealing.publication_generation ||
        certificate.sealing.publication_generation != certificate.seal.generation ||
        certificate.opened.before.allocation_mark().segment() > certificate.number ||
        certificate.sealing.before.allocation_mark().segment() > certificate.number ||
        detail::raw(certificate.opened.before.allocation_mark().next_free()) >
            detail::raw(certificate.capacity) ||
        detail::raw(certificate.sealing.before.allocation_mark().next_free()) >
            detail::raw(certificate.capacity) ||
        (certificate.sealing.before.allocation_mark().segment() == certificate.number &&
         certificate.sealing.before.allocation_mark().next_free() > certificate.seal.used_end) ||
        (certificate.opened.before.allocation_mark().segment() == certificate.number &&
         detail::raw(certificate.opened.before.allocation_mark().next_free()) !=
             detail::first_object) ||
        detail::raw(certificate.seal.used_end) < detail::first_object ||
        detail::raw(certificate.seal.used_end) > detail::raw(certificate.capacity)) {
        throw DatabaseRefused(Refusal::damaged, certificate.number);
    }
}

inline base::Bytes encode_certificate(const SegmentCertificate &certificate) {
    validate_certificate(certificate);
    base::Bytes bytes(segment_certificate_bytes, 0);
    detail::root_put(bytes, 0, 0x67796c6365727431ULL);
    detail::root_uuid(bytes, 8, certificate.common.file.uuid());
    detail::root_uuid(bytes, 24, certificate.common.database.uuid());
    detail::root_uuid(bytes, 40, certificate.common.unit.uuid());
    detail::root_uuid(bytes, 56, certificate.opened.root.set.uuid());
    detail::root_put(bytes, 72, detail::raw(certificate.number), 2);
    detail::root_put(bytes, 74, detail::raw(certificate.tier), 2);
    detail::root_put(bytes, 80, detail::raw(certificate.capacity));
    const auto seal = encode_seal(certificate.seal);
    std::copy(seal.begin(), seal.end(), bytes.begin() + 88);
    const auto opened = encode_origin(certificate.opened),
               sealing = encode_origin(certificate.sealing);
    std::copy(opened.begin(), opened.end(), bytes.begin() + 136);
    std::copy(sealing.begin(), sealing.end(), bytes.begin() + 648);
    detail::root_put(bytes, 1160, detail::raw(base::Crc32c::of(base::ByteView(bytes).first(1160))),
                     4);
    return bytes;
}

inline SegmentCertificate decode_certificate(const catalog::CommonHeader &common,
                                             base::ByteView bytes) {
    if (bytes.size() != segment_certificate_bytes ||
        detail::root_get(bytes, 0) != 0x67796c6365727431ULL ||
        detail::root_get(bytes, 1160, 4) != detail::raw(base::Crc32c::of(bytes.first(1160))) ||
        !detail::root_zero(bytes, 76, 80) || !detail::root_zero(bytes, 1164, 1168) ||
        detail::root_uuid_at(bytes, 8) != common.file.uuid() ||
        detail::root_uuid_at(bytes, 24) != common.database.uuid() ||
        detail::root_uuid_at(bytes, 40) != common.unit.uuid() ||
        !common.coordinates.working_set() ||
        detail::root_uuid_at(bytes, 56) != common.coordinates.working_set()->uuid() ||
        !SegmentSize::allows(base::ByteCount::bytes(detail::root_get(bytes, 80)))) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto capacity = SegmentSize::of(base::ByteCount::bytes(detail::root_get(bytes, 80)));
    const auto seal = read_seal(bytes.subspan(88, detail::seal_bytes), capacity);
    if (!seal) {
        throw DatabaseRefused(Refusal::damaged);
    }
    SegmentCertificate result{
        common,
        SegmentNumber::at(static_cast<std::uint16_t>(detail::root_get(bytes, 72, 2))),
        Tier::of(static_cast<std::uint16_t>(detail::root_get(bytes, 74, 2))),
        capacity,
        *seal,
        decode_origin(bytes.subspan(136, checkpoint_origin_bytes)),
        decode_origin(bytes.subspan(648, checkpoint_origin_bytes))};
    validate_certificate(result);
    return result;
}

template <files::File File>
std::optional<SegmentCertificate> inspect_certificate(File &file,
                                                      const catalog::KnownFile &observed) {
    if (file.physical() != observed.physical ||
        observed.header.role != catalog::FileRole::unit_segment) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto readers = kind_readers();
    const auto prefix = catalog::probe_header(
        file.read(base::ByteOffset::zero(), catalog::fixed_prefix_size()), readers.registry());
    if (prefix.result.check != catalog::HeaderCheck::good) {
        throw DatabaseRefused(Refusal::unsupported_format);
    }
    const auto bytes = file.read(base::ByteOffset::zero(), *prefix.required);
    const auto decoded = catalog::read_header(bytes, readers.registry());
    if (decoded.check != catalog::HeaderCheck::good || *decoded.header != observed.header ||
        decoded.layout->kind.from != observed.layout.kind.from ||
        decoded.layout->kind.count != observed.layout.kind.count ||
        observed.common_bytes !=
            base::Bytes(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(detail::raw(
                                                           decoded.layout->kind.from)))) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto kind = base::ByteView(bytes).subspan(
        static_cast<std::size_t>(detail::raw(decoded.layout->kind.from)),
        static_cast<std::size_t>(detail::raw(decoded.layout->kind.count)));
    const auto header = read_segment_header(kind);
    // Metadata remains usable to reconstruct a truncated body at its original
    // full capacity. Retained body admission separately enforces exact EOF.
    if (!header.restart_capable) {
        return {};
    }
    const auto encoded = kind.subspan(segment_certificate_offset, segment_certificate_bytes);
    if (detail::root_zero(encoded, 0, encoded.size())) {
        return {};
    }
    auto result = decode_certificate(observed.header, encoded);
    if (!header.seal || result.number != header.number || result.tier != header.tier ||
        result.capacity != header.capacity || result.seal.used_end != header.seal->used_end ||
        result.seal.generation != header.seal->generation ||
        result.seal.checksum != header.seal->checksum) {
        throw DatabaseRefused(Refusal::damaged, header.number);
    }
    return result;
}
} // namespace gyldan::mapped
