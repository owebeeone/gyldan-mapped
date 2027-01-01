#include <gtest/gtest.h>
#include <gyldan/mapped/mapped.h>
#include <gyldan/generations/testing/model.h>
#include <gyldan/generations/testing/provider_model.h>
#include <gyldan/store/testing/allocation_conformance.h>
#include "allocation_probe.h"
#include <filesystem>
#include <thread>
namespace m = gyldan::mapped;
namespace g = gyldan::generations;
namespace b = gyldan::base;
namespace c = gyldan::catalog;
namespace f = gyldan::files;
using Space = m::SegmentFiles<>;
using Count = b::ByteCount;
using Offset = b::ByteOffset;

static b::Uuid uuid(std::uint64_t value) {
    b::Uuid::Bytes bytes{};
    for (std::size_t i = 0; i < 8; ++i) {
        bytes[15 - i] = static_cast<std::uint8_t>(value & 255);
        value >>= 8;
    }
    return b::Uuid::from_bytes(bytes);
}

static m::UnitSpec spec() {
    return {{c::DatabaseStem::from_text("mapped"),
             {c::DatabaseId::from_uuid(uuid(1)), c::UnitId::from_uuid(uuid(1)), {}}},
            c::WorkingSetId::from_uuid(uuid(2)),
            m::Tier::of(1),
            m::SegmentSize::smallest()};
}

class MappedDisk : public ::testing::Test {
  protected:
    std::filesystem::path path =
        std::filesystem::temp_directory_path() / ("mapped-" + f::SystemUuidSource{}.next().text());
    f::DiskFolders folders;
    f::DiskFolders::folder folder = [&] {
        std::filesystem::create_directories(path);
        return folders.open(f::FolderPath::from_native(path));
    }();
    std::optional<Space> space;

    void SetUp() override {
        space.emplace(Space::create_unit(folder, spec()));
        space->record_boot();
    }

    void TearDown() override {
        space.reset();
        for (const auto &name : folder.entries()) {
            folder.remove(name);
        }
        std::filesystem::remove_all(path);
    }

    c::KnownFile segment_info(m::SegmentNumber number) {
        c::Catalog<c::CatalogTraits<f::DiskFolders::folder>> catalog(folder, m::kind_readers());
        auto inventory = catalog.scan();
        const auto *database = inventory.database(spec().naming.handle.database);
        if (database) {
            for (const auto &item : database->files()) {
                if (item.header.coordinates.segment_number() ==
                    c::SegmentNumber::of(b::NumberAccess::raw(number))) {
                    return item;
                }
            }
        }
        throw std::logic_error("missing test segment");
    }

    c::KnownFile root_info(c::WorkingSetId set = spec().set) {
        c::Catalog<c::CatalogTraits<f::DiskFolders::folder>> catalog(folder, m::kind_readers());
        auto inventory = catalog.scan();
        if (const auto *database = inventory.database(spec().naming.handle.database)) {
            for (const auto &item : database->files()) {
                if (item.header.role == c::FileRole::unit_root &&
                    item.header.coordinates.working_set() == set) {
                    return item;
                }
            }
        }
        throw std::logic_error("missing test root");
    }
};

TEST_F(MappedDisk, TypedRootInspectionPreservesCommonHeaderAndAllocatorSettings) {
    const auto known = root_info();
    auto file = folder.open(known.name, {f::FileAccess::read_only});
    const auto root = m::inspect_root(file, known);
    EXPECT_EQ(root.identity(), space->root_identity());
    EXPECT_EQ(root.common(), known.header);
    EXPECT_EQ(root.common().version.major, c::MajorVersion::of(4));
    EXPECT_EQ(root.head().sequence, m::HeadSequence::first());
    EXPECT_EQ(root.head().address, g::Snapshot<Space>::latest(*space).address());
    EXPECT_EQ(root.lineage().phase, m::RootPhase::active);
    EXPECT_EQ(root.lineage().intent, root.head());
    EXPECT_EQ(root.unit_spec(spec().naming).tier, spec().tier);
    EXPECT_EQ(root.unit_spec(spec().naming).capacity, spec().capacity);
    EXPECT_EQ(b::NumberAccess::raw(known.layout.body), 8192U);
    EXPECT_EQ(b::NumberAccess::raw(g::Snapshot<Space>::latest(*space).descriptor().offset()),
              8256U);
    EXPECT_EQ(file.read(Offset::zero(), known.layout.common.count), known.common_bytes);
}

TEST_F(MappedDisk, HeaderVersionsSeparateRootLayoutFromSegmentEnvelope) {
    const auto number = m::SegmentNumber::first();
    space->prepare_segment(number);
    const auto root = root_info();
    const auto segment = segment_info(number);
    auto root_file = folder.open(root.name, {f::FileAccess::read_only});
    auto segment_file = folder.open(segment.name, {f::FileAccess::read_only});
    auto root_prefix = root_file.read(Offset::zero(), c::fixed_prefix_size());
    const auto segment_prefix = segment_file.read(Offset::zero(), c::fixed_prefix_size());
    EXPECT_EQ(m::detail::get(root_prefix, 16, 4), 0x00040000U);
    EXPECT_EQ(m::detail::get(segment_prefix, 16, 4), 0x00020000U);
    EXPECT_EQ(root_file.read(root.layout.kind.from, Count::bytes(8)),
              (b::Bytes{'g', 'y', 'l', 'r', 'o', 'o', 't', '4'}));
    EXPECT_EQ(segment_file.read(segment.layout.kind.from, Count::bytes(8)),
              (b::Bytes{'g', 'y', 'l', 's', 'e', 'g', '0', '2'}));

    const auto readers = m::kind_readers();
    for (const auto old_major : std::array<std::uint8_t, 2>{2, 3}) {
        root_prefix.at(17) = old_major;
        const auto probe = c::probe_header(root_prefix, readers.registry());
        EXPECT_EQ(probe.result.check, c::HeaderCheck::unknown_major);
    }
}

TEST_F(MappedDisk, RuntimeRootRefusesVersionOneNumberedSegment) {
    const auto configured = spec();
    const auto &handle = configured.naming.handle;
    const auto number = m::SegmentNumber::first();
    const c::CommonHeader common{c::FileKind::segment(),
                                 {c::MajorVersion::of(1), c::MinorVersion::of(0)},
                                 c::CommonVersion::current(),
                                 handle.database,
                                 c::FileId::from_uuid(uuid(100)),
                                 handle.unit,
                                 c::FileRole::unit_segment,
                                 c::Coordinates::segment(configured.set, c::SegmentNumber::of(1)),
                                 handle.parents,
                                 {}};
    c::Catalog<c::CatalogTraits<f::DiskFolders::folder>> catalog(folder, m::kind_readers());
    const auto created = catalog.create_file(
        configured.naming, common,
        m::encode_segment_header(number, configured.tier, configured.capacity),
        [&](auto &file, const auto &) { file.allocate(configured.capacity.bytes()); });
    ASSERT_EQ(created.outcome, f::Creation::created);
    try {
        static_cast<void>(space->view(number));
        FAIL() << "Version 1 segment attached to a version 4 root";
    } catch (const m::DatabaseRefused &error) {
        EXPECT_EQ(error.reason(), m::Refusal::unsupported_format);
    }
}

