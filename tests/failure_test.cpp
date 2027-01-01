#include <gtest/gtest.h>
#include <gyldan/mapped/mapped.h>
#include <filesystem>
#include <functional>
#include <future>
#include <stdexcept>
namespace m = gyldan::mapped;
namespace f = gyldan::files;
namespace g = gyldan::generations;
namespace b = gyldan::base;
namespace c = gyldan::catalog;

namespace {
struct ObservedFile : f::DiskFolders::folder::file {
    using Base = f::DiskFolders::folder::file;

    explicit ObservedFile(Base file) : Base(std::move(file)) {}

    ObservedFile(ObservedFile &&) noexcept = default;
    ObservedFile &operator=(ObservedFile &&other) noexcept {
        Base::operator=(std::move(other));
        ++replacements;
        return *this;
    }

    unsigned replacements = 0;
    ObservedFile pin() const {
        return ObservedFile(Base::pin());
    }

    inline static thread_local const std::function<void(const ObservedFile &)> *origin_read = nullptr;

    auto read(b::ByteOffset at, b::ByteCount count) const {
        if (origin_read && count == b::ByteCount::bytes(m::checkpoint_origin_bytes)) {
            (*origin_read)(*this);
        }
        return Base::read(at, count);
    }

    ~ObservedFile() {
        ++destructions;
    }

    inline static std::atomic<unsigned> destructions{0};
    inline static std::atomic<bool> fail_guard{false};
    inline static std::atomic<unsigned> writes{0};
    inline static std::atomic<bool> fail_sync{false};
    inline static std::atomic<unsigned> syncs{0};
    inline static thread_local const std::function<void(const ObservedFile &)> *after_length =
        nullptr;

    auto length() const {
        const auto size = Base::length();
        if (after_length) {
            (*after_length)(*this);
        }
        return size;
    }

    auto sync() {
        ++syncs;
        if (fail_sync.exchange(false)) {
            throw f::IoError(f::IoFault::sync_file, std::make_error_code(std::errc::io_error),
                             f::IoSubject::system(f::SystemResource::address_space));
        }
        return Base::sync();
    }

    void write_at(b::ByteOffset at, b::ByteView bytes) {
        ++writes;
        Base::write_at(at, bytes);
    }

    void make_read_only() {
        if (fail_guard.exchange(false)) {
            throw f::IoError(f::IoFault::make_file_read_only,
                             std::make_error_code(std::errc::permission_denied),
                             f::IoSubject::system(f::SystemResource::address_space));
        }
        Base::make_read_only();
    }
};

struct ObservedMapping {
    f::Mapping mapping;
    inline static std::atomic<bool> fail{false};
    inline static std::atomic<bool> fail_protection{false};
    inline static thread_local const std::function<void()> *before_durable = nullptr;
    inline static std::atomic<unsigned> maps{0};

    static constexpr auto unit() noexcept {
        return f::Mapping::unit();
    }

    static ObservedMapping map(f::DiskFolders::folder::file &file, b::Alignment alignment,
                               f::MappingAccess access,
                               f::AddressLimit limit = f::AddressLimit::none()) {
        maps.fetch_add(1);
        if (fail.exchange(false)) {
            throw f::IoError(f::IoFault::map, std::make_error_code(std::errc::not_enough_memory),
                             f::IoSubject::system(f::SystemResource::address_space));
        }
        return {f::Mapping::map(file, alignment, access, limit)};
    }

    auto base() const noexcept {
        return mapping.base();
    }

    auto length() const noexcept {
        return mapping.length();
    }

    auto access() const noexcept {
        return mapping.access();
    }

    void make_read_only() {
        if (fail_protection.exchange(false)) {
            throw f::IoError(f::IoFault::map, std::make_error_code(std::errc::permission_denied),
                             f::IoSubject::system(f::SystemResource::address_space));
        }
        mapping.make_read_only();
    }

    auto make_durable(b::ByteOffset at, b::ByteCount count) {
        if (before_durable) {
            (*before_durable)();
        }
        return mapping.make_durable(at, count);
    }
};

struct ObservedFolder : f::DiskFolders::folder {
    using Base = f::DiskFolders::folder;
    using file = ObservedFile;

    explicit ObservedFolder(Base folder) : Base(std::move(folder)) {}

    inline static bool fail_after_prepare = false;
    inline static bool fail_remove = false;
    inline static thread_local const f::FileName *protected_file = nullptr;
    inline static std::atomic<unsigned> scans{0};
    inline static thread_local const std::function<void()> *after_scan = nullptr;

    // Name-only validation can list without opening every catalog file.
    std::vector<f::FileName> entries() const {
        return Base::entries();
    }

    // A Catalog scan ends by pruning expired identities, after it has observed every entry
    // and before its caller sees the inventory.
    void prune_expired_identities() const {
        ++scans;
        Base::prune_expired_identities();
        if (after_scan) {
            (*after_scan)();
        }
    }

    template <class Prepare> auto create(const f::FileName &name, Prepare &&prepare) {
        return Base::create(name, [&](auto &file) {
            ObservedFile opened(std::move(file));
            std::invoke(prepare, opened);
            file = std::move(static_cast<ObservedFile::Base &>(opened));
            if (std::exchange(fail_after_prepare, false)) {
                throw f::IoError(f::IoFault::allocate,
                                 std::make_error_code(std::errc::no_space_on_device),
                                 f::IoSubject::file(name.native()));
            }
        });
    }

