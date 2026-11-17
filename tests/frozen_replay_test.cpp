#include <gtest/gtest.h>
#include <filesystem>
#include <gyldan/mapped/frozen_replay.h>

namespace {
namespace m = gyldan::mapped;
namespace g = gyldan::generations;
namespace b = gyldan::base;
namespace c = gyldan::catalog;
namespace f = gyldan::files;
using Space = m::SegmentFiles<>;
using Replay = m::FrozenReplay<>;
using Writer = g::Writer<Space, g::HeapLock>;
using Count = b::ByteCount;
using Offset = b::ByteOffset;

b::Uuid identity(std::uint64_t number) {
    b::Uuid::Bytes bytes{};
    for (std::size_t index = 0; index != 8; ++index) {
        bytes[15 - index] = static_cast<std::uint8_t>(number & 255);
        number >>= 8;
    }
    return b::Uuid::from_bytes(bytes);
}

m::UnitSpec settings() {
    return {{c::DatabaseStem::from_text("frozen"),
             {c::DatabaseId::from_uuid(identity(5501)), c::UnitId::from_uuid(identity(5502)), {}}},
            c::WorkingSetId::from_uuid(identity(5503)),
            m::Tier::of(1),
            m::SegmentSize::smallest()};
}

m::ReplayAnchor anchor(std::uint64_t number) {
    std::array<std::uint8_t, 64> position{};
    return m::ReplayAnchor::from_bytes(position, identity(number), {});
}

class FrozenDisk : public ::testing::Test {
  protected:
    std::filesystem::path path = std::filesystem::temp_directory_path() /
                                 ("frozen-replay-" + f::SystemUuidSource{}.next().text());
    f::DiskFolders folders;
    f::DiskFolders::folder folder = [&] {
        std::filesystem::create_directories(path);
        return folders.open(f::FolderPath::from_native(path));
    }();
    std::optional<Space> source;
    std::optional<g::Checkpoint> first;
    std::optional<g::Checkpoint> second;
    std::optional<g::Checkpoint> final;
    std::vector<m::SegmentCertificate> certificates;

    void TearDown() override {
        source.reset();
        const auto resolved = std::filesystem::weakly_canonical(path);
        const auto temporary =
            std::filesystem::weakly_canonical(std::filesystem::temp_directory_path());
        if (resolved.parent_path() != temporary ||
            !resolved.filename().string().starts_with("frozen-replay-")) {
            throw std::logic_error("refusing cleanup outside the frozen replay fixture");
        }
        for (const auto &name : folder.entries()) {
            folder.remove(name);
        }
        std::filesystem::remove_all(resolved);
    }

    auto information(g::SegmentNumber number) {
        c::Catalog<c::CatalogTraits<f::DiskFolders::folder>> catalog(folder, m::kind_readers());
        const auto inventory = catalog.scan();
        const auto *database = inventory.database(settings().naming.handle.database);
        if (!database) {
            throw std::logic_error("missing fixture database");
        }
        for (const auto &item : database->files()) {
            if (item.header.coordinates.segment_number() ==
                c::SegmentNumber::of(b::NumberAccess::raw(number))) {
                return item;
            }
        }
        throw std::logic_error("missing fixture member");
    }

    static void allocate(Writer::Commit &transaction, std::uint8_t value) {
        auto block = transaction.allocate(Count::bytes(40000), b::Alignment::word());
        std::memset(block.address, value, 40000);
        transaction.set_root(g::RootSlot::at(0), block.pointer);
    }