TEST(MappedRootFormat, RuntimeTreeLayoutUsesWideCheckedFields) {
    const auto tier = m::Tier::of(1);
    const auto capacity = m::SegmentSize::standard();
    const b::TreeLayout layout{.bplus_node_size = (std::uint64_t{1} << 32) + 5,
                               .radix_node_size = (std::uint64_t{1} << 16) + 33};
    const auto encoded = m::encode_root_header(tier, capacity, 120, layout);
    EXPECT_EQ(m::detail::get(encoded, 0), 0x67796c726f6f7434ULL);
    EXPECT_EQ(m::detail::get(encoded, 144), layout.bplus_node_size);
    EXPECT_EQ(m::detail::get(encoded, 152), layout.radix_node_size);
    EXPECT_EQ(m::validate_root_header(encoded, tier, capacity), layout);

    for (const std::size_t at : {144, 152, 160}) {
        auto damaged = encoded;
        damaged.at(at) ^= 1;
        EXPECT_THROW(m::validate_root_header(damaged, tier, capacity), m::DatabaseRefused);
    }
    EXPECT_THROW(m::encode_root_header(tier, capacity, 120, {.bplus_node_size = 1}),
                 m::DatabaseRefused);
    EXPECT_THROW(m::encode_root_header(tier, m::SegmentSize::smallest(), 120, layout),
                 m::DatabaseRefused);

    const auto readers = m::kind_readers();
    EXPECT_NE(readers.registry().find(c::FileKind::root(), c::MajorVersion::of(4)), nullptr);
    EXPECT_EQ(readers.registry().find(c::FileKind::root(), c::MajorVersion::of(3)), nullptr);
    EXPECT_NE(readers.registry().find(c::FileKind::segment(), c::MajorVersion::of(2)), nullptr);
}

TEST_F(MappedDisk, ReopenUsesPersistedRuntimeTreeLayout) {
    auto configured = spec();
    configured.set = c::WorkingSetId::from_uuid(uuid(3));
    configured.tree_layout = {.bplus_node_size = 5, .radix_node_size = 732};
    {
        auto working = Space::create_unit(folder, configured);
        working.record_boot();
        working.prepare_segment(m::SegmentNumber::first());
        EXPECT_EQ(working.snapshot().tree_layout(), configured.tree_layout);
    }
    const auto known = root_info(configured.set);
    auto file = folder.open(known.name, {f::FileAccess::read_only});
    const auto inspected = m::inspect_root(file, known);
    EXPECT_EQ(inspected.tree_layout(), configured.tree_layout);
    const auto reopen_spec = inspected.unit_spec(configured.naming);
    auto reopened = Space::open(folder, reopen_spec);
    EXPECT_EQ(reopened.snapshot().tree_layout(), configured.tree_layout);
    auto mismatched = reopen_spec;
    mismatched.tree_layout.bplus_node_size = 33;
    EXPECT_THROW(Space::open(folder, mismatched), m::DatabaseRefused);
}

TEST_F(MappedDisk, PendingHeadAndReplayAnchorRemainInvisibleUntilJournalHookReturns) {
    space->prepare_segment(m::SegmentNumber::first());
    const auto before = space->snapshot();
    const auto known = root_info();
    auto file = folder.open(known.name, {f::FileAccess::read_only});
    std::array<std::uint8_t, 64> prior{};
    prior[63] = 17;
    const auto anchor = m::ReplayAnchor::from_bytes(prior, uuid(91), uuid(90));
    space->stage_replay_anchor(anchor);
    g::HeapLock::Name name;
    g::Writer<Space> writer(*space, name, spec().capacity);
    auto tx = writer.begin();
    auto object = tx.create<g::testing::ModelWord>();
    tx.set_root(g::RootSlot::at(2), object.pointer);
    bool fail = true;
    const auto hook = [&] {
        EXPECT_EQ(space->snapshot().head(), before.head());
        EXPECT_EQ(m::inspect_root(file, known).head(), before.head());
        auto reopen = Space::open(folder, spec());
        EXPECT_EQ(g::Snapshot<Space>::latest(reopen).generation(), before.head().generation);
        if (fail) {
            throw std::runtime_error("journal durability failure");
        }
    };
    EXPECT_THROW(tx.publish(hook), std::runtime_error);
    EXPECT_EQ(space->snapshot().head(), before.head());
    EXPECT_THROW(space->stage_replay_anchor({}), m::DatabaseRefused);
    fail = false;
    tx.publish(hook);
    const auto after = m::inspect_root(file, known);
    EXPECT_EQ(after.head().sequence, before.head().sequence.next());
    EXPECT_EQ(after.head().anchor, anchor);
    EXPECT_EQ(after.head().address, writer.latest().address());
    auto mapping = f::Mapping::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_only);
    const auto one =
        m::detail::decode_head(m::detail::load_head_words(mapping.base() + 512), known.header.file);
    const auto two = m::detail::decode_head(m::detail::load_head_words(mapping.base() + 4096),
                                            known.header.file);
    ASSERT_TRUE(one);
    ASSERT_TRUE(two);
    EXPECT_EQ(*one, before.head());
    EXPECT_EQ(*two, after.head());
    EXPECT_EQ(file.read(Offset::zero(), known.layout.common.count), known.common_bytes);
}

TEST_F(MappedDisk, TornHeadAndLineageSlotsSelectOnlyIntegrityCheckedRecords) {
    const auto first = space->snapshot();
    auto next = first.head();
    next.sequence = next.sequence.next();
    next.generation = next.generation.next();
    const auto old_bytes = m::detail::encode_head(first.head(), first.identity().file);
    const auto new_bytes = m::detail::encode_head(next, first.identity().file);
    for (std::size_t cut = 0; cut <= new_bytes.size(); ++cut) {
        auto torn = old_bytes;
        std::copy_n(new_bytes.begin(), cut, torn.begin());
        const auto decoded = m::detail::decode_head(torn, first.identity().file);
        if (decoded) {
            EXPECT_TRUE(*decoded == first.head() || *decoded == next) << cut;
        }
        const auto chosen = m::detail::select_heads(first.head(), decoded);
        EXPECT_TRUE(chosen == first.head() || chosen == next) << cut;
    }
    auto conflict = first.head();
    conflict.generation = conflict.generation.next();
    EXPECT_THROW(m::detail::select_heads(first.head(), conflict), m::DatabaseRefused);
    auto lineage = first.lineage();
    lineage.revision = lineage.revision.next();
    const auto old_lineage = m::detail::encode_lineage(first.lineage(), first.identity());
    const auto new_lineage = m::detail::encode_lineage(lineage, first.identity());
    for (std::size_t cut = 0; cut <= new_lineage.size(); ++cut) {
        auto torn = old_lineage;
        std::copy_n(new_lineage.begin(), cut, torn.begin());
        const auto decoded = m::detail::decode_lineage(torn, first.identity());
        if (decoded) {
            EXPECT_TRUE(*decoded == first.lineage() || *decoded == lineage) << cut;
        }
    }
}

TEST_F(MappedDisk, IndependentRootInspectorCapturesOnlyCompleteConcurrentHeads) {
    space->prepare_segment(m::SegmentNumber::first());
    const auto known = root_info();
    std::atomic<bool> start{false}, done{false};
    std::exception_ptr failure;
    std::thread producer([&] {
        try {
            g::HeapLock::Name name;
            g::Writer<Space> writer(*space, name, spec().capacity);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (unsigned i = 0; i != 100; ++i) {
                auto tx = writer.begin();
                tx.publish();
            }
        } catch (...) {
            failure = std::current_exception();
        }
        done.store(true, std::memory_order_release);
    });
    auto file = folder.open(known.name, {f::FileAccess::read_only});
    auto last = m::HeadSequence::first();
    start.store(true, std::memory_order_release);
    do {
        try {
            const auto root = m::inspect_root(file, known);
            EXPECT_GE(root.head().sequence, last);
            last = root.head().sequence;
            EXPECT_EQ(b::NumberAccess::raw(root.head().sequence),
                      b::NumberAccess::raw(root.head().generation));
        } catch (...) {
            producer.join();
            throw;
        }
    } while (!done.load(std::memory_order_acquire));
    producer.join();
    if (failure) {
        std::rethrow_exception(failure);
    }
    EXPECT_EQ(b::NumberAccess::raw(m::inspect_root(file, known).head().sequence), 101U);
}