    file open(const f::FileName &name, f::OpenOptions options = {}) {
        if (options.access == f::FileAccess::read_write && protected_file &&
            name == *protected_file) {
            throw f::IoError(f::IoFault::open_file,
                             std::make_error_code(std::errc::permission_denied),
                             f::IoSubject::file(name.native()));
        }
        return file(Base::open(name, options));
    }

    file open(const f::TemporaryName &name) {
        return file(Base::open(name));
    }

    using Base::remove;

    auto remove(const f::FileName &name) {
        if (fail_remove) {
            throw f::IoError(f::IoFault::remove, std::make_error_code(std::errc::permission_denied),
                             f::IoSubject::file(name.native()));
        }
        return Base::remove(name);
    }
};

using Space = m::SegmentFiles<m::MappedTraits<ObservedFolder, ObservedMapping>>;

static m::UnitSpec settings() {
    const auto first = b::Uuid::parse("00000000-0000-0000-0000-000000000001");
    const auto second = b::Uuid::parse("00000000-0000-0000-0000-000000000002");
    return {{c::DatabaseStem::from_text("failures"),
             {c::DatabaseId::from_uuid(first), c::UnitId::from_uuid(first), {}}},
            c::WorkingSetId::from_uuid(second),
            m::Tier::of(1),
            m::SegmentSize::smallest()};
}

class MappedFailures : public ::testing::Test {
  protected:
    std::filesystem::path path = std::filesystem::temp_directory_path() /
                                 ("mapped-failure-" + f::SystemUuidSource{}.next().text());
    f::DiskFolders folders;
    ObservedFolder folder = [&] {
        std::filesystem::create_directories(path);
        return ObservedFolder(folders.open(f::FolderPath::from_native(path)));
    }();

    void TearDown() override {
        ObservedFile::fail_guard = false;
        ObservedFile::fail_sync = false;
        ObservedFile::after_length = nullptr;
        ObservedFile::origin_read = nullptr;
        ObservedMapping::fail = false;
        ObservedMapping::fail_protection = false;
        ObservedFolder::fail_after_prepare = false;
        ObservedFolder::fail_remove = false;
        ObservedFolder::protected_file = nullptr;
        ObservedFolder::after_scan = nullptr;
        for (const auto &name : folder.entries()) {
            folder.remove(name);
        }
        std::filesystem::remove_all(path);
    }

    std::filesystem::path segment_path(m::SegmentNumber number) {
        c::Catalog<c::CatalogTraits<ObservedFolder>> catalog(folder, m::kind_readers());
        const auto inventory = catalog.scan();
        if (const auto *database = inventory.database(settings().naming.handle.database)) {
            for (const auto &item : database->files()) {
                if (item.header.coordinates.segment_number() ==
                    c::SegmentNumber::of(b::NumberAccess::raw(number))) {
                    return path / item.name.native();
                }
            }
        }
        throw std::logic_error("missing test segment");
    }
};

// Changes the folder once, when the scan that brings the scan count to `scan` ends.
class AfterScan {
    std::function<void()> hook_;
    bool ran_ = false;

  public:
    AfterScan(unsigned scan, std::function<void()> change)
        : hook_([this, scan, change = std::move(change)] {
              if (!ran_ && ObservedFolder::scans.load() == scan) {
                  ran_ = true;
                  change();
              }
          }) {
        ObservedFolder::after_scan = &hook_;
    }

    AfterScan(const AfterScan &) = delete;
    AfterScan &operator=(const AfterScan &) = delete;

    ~AfterScan() {
        ObservedFolder::after_scan = nullptr;
    }

    bool ran() const noexcept {
        return ran_;
    }
};

TEST_F(MappedFailures, FinalCurrentReadinessRetainsItsLastBackingPinUntilTokenDestruction) {
    auto ready = [&] {
        auto space = Space::create_unit(folder, settings());
        space.record_boot();
        auto replay = space.begin_current_replay(space.snapshot());
        return space.prepare_current_ready(std::move(replay), space.snapshot().head());
    }();
    const auto before = ObservedFile::destructions.load();
    EXPECT_EQ(std::move(ready).publish(), Space::Activation::ready);
    EXPECT_EQ(ObservedFile::destructions.load(), before);
    EXPECT_EQ(std::move(ready).publish(), Space::Activation::consumed);
    EXPECT_EQ(ObservedFile::destructions.load(), before);
}

TEST_F(MappedFailures, ActivationSyncFailureLeavesCandidateUnavailableAndFinalStepDoesNoIo) {
    auto spec = settings();
    spec.initial_availability = m::Availability::rebuilding;
    auto candidate = Space::create_unit(folder, spec);
    candidate.record_boot();
    auto token = candidate.prepare_activation(candidate.snapshot().head());
    ObservedFile::fail_sync = true;
    EXPECT_THROW(candidate.make_candidate_durable(token), f::IoError);
    EXPECT_FALSE(token.durable());
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::not_durable);
    EXPECT_EQ(candidate.availability(), m::Availability::rebuilding);
    EXPECT_THROW(Space::open(folder, spec), m::DatabaseRefused);
    candidate.make_candidate_durable(token);
    const auto writes = ObservedFile::writes.load(), syncs = ObservedFile::syncs.load();
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::ready);
    EXPECT_EQ(ObservedFile::writes.load(), writes);
    EXPECT_EQ(ObservedFile::syncs.load(), syncs);
}

