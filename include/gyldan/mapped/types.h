#pragma once
#include <exception>
#include <optional>
#include <span>
#include <gyldan/catalog/catalog.h>
#include <gyldan/generations/generations.h>

namespace gyldan::mapped {
using SegmentNumber = generations::SegmentNumber;
using SegmentSize = generations::SegmentSize;
using GenerationNumber = generations::GenerationNumber;
using AllocationMark = generations::AllocationMark;
using Tier = generations::Tier;
enum class Access { reader, writer, rebuilding };
enum class Availability { ready, rebuilding };
enum class Trust { trusted, not_trusted };
enum class MappingState { not_mapped, mapped };
enum class Standing { current, replaced };
enum class SealCheck { matches, differs, not_sealed };
enum class Refusal {
    missing,
    already_there,
    not_segment,
    other_kind,
    unsupported_format,
    damaged,
    other_database,
    wrong_number,
    wrong_length,
    replaced,
    rebuilding,
    read_only,
    preparation_required,
    publication_quarantined,
    wrong_working_set
};
class DatabaseRefused : public std::runtime_error {
    Refusal reason_;
    std::optional<SegmentNumber> segment_;

  public:
    explicit DatabaseRefused(Refusal reason, std::optional<SegmentNumber> segment = {})
        : std::runtime_error("mapped space refused"), reason_(reason), segment_(segment) {}
    Refusal reason() const noexcept {
        return reason_;
    }
    std::optional<SegmentNumber> segment() const noexcept {
        return segment_;
    }
};
struct SealRecord {
    base::ByteOffset used_end;
    base::Checksum32 checksum;
    GenerationNumber generation;
    friend bool operator==(const SealRecord &, const SealRecord &) = default;
};
struct UnitSpec {
    catalog::NamingContext naming;
    catalog::WorkingSetId set;
    Tier tier;
    SegmentSize capacity = SegmentSize::standard();
    Availability initial_availability = Availability::ready;
};
enum class SealProgress { idle, completed, protection_failed };
struct SealResult {
    SealProgress progress;
    std::optional<SegmentNumber> segment;
    std::exception_ptr protection_error;
    std::optional<SealRecord> durable_seal{};
};
namespace detail {
template <class N> constexpr auto raw(N n) noexcept {
    return base::NumberAccess::raw(n);
}
inline constexpr std::uint64_t first_object = 4096;
inline constexpr std::uint64_t slice_bytes = std::uint64_t{1} << 22;
inline constexpr std::uint64_t address_end = std::uint64_t{1} << 48;
inline constexpr std::size_t segment_header_bytes = 80;
inline constexpr std::size_t root_header_bytes = 256;
inline constexpr std::size_t seal_offset = 32;
inline constexpr std::size_t seal_bytes = 48;
inline constexpr std::size_t publication_offset = 32;
inline constexpr std::size_t replaced_offset = 40;
inline constexpr std::size_t ready_offset = 48;
inline constexpr std::size_t boot_offset = 64;
inline constexpr std::size_t boot_bytes = 80;
} // namespace detail
} // namespace gyldan::mapped