TEST_F(MappedDisk, DurableReplacementBindsExactSuccessorBeforeNonthrowingActivation) {
    const auto original = space->snapshot();
    auto settings = spec();
    settings.set = c::WorkingSetId::from_uuid(uuid(3));
    settings.tier = m::Tier::of(7);
    settings.initial_availability = m::Availability::rebuilding;
    settings.incarnation = original.lineage().incarnation.next();
    settings.predecessor = original.identity();
    space->mark_rebuilding();
    auto candidate = Space::create_unit(folder, settings);
    candidate.record_boot();
    auto token = candidate.prepare_activation(candidate.snapshot().head());
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::not_durable);
    candidate.make_candidate_durable(token);
    EXPECT_EQ(candidate.availability(), m::Availability::rebuilding);
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::missing_predecessor);
    const auto known = root_info(settings.set);
    auto file = folder.open(known.name, {f::FileAccess::read_only});
    const auto prepared = m::inspect_root(file, known);
    EXPECT_EQ(prepared.unit_spec(settings.naming).tier, settings.tier);
    EXPECT_EQ(prepared.lineage().phase, m::RootPhase::active);
    EXPECT_EQ(prepared.availability(), m::Availability::rebuilding);
    space->mark_replaced_durable(token);
    const auto old = space->snapshot();
    ASSERT_TRUE(old.lineage().successor);
    EXPECT_EQ(old.lineage().successor->identity, prepared.identity());
    EXPECT_EQ(old.lineage().successor->intent, prepared.head());
    EXPECT_EQ(old.standing(), m::Standing::replaced);
    begin_allocation_probe();
    const auto result = candidate.activate(std::move(token));
    const auto attempts = end_allocation_probe();
    EXPECT_EQ(result, Space::Activation::ready);
    EXPECT_EQ(b::NumberAccess::raw(attempts), 0U);
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::consumed);
    EXPECT_EQ(m::inspect_root(file, known).availability(), m::Availability::ready);
    EXPECT_THROW(Space::open(folder, spec()), m::DatabaseRefused);
    const auto current = Space::open(folder, settings);
    EXPECT_EQ(g::Snapshot<Space>::latest(current).generation(), g::GenerationNumber::first());
    // Retired predecessor files are not required for an already-active root.
    const auto old_known = root_info();
    folder.remove(old_known.name);
    EXPECT_NO_THROW(Space::open(folder, settings));
    auto active = Space::open(folder, settings, m::Access::writer);
    auto reader = Space::open(folder, settings);
    active.prepare_segment(m::SegmentNumber::first());
    const auto intent = active.snapshot().lineage();
    auto replay = active.begin_current_replay(active.snapshot());
    EXPECT_THROW(g::Snapshot<Space>::latest(reader), m::DatabaseRefused);
    {
        g::HeapLock::Name name;
        g::Writer<Space> writer(active, name, settings.capacity);
        auto tx = writer.begin();
        tx.publish();
    }
    auto ready = active.prepare_current_ready(std::move(replay), active.snapshot().head());
    EXPECT_THROW(g::Snapshot<Space>::latest(reader), m::DatabaseRefused);
    begin_allocation_probe();
    const auto caught_up = std::move(ready).publish();
    const auto replay_attempts = end_allocation_probe();
    EXPECT_EQ(caught_up, Space::Activation::ready);
    EXPECT_EQ(b::NumberAccess::raw(replay_attempts), 0U);
    EXPECT_EQ(active.snapshot().lineage(), intent);
    EXPECT_NO_THROW(g::Snapshot<Space>::latest(reader));
}

TEST_F(MappedDisk, DurablePreparedCandidateCanResumeWithExactPredecessorEvidence) {
    const auto original = space->snapshot();
    auto settings = spec();
    settings.set = c::WorkingSetId::from_uuid(uuid(4));
    settings.initial_availability = m::Availability::rebuilding;
    settings.incarnation = original.lineage().incarnation.next();
    settings.predecessor = original.identity();
    {
        auto candidate = Space::create_unit(folder, settings);
        candidate.record_boot();
        auto token = candidate.prepare_activation(candidate.snapshot().head());
        candidate.make_candidate_durable(token);
        space->mark_replaced_durable(token);
        // Process stopped before activation. Destruction performs no activation.
    }
    const auto proof = root_info();
    auto resumed = Space::open(folder, settings, m::Access::rebuilding);
    auto token = resumed.prepare_activation(resumed.snapshot().head());
    resumed.make_candidate_durable(token);
    const auto wrong = root_info(settings.set);
    auto wrong_file = folder.open(wrong.name, {f::FileAccess::read_write});
    EXPECT_THROW(resumed.confirm_predecessor(token, wrong_file, wrong), m::DatabaseRefused);
    auto predecessor_file = folder.open(proof.name, {f::FileAccess::read_write});
    resumed.confirm_predecessor(token, predecessor_file, proof);
    EXPECT_EQ(resumed.activate(std::move(token)), Space::Activation::ready);
}

TEST_F(MappedDisk, ReopenedCandidateDurabilityUsesVerifiedSealInsteadOfFlushingReadOnlyFile) {
    auto settings = spec();
    settings.naming.handle.unit = c::UnitId::from_uuid(uuid(6));
    settings.naming.handle.parents = {spec().naming.handle.unit};
    settings.set = c::WorkingSetId::from_uuid(uuid(7));
    settings.initial_availability = m::Availability::rebuilding;
    {
        auto candidate = Space::create_unit(folder, settings);
        candidate.record_boot();
        candidate.prepare_through(m::SegmentNumber::at(3));
        g::HeapLock::Name name;
        g::Writer<Space> writer(candidate, name, settings.capacity);
        auto tx = writer.begin();
        tx.allocate(Count::bytes(50000), b::Alignment::word());
        tx.allocate(Count::bytes(50000), b::Alignment::word());
        tx.publish();
        EXPECT_EQ(candidate.seal_next().progress, m::SealProgress::completed);
    }
    auto candidate = Space::open(folder, settings, m::Access::rebuilding);
    auto token = candidate.prepare_activation(candidate.snapshot().head());
    EXPECT_NO_THROW(candidate.make_candidate_durable(token));
    ASSERT_TRUE(token.durable());
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::ready);
}

TEST_F(MappedDisk, CatalogObservedNamesResolveRenamedRootSegmentsAndLaterGrowth) {
    space->prepare_segment(m::SegmentNumber::first());
    auto root = root_info();
    auto segment = segment_info(m::SegmentNumber::first());
    space.reset();
    // External renaming is fixture setup; production lookup remains Files/Catalog.
    std::filesystem::rename(path / root.name.native(), path / "renamed-root.bin");
    std::filesystem::rename(path / segment.name.native(), path / "renamed-segment.bin");
    auto reader = Space::open(folder, spec());
    space.emplace(Space::open(folder, spec(), m::Access::writer));
    EXPECT_TRUE(reader.view(m::SegmentNumber::first()).is_known());
    space->prepare_segment(m::SegmentNumber::at(2));
    const auto later = segment_info(m::SegmentNumber::at(2));
    std::filesystem::rename(path / later.name.native(), path / "later-growth.bin");
    EXPECT_TRUE(reader.view(m::SegmentNumber::at(2)).is_known());
}

