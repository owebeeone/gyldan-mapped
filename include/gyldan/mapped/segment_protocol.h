#pragma once
#include <gyldan/mapped/segment_header.h>

namespace gyldan::mapped {
// Both byte-image protocol tests and native file jobs use this exact sequence.
// A valid seal surviving a failed guard remains a completed durable seal.
template <class Image>
SealResult finish_seal(Image &image, SegmentNumber number, base::ByteOffset seal_at,
                       SealRecord seal) {
    if (detail::raw(seal.used_end) < detail::first_object ||
        detail::raw(seal.used_end) > detail::address_end) {
        throw DatabaseRefused(Refusal::damaged);
    }
    image.make_read_only();
    const auto count = base::ByteCount::bytes(detail::raw(seal.used_end) - detail::first_object);
    seal.checksum = image.checksum(base::ByteOffset::at(detail::first_object), count);
    image.make_durable(base::ByteOffset::at(detail::first_object), count);
    image.write_seal(seal_at, encode_seal(seal));
    image.sync_seal();
    try {
        image.protect_file();
    } catch (...) {
        return {SealProgress::protection_failed, number, std::current_exception(), seal};
    }
    return {SealProgress::completed, number, {}, seal};
}
} // namespace gyldan::mapped
