#pragma once
#include <gyldan/mapped/root_codec.h>

namespace gyldan::mapped {
// A proposed allocation origin is not restart evidence by itself. Its target
// publication must be represented, and a final seal certificate made durable.
struct CheckpointOrigin {
    RootIdentity root;
    Incarnation incarnation;
    GenerationNumber publication_generation;
    generations::Checkpoint before;
    std::optional<ReplayAnchor> represented;
    std::optional<ReplayAnchor> replay;
    friend bool operator==(const CheckpointOrigin &, const CheckpointOrigin &) = default;
};

inline constexpr std::size_t checkpoint_origin_bytes = 512;
inline constexpr std::size_t segment_certificate_bytes = 1168;
inline constexpr std::size_t provisional_origin_offset = 80;
inline constexpr std::size_t segment_certificate_offset =
    provisional_origin_offset + checkpoint_origin_bytes;
inline constexpr std::size_t segment_v2_header_bytes =
    segment_certificate_offset + segment_certificate_bytes;

namespace detail {
inline constexpr std::uint64_t origin_magic = 0x67796c6f72673031ULL;

inline void validate_origin(const CheckpointOrigin &origin) {
    const auto prior = raw(origin.before.generation());
    if (prior == std::numeric_limits<std::uint64_t>::max() ||
        raw(origin.publication_generation) != prior + 1 || origin.root.database.uuid().is_nil() ||
        origin.root.unit.uuid().is_nil() || origin.root.set.uuid().is_nil() ||
        origin.root.file.uuid().is_nil()) {
        throw DatabaseRefused(Refusal::damaged);
    }
}

inline void origin_anchor(std::span<std::uint8_t> bytes, std::size_t at,
                          const ReplayAnchor &anchor) noexcept {
    std::copy(anchor.before().begin(), anchor.before().end(),
              bytes.begin() + static_cast<std::ptrdiff_t>(at));
    root_uuid(bytes, at + 64, anchor.own());
    if (anchor.previous()) {
        root_uuid(bytes, at + 80, *anchor.previous());
    }
}

inline ReplayAnchor origin_anchor_at(base::ByteView bytes, std::size_t at) {
    const auto previous = root_uuid_at(bytes, at + 80);
    return ReplayAnchor::from_bytes(bytes.subspan(at, 64), root_uuid_at(bytes, at + 64),
                                    previous.is_nil() ? std::nullopt : std::optional(previous));
}
} // namespace detail

inline std::array<std::uint8_t, checkpoint_origin_bytes>
encode_origin(const CheckpointOrigin &origin) {
    detail::validate_origin(origin);
    std::array<std::uint8_t, checkpoint_origin_bytes> bytes{};
    detail::root_put(bytes, 0, detail::origin_magic);
    detail::identity_into(bytes, 8, origin.root);
    detail::root_put(bytes, 72, detail::raw(origin.incarnation));
    detail::root_put(bytes, 80, detail::raw(origin.publication_generation));
    const auto checkpoint = origin.before.encode();
    std::copy(checkpoint.begin(), checkpoint.end(), bytes.begin() + 88);
    detail::root_put(bytes, 280, (origin.represented ? 1U : 0U) | (origin.replay ? 2U : 0U));
    if (origin.represented) {
        detail::origin_anchor(bytes, 288, *origin.represented);
    }
    if (origin.replay) {
        detail::origin_anchor(bytes, 384, *origin.replay);
    }
    detail::root_put(bytes, 504, detail::raw(base::Crc32c::of(base::ByteView(bytes).first(504))),
                     4);
    return bytes;
}

inline CheckpointOrigin decode_origin(base::ByteView bytes) {
    if (bytes.size() != checkpoint_origin_bytes ||
        detail::root_get(bytes, 0) != detail::origin_magic ||
        detail::root_get(bytes, 504, 4) != detail::raw(base::Crc32c::of(bytes.first(504))) ||
        !detail::root_zero(bytes, 480, 504) || !detail::root_zero(bytes, 508, 512)) {
        throw DatabaseRefused(Refusal::damaged);
    }
    const auto flags = detail::root_get(bytes, 280);
    if (flags > 3 || (!(flags & 1) && !detail::root_zero(bytes, 288, 384)) ||
        (!(flags & 2) && !detail::root_zero(bytes, 384, 480))) {
        throw DatabaseRefused(Refusal::damaged);
    }
    try {
        CheckpointOrigin result{
            detail::identity_at(bytes, 8),
            base::NumberAccess::make<Incarnation>(detail::root_get(bytes, 72)),
            base::NumberAccess::make<GenerationNumber>(detail::root_get(bytes, 80)),
            generations::Checkpoint::decode(bytes.subspan(88, 192)),
            (flags & 1) ? std::optional(detail::origin_anchor_at(bytes, 288)) : std::nullopt,
            (flags & 2) ? std::optional(detail::origin_anchor_at(bytes, 384)) : std::nullopt};
        detail::validate_origin(result);
        return result;
    } catch (const base::Damaged &) {
        throw DatabaseRefused(Refusal::damaged);
    }
}
} // namespace gyldan::mapped