TEST_F(MappedDisk, RootOnlyRecoveryDoesNotReadCorruptMembersOrOfferCurrentData) {
    space->prepare_segment(m::SegmentNumber::first());
    const auto root = root_info();
    const auto segment = segment_info(m::SegmentNumber::first());
    {
        auto damaged = folder.open(segment.name, {f::FileAccess::read_write});
        damaged.write_at(segment.layout.kind.from, b::Bytes{0});
    }
    EXPECT_THROW(Space::open(folder, spec(), m::Access::rebuilding), m::DatabaseRefused);
    auto control = Space::open_control(folder, spec(), root);
    control.mark_rebuilding();
    EXPECT_THROW(g::Snapshot<Space>::latest(control), m::DatabaseRefused);
    EXPECT_THROW(control.view(m::SegmentNumber::first()), m::DatabaseRefused);
    auto replacement = spec();
    replacement.set = c::WorkingSetId::from_uuid(uuid(5));
    replacement.incarnation = spec().incarnation.next();
    replacement.predecessor = control.root_identity();
    replacement.initial_availability = m::Availability::rebuilding;
    auto candidate = Space::create_unit(folder, replacement);
    candidate.record_boot();
    auto token = candidate.prepare_activation(candidate.snapshot().head());
    candidate.make_candidate_durable(token);
    control.mark_replaced_durable(token);
    auto retry = Space::open_control(folder, spec(), root);
    EXPECT_EQ(retry.standing(), m::Standing::replaced);
    retry.mark_replaced_durable(token);
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::ready);
}

TEST(MappedCodec, CanonicalHeaderAndEveryImmutableByte) {
    auto bytes = m::encode_segment_header(m::SegmentNumber::at(0x1234), m::Tier::of(0x5678),
                                          m::SegmentSize::smallest());
    EXPECT_EQ(bytes[13], 1);
    EXPECT_EQ(bytes[14], 0);
    EXPECT_EQ(bytes[15], 0);
    EXPECT_EQ(bytes[16], 0x12);
    EXPECT_EQ(bytes[17], 0x34);
    EXPECT_EQ(bytes[18], 0x56);
    EXPECT_EQ(bytes[19], 0x78);
    for (std::size_t at = 0; at < 32; ++at) {
        auto changed = bytes;
        changed[at] ^= 1;
        EXPECT_THROW(m::read_segment_header(changed), m::DatabaseRefused) << at;
    }
}

TEST(MappedCodec, TornSealNeverClaimsDurability) {
    m::SealRecord seal{Offset::at(5000), b::Crc32c::of({}), g::GenerationNumber::first()};
    auto bytes = m::encode_seal(seal);
    ASSERT_EQ(m::read_seal(bytes, m::SegmentSize::smallest()), seal);
    for (std::size_t at = 0; at < 44; ++at) {
        auto changed = bytes;
        changed[at] ^= 1;
        EXPECT_FALSE(m::read_seal(changed, m::SegmentSize::smallest())) << at;
    }
}

struct BufferedSegmentImage {
    std::vector<std::string> calls;
    unsigned fail = 0;

    void step(std::string name) {
        calls.push_back(std::move(name));
        if (calls.size() == fail) {
            throw std::runtime_error("injected barrier failure");
        }
    }

    void make_read_only() {
        step("protect mapping");
    }

    b::Checksum32 checksum(Offset, Count) {
        step("checksum");
        return b::Crc32c::of({});
    }

    void make_durable(Offset, Count) {
        step("body durable");
    }

    void write_seal(Offset, b::ByteView) {
        step("seal write");
    }

    void sync_seal() {
        step("seal sync");
    }

    void protect_file() {
        step("protect file");
    }
};

TEST(MappedProtocol, OrderedBarriersAndGuardFailure) {
    for (unsigned fail = 0; fail <= 6; ++fail) {
        BufferedSegmentImage image;
        image.fail = fail;
        const auto work = [&] {
            return m::finish_seal(
                image, m::SegmentNumber::first(), Offset::at(160),
                m::SealRecord{Offset::at(5000), b::Crc32c::of({}), g::GenerationNumber::first()});
        };
        if (fail != 0 && fail < 6) {
            EXPECT_THROW(work(), std::runtime_error);
        } else {
            auto result = work();
            EXPECT_EQ(result.progress,
                      fail == 6 ? m::SealProgress::protection_failed : m::SealProgress::completed);
            EXPECT_EQ(image.calls,
                      (std::vector<std::string>{"protect mapping", "checksum", "body durable",
                                                "seal write", "seal sync", "protect file"}));
        }
    }
}

TEST(MappedProtocol, EveryTornSealPrefixRequiresDurableBody) {
    struct CrashImage {
        b::Bytes body{'1', '2', '3', '4', '5', '6', '7', '8', '9'};
        b::Bytes durable_body = b::Bytes(9, 0);
        b::Bytes header = b::Bytes(48, 0);
        unsigned fail = 0, step = 0;

        void barrier() {
            if (++step == fail) {
                throw std::runtime_error("power cut");
            }
        }

        void make_read_only() {
            barrier();
        }

        b::Checksum32 checksum(Offset, Count) {
            barrier();
            return b::Crc32c::of(body);
        }

        void make_durable(Offset, Count) {
            barrier();
            durable_body = body;
        }

        void write_seal(Offset, b::ByteView bytes) {
            header.assign(bytes.begin(), bytes.end());
            barrier();
        }

        void sync_seal() {
            barrier();
        }

        void protect_file() {
            barrier();
        }
    };

    for (unsigned fail = 0; fail <= 6; ++fail) {
        CrashImage image;
        image.fail = fail;
        try {
            static_cast<void>(m::finish_seal(
                image, m::SegmentNumber::first(), Offset::at(160),
                {Offset::at(4105), b::Crc32c::of({}), g::GenerationNumber::first()}));
        } catch (const std::runtime_error &) { /* Observe every permitted surviving prefix below. */
        }
        for (std::size_t cut = 0; cut <= image.header.size(); ++cut) {
            b::Bytes survived(48, 0);
            std::copy_n(image.header.begin(), cut, survived.begin());
            const auto seal = m::read_seal(survived, m::SegmentSize::smallest());
            if (seal) {
                EXPECT_EQ(b::Crc32c::of(image.durable_body), seal->checksum);
                EXPECT_EQ(image.durable_body, image.body);
            }
        }
    }
}

TEST_F(MappedDisk, CreateReopenAndSeparateMappings) {
    space->prepare_through(m::SegmentNumber::at(2));
    auto reader = Space::open(folder, spec());
    EXPECT_EQ(reader.state(m::SegmentNumber::at(2)), m::MappingState::mapped);
    auto first = space->view(m::SegmentNumber::first());
    auto second = reader.view(m::SegmentNumber::first());
    EXPECT_NE(first.base(), second.base());
    EXPECT_EQ(reader.trust(), m::Trust::trusted);
}

