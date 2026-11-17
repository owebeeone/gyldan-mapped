#include <filesystem>
#include <functional>
#include <gtest/gtest.h>
#include <gyldan/mapped/physical_recovery.h>

namespace {
namespace m = gyldan::mapped;
namespace g = gyldan::generations;
namespace b = gyldan::base;
namespace c = gyldan::catalog;
namespace f = gyldan::files;

b::Uuid physical_uuid(std::uint64_t number) {
    b::Uuid::Bytes bytes{};
    for (std::size_t index = 0; index < 8; ++index) {
        bytes[15 - index] = static_cast<std::uint8_t>(number & 255);
        number >>= 8;
    }
    return b::Uuid::from_bytes(bytes);
}

using Heap = g::GenerationStore<g::HeapSegments>;

TEST(PhysicalRecoveryCodec, OwnerBoundCheckpointHeadAndTornRecordSelection) {
    Heap heap(g::SegmentSize::smallest());
    const auto checkpoint = heap.latest().snapshot().checkpoint();
    const auto owner = c::FileId::from_uuid(physical_uuid(6101));
    m::PhysicalRecoveryRecord record{
        m::PhysicalRecoveryRevision::first(),
        m::PhysicalRecoveryPhase::retiring,
        physical_uuid(6102),
        c::FileId::from_uuid(physical_uuid(6103)),
        checkpoint,
        {m::HeadSequence::first(), checkpoint.address(), checkpoint.generation(), {}}};
    const auto encoded = m::encode_physical_recovery(record, owner);
    ASSERT_EQ(m::decode_physical_recovery(encoded, owner), std::optional(record));
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        auto torn = encoded;
        torn[index] ^= 1;
        std::optional<m::PhysicalRecoveryRecord> damaged;
        try {
            damaged = m::decode_physical_recovery(torn, owner);
        } catch (const m::DatabaseRefused &) {
        }
        EXPECT_FALSE(damaged) << index;
        EXPECT_EQ(m::select_physical_recovery(damaged, record), std::optional(record));
    }
    EXPECT_THROW(m::decode_physical_recovery(encoded, c::FileId::from_uuid(physical_uuid(6199))),
                 m::DatabaseRefused);
    auto ready = record;
    ready.revision = ready.revision.next();
    ready.phase = m::PhysicalRecoveryPhase::ready;
    EXPECT_EQ(m::select_physical_recovery(record, ready), std::optional(ready));
    auto conflict = record;
    conflict.nonce = physical_uuid(6110);
    EXPECT_THROW(m::select_physical_recovery(record, conflict), m::DatabaseRefused);
    auto no_nonce = record;
    no_nonce.nonce = {};
    EXPECT_THROW(m::encode_physical_recovery(no_nonce, owner), m::DatabaseRefused);
    auto transaction = heap.begin();
    using Word = b::Fixed<b::WireU64>;
    const auto made =
        Heap::fixed_ref<Word>::create(transaction, [](Word &value) { value = std::uint64_t{37}; });
    transaction.set_root(g::RootSlot::at(0), made.ref);
    heap.publish(std::move(transaction));
    auto mismatch = record;
    mismatch.checkpoint = heap.latest().snapshot().checkpoint();
    EXPECT_THROW(m::encode_physical_recovery(mismatch, owner), m::DatabaseRefused);
}

class FixtureUuids {
    std::uint64_t next_ = 6210;

  public:
    b::Uuid next() {
        return physical_uuid(next_++);
    }
};

using Traits = m::MappedTraits<f::DiskFolders::folder, f::Mapping, f::Reservation, f::SystemBoot,
                               FixtureUuids>;
using Space = m::SegmentFiles<Traits>;
using Repair = m::PhysicalRecovery<Traits>;
using Writer = g::Writer<Space, g::HeapLock>;

m::UnitSpec physical_settings() {
    return {{c::DatabaseStem::from_text("physical"),
             {c::DatabaseId::from_uuid(physical_uuid(6201)),
              c::UnitId::from_uuid(physical_uuid(6202)),
              {}}},
            c::WorkingSetId::from_uuid(physical_uuid(6203)),
            m::Tier::of(1),
            m::SegmentSize::smallest()};
}

class PhysicalDisk : public ::testing::Test {
  protected:
    std::filesystem::path path = std::filesystem::temp_directory_path() /
                                 ("physical-recovery-" + f::SystemUuidSource{}.next().text());
    f::DiskFolders folders;
    f::DiskFolders::folder folder = [&] {
        std::filesystem::create_directories(path / "source");
        return folders.open(f::FolderPath::from_native(path / "source"));
    }();
    f::DiskFolders::folder private_folder = [&] {
        std::filesystem::create_directories(path / "private");
        return folders.open(f::FolderPath::from_native(path / "private"));
    }();
    std::optional<Space> old;
    std::optional<Space> candidate;
    std::optional<g::Checkpoint> final;