TEST_F(MappedFailures, FailedOldReplacementSyncCannotAuthorizeCandidateActivation) {
    auto old = Space::create_unit(folder, settings());
    old.record_boot();
    const auto root = old.snapshot();
    auto spec = settings();
    spec.set = c::WorkingSetId::from_uuid(b::Uuid::parse("00000000-0000-0000-0000-000000000003"));
    spec.initial_availability = m::Availability::rebuilding;
    spec.incarnation = root.lineage().incarnation.next();
    spec.predecessor = root.identity();
    auto candidate = Space::create_unit(folder, spec);
    candidate.record_boot();
    auto token = candidate.prepare_activation(candidate.snapshot().head());
    candidate.make_candidate_durable(token);
    ObservedFile::fail_sync = true;
    EXPECT_THROW(old.mark_replaced_durable(token), f::IoError);
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::missing_predecessor);
    EXPECT_EQ(old.standing(), m::Standing::replaced);
    EXPECT_EQ(old.availability(), m::Availability::rebuilding);
    old.mark_replaced_durable(token);
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::ready);
}

TEST_F(MappedFailures, MappingFailureAfterNamingCleansOwnedRootAndPreservesCause) {
    ObservedMapping::fail = true;
    try {
        auto space = Space::create_unit(folder, settings());
        FAIL();
    } catch (const f::CreationFailed &error) {
        EXPECT_TRUE(error.cleanup_failures().empty());
        EXPECT_EQ(error.observation().final_name.presence, f::EntryPresence::absent);
        try {
            std::rethrow_exception(error.primary());
        } catch (const f::IoError &primary) {
            EXPECT_EQ(primary.fault(), f::IoFault::map);
        }
    }
    EXPECT_TRUE(folder.entries().empty());
    EXPECT_TRUE(folder.leftovers().empty());
    EXPECT_NO_THROW(Space::create_unit(folder, settings()));
}

TEST_F(MappedFailures, FailedSegmentCreationAndAttachmentCanRetryInSameOpen) {
    auto space = Space::create_unit(folder, settings());
    space.record_boot();
    ObservedFolder::fail_after_prepare = true;
    EXPECT_THROW(space.prepare_segment(m::SegmentNumber::first()), f::CreationFailed);
    EXPECT_EQ(folder.entries().size(), 1U);
    EXPECT_TRUE(folder.leftovers().empty());
    ObservedMapping::fail = true;
    EXPECT_THROW(space.prepare_segment(m::SegmentNumber::first()), f::CreationFailed);
    EXPECT_EQ(space.state(m::SegmentNumber::first()), m::MappingState::not_mapped);
    EXPECT_EQ(folder.entries().size(), 1U);
    EXPECT_NO_THROW(space.prepare_segment(m::SegmentNumber::first()));
}

TEST_F(MappedFailures, CleanupFailureReportsValidSurvivingFileAndRetryRevalidatesIt) {
    auto space = Space::create_unit(folder, settings());
    space.record_boot();
    ObservedMapping::fail = true;
    ObservedFolder::fail_remove = true;
    try {
        space.prepare_segment(m::SegmentNumber::first());
        FAIL();
    } catch (const f::CreationFailed &error) {
        EXPECT_EQ(error.cleanup_failures().size(), 1U);
        EXPECT_EQ(error.observation().final_name.presence, f::EntryPresence::present);
        EXPECT_EQ(error.observation().final_name.observed_identity,
                  error.observation().attempted_identity);
    }
    ObservedFolder::fail_remove = false;
    EXPECT_NO_THROW(space.prepare_segment(m::SegmentNumber::first()));
    EXPECT_EQ(folder.entries().size(), 2U);
}

TEST_F(MappedFailures, ColdIoFailurePropagatesInBothPoliciesAndWarmReadsMapNothing) {
    auto space = Space::create_unit(folder, settings());
    space.record_boot();
    auto reader = Space::open(folder, settings());
    space.prepare_segment(m::SegmentNumber::first());
    auto checked = g::SegmentPtr<std::byte, Space, g::Checking::checked>::at(
        reader, m::SegmentNumber::first(), b::ByteOffset::at(8192));
    g::SegmentPtr<std::byte, Space, g::Checking::unchecked> unchecked = checked;
    ObservedMapping::fail = true;
    EXPECT_THROW(checked.get(), f::IoError);
    ObservedMapping::fail = true;
    EXPECT_THROW(unchecked.get(), f::IoError);
    EXPECT_EQ(reader.state(m::SegmentNumber::first()), m::MappingState::not_mapped);
    EXPECT_NE(checked.get(), nullptr);
    const auto maps = ObservedMapping::maps.load();
    for (unsigned n = 0; n < 1000; ++n) {
        static_cast<void>(unchecked.get());
        static_cast<void>(Space::locate(checked.get()));
    }
    EXPECT_EQ(ObservedMapping::maps.load(), maps);
    EXPECT_EQ(reader.standing(), m::Standing::current);
}