TEST_F(MappedDisk, BootstrapAndPublishedHistorySurviveReopen) {
    space->prepare_through(m::SegmentNumber::at(3));
    g::HeapLock::Name name;
    g::Writer<Space> writer(*space, name, spec().capacity);
    auto before = writer.latest();
    auto tx = writer.begin();
    auto value = tx.create<g::testing::ModelWord>();
    value.address->value = std::uint64_t{71};
    tx.set_root(g::RootSlot::at(0), value.pointer);
    tx.publish();
    auto reader = Space::open(folder, spec());
    auto after = g::Snapshot<Space>::latest(reader);
    EXPECT_EQ(after.root<g::testing::ModelWord>(g::RootSlot::at(0))->value.value(), 71U);
    EXPECT_EQ(after.generation(), before.generation().next());
}

TEST_F(MappedDisk, LaterAttachmentKeepsCapturedSnapshot) {
    auto reader = Space::open(folder, spec());
    auto snapshot = g::Snapshot<Space>::latest(reader);
    space->prepare_segment(m::SegmentNumber::first());
    EXPECT_EQ(reader.state(m::SegmentNumber::first()), m::MappingState::not_mapped);
    EXPECT_TRUE(reader.view(m::SegmentNumber::first()).is_known());
    EXPECT_EQ(snapshot.generation(), g::GenerationNumber::first());
}

TEST_F(MappedDisk, AbortReusesFullLengthFiles) {
    space->prepare_through(m::SegmentNumber::at(3));
    g::HeapLock::Name name;
    g::Writer<Space> writer(*space, name, spec().capacity);
    auto tx = writer.begin();
    auto first = tx.allocate(Count::bytes(50000), b::Alignment::word());
    auto second = tx.allocate(Count::bytes(50000), b::Alignment::word());
    tx.abandon();
    auto retry = writer.begin();
    EXPECT_EQ(retry.allocate(Count::bytes(50000), b::Alignment::word()).pointer, first.pointer);
    EXPECT_EQ(retry.allocate(Count::bytes(50000), b::Alignment::word()).pointer, second.pointer);
    for (const auto &name_of_file : folder.entries()) {
        auto file = folder.open(name_of_file, {f::FileAccess::read_only});
        EXPECT_EQ(file.length(), Count::kibibytes(64));
    }
    EXPECT_EQ(space->seal_next().progress, m::SealProgress::idle);
}

TEST_F(MappedDisk, PublicationFreezesExactExtentAndWorkerSeals) {
    space->prepare_through(m::SegmentNumber::at(3));
    g::HeapLock::Name name;
    g::Writer<Space> writer(*space, name, spec().capacity);
    auto tx = writer.begin();
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    const auto frozen = tx.mark().next_free();
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    tx.publish();
    EXPECT_EQ(space->view(m::SegmentNumber::first()).end(), frozen);
    EXPECT_EQ(space->seal_next().progress, m::SealProgress::completed);
    auto reader = Space::open(folder, spec());
    EXPECT_EQ(reader.view(m::SegmentNumber::first()).end(), frozen);
}

TEST_F(MappedDisk, ColdPublicationPreservesPendingExtentThroughRemaps) {
    const auto number = m::SegmentNumber::first();
    space->prepare_through(number.next());
    g::HeapLock::Name name;
    g::Writer<Space> writer(*space, name, spec().capacity);
    auto tx = writer.begin();
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    const auto frozen = tx.mark().next_free();
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    space->unmap(number);
    tx.publish([&] {
        EXPECT_EQ(space->state(number), m::MappingState::not_mapped);
        EXPECT_EQ(space->view(number).end(), frozen);
        EXPECT_EQ(space->context_handle()->slots.segment(number)->mapping->access(),
                  f::MappingAccess::read_only);
        space->unmap(number);
    });
    EXPECT_EQ(space->view(number).end(), frozen);
    space->unmap(number);
    EXPECT_EQ(space->seal_next().progress, m::SealProgress::completed);
    EXPECT_EQ(space->view(number).end(), frozen);
    EXPECT_EQ(space->check_seal(number), m::SealCheck::matches);
}

TEST_F(MappedDisk, ReadinessAndReplacementDoNotRebindRetainedSnapshot) {
    auto reader = Space::open(folder, spec());
    auto retained = g::Snapshot<Space>::latest(reader);
    space->mark_rebuilding();
    EXPECT_THROW(g::Snapshot<Space>::latest(reader), m::DatabaseRefused);
    EXPECT_EQ(retained.generation(), g::GenerationNumber::first());
    space->publish_ready();
    EXPECT_NO_THROW(g::Snapshot<Space>::latest(reader));
    space->mark_replaced();
    EXPECT_THROW(g::Snapshot<Space>::latest(reader), m::DatabaseRefused);
    EXPECT_EQ(retained.generation(), g::GenerationNumber::first());
    EXPECT_THROW(space->publish_ready(), m::DatabaseRefused);
}

TEST_F(MappedDisk, MissingPreparationIsNamedAndPlanHasNoTransactionCap) {
    std::vector<g::AllocationRequest> plan(23, {Count::bytes(50000), b::Alignment::word()});
    space->prepare_for(g::AllocationMark::start(), plan);
    g::HeapLock::Name name;
    g::Writer<Space> writer(*space, name, spec().capacity);
    auto tx = writer.begin();
    for (auto request : plan) {
        tx.allocate(request.bytes, request.alignment);
    }
    EXPECT_NO_THROW(tx.publish());
}

namespace {
// A Files-shaped reservation over ordinary zeroed memory that records every reservation and
// can refuse from a chosen one on. Each tag gives its own registry instantiation, so these
// tests see only their own leaves, whatever order they run in.
template <class Tag> class CountedReservation {
    std::unique_ptr<std::uintptr_t[]> words_;

    explicit CountedReservation(std::size_t words)
        : words_(std::make_unique<std::uintptr_t[]>(words)) {}

  public:
    inline static std::vector<std::uint64_t> reserved;
    inline static std::size_t refused_from = std::numeric_limits<std::size_t>::max();

    static CountedReservation reserve(Count size) {
        if (reserved.size() >= refused_from) {
            throw f::IoError(f::IoFault::reserve,
                             std::make_error_code(std::errc::not_enough_memory),
                             f::IoSubject::system(f::SystemResource::address_space));
        }
        const auto bytes = b::NumberAccess::raw(size);
        CountedReservation memory(static_cast<std::size_t>(bytes / sizeof(std::uintptr_t)));
        reserved.push_back(bytes);
        return memory;
    }

    std::byte *base() const noexcept {
        return reinterpret_cast<std::byte *>(words_.get());
    }
};

struct WindowTag;
struct SpanTag;
struct RaceTag;
constexpr std::uint64_t registry_slice = m::detail::slice_bytes;
constexpr std::uint64_t registry_window = std::uint64_t{1} << 35;
constexpr std::uint64_t registry_leaf = 65536;

std::byte *registry_address(std::uint64_t at) {
    return reinterpret_cast<std::byte *>(static_cast<std::uintptr_t>(at));
}

std::uint64_t registry_at(const std::byte *address) {
    return reinterpret_cast<std::uintptr_t>(address);
}
} // namespace

