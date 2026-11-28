#pragma once
#include <gyldan/base/tree_layout.h>
#include <algorithm>
#include <array>
#include <exception>
#include <limits>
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

inline constexpr bool tree_layout_fits_segment(base::TreeLayout layout,
                                              SegmentSize capacity) noexcept {
    // Generations reserves the first 8 KiB when bounding a single allocation.
    // Each radix branch needs at least one 64-bit stored reference per slot.
    const auto payload = base::NumberAccess::raw(capacity.bytes()) - 8192;
    return layout.valid() && layout.radix_node_size <= payload / sizeof(std::uint64_t);
}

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
    wrong_working_set,
    invalid_lineage,
    activation_not_durable,
    activation_changed,
    sequence_exhausted,
    control_only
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

template <class Domain>
class RootOrdinal : public base::TypedNumber<RootOrdinal<Domain>, std::uint64_t> {
    friend struct base::NumberAccess;

    explicit constexpr RootOrdinal(std::uint64_t value)
        : base::TypedNumber<RootOrdinal<Domain>, std::uint64_t>(value) {}

    static constexpr RootOrdinal from_representation(std::uint64_t value) {
        if (value == 0) {
            throw DatabaseRefused(Refusal::damaged);
        }
        return RootOrdinal(value);
    }

  public:
    static constexpr RootOrdinal first() noexcept {
        return RootOrdinal(1);
    }

    RootOrdinal next() const {
        if (this->raw() == std::numeric_limits<std::uint64_t>::max()) {
            throw DatabaseRefused(Refusal::sequence_exhausted);
        }
        return RootOrdinal(this->raw() + 1);
    }
};
using HeadSequence = RootOrdinal<struct HeadSequenceDomain>;
using Incarnation = RootOrdinal<struct IncarnationDomain>;
using RootRevision = RootOrdinal<struct RootRevisionDomain>;

struct RootIdentity {
    catalog::DatabaseId database;
    catalog::UnitId unit;
    catalog::WorkingSetId set;
    catalog::FileId file;
    friend bool operator==(const RootIdentity &, const RootIdentity &) = default;
};

class ReplayAnchor {
    std::array<std::uint8_t, 64> before_{};
    base::Uuid own_;
    std::optional<base::Uuid> previous_;

    ReplayAnchor(std::array<std::uint8_t, 64> before, base::Uuid own,
                 std::optional<base::Uuid> previous)
        : before_(before), own_(own), previous_(previous) {}

  public:
    static ReplayAnchor from_bytes(base::ByteView before, base::Uuid own,
                                   std::optional<base::Uuid> previous = {}) {
        if (before.size() != 64 || own.is_nil() || (previous && previous->is_nil())) {
            throw DatabaseRefused(Refusal::damaged);
        }
        std::array<std::uint8_t, 64> bytes{};
        std::copy(before.begin(), before.end(), bytes.begin());
        return {bytes, own, previous};
    }

    const auto &before() const noexcept {
        return before_;
    }

    base::Uuid own() const noexcept {
        return own_;
    }

    std::optional<base::Uuid> previous() const noexcept {
        return previous_;
    }

    friend bool operator==(const ReplayAnchor &, const ReplayAnchor &) = default;
};

struct RootHead {
    HeadSequence sequence;
    generations::PublicationAddress address;
    GenerationNumber generation;
    std::optional<ReplayAnchor> anchor;
    friend bool operator==(const RootHead &, const RootHead &) = default;
};
enum class RootPhase { prepared, active, replaced };

struct SuccessorEvidence {
    RootIdentity identity;
    Incarnation incarnation;
    RootHead intent;
    friend bool operator==(const SuccessorEvidence &, const SuccessorEvidence &) = default;
};

struct RootLineage {
    RootRevision revision = RootRevision::first();
    Incarnation incarnation = Incarnation::first();
    RootPhase phase = RootPhase::prepared;
    std::optional<RootIdentity> predecessor{};
    std::optional<RootHead> intent{};
    std::optional<SuccessorEvidence> successor{};
    friend bool operator==(const RootLineage &, const RootLineage &) = default;
};
using PhysicalRecoveryRevision = RootOrdinal<struct PhysicalRecoveryRevisionDomain>;
enum class PhysicalRecoveryPhase { retiring, ready };