TEST_F(MappedFailures, CheckpointHandleSurvivesReaderRemappingThePreviousTail) {
    g::HeapLock::Name name;
    const auto first = m::SegmentNumber::first();
    {
        auto initial = Space::create_unit(folder, settings());
        initial.record_boot();
        initial.prepare_segment(first);
        g::Writer<Space> writer(initial, name, settings().capacity);
        auto tx = writer.begin();
        tx.allocate(b::ByteCount::bytes(32000), b::Alignment::word());
        tx.publish();
    }
    auto space = Space::open(folder, settings(), m::Access::writer);
    space.prepare_through(first.next());
    g::Writer<Space> writer(space, name, settings().capacity);
    auto tx = writer.begin();
    tx.allocate(b::ByteCount::bytes(8000), b::Alignment::word());
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    space.unmap(first);
    bool observed = false;
    const std::function<void(const ObservedFile &)> inspect = [&](const ObservedFile &file) {
        if (!observed && file.physical() == space.context_handle()->slots.segment(first)->physical) {
            observed = true;
            const auto before = file.replacements;
            auto reader = std::async(std::launch::async, [&] { return space.view(first).is_known(); });
            EXPECT_TRUE(reader.get());
            EXPECT_EQ(file.replacements, before);
        }
    };
    ObservedFile::origin_read = &inspect;
    tx.publish();
    ObservedFile::origin_read = nullptr;
    EXPECT_TRUE(observed);
    EXPECT_EQ(space.seal_next().progress, m::SealProgress::completed);
}

TEST_F(MappedFailures, NativeGuardFailurePreservesDurableSealAndRetryWritesNoBytes) {
    auto space = Space::create_unit(folder, settings());
    space.record_boot();
    space.prepare_through(m::SegmentNumber::at(3));
    g::HeapLock::Name name;
    g::Writer<Space> writer(space, name, settings().capacity);
    auto tx = writer.begin();
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    tx.publish();
    ObservedFile::fail_guard = true;
    auto result = space.seal_next();
    ASSERT_EQ(result.progress, m::SealProgress::protection_failed);
    ASSERT_TRUE(result.durable_seal);
    EXPECT_TRUE(result.protection_error);
    EXPECT_EQ(space.check_seal(m::SegmentNumber::first()), m::SealCheck::matches);
    const auto writes = ObservedFile::writes.load();
    result = space.seal_next();
    EXPECT_EQ(result.progress, m::SealProgress::completed);
    EXPECT_TRUE(result.durable_seal);
    EXPECT_EQ(ObservedFile::writes.load(), writes);
}

TEST_F(MappedFailures, ExplicitSealRetriesProtectionAndKeepsTheRecordedGeneration) {
    auto original = Space::create_unit(folder, settings());
    original.record_boot();
    original.prepare_through(m::SegmentNumber::at(3));
    const auto first = m::SegmentNumber::first();
    g::HeapLock::Name name;
    g::Writer<Space> writer(original, name, settings().capacity);
    auto tx = writer.begin();
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    const auto end = tx.mark().next_free();
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    tx.publish();
    const auto generation = writer.latest().generation();

    auto reopened = Space::open(folder, settings(), m::Access::writer);
    ObservedMapping::fail_protection = true;
    EXPECT_THROW(reopened.seal_segment(first, generation, end), f::IoError);
    EXPECT_FALSE(reopened.sealed_by(first));
    EXPECT_EQ(reopened.seal_next().progress, m::SealProgress::idle);
    ASSERT_EQ(reopened.seal_segment(first, generation, end).sealed_by(), generation);
    const auto earlier = g::GenerationNumber::first();
    EXPECT_EQ(reopened.seal_segment(first, earlier, end).sealed_by(), generation);
    ASSERT_EQ(reopened.seal_next().progress, m::SealProgress::completed);
    EXPECT_EQ(reopened.seal_segment(first, earlier, end).sealed_by(), generation);
    EXPECT_EQ(reopened.seal_next().progress, m::SealProgress::idle);
    auto reader = Space::open(folder, settings());
    EXPECT_EQ(reader.sealed_by(first), generation);
    EXPECT_EQ(reader.view(first).end(), end);
}

TEST_F(MappedFailures, WriterOpensWhileHistoricalSealFinishes) {
    const auto spec = settings();
    auto space = Space::create_unit(folder, spec);
    space.record_boot();
    space.prepare_through(m::SegmentNumber::at(2));
    const auto first = m::SegmentNumber::first();
    g::HeapLock::Name name;
    {
        g::Writer<Space> writer(space, name, spec.capacity);
        auto tx = writer.begin();
        tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
        tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
        tx.publish();
    }
    ASSERT_EQ(space.check_seal(first), m::SealCheck::not_sealed);

    c::Catalog<c::CatalogTraits<ObservedFolder>> catalog(folder, m::kind_readers());
    const auto inventory = catalog.scan();
    const auto *database = inventory.database(spec.naming.handle.database);
    ASSERT_NE(database, nullptr);
    const auto historical = std::ranges::find_if(database->files(), [](const auto &item) {
        return item.header.coordinates.segment_number() == c::SegmentNumber::of(1);
    });
    ASSERT_NE(historical, database->files().end());

    // A separate writer context has already read the unsealed header when the
    // worker completes. Model permission enforcement even on privileged hosts.
    const std::function<void(const ObservedFile &)> finish_seal = [&](const auto &inspected) {
        if (inspected.physical() == historical->physical) {
            ObservedFile::after_length = nullptr;
            EXPECT_EQ(space.seal_next().progress, m::SealProgress::completed);
            ObservedFolder::protected_file = &historical->name;
        }
    };
    g::HeapLock authority(name);
    ObservedFile::after_length = &finish_seal;
    auto reopened = Space::open(folder, spec, m::Access::writer);
    ASSERT_EQ(ObservedFile::after_length, nullptr);
    EXPECT_EQ(reopened.check_seal(first), m::SealCheck::matches);
    g::Writer<Space, g::HeapLock> writer(reopened, authority, spec.capacity);
    auto tx = writer.begin();
    tx.allocate(b::ByteCount::bytes(32), b::Alignment::word());
    EXPECT_EQ(tx.publish(), g::GenerationNumber::first().next().next());
}