// Leaves live as long as the process, so each repetition of these tests in one process
// (--gtest_repeat) works in address windows that it has not used before.
TEST(MappedRegistry, LeavesAreReservedOnlyForWindowsThatHoldRegistrations) {
    using Reservation = CountedReservation<WindowTag>;
    using Table = m::detail::AddressTable<Reservation>;
    static std::uint64_t runs = 0;
    const auto run = runs++;
    if (run >= 1000) {
        GTEST_SKIP() << "every window this test uses already has a leaf";
    }
    const auto w = (1 + 8 * run) * registry_window;
    const auto window = registry_window;
    const auto slice = registry_slice;
    const auto reserved = Reservation::reserved.size();
    EXPECT_EQ(Table::find(registry_address(w + 5 * slice)), nullptr);
    EXPECT_EQ(Table::find(nullptr), nullptr);

    m::detail::AddressRegistration first{};
    first.base = registry_address(w + 5 * slice);
    first.capacity = registry_leaf;
    Table::install(first);
    EXPECT_EQ(Reservation::reserved.size(), reserved + 1);
    EXPECT_EQ(Reservation::reserved.back(), registry_leaf);
    EXPECT_EQ(Table::find(first.base), &first);
    EXPECT_EQ(Table::find(registry_address(registry_at(first.base) + registry_leaf - 1)), &first);
    EXPECT_EQ(Table::find(registry_address(registry_at(first.base) + registry_leaf)), nullptr);
    EXPECT_EQ(Table::find(registry_address(registry_at(first.base) - 1)), nullptr);
    EXPECT_EQ(Table::find(registry_address(w + 6 * slice)), nullptr);
    EXPECT_EQ(Table::find(registry_address(w + window + 5 * slice)), nullptr);
    EXPECT_EQ(Table::find(registry_address(m::detail::address_end - 1)), nullptr);
    EXPECT_EQ(Table::find(registry_address(m::detail::address_end)), nullptr);
    EXPECT_EQ(Reservation::reserved.size(), reserved + 1);

    m::detail::AddressRegistration second{};
    second.base = registry_address(w + 100 * slice);
    second.capacity = 2 * slice;
    Table::install(second);
    m::detail::AddressRegistration third{};
    third.base = registry_address(w + 4 * window);
    third.capacity = slice;
    Table::install(third);
    EXPECT_EQ(Reservation::reserved.size(), reserved + 2);
    EXPECT_EQ(Table::find(registry_address(registry_at(second.base) + slice + 1)), &second);
    EXPECT_EQ(Table::find(registry_address(registry_at(third.base) + slice - 1)), &third);
    EXPECT_EQ(Table::find(first.base), &first);

    Table::remove(first);
    EXPECT_EQ(Table::find(first.base), nullptr);
    EXPECT_EQ(Table::find(second.base), &second);
    Table::install(first);
    EXPECT_EQ(Table::find(first.base), &first);
    EXPECT_EQ(Reservation::reserved.size(), reserved + 2);

    m::detail::AddressRegistration absent{};
    absent.base = registry_address(w + 6 * window + slice);
    absent.capacity = slice;
    static_assert(noexcept(Table::remove(absent)));
    Table::remove(absent);
    EXPECT_EQ(Table::find(absent.base), nullptr);
    EXPECT_EQ(Reservation::reserved.size(), reserved + 2);

    Table::remove(first);
    Table::remove(second);
    Table::remove(third);
    EXPECT_EQ(Table::find(first.base), nullptr);
    EXPECT_EQ(Table::find(registry_address(registry_at(second.base) + slice)), nullptr);
    EXPECT_EQ(Table::find(third.base), nullptr);
    EXPECT_EQ(Reservation::reserved.size(), reserved + 2);
}

TEST(MappedRegistry, RangeAcrossLeavesPublishesNothingUntilEveryLeafIsReserved) {
    using Reservation = CountedReservation<SpanTag>;
    using Table = m::detail::AddressTable<Reservation>;
    static std::uint64_t runs = 0;
    const auto run = runs++;
    if (run >= 4000) {
        GTEST_SKIP() << "every window this test uses already has a leaf";
    }
    const auto slice = registry_slice;
    const auto reserved = Reservation::reserved.size();
    m::detail::AddressRegistration record{};
    record.base = registry_address((2 + 2 * run) * registry_window - slice);
    record.capacity = 3 * slice;
    const auto expect_none = [&] {
        for (std::uint64_t at = 0; at < 3 * slice; at += slice) {
            EXPECT_EQ(Table::find(registry_address(registry_at(record.base) + at)), nullptr);
        }
    };

    Reservation::refused_from = reserved;
    try {
        Table::install(record);
        ADD_FAILURE() << "the first leaf reservation was refused";
    } catch (const f::IoError &error) {
        EXPECT_EQ(error.fault(), f::IoFault::reserve);
    }
    EXPECT_EQ(Reservation::reserved.size(), reserved);
    expect_none();

    Reservation::refused_from = reserved + 1;
    try {
        Table::install(record);
        ADD_FAILURE() << "the second leaf reservation was refused";
    } catch (const f::IoError &error) {
        EXPECT_EQ(error.fault(), f::IoFault::reserve);
    }
    EXPECT_EQ(Reservation::reserved.size(), reserved + 1);
    expect_none();

    Reservation::refused_from = std::numeric_limits<std::size_t>::max();
    Table::install(record);
    EXPECT_EQ(Reservation::reserved.size(), reserved + 2);
    for (std::uint64_t at = 0; at < 3 * slice; at += slice) {
        EXPECT_EQ(Table::find(registry_address(registry_at(record.base) + at)), &record);
    }
    EXPECT_EQ(Table::find(registry_address(registry_at(record.base) + 3 * slice - 1)), &record);
    EXPECT_EQ(Table::find(registry_address(registry_at(record.base) + 3 * slice)), nullptr);
    Table::remove(record);
    expect_none();
}

TEST(MappedRegistry, LookupsRacingLeafCreationSeeNothingOrTheWholeRegistration) {
    using Reservation = CountedReservation<RaceTag>;
    using Table = m::detail::AddressTable<Reservation>;
    static std::uint64_t runs = 0;
    const auto run = runs++;
    if (run >= 127) {
        GTEST_SKIP() << "every window this test uses already has a leaf";
    }
    constexpr std::size_t records = 64;
    const auto reserved = Reservation::reserved.size();
    std::array<m::detail::AddressRegistration, records> registrations{};
    for (std::size_t i = 0; i < records; ++i) {
        registrations[i].base =
            registry_address((128 * i + 1 + run) * registry_window + i * registry_slice);
        registrations[i].capacity = registry_slice;
    }
    std::atomic<std::size_t> installed{0};
    std::atomic<bool> wrong{false};
    const auto read = [&] {
        for (;;) {
            const auto done = installed.load(std::memory_order_acquire);
            for (std::size_t i = 0; i < records; ++i) {
                const auto &record = registrations[i];
                const auto *found =
                    Table::find(registry_address(registry_at(record.base) + registry_slice / 2));
                const bool published = i < done;
                if (found != &record && (published || found != nullptr)) {
                    wrong.store(true, std::memory_order_relaxed);
                }
            }
            if (done == records) {
                return;
            }
        }
    };
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back(read);
    }
    for (std::size_t i = 0; i < records; ++i) {
        Table::install(registrations[i]);
        installed.store(i + 1, std::memory_order_release);
    }
    for (auto &reader : readers) {
        reader.join();
    }
    EXPECT_FALSE(wrong.load());
    EXPECT_EQ(Reservation::reserved.size(), reserved + records);
    for (auto &record : registrations) {
        Table::remove(record);
        EXPECT_EQ(Table::find(record.base), nullptr);
    }
}

