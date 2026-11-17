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
};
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