    void TearDown() override {
        old.reset();
        candidate.reset();
        if (path.parent_path() == std::filesystem::temp_directory_path() &&
            path.filename().string().starts_with("physical-recovery-")) {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    }

    Space make(f::DiskFolders::folder source) {
        auto space = Space::create_unit(std::move(source), physical_settings(), f::SystemBoot{},
                                        FixtureUuids{});
        space.record_boot();
        space.prepare_through(g::SegmentNumber::first());
        g::HeapLock::Name name;
        g::HeapLock lock(name);
        Writer writer(space, lock, physical_settings().capacity);
        auto transaction = writer.begin();
        auto block = transaction.allocate(b::ByteCount::bytes(64), b::Alignment::word());
        std::memset(block.address, 27, 64);
        transaction.set_root(g::RootSlot::at(0), block.pointer);
        transaction.publish();
        return space;
    }

    void seed() {
        old.emplace(make(folder));
        candidate.emplace(make(private_folder));
        final = g::Snapshot<Space>::latest(*candidate).checkpoint();
        ASSERT_EQ(g::Snapshot<Space>::latest(*old).checkpoint(), *final);
        old->mark_rebuilding();
        candidate->mark_rebuilding();
    }

    auto information() {
        c::Catalog<c::CatalogTraits<f::DiskFolders::folder>> catalog(folder, m::kind_readers());
        const auto inventory = catalog.scan();
        auto found = catalog.lookup(inventory, physical_settings().naming.handle.database,
                                    old->root_identity().file);
        if (found.state != c::LookupState::found || !found.metadata) {
            throw std::logic_error("fixture root missing");
        }
        return *found.metadata;
    }

    auto token() {
        return Repair::prepare(*old, *candidate, *final, c::FileId::from_uuid(physical_uuid(6211)),
                               physical_uuid(6220));
    }
};

TEST_F(PhysicalDisk, RetiresOldPhysicalAndPrebindsActualInstalledControlWithoutLogicalSuccessor) {
    seed();
    const auto before = old->snapshot();
    const auto observed = information();
    auto prepared = token();
    EXPECT_THROW(prepared.retire_old_durable(), m::DatabaseRefused);
    prepared.make_candidate_durable();
    EXPECT_EQ(candidate->snapshot().physical_recovery(), std::optional(prepared.ready()));
    prepared.retire_old_durable();
    const auto retired = old->snapshot();
    EXPECT_EQ(retired.physical_recovery(), std::optional(prepared.retiring()));
    EXPECT_EQ(retired.lineage(), before.lineage());
    EXPECT_EQ(retired.lineage().phase, m::RootPhase::active);
    EXPECT_FALSE(retired.lineage().successor);
    EXPECT_EQ(retired.availability(), m::Availability::rebuilding);
    EXPECT_EQ(retired.standing(), m::Standing::replaced);
    // A crash can preserve the intent even with the former ready word.
    auto raw = old->context_handle()->root_file->read(observed.layout.kind.from,
                                                      observed.layout.kind.count);
    m::detail::put(raw, m::detail::ready_offset, 1);
    m::detail::put(raw, m::detail::replaced_offset, 0);
    const auto detective = m::read_root_kind(observed.header, raw);
    EXPECT_EQ(detective.availability(), m::Availability::rebuilding);
    EXPECT_EQ(detective.standing(), m::Standing::replaced);
    std::optional<Space> bound;
    c::Catalog<c::CatalogTraits<f::DiskFolders::folder>> catalog(folder, m::kind_readers());
    const auto inventory = catalog.scan();
    const auto installed = catalog.replace_file(
        inventory, observed.header.database, observed.header.file,
        [&](auto &destination, const auto &original) {
            EXPECT_EQ(original.physical, prepared.expected_physical());
            prepared.write_control_to(destination);
            bound.emplace(prepared.control_space(destination));
            EXPECT_EQ(bound->context_handle()->root_file->physical(), destination.physical());
        });
    ASSERT_EQ(installed.outcome, f::Replacement::replaced);
    ASSERT_TRUE(bound);
    EXPECT_EQ(bound->context_handle()->root_file->physical(), installed.installed);
    EXPECT_NE(bound->context_handle()->root_file->physical(), observed.physical);
    EXPECT_EQ(bound->snapshot().identity(), before.identity());
    EXPECT_EQ(bound->snapshot().lineage(), before.lineage());
    EXPECT_EQ(bound->snapshot().physical_recovery(), std::optional(prepared.ready()));
    EXPECT_EQ(bound->snapshot().standing(), m::Standing::current);
    EXPECT_EQ(bound->snapshot().availability(), m::Availability::ready);
    EXPECT_EQ(g::Snapshot<Space>::latest(*bound).checkpoint(), *final);
    EXPECT_EQ(old->standing(), m::Standing::replaced);
    g::HeapLock::Name name;
    g::HeapLock lock(name);
    Writer writer(*bound, lock, physical_settings().capacity);
    auto transaction = writer.begin();
    auto block = transaction.allocate(b::ByteCount::bytes(32), b::Alignment::word());
    std::memset(block.address, 43, 32);
    transaction.set_root(g::RootSlot::at(0), block.pointer);
    transaction.publish();
    EXPECT_EQ(writer.latest().generation(), final->generation().next());
    EXPECT_EQ(bound->snapshot().physical_recovery(), std::optional(prepared.ready()));
}

TEST_F(PhysicalDisk, FailedControlPreparationKeepsRetirementAndCanRetryWithoutChangingIdentity) {
    seed();
    const auto observed = information();
    auto prepared = token();
    prepared.make_candidate_durable();
    prepared.retire_old_durable();
    c::Catalog<c::CatalogTraits<f::DiskFolders::folder>> catalog(folder, m::kind_readers());
    const std::function<void()> interrupt = [] {
        throw std::runtime_error("stop before control namespace visibility");
    };
    try {
        const auto inventory = catalog.scan();
        catalog.replace_file(inventory, observed.header.database, observed.header.file,
                             [&](auto &destination, const auto &) {
                                 prepared.write_control_to(destination);
                                 interrupt();
                             });
        FAIL();
    } catch (const f::ReplacementFailed &error) {
        try {
            std::rethrow_exception(error.primary());
        } catch (const std::runtime_error &cause) {
            EXPECT_STREQ(cause.what(), "stop before control namespace visibility");
        }
    }
    EXPECT_EQ(folder.physical(observed.name), observed.physical);
    EXPECT_EQ(old->snapshot().physical_recovery(), std::optional(prepared.retiring()));
    std::optional<Space> bound;
    const auto inventory = catalog.scan();
    const auto installed =
        catalog.replace_file(inventory, observed.header.database, observed.header.file,
                             [&](auto &destination, const auto &) {
                                 prepared.write_control_to(destination);
                                 bound.emplace(prepared.control_space(destination));
                             });
    ASSERT_EQ(installed.outcome, f::Replacement::replaced);
    ASSERT_TRUE(bound);
    EXPECT_EQ(bound->snapshot().identity(), old->snapshot().identity());
    EXPECT_EQ(g::Snapshot<Space>::latest(*bound).checkpoint(), *final);
}

TEST_F(PhysicalDisk, SupersedingUnavailableIntentRequiresSameFinalCheckpointAndAnchor) {
    seed();
    auto first = token();
    first.make_candidate_durable();
    first.retire_old_durable();
    auto next_path = path / "superseding";
    std::filesystem::create_directories(next_path);
    auto next = make(folders.open(f::FolderPath::from_native(next_path)));
    next.mark_rebuilding();
    auto *state = next.context_handle();
    auto head = next.snapshot().head();
    head.sequence = head.sequence.next();
    const auto bytes = m::detail::encode_head(head, next.root_identity().file);
    for (const auto offset : m::detail::head_offsets) {
        m::detail::store_head_words(state->root_mapping->base() + offset, bytes);
    }
    auto superseding = Repair::prepare(
        *old, next, *final, c::FileId::from_uuid(physical_uuid(6291)), physical_uuid(6292));
    EXPECT_EQ(superseding.retiring().revision, first.retiring().revision.next());
    EXPECT_EQ(superseding.retiring().checkpoint, first.retiring().checkpoint);
    EXPECT_NE(superseding.retiring().head.sequence, first.retiring().head.sequence);
    superseding.make_candidate_durable();
    superseding.retire_old_durable();
    EXPECT_EQ(old->snapshot().physical_recovery(), std::optional(superseding.retiring()));
    auto changed = next.snapshot().head();
    std::array<std::uint8_t, 64> prior{};
    changed.anchor = m::ReplayAnchor::from_bytes(prior, physical_uuid(6299));
    const auto altered = m::detail::encode_head(changed, next.root_identity().file);
    for (const auto offset : m::detail::head_offsets) {
        m::detail::store_head_words(state->root_mapping->base() + offset, altered);
    }
    next.mark_rebuilding();
    EXPECT_THROW(Repair::prepare(*old, next, *final, c::FileId::from_uuid(physical_uuid(6293)),
                                 physical_uuid(6294)),
                 m::DatabaseRefused);
}
} // namespace