TEST_F(MappedDisk, AddressSlicesAndRemappingPreserveRuntimeIdentity) {
    space->prepare_segment(m::SegmentNumber::first());
    g::BumpAllocator<Space> allocator(*space, g::AllocationMark::start(), spec().capacity);
    auto value = allocator.create<g::testing::ModelWord>();
    value.address->value = std::uint64_t{33};
    auto view = space->view(m::SegmentNumber::first());
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(view.base()) % (std::uint64_t{1} << 22), 0U);
    EXPECT_TRUE(Space::locate(view.base()));
    EXPECT_TRUE(Space::locate(view.base() + 65535));
    EXPECT_FALSE(Space::locate(view.base() + 65536));
    EXPECT_FALSE(Space::locate(nullptr));
    const auto *old = view.base();
    space->unmap(m::SegmentNumber::first());
    EXPECT_EQ(space->state(m::SegmentNumber::first()), m::MappingState::not_mapped);
    EXPECT_FALSE(Space::locate(old));
    EXPECT_EQ(value.pointer->value.value(), 33U);
    EXPECT_EQ(decltype(value.pointer)::from_address(value.pointer.get()), value.pointer);
}

// A space keeps its segment slots in leaves of 256 numbers, created on first use, instead of
// a table with an entry for every number in the context that every open allocates. Two such
// inline tables made it 1,050,200 bytes. Above 1,040,368 bytes, the Windows process heap
// maps, zero-faults and releases a fresh block for each allocation.
TEST(MappedContext, ContextHoldsNoTableForEverySegmentNumber) {
    constexpr std::size_t every_number = std::size_t{1} << 16;
    EXPECT_LT(sizeof(Space::context), every_number * sizeof(void *));
}

// Numbers at both edges of a leaf and the last number attach, resolve, unmap and reattach as
// the first one does. Numbers never attached, in a leaf that exists or in one that does not,
// stay missing. Lookups of either kind allocate nothing.
TEST_F(MappedDisk, SlotLeavesCoverTheWholeSegmentNumberDomain) {
    const std::array numbers{m::SegmentNumber::first(), m::SegmentNumber::at(255),
                             m::SegmentNumber::at(256), m::SegmentNumber::at(65535)};
    const std::array absent{m::SegmentNumber::at(2), m::SegmentNumber::at(257),
                            m::SegmentNumber::at(4096), m::SegmentNumber::at(65534)};
    for (const auto number : numbers) {
        space->prepare_segment(number);
    }
    const auto check = [&](const Space &opened) {
        auto *s = opened.context_handle();
        for (const auto number : numbers) {
            auto *resolved = Space::address(s, number, Offset::at(8192));
            EXPECT_EQ(resolved, opened.view(number).base() + 8192);
            EXPECT_EQ(opened.state(number), m::MappingState::mapped);
        }
        auto *root = Space::address(s, m::SegmentNumber::control(), Offset::at(8));
        EXPECT_EQ(root, opened.view(m::SegmentNumber::control()).base() + 8);
        for (const auto number : absent) {
            try {
                static_cast<void>(Space::address(s, number, Offset::at(8192)));
                ADD_FAILURE() << "a number never attached has no address";
            } catch (const m::DatabaseRefused &error) {
                EXPECT_EQ(error.reason(), m::Refusal::missing);
            }
        }
        std::uint64_t found = 0;
        begin_allocation_probe();
        for (const auto number : numbers) {
            found += Space::address(s, number, Offset::at(8192)) != nullptr ? 1 : 0;
            found += opened.state(number) == m::MappingState::mapped ? 1 : 0;
        }
        for (const auto number : absent) {
            found += opened.state(number) == m::MappingState::mapped ? 1 : 0;
        }
        const auto allocations = end_allocation_probe();
        EXPECT_EQ(b::NumberAccess::raw(allocations), 0U);
        EXPECT_EQ(found, 2 * numbers.size());
    };
    check(*space);
    space->unmap(m::SegmentNumber::at(65535));
    EXPECT_EQ(space->state(m::SegmentNumber::at(65535)), m::MappingState::not_mapped);
    check(*space);
    check(Space::open(folder, spec()));
}

// Lock-free lookups racing the creation of new leaves see each number either without a
// segment or with its attached mapping, and see every segment prepared before they looked.
TEST_F(MappedDisk, SlotLookupsRacingLeafCreationSeeNothingOrTheAttachedSegment) {
    constexpr std::size_t leaves = 8;
    std::vector<m::SegmentNumber> numbers;
    for (std::size_t i = 0; i < leaves; ++i) {
        numbers.push_back(m::SegmentNumber::at(static_cast<std::uint16_t>(256 * (i + 1) + 7)));
    }
    std::atomic<std::size_t> prepared{0};
    std::atomic<bool> wrong{false};
    const auto read = [&] {
        for (;;) {
            const auto done = prepared.load(std::memory_order_acquire);
            for (std::size_t i = 0; i < leaves; ++i) {
                const bool mapped = space->state(numbers[i]) == m::MappingState::mapped;
                if (i < done && !mapped) {
                    wrong.store(true, std::memory_order_relaxed);
                }
            }
            if (done == leaves) {
                return;
            }
            std::this_thread::yield();
        }
    };
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back(read);
    }
    for (std::size_t i = 0; i < leaves; ++i) {
        space->prepare_segment(numbers[i]);
        prepared.store(i + 1, std::memory_order_release);
    }
    for (auto &reader : readers) {
        reader.join();
    }
    EXPECT_FALSE(wrong.load());
    for (const auto number : numbers) {
        EXPECT_EQ(space->state(number), m::MappingState::mapped);
    }
}

TEST_F(MappedDisk, WarmFollowsAllocateNothing) {
    space->prepare_segment(m::SegmentNumber::first());
    g::BumpAllocator<Space> allocator(*space, g::AllocationMark::start(), spec().capacity);
    auto value = allocator.create<g::testing::ModelWord>();
    value.address->value = std::uint64_t{33};
    begin_allocation_probe();
    std::uint64_t total = 0;
    for (unsigned i = 0; i < 10000; ++i) {
        total += value.pointer->value.value();
        total += Space::locate(value.address).has_value() ? 1 : 0;
    }
    const auto allocations = end_allocation_probe();
    EXPECT_EQ(b::NumberAccess::raw(allocations), 0U);
    EXPECT_EQ(total, 340000U);
}

TEST_F(MappedDisk, ReaderMappingReallyRefusesWrites) {
    space->prepare_segment(m::SegmentNumber::first());
    auto reader = Space::open(folder, spec());
    auto *raw = reader.view(m::SegmentNumber::first()).address(Offset::at(8192));
    EXPECT_DEATH({ *static_cast<volatile std::byte *>(raw) = std::byte{1}; }, "");
}

TEST_F(MappedDisk, LogicalSealRevokesAnotherWriterBeforeDurableSeal) {
    space->prepare_through(m::SegmentNumber::at(3));
    auto other = Space::open(folder, spec(), m::Access::writer);
    auto *raw = other.view(m::SegmentNumber::first()).base();
    g::HeapLock::Name name;
    g::Writer<Space> writer(*space, name, spec().capacity);
    auto tx = writer.begin();
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    tx.publish();
    other.refresh_seals(writer.latest().allocation_mark());
    EXPECT_EQ(other.check_seal(m::SegmentNumber::first()), m::SealCheck::not_sealed);
    EXPECT_EQ(other.view(m::SegmentNumber::first()).base(), raw);
    EXPECT_DEATH({ *static_cast<volatile std::byte *>(raw + 8192) = std::byte{1}; }, "");
}