TEST_F(MappedFailures, PendingSealCanBeQueriedAndTheNextCommitCanPublishDuringFlush) {
    using namespace std::chrono_literals;
    auto space = Space::create_unit(folder, settings());
    space.record_boot();
    space.prepare_through(m::SegmentNumber::at(4));
    const auto first = m::SegmentNumber::first();
    g::HeapLock::Name name;
    g::Writer<Space> writer(space, name, settings().capacity);
    auto tx = writer.begin();
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    const auto end = tx.mark().next_free();
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    tx.publish();
    const auto generation = writer.latest().generation();

    std::promise<void> entered;
    std::promise<void> resume;
    auto entered_future = entered.get_future();
    auto resume_future = resume.get_future();
    auto sealer = std::async(std::launch::async, [&] {
        const std::function<void()> pause = [&] {
            entered.set_value();
            if (resume_future.wait_for(15s) != std::future_status::ready) {
                throw std::runtime_error("seal test did not release the worker");
            }
        };
        struct PauseFlush {
            ~PauseFlush() {
                ObservedMapping::before_durable = nullptr;
            }
        } reset;
        ObservedMapping::before_durable = &pause;
        return space.seal_next();
    });
    if (entered_future.wait_for(10s) != std::future_status::ready) {
        resume.set_value();
        FAIL() << "seal worker did not reach its flush";
    }
    auto next = std::async(std::launch::async, [&] {
        const auto repeat = space.seal_segment(first, g::GenerationNumber::first(), end);
        EXPECT_EQ(repeat.sealed_by(), generation);
        EXPECT_EQ(space.sealed_by(first), generation);
        auto following = writer.begin();
        following.allocate(b::ByteCount::bytes(32), b::Alignment::word());
        following.publish();
        return writer.latest().generation();
    });
    const auto progress = next.wait_for(10s);
    resume.set_value();
    EXPECT_EQ(progress, std::future_status::ready);
    EXPECT_EQ(next.get(), generation.next());
    const auto result = sealer.get();
    ASSERT_EQ(result.progress, m::SealProgress::completed);
    ASSERT_TRUE(result.durable_seal);
    EXPECT_EQ(result.durable_seal->generation, generation);
}

TEST_F(MappedFailures, PrivateRebuildRetriesAndReaderAttachmentsReuseVerifiedNames) {
    auto spec = settings();
    spec.initial_availability = m::Availability::rebuilding;
    auto owner = Space::create_unit(folder, spec);
    owner.record_boot();
    auto reader = Space::open(folder, spec, m::Access::rebuilding);
    const auto before = ObservedFolder::scans.load();
    for (std::uint16_t n = 1; n <= 4; ++n) {
        const auto number = m::SegmentNumber::at(n);
        auto writer = reader.private_rebuild_peer();
        writer.prepare_through(number);
        EXPECT_NE(writer.context_handle(), reader.context_handle());
        EXPECT_TRUE(reader.view(number).is_known());
    }
    EXPECT_EQ(ObservedFolder::scans.load(), before);
    auto retry = reader.private_rebuild_peer();
    EXPECT_EQ(retry.state(m::SegmentNumber::at(4)), m::MappingState::mapped);
    EXPECT_EQ(ObservedFolder::scans.load(), before);
}

TEST_F(MappedFailures, PrivateRebuildFailureCanRetryButCannotSubstituteACopy) {
    auto spec = settings();
    spec.initial_availability = m::Availability::rebuilding;
    auto owner = Space::create_unit(folder, spec);
    owner.record_boot();
    const auto first = m::SegmentNumber::at(1);
    {
        auto writer = owner.private_rebuild_peer();
        ObservedMapping::fail = true;
        EXPECT_THROW(writer.prepare_segment(first), f::CreationFailed);
        ObservedMapping::fail = false;
        writer.prepare_segment(first);
    }
    const auto file = segment_path(first);
    const auto moved = path / "moved.bin";
    std::filesystem::rename(file, moved);
    EXPECT_TRUE(owner.private_rebuild_peer().view(first).is_known());
    std::filesystem::copy_file(moved, file);
    std::filesystem::remove(moved);
    EXPECT_THROW(owner.private_rebuild_peer(), m::DatabaseRefused);
}

TEST_F(MappedFailures, CurrentSpacesCannotStartAPrivateRebuildDirectory) {
    auto space = Space::create_unit(folder, settings());
    EXPECT_THROW(space.private_rebuild_peer(), m::DatabaseRefused);
    EXPECT_THROW(space.detach_private(m::SegmentNumber::first()), m::DatabaseRefused);
}

