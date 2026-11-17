#include <gtest/gtest.h>
#include <gyldan/mapped/mapped.h>
#include <filesystem>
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
    ObservedFile &operator=(ObservedFile &&) noexcept = default;

    ~ObservedFile() {
        ++destructions;
    }

    inline static unsigned destructions = 0;
    inline static bool fail_guard = false;
    inline static unsigned writes = 0;
    inline static bool fail_sync = false;
    inline static unsigned syncs = 0;

    auto sync() {
        ++syncs;
        if (std::exchange(fail_sync, false)) {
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
        if (std::exchange(fail_guard, false)) {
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
        mapping.make_read_only();
    }

    auto make_durable(b::ByteOffset at, b::ByteCount count) {
        return mapping.make_durable(at, count);
    }
};

struct ObservedFolder : f::DiskFolders::folder {
    using Base = f::DiskFolders::folder;
    using file = ObservedFile;

    explicit ObservedFolder(Base folder) : Base(std::move(folder)) {}

    inline static bool fail_after_prepare = false;
    inline static bool fail_remove = false;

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
        ObservedMapping::fail = false;
        ObservedFolder::fail_after_prepare = false;
        ObservedFolder::fail_remove = false;
        for (const auto &name : folder.entries()) {
            folder.remove(name);
        }
        std::filesystem::remove_all(path);
    }
};

TEST_F(MappedFailures, FinalCurrentReadinessRetainsItsLastBackingPinUntilTokenDestruction) {
    auto ready = [&] {
        auto space = Space::create_unit(folder, settings());
        space.record_boot();
        auto replay = space.begin_current_replay(space.snapshot());
        return space.prepare_current_ready(std::move(replay), space.snapshot().head());
    }();
    const auto before = ObservedFile::destructions;
    EXPECT_EQ(std::move(ready).publish(), Space::Activation::ready);
    EXPECT_EQ(ObservedFile::destructions, before);
    EXPECT_EQ(std::move(ready).publish(), Space::Activation::consumed);
    EXPECT_EQ(ObservedFile::destructions, before);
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
    const auto writes = ObservedFile::writes, syncs = ObservedFile::syncs;
    EXPECT_EQ(candidate.activate(std::move(token)), Space::Activation::ready);
    EXPECT_EQ(ObservedFile::writes, writes);
    EXPECT_EQ(ObservedFile::syncs, syncs);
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
    const auto writes = ObservedFile::writes;
    result = space.seal_next();
    EXPECT_EQ(result.progress, m::SealProgress::completed);
    EXPECT_TRUE(result.durable_seal);
    EXPECT_EQ(ObservedFile::writes, writes);
}
} // namespace