    void seed() {
        source.emplace(Space::create_unit(folder, settings()));
        source->record_boot();
        source->prepare_through(g::SegmentNumber::at(3));
        g::HeapLock::Name lock_name;
        g::HeapLock lock(lock_name);
        Writer writer(*source, lock, settings().capacity);
        first = writer.latest().checkpoint();
        {
            auto transaction = writer.begin();
            allocate(transaction, 17);
            source->stage_replay_anchor(anchor(5601));
            transaction.publish();
        }
        second = writer.latest().checkpoint();
        {
            auto transaction = writer.begin();
            allocate(transaction, 31);
            allocate(transaction, 47);
            source->stage_replay_anchor(anchor(5602));
            transaction.publish();
        }
        final = writer.latest().checkpoint();
        for (;;) {
            const auto sealed = source->seal_next();
            if (sealed.progress == m::SealProgress::idle) {
                break;
            }
            if (!sealed.segment || !sealed.durable_seal) {
                throw std::logic_error("fixture seal failed");
            }
            const auto info = information(*sealed.segment);
            const auto opened = *sealed.segment == g::SegmentNumber::first()
                                    ? m::CheckpointOrigin{source->root_identity(),
                                                          settings().incarnation,
                                                          second->generation(),
                                                          *first,
                                                          {},
                                                          anchor(5601)}
                                    : m::CheckpointOrigin{source->root_identity(),
                                                          settings().incarnation,
                                                          final->generation(),
                                                          *second,
                                                          anchor(5601),
                                                          anchor(5602)};
            const m::CheckpointOrigin sealing{source->root_identity(),
                                              settings().incarnation,
                                              final->generation(),
                                              *second,
                                              anchor(5601),
                                              anchor(5602)};
            certificates.push_back({info.header, *sealed.segment, settings().tier,
                                    settings().capacity, *sealed.durable_seal, opened, sealing});
        }
        ASSERT_EQ(certificates.size(), 2U);
    }