TEST_F(MappedFailures, DetachedRebuildFileStaysColdThroughCheckpointAndSeal) {
    auto spec = settings();
    spec.initial_availability = m::Availability::rebuilding;
    auto owner = Space::create_unit(folder, spec);
    owner.record_boot();
    auto space = owner.private_rebuild_peer();
    const auto first = m::SegmentNumber::first();
    space.prepare_through(first.next());
    g::HeapLock::Name name;
    g::Writer<Space> writer(space, name, spec.capacity);
    auto tx = writer.begin();
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    const auto frozen = tx.mark().next_free();
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    const auto *slot = space.context_handle()->slots.segment(first);
    space.detach_private(first);
    EXPECT_FALSE(slot->file);
    EXPECT_EQ(space.state(first), m::MappingState::not_mapped);
    tx.publish();
    EXPECT_FALSE(slot->file);
    EXPECT_EQ(space.seal_next().progress, m::SealProgress::completed);
    EXPECT_FALSE(slot->file);
    EXPECT_EQ(space.view(first).end(), frozen);
    EXPECT_TRUE(slot->file);
    EXPECT_EQ(space.check_seal(first), m::SealCheck::matches);
}

TEST_F(MappedFailures, ColdRebuildRefusesCopiedCheckpointTargetBeforeHook) {
    auto spec = settings();
    spec.initial_availability = m::Availability::rebuilding;
    auto owner = Space::create_unit(folder, spec);
    owner.record_boot();
    auto space = owner.private_rebuild_peer();
    const auto first = m::SegmentNumber::first();
    space.prepare_through(first.next());
    g::HeapLock::Name name;
    g::Writer<Space> writer(space, name, spec.capacity);
    auto tx = writer.begin();
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    space.detach_private(first);
    const auto file = segment_path(first);
    const auto saved = path / "held.bin";
    std::filesystem::rename(file, saved);
    std::filesystem::copy_file(saved, file);
    bool hook = false;
    const auto before = ObservedFile::writes.load();
    EXPECT_THROW(tx.publish([&] { hook = true; }), m::DatabaseRefused);
    EXPECT_FALSE(hook);
    EXPECT_EQ(ObservedFile::writes.load(), before);
    EXPECT_FALSE(space.context_handle()->slots.segment(first)->file);
}

TEST_F(MappedFailures, PrivateActivationRechecksEachColdSealedBodyAndKeepsItDetached) {
    auto spec = settings();
    spec.initial_availability = m::Availability::rebuilding;
    auto owner = Space::create_unit(folder, spec);
    owner.record_boot();
    auto space = owner.private_rebuild_peer();
    const auto first = m::SegmentNumber::first();
    space.prepare_through(m::SegmentNumber::at(4));
    g::HeapLock::Name name;
    g::Writer<Space> writer(space, name, spec.capacity);
    auto tx = writer.begin();
    for (unsigned i = 0; i < 4; ++i) {
        tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
    }
    tx.publish();
    for (unsigned i = 0; i < 3; ++i) {
        const auto job = space.seal_next();
        ASSERT_EQ(job.progress, m::SealProgress::completed);
        space.detach_private(*job.segment);
    }
    const auto verify_cold = [&] {
        for (auto n = first; n < m::SegmentNumber::at(4); n = n.next()) {
            EXPECT_EQ(space.state(n), m::MappingState::not_mapped);
            EXPECT_FALSE(space.context_handle()->slots.segment(n)->file);
        }
    };
    const auto head = space.snapshot().head();
    {
        auto token = space.prepare_activation(head);
        verify_cold();
        ObservedFile::fail_sync = true;
        EXPECT_THROW(space.make_candidate_durable(token), f::IoError);
        EXPECT_EQ(space.activate(std::move(token)), Space::Activation::not_durable);
        EXPECT_EQ(space.availability(), m::Availability::rebuilding);
    }
    const auto segment = space.context_handle()->slots.segment(first)->name;
    std::filesystem::permissions(path / segment.native(), std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add);
    {
        auto damaged = folder.open(segment);
        const auto at = b::ByteOffset::at(8192);
        const auto previous = damaged.read(at, b::ByteCount::bytes(1));
        auto changed = previous;
        changed.front() ^= 1;
        damaged.write_at(at, changed);
        damaged.sync();
        EXPECT_THROW(space.prepare_activation(head), m::DatabaseRefused);
        EXPECT_EQ(space.availability(), m::Availability::rebuilding);
        verify_cold();
        damaged.write_at(at, previous);
        damaged.sync();
        damaged.make_read_only();
    }
    auto token = space.prepare_activation(head);
    space.make_candidate_durable(token);
    verify_cold();
    EXPECT_EQ(space.activate(std::move(token)), Space::Activation::ready);
    verify_cold();
    EXPECT_EQ(space.check_seal(first), m::SealCheck::matches);
    auto reader = Space::open_windowed_reader(folder, spec);
    const auto second = first.next();
    EXPECT_EQ(reader.snapshot().head(), head);
    EXPECT_EQ(reader.state(second), m::MappingState::not_mapped);
    EXPECT_FALSE(reader.context_handle()->slots.segment(second)->file);
    EXPECT_TRUE(reader.view(second).is_known());
    EXPECT_EQ(reader.check_seal(second), m::SealCheck::matches);
    reader.unmap(second);
    EXPECT_FALSE(reader.context_handle()->slots.segment(second)->file);
    EXPECT_TRUE(reader.view(second).is_known());
    EXPECT_EQ(reader.snapshot().head(), head);
}