TEST_F(MappedDisk, TwoUnitsHaveIndependentRootsNumbersAndReplacement) {
    auto child_spec = spec();
    child_spec.naming.handle.unit = c::UnitId::from_uuid(uuid(3));
    child_spec.naming.handle.parents = {spec().naming.handle.unit};
    child_spec.tier = m::Tier::of(2);
    auto child = Space::create_unit(folder, child_spec);
    child.record_boot();
    child.prepare_segment(m::SegmentNumber::first());
    space->prepare_segment(m::SegmentNumber::first());
    g::HeapLock::Name first_name, second_name;
    g::Writer<Space> first(*space, first_name, spec().capacity),
        second(child, second_name, child_spec.capacity);
    auto first_tx = first.begin();
    auto second_tx = second.begin();
    first_tx.publish();
    second_tx.publish();
    EXPECT_NE(child.view(m::SegmentNumber::first()).base(),
              space->view(m::SegmentNumber::first()).base());
    space->mark_replaced();
    EXPECT_NO_THROW(second.begin());
}

TEST_F(MappedDisk, AbandonedPreparedPublicationQuarantinesOnlyWriter) {
    space->prepare_through(m::SegmentNumber::at(3));
    g::HeapLock::Name name;
    g::Writer<Space> writer(*space, name, spec().capacity);
    const auto old = writer.latest();
    auto tx = writer.begin();
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    EXPECT_THROW(tx.publish([] { throw std::runtime_error("journal refused"); }),
                 std::runtime_error);
    tx.abandon();
    EXPECT_THROW(writer.begin(), m::DatabaseRefused);
    EXPECT_EQ(writer.latest().generation(), old.generation());
    auto reopened = Space::open(folder, spec(), m::Access::writer);
    g::HeapLock::Name retry_name;
    g::Writer<Space> retry(reopened, retry_name, spec().capacity);
    auto retried = retry.begin();
    EXPECT_EQ(retried.mark(), old.allocation_mark());
}

TEST_F(MappedDisk, RetryPreparedPublicationUsesOneCandidateAndExactExtent) {
    space->prepare_through(m::SegmentNumber::at(3));
    g::HeapLock::Name name;
    g::Writer<Space> writer(*space, name, spec().capacity);
    auto tx = writer.begin();
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    const auto exact = tx.mark().next_free();
    tx.allocate(Count::bytes(50000), b::Alignment::word());
    EXPECT_THROW(tx.publish([] { throw std::runtime_error("hook refused"); }), std::runtime_error);
    const auto mark = tx.mark();
    EXPECT_NO_THROW(tx.publish());
    EXPECT_EQ(tx.mark(), mark);
    EXPECT_EQ(space->seal_next().progress, m::SealProgress::completed);
    EXPECT_EQ(space->view(m::SegmentNumber::first()).end(), exact);
}

TEST_F(MappedDisk, SealedDamageIsLazyAndIndependentOfFilePermissions) {
    space->prepare_through(m::SegmentNumber::at(3));
    {
        g::HeapLock::Name name;
        g::Writer<Space> writer(*space, name, spec().capacity);
        auto tx = writer.begin();
        tx.allocate(Count::bytes(50000), b::Alignment::word());
        tx.allocate(Count::bytes(50000), b::Alignment::word());
        tx.publish();
        ASSERT_EQ(space->seal_next().progress, m::SealProgress::completed);
    }
    const auto info = segment_info(m::SegmentNumber::first());
    auto original = folder.open(info.name, {f::FileAccess::read_only})
                        .read(Offset::zero(), Count::kibibytes(64));
    original[8192] ^= 1;
    space.reset();
    folder.remove(info.name);
    folder.create(info.name, [&](auto &file) { file.append(original); });
    auto reader = Space::open(folder, spec());
    EXPECT_EQ(reader.state(m::SegmentNumber::first()), m::MappingState::mapped);
    auto checked = g::SegmentPtr<g::testing::ModelWord, Space, g::Checking::checked>::at(
        reader, m::SegmentNumber::first(), Offset::at(4160));
    auto unchecked = g::SegmentPtr<g::testing::ModelWord, Space, g::Checking::unchecked>::at(
        reader, m::SegmentNumber::first(), Offset::at(4160));
    EXPECT_THROW(checked.get(), m::DatabaseRefused);
    EXPECT_THROW(unchecked.get(), m::DatabaseRefused);
    EXPECT_EQ(reader.check_seal(m::SegmentNumber::first()), m::SealCheck::differs);
}

TEST_F(MappedDisk, WrongPhysicalLengthRefusedBeforeBodyExposure) {
    space->prepare_segment(m::SegmentNumber::first());
    const auto info = segment_info(m::SegmentNumber::first());
    auto bytes = folder.open(info.name, {f::FileAccess::read_only})
                     .read(Offset::zero(), Count::kibibytes(64));
    space.reset();
    folder.remove(info.name);
    bytes.pop_back();
    folder.create(info.name, [&](auto &file) { file.append(bytes); });
    try {
        auto reader = Space::open(folder, spec());
        FAIL();
    } catch (const m::DatabaseRefused &error) {
        EXPECT_EQ(error.reason(), m::Refusal::wrong_length);
    }
}

TEST_F(MappedDisk, ReadOnlyInspectionAndCloseWriteNoBytes) {
    const auto names = folder.entries();
    ASSERT_EQ(names.size(), 1U);
    auto before = folder.open(names.front(), {f::FileAccess::read_only})
                      .read(Offset::zero(), Count::kibibytes(64));
    {
        auto reader = Space::open(folder, spec());
        EXPECT_EQ(reader.trust(), m::Trust::trusted);
        EXPECT_THROW(reader.record_boot(), m::DatabaseRefused);
    }
    auto after = folder.open(names.front(), {f::FileAccess::read_only})
                     .read(Offset::zero(), Count::kibibytes(64));
    EXPECT_EQ(after, before);
}

template <g::Checking Check> struct NativeWorld {
    using store = g::GenerationStore<Space, g::HeapLock, Check>;

    struct Cleanup {
        std::vector<std::filesystem::path> paths;

        ~Cleanup() {
            for (const auto &path : paths) {
                try {
                    f::DiskFolders folders;
                    auto folder = folders.open(f::FolderPath::from_native(path));
                    for (const auto &name : folder.entries()) {
                        folder.remove(name);
                    }
                    std::filesystem::remove_all(path);
                } catch (...) { /* Test cleanup must not throw during process shutdown. */
                }
            }
        }
    };

    static auto make_store() {
        static Cleanup cleanup;
        auto path = std::filesystem::temp_directory_path() /
                    ("mapped-world-" + f::SystemUuidSource{}.next().text());
        cleanup.paths.push_back(path);
        std::filesystem::create_directories(path);
        f::DiskFolders folders;
        auto folder = folders.open(f::FolderPath::from_native(path));
        auto space = Space::create_unit(folder, spec());
        space.record_boot();
        space.prepare_through(m::SegmentNumber::at(3));
        return std::make_unique<store>(space, g::HeapLock::Name{});
    }

    static auto begin(store &s) {
        return s.begin();
    }

    static auto latest(const store &s) {
        return s.latest();
    }

    static auto publish(store &s, typename store::transaction &&tx) {
        return s.publish(std::move(tx));
    }

    static void abandon(store &s, typename store::transaction &&tx) {
        s.abandon(std::move(tx));
    }
};

using NativeWorlds =
    ::testing::Types<NativeWorld<g::Checking::checked>, NativeWorld<g::Checking::unchecked>>;

namespace gyldan::generations::testing {
INSTANTIATE_TYPED_TEST_SUITE_P(MappedNative, GenerationModel, ::NativeWorlds);
INSTANTIATE_TYPED_TEST_SUITE_P(MappedNative, ProviderModel, ::NativeWorlds);
} // namespace gyldan::generations::testing

namespace gyldan::store::testing {
INSTANTIATE_TYPED_TEST_SUITE_P(MappedNative, AllocationConformance, ::NativeWorlds);
}