    auto replay_boundary(Replay &replay, bool mismatch = false) {
        auto space = replay.writer_space();
        g::HeapLock::Name lock_name;
        g::HeapLock lock(lock_name);
        Writer writer(space, lock, settings().capacity);
        auto transaction = writer.begin_from(*replay.checkpoint(space));
        allocate(transaction, mismatch ? 99 : 31);
        allocate(transaction, 47);
        space.stage_replay_anchor(anchor(5602));
        transaction.publish();
        return writer.latest().checkpoint();
    }
};

TEST_F(FrozenDisk, BoundaryReplayWritesOnlyPrivateImagesAndRebindsVerifiedSealedBytes) {
    seed();
    const auto names = folder.entries();
    std::vector<std::pair<f::PhysicalFile, b::Bytes>> original;
    for (const auto &certificate : certificates) {
        auto file = folder.open(information(certificate.number).name, {f::FileAccess::read_only});
        original.emplace_back(file.physical(), file.read(Offset::zero(), file.length()));
    }
    auto replay = Replay::restart(*source, certificates.back(), certificates);
    EXPECT_EQ(replay_boundary(replay), *final);
    EXPECT_NO_THROW(replay.verify_and_rebind());
    EXPECT_EQ(folder.entries(), names);
    for (std::size_t index = 0; index < certificates.size(); ++index) {
        auto file =
            folder.open(information(certificates[index].number).name, {f::FileAccess::read_only});
        EXPECT_EQ(file.physical(), original[index].first);
        EXPECT_EQ(file.read(Offset::zero(), file.length()), original[index].second);
        EXPECT_EQ(replay.space().check_seal(certificates[index].number), m::SealCheck::matches);
        EXPECT_TRUE(replay.space().view(certificates[index].number).is_known());
    }
    EXPECT_EQ(g::Snapshot<Space>::latest(*source).checkpoint(), *final);
}

TEST_F(FrozenDisk, DifferingBoundaryBytesRefuseBeforeAnyOriginalMutation) {
    seed();
    const auto names = folder.entries();
    auto file =
        folder.open(information(certificates.front().number).name, {f::FileAccess::read_only});
    const auto original = file.read(Offset::zero(), file.length());
    auto replay = Replay::restart(*source, certificates.back(), certificates);
    EXPECT_THROW(replay_boundary(replay, true), m::DatabaseRefused);
    EXPECT_THROW(replay.verify_and_rebind(), m::DatabaseRefused);
    EXPECT_EQ(file.read(Offset::zero(), file.length()), original);
    EXPECT_EQ(folder.entries(), names);
    EXPECT_EQ(source->availability(), m::Availability::ready);
}

TEST_F(FrozenDisk, FailureAfterBoundaryVerificationCanReconstructAndRetryPrivately) {
    seed();
    const auto names = folder.entries();
    auto replay = Replay::restart(*source, certificates.back(), certificates);
    {
        auto space = replay.writer_space();
        g::HeapLock::Name lock_name;
        g::HeapLock lock(lock_name);
        Writer writer(space, lock, settings().capacity);
        auto transaction = writer.begin_from(*replay.checkpoint(space));
        allocate(transaction, 31);
        allocate(transaction, 47);
        space.stage_replay_anchor(anchor(5602));

        struct Interrupted {};

        EXPECT_THROW(transaction.publish([] { throw Interrupted{}; }), Interrupted);
        EXPECT_THROW(replay.verify_and_rebind(), m::DatabaseRefused);
    }
    EXPECT_EQ(replay_boundary(replay), *final);
    EXPECT_NO_THROW(replay.verify_and_rebind());
    EXPECT_EQ(folder.entries(), names);
    EXPECT_EQ(source->availability(), m::Availability::ready);
}

TEST_F(FrozenDisk, SuffixSealJobsSurviveCloningAndInstallWithoutRewritingFrozenMembers) {
    seed();
    const auto first_info = information(certificates.front().number);
    auto frozen = folder.open(first_info.name, {f::FileAccess::read_only});
    const auto original = frozen.read(Offset::zero(), frozen.length());
    const auto physical = frozen.physical();
    auto replay = Replay::restart(*source, certificates.back(), certificates);
    ASSERT_EQ(replay_boundary(replay), *final);
    {
        auto space = replay.writer_space();
        space.prepare_segment(g::SegmentNumber::at(4));
        g::HeapLock::Name lock_name;
        g::HeapLock lock(lock_name);
        Writer writer(space, lock, settings().capacity);
        auto transaction = writer.begin_from(*replay.checkpoint(space));
        allocate(transaction, 63);
        space.stage_replay_anchor(anchor(5603));
        transaction.publish();
    }
    // The queued job is retained by the fresh private writer context even
    // when no later transaction happens to commit in that context.
    auto current = replay.writer_space();
    bool sealed = false;
    for (;;) {
        const auto job = current.seal_next();
        if (job.progress == m::SealProgress::idle) {
            break;
        }
        ASSERT_TRUE(job.segment);
        ASSERT_TRUE(job.durable_seal);
        EXPECT_EQ(job.segment, g::SegmentNumber::at(3));
        sealed = true;
    }
    ASSERT_TRUE(sealed);
    source->mark_rebuilding();
    EXPECT_NO_THROW(replay.install_suffix());
    EXPECT_EQ(source->availability(), m::Availability::rebuilding);
    EXPECT_EQ(frozen.physical(), physical);
    EXPECT_EQ(frozen.read(Offset::zero(), frozen.length()), original);
    const auto new_info = information(g::SegmentNumber::at(4));
    EXPECT_EQ(new_info.header.coordinates.working_set(), settings().set);
    const auto replaced = information(g::SegmentNumber::at(3));
    auto replacement = folder.open(replaced.name, {f::FileAccess::read_only});
    EXPECT_TRUE(m::inspect_certificate(replacement, replaced).has_value());
}

TEST_F(FrozenDisk, RepairReplacesOnlyDamagedMemberAtItsOriginalCoordinatesAndCapacity) {
    seed();
    const auto target = certificates.front();
    const auto target_info = information(target.number);
    const auto healthy_info = information(certificates.back().number);
    auto healthy = folder.open(healthy_info.name, {f::FileAccess::read_only});
    const auto healthy_before = healthy.read(Offset::zero(), healthy.length());
    const auto healthy_identity = healthy.physical();
    auto target_file = folder.open(target_info.name, {f::FileAccess::read_only});
    const auto expected = target_file.read(Offset::zero(), target_file.length());
    std::filesystem::permissions(path / target_info.name.native(),
                                 std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add);
    auto damaged = folder.open(target_info.name);
    damaged.write_at(Offset::at(8192), b::view_of("damaged stored data"));
    damaged.sync();
    damaged.make_read_only();
    EXPECT_EQ(Replay::damaged_members(*source, certificates),
              std::vector<g::SegmentNumber>{target.number});
    auto replay = Replay::repair(*source, target, certificates);
    {
        auto space = replay.writer_space();
        g::HeapLock::Name lock_name;
        g::HeapLock lock(lock_name);
        Writer writer(space, lock, settings().capacity);
        auto transaction = writer.begin_from(*replay.checkpoint(space));
        allocate(transaction, 17);
        space.stage_replay_anchor(anchor(5601));
        transaction.publish();
    }
    EXPECT_EQ(replay_boundary(replay), *final);
    const auto repaired = replay.repair_target();
    EXPECT_EQ(repaired.outcome, f::Replacement::replaced);
    auto restored = folder.open(target_info.name, {f::FileAccess::read_only});
    EXPECT_NE(restored.physical(), target_info.physical);
    EXPECT_EQ(restored.length(), target.capacity.bytes());
    EXPECT_EQ(restored.read(Offset::zero(), restored.length()), expected);
    EXPECT_EQ(healthy.physical(), healthy_identity);
    EXPECT_EQ(healthy.read(Offset::zero(), healthy.length()), healthy_before);
}

TEST_F(FrozenDisk, IntactCertificateCanRepairTruncatedBodyToFullOriginalCapacity) {
    seed();
    const auto target = certificates.front();
    const auto target_info = information(target.number);
    const auto healthy_info = information(certificates.back().number);
    auto healthy = folder.open(healthy_info.name, {f::FileAccess::read_only});
    const auto healthy_before = healthy.read(Offset::zero(), healthy.length());
    const auto healthy_identity = healthy.physical();
    auto target_file = folder.open(target_info.name, {f::FileAccess::read_only});
    const auto expected = target_file.read(Offset::zero(), target_file.length());
    std::filesystem::permissions(path / target_info.name.native(),
                                 std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add);
    source->unmap(target.number);
    auto damaged = folder.open(target_info.name);
    damaged.truncate(Count::bytes(b::NumberAccess::raw(target_info.layout.body) + 8));
    damaged.sync();
    damaged.make_read_only();
    EXPECT_EQ(Replay::damaged_members(*source, certificates),
              std::vector<g::SegmentNumber>{target.number});
    auto replay = Replay::repair(*source, target, certificates);
    {
        auto space = replay.writer_space();
        g::HeapLock::Name lock_name;
        g::HeapLock lock(lock_name);
        Writer writer(space, lock, settings().capacity);
        auto transaction = writer.begin_from(*replay.checkpoint(space));
        allocate(transaction, 17);
        space.stage_replay_anchor(anchor(5601));
        transaction.publish();
    }
    EXPECT_EQ(replay_boundary(replay), *final);
    const auto repaired = replay.repair_target();
    EXPECT_EQ(repaired.outcome, f::Replacement::replaced);
    auto restored = folder.open(target_info.name, {f::FileAccess::read_only});
    EXPECT_NE(restored.physical(), target_info.physical);
    EXPECT_EQ(restored.length(), target.capacity.bytes());
    EXPECT_EQ(restored.read(Offset::zero(), restored.length()), expected);
    EXPECT_EQ(healthy.physical(), healthy_identity);
    EXPECT_EQ(healthy.read(Offset::zero(), healthy.length()), healthy_before);
}
} // namespace