TEST_F(MappedFailures, WriterRetryReusesBindingsButHasIndependentMappingsAndIndexes) {
    const auto spec = settings();
    auto source = Space::create_unit(folder, spec);
    source.record_boot();
    source.prepare_through(m::SegmentNumber::at(3));
    const auto before = ObservedFolder::scans.load();
    auto retry = source.writer_retry_peer();
    EXPECT_NE(retry.context_handle(), source.context_handle());
    EXPECT_EQ(ObservedFolder::scans.load(), before);
    retry.prepare_segment(m::SegmentNumber::at(4));
    const auto prepared = ObservedFolder::scans.load();
    auto next = retry.writer_retry_peer();
    EXPECT_NE(next.context_handle(), retry.context_handle());
    EXPECT_TRUE(next.view(m::SegmentNumber::at(4)).is_known());
    EXPECT_EQ(ObservedFolder::scans.load(), prepared);
}

TEST_F(MappedFailures, WriterRetryRefreshesRenamedBindingsWithoutSubstitutingACopy) {
    const auto spec = settings();
    auto source = Space::create_unit(folder, spec);
    source.record_boot();
    source.prepare_segment(m::SegmentNumber::first());
    const auto original = segment_path(m::SegmentNumber::first());
    const auto moved = path / "renamed.bin";
    std::filesystem::rename(original, moved);
    auto retry = source.writer_retry_peer();
    EXPECT_TRUE(retry.view(m::SegmentNumber::first()).is_known());
    const auto replacement = path / "replacement.bin";
    std::filesystem::copy_file(moved, replacement);
    std::filesystem::remove(moved);
    std::filesystem::rename(replacement, moved);
    EXPECT_THROW(retry.writer_retry_peer(), m::DatabaseRefused);
}

TEST_F(MappedFailures, WriterRetryRefreshesARootRenameButRefusesAReplacement) {
    const auto spec = settings();
    auto source = Space::create_unit(folder, spec);
    source.record_boot();
    const auto original = path / source.context_handle()->bindings.at(0).name.native();
    const auto moved = path / "root-renamed.bin";
    std::filesystem::rename(original, moved);
    auto retry = source.writer_retry_peer();
    EXPECT_NE(retry.context_handle(), source.context_handle());
    const auto replacement = path / "replacement.bin";
    std::filesystem::copy_file(moved, replacement);
    std::filesystem::remove(moved);
    std::filesystem::rename(replacement, moved);
    EXPECT_THROW(retry.writer_retry_peer(), m::DatabaseRefused);
}

TEST_F(MappedFailures, WriterRetryRefreshesNamesSwappedAfterNamespaceValidation) {
    const auto spec = settings();
    auto source = Space::create_unit(folder, spec);
    source.record_boot();
    source.prepare_through(m::SegmentNumber::at(3));
    const auto second = segment_path(m::SegmentNumber::at(2));
    const auto third = segment_path(m::SegmentNumber::at(3));
    const auto root = source.context_handle()->root_file->physical();
    bool swapped = false;
    const std::function<void(const ObservedFile &)> exchange = [&](const auto &file) {
        if (file.physical() == root) {
            ObservedFile::after_length = nullptr;
            const auto held = path / "held.bin";
            std::filesystem::rename(second, held);
            std::filesystem::rename(third, second);
            std::filesystem::rename(held, third);
            swapped = true;
        }
    };
    ObservedFile::after_length = &exchange;
    auto retry = source.writer_retry_peer();
    EXPECT_TRUE(swapped);
    EXPECT_EQ(retry.context_handle()->bindings.at(2).name.native(), third.filename());
    EXPECT_EQ(retry.context_handle()->bindings.at(3).name.native(), second.filename());
}

TEST_F(MappedFailures, WriterRetryRefusesANewDuplicateAndAReaderCannotRetryAsWriter) {
    const auto spec = settings();
    auto source = Space::create_unit(folder, spec);
    source.record_boot();
    source.prepare_segment(m::SegmentNumber::first());
    auto reader = Space::open(folder, spec);
    EXPECT_THROW(reader.writer_retry_peer(), m::DatabaseRefused);
    const auto original = segment_path(m::SegmentNumber::first());
    std::filesystem::copy_file(original, path / "duplicate.bin");
    EXPECT_THROW(source.writer_retry_peer(), m::DatabaseRefused);
}