struct PhysicalRecoveryRecord {
    PhysicalRecoveryRevision revision;
    PhysicalRecoveryPhase phase;
    base::Uuid nonce;
    catalog::FileId source_certificate;
    generations::Checkpoint checkpoint;
    RootHead head;
    friend bool operator==(const PhysicalRecoveryRecord &,
                           const PhysicalRecoveryRecord &) = default;
};
struct UnitSpec;

class RootSnapshot {
    catalog::CommonHeader common_;
    RootLineage lineage_;
    RootHead head_;
    Availability availability_;
    Standing standing_;
    files::BootIdentity boot_;
    Tier tier_;
    SegmentSize capacity_;
    std::optional<PhysicalRecoveryRecord> physical_recovery_;
    base::TreeLayout tree_layout_;

  public:
    RootSnapshot(catalog::CommonHeader common, RootLineage lineage, RootHead head,
                 Availability availability, Standing standing, files::BootIdentity boot, Tier tier,
                 SegmentSize capacity, std::optional<PhysicalRecoveryRecord> physical_recovery = {},
                 base::TreeLayout tree_layout = {})
        : common_(std::move(common)), lineage_(std::move(lineage)), head_(std::move(head)),
          availability_(availability), standing_(standing), boot_(boot), tier_(tier),
          capacity_(capacity), physical_recovery_(std::move(physical_recovery)),
          tree_layout_(tree_layout) {}

    RootIdentity identity() const {
        return {common_.database, common_.unit, *common_.coordinates.working_set(), common_.file};
    }

    const catalog::CommonHeader &common() const noexcept {
        return common_;
    }

    const RootLineage &lineage() const noexcept {
        return lineage_;
    }

    const RootHead &head() const noexcept {
        return head_;
    }

    const std::optional<PhysicalRecoveryRecord> &physical_recovery() const noexcept {
        return physical_recovery_;
    }

    Availability availability() const noexcept {
        return availability_;
    }

    Standing standing() const noexcept {
        return standing_;
    }

    Tier tier() const noexcept {
        return tier_;
    }

    SegmentSize capacity() const noexcept {
        return capacity_;
    }

    base::TreeLayout tree_layout() const noexcept {
        return tree_layout_;
    }

    files::BootIdentity recorded_boot() const noexcept {
        return boot_;
    }

    Trust boot_trust(const files::BootIdentity &current) const noexcept {
        return standing_ == Standing::current && !boot_.is_none() && boot_ == current
                   ? Trust::trusted
                   : Trust::not_trusted;
    }

    UnitSpec unit_spec(const catalog::NamingContext &naming) const;
};

struct UnitSpec {
    catalog::NamingContext naming;
    catalog::WorkingSetId set;
    Tier tier;
    SegmentSize capacity = SegmentSize::standard();
    Availability initial_availability = Availability::ready;
    Incarnation incarnation = Incarnation::first();
    std::optional<RootIdentity> predecessor{};
    base::TreeLayout tree_layout{};
};

inline UnitSpec RootSnapshot::unit_spec(const catalog::NamingContext &naming) const {
    if (naming.handle.database != common_.database || naming.handle.unit != common_.unit ||
        naming.handle.parents != common_.parents) {
        throw DatabaseRefused(Refusal::wrong_working_set);
    }
    return {naming,
            *common_.coordinates.working_set(),
            tier_,
            capacity_,
            availability_,
            lineage_.incarnation,
            lineage_.predecessor,
            tree_layout_};
}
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
inline constexpr std::uint64_t root_first_object = 8192;
inline constexpr std::size_t root_common_limit = 256;
inline constexpr std::size_t head_bytes = 256;
inline constexpr std::array<std::size_t, 2> head_offsets{512, 4096};
inline constexpr std::size_t lineage_bytes = 768;
inline constexpr std::array<std::size_t, 2> lineage_offsets{1024, 2048};
inline constexpr std::size_t seal_offset = 32;
inline constexpr std::size_t seal_bytes = 48;
inline constexpr std::size_t publication_offset = 32;
inline constexpr std::size_t replaced_offset = 40;
inline constexpr std::size_t ready_offset = 48;
inline constexpr std::size_t boot_offset = 64;
inline constexpr std::size_t boot_bytes = 80;
inline constexpr std::size_t root_tree_layout_offset = boot_offset + boot_bytes;
inline constexpr std::size_t root_tree_layout_values = 16;
inline constexpr std::size_t root_tree_layout_bytes = 24;
static_assert(root_tree_layout_offset + root_tree_layout_bytes <= root_header_bytes);
} // namespace detail
} // namespace gyldan::mapped