TEST_F(MappedFailures, ReaderReusesDiscoveryOnlyWhileTheNamespaceIsStable) {
    const auto spec = settings();
    auto space = Space::create_unit(folder, spec);
    space.record_boot();
    space.prepare_through(m::SegmentNumber::at(3));
    const auto listed = segment_path(m::SegmentNumber::at(2));
    const auto names = m::NamespaceNames::capture(folder);
    c::Catalog<c::CatalogTraits<ObservedFolder>> catalog(folder, m::kind_readers());
    const auto inventory = catalog.scan();
    const m::ReadInventory observed{names, inventory};
    const auto before = ObservedFolder::scans.load();
    {
        auto reader = Space::open(folder, spec, m::Access::reader, {}, {}, {}, &observed);
        EXPECT_TRUE(reader.view(m::SegmentNumber::at(2)).is_known());
        EXPECT_EQ(ObservedFolder::scans.load(), before);
    }
    std::filesystem::rename(listed, path / "moved.bin");
    auto renamed = Space::open(folder, spec, m::Access::reader, {}, {}, {}, &observed);
    EXPECT_TRUE(renamed.view(m::SegmentNumber::at(2)).is_known());
    EXPECT_GT(ObservedFolder::scans.load(), before);
    std::filesystem::copy_file(path / "moved.bin", path / "duplicate.bin");
    EXPECT_THROW(Space::open(folder, spec, m::Access::reader, {}, {}, {}, &observed),
                 m::DatabaseRefused);
}

TEST_F(MappedFailures, OpenScansOnceForItsRootAndOnceForAllListedSegments) {
    const auto spec = settings();
    auto space = Space::create_unit(folder, spec);
    space.record_boot();
    space.prepare_through(m::SegmentNumber::at(4));
    const auto scans_to_open = [&](m::Access access) {
        const auto before = ObservedFolder::scans.load();
        auto opened = Space::open(folder, spec, access);
        const auto scans = ObservedFolder::scans.load() - before;
        for (std::uint16_t n = 1; n <= 4; ++n) {
            EXPECT_EQ(opened.state(m::SegmentNumber::at(n)), m::MappingState::mapped) << n;
        }
        return scans;
    };
    EXPECT_EQ(scans_to_open(m::Access::reader), 2U);
    EXPECT_EQ(scans_to_open(m::Access::writer), 2U);
    {
        g::HeapLock::Name name;
        g::Writer<Space> writer(space, name, spec.capacity);
        auto tx = writer.begin();
        tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
        tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
        tx.publish();
    }
    EXPECT_EQ(scans_to_open(m::Access::reader), 2U);
    // A writer first resolves the published boundary in its segment. That attachment keeps
    // its own refresh; the listed segments still share one scan.
    EXPECT_EQ(scans_to_open(m::Access::writer), 3U);
}

TEST_F(MappedFailures, OpenRefreshesOnceWhenAListedSegmentIsRenamedAfterItsScan) {
    const auto spec = settings();
    {
        auto space = Space::create_unit(folder, spec);
        space.record_boot();
        space.prepare_through(m::SegmentNumber::at(3));
    }
    const auto listed = segment_path(m::SegmentNumber::at(2));
    // A reader open scans once to bind its root, then once for its inventory.
    const auto inventory = ObservedFolder::scans.load() + 2;
    AfterScan renamed(inventory, [&] { std::filesystem::rename(listed, path / "renamed.bin"); });
    auto reader = Space::open(folder, spec);
    EXPECT_TRUE(renamed.ran());
    EXPECT_EQ(ObservedFolder::scans.load(), inventory + 1);
    for (std::uint16_t n = 1; n <= 3; ++n) {
        EXPECT_TRUE(reader.view(m::SegmentNumber::at(n)).is_known()) << n;
    }
}

TEST_F(MappedFailures, OpenRefreshesBeforeReadingAListedNameThatNowHoldsAnotherSegment) {
    const auto spec = settings();
    {
        auto space = Space::create_unit(folder, spec);
        space.record_boot();
        space.prepare_through(m::SegmentNumber::at(3));
    }
    const auto second = segment_path(m::SegmentNumber::at(2));
    const auto third = segment_path(m::SegmentNumber::at(3));
    const auto inventory = ObservedFolder::scans.load() + 2;
    // Each listed name is replaced by the other segment's file. Reading either header under
    // its listed number would refuse the open as the wrong number.
    AfterScan swapped(inventory, [&] {
        const auto held = path / "held.bin";
        std::filesystem::rename(second, held);
        std::filesystem::rename(third, second);
        std::filesystem::rename(held, third);
    });
    auto reader = Space::open(folder, spec);
    EXPECT_TRUE(swapped.ran());
    EXPECT_EQ(ObservedFolder::scans.load(), inventory + 1);
    for (std::uint16_t n = 1; n <= 3; ++n) {
        EXPECT_TRUE(reader.view(m::SegmentNumber::at(n)).is_known()) << n;
    }
}

TEST_F(MappedFailures, OpenRefusesASecondFileForASegmentThatAppearsBeforeItsInventory) {
    const auto spec = settings();
    {
        auto space = Space::create_unit(folder, spec);
        space.record_boot();
        space.prepare_through(m::SegmentNumber::at(3));
    }
    const auto listed = segment_path(m::SegmentNumber::at(2));
    // The copy appears after the root's scan, so only the inventory sees both files.
    AfterScan copied(ObservedFolder::scans.load() + 1,
                     [&] { std::filesystem::copy_file(listed, path / "copy.bin"); });
    try {
        auto reader = Space::open(folder, spec);
        FAIL() << "a second file for one segment number was accepted";
    } catch (const m::DatabaseRefused &error) {
        EXPECT_EQ(error.reason(), m::Refusal::wrong_number);
        EXPECT_FALSE(error.segment());
    }
    EXPECT_TRUE(copied.ran());
}
} // namespace
