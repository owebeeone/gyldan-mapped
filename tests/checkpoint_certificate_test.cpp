#include <gtest/gtest.h>
#include <gyldan/mapped/segment_certificate.h>
#include <gyldan/generations/generations.h>

namespace {
namespace b = gyldan::base;
namespace c = gyldan::catalog;
namespace f = gyldan::files;
namespace g = gyldan::generations;
namespace m = gyldan::mapped;
using Heap = g::GenerationStore<g::HeapSegments>;
using Word = b::Fixed<b::WireU64>;

b::Uuid certificate_uuid(std::uint64_t number) {
    b::Uuid::Bytes bytes{};
    for (std::size_t index = 0; index < 8; ++index) {
        bytes[15 - index] = static_cast<std::uint8_t>(number & 255);
        number >>= 8;
    }
    return b::Uuid::from_bytes(bytes);
}

void certificate_word(std::span<std::uint8_t> bytes, std::uint64_t value) {
    for (std::size_t index = bytes.size(); index != 0; --index) {
        bytes[index - 1] = static_cast<std::uint8_t>(value & 255);
        value >>= 8;
    }
}

template <class Bytes> void certificate_checksum(Bytes &bytes) {
    certificate_word(std::span(bytes).subspan(1160, 4),
                     b::NumberAccess::raw(b::Crc32c::of(b::ByteView(bytes).first(1160))));
}

template <class Bytes> void origin_checksum(Bytes &bytes) {
    certificate_word(std::span(bytes).subspan(504, 4),
                     b::NumberAccess::raw(b::Crc32c::of(b::ByteView(bytes).first(504))));
}

m::ReplayAnchor certificate_anchor(std::uint8_t position, std::uint64_t own,
                                   std::optional<std::uint64_t> previous = {}) {
    std::array<std::uint8_t, 64> opaque{};
    opaque.back() = position;
    return m::ReplayAnchor::from_bytes(opaque, certificate_uuid(own),
                                       previous ? std::optional(certificate_uuid(*previous))
                                                : std::nullopt);
}

struct CertificateFixture {
    Heap store{g::SegmentSize::smallest()};
    g::Checkpoint initial = store.latest().snapshot().checkpoint();
    g::Checkpoint before_sealing = [&] {
        auto transaction = store.begin();
        const auto made = Heap::fixed_ref<Word>::create(
            transaction, [](Word &value) { value = std::uint64_t{37}; });
        transaction.set_root(g::RootSlot::at(0), made.ref);
        return store.publish(std::move(transaction)).snapshot().checkpoint();
    }();
    m::RootIdentity root{
        c::DatabaseId::from_uuid(certificate_uuid(1)), c::UnitId::from_uuid(certificate_uuid(2)),
        c::WorkingSetId::from_uuid(certificate_uuid(3)), c::FileId::from_uuid(certificate_uuid(4))};
    c::CommonHeader common{c::FileKind::segment(),
                           {c::MajorVersion::of(2), c::MinorVersion::of(0)},
                           c::CommonVersion::current(),
                           root.database,
                           c::FileId::from_uuid(certificate_uuid(5)),
                           root.unit,
                           c::FileRole::unit_segment,
                           c::Coordinates::segment(root.set, c::SegmentNumber::of(1)),
                           {},
                           {}};
    m::CheckpointOrigin opened{
        root, m::Incarnation::first(),    initial.generation().next(), initial,
        {},   certificate_anchor(11, 101)};
    m::CheckpointOrigin sealing{
        root,           m::Incarnation::first(),     before_sealing.generation().next(),
        before_sealing, certificate_anchor(11, 101), certificate_anchor(22, 102, 101)};
    m::SegmentCertificate certificate{
        common,
        g::SegmentNumber::at(1),
        g::Tier::of(1),
        g::SegmentSize::smallest(),
        {b::ByteOffset::at(b::NumberAccess::raw(before_sealing.allocation_mark().next_free()) +
                           256),
         b::Crc32c::of(b::view_of("opaque sealed contents")), sealing.publication_generation},
        opened,
        sealing};
};

TEST(CheckpointCertificate, RealCheckpointOriginsRoundTripAndEveryCorruptedByteIsRefused) {
    CertificateFixture fixture;
    for (const auto *origin : {&fixture.opened, &fixture.sealing}) {
        const auto encoded = m::encode_origin(*origin);
        EXPECT_EQ(m::decode_origin(encoded), *origin);
        for (std::size_t index = 0; index < encoded.size(); ++index) {
            auto damaged = encoded;
            damaged[index] ^= 1;
            EXPECT_THROW(m::decode_origin(damaged), m::DatabaseRefused) << index;
        }
        EXPECT_THROW(m::decode_origin(b::ByteView(encoded).first(encoded.size() - 1)),
                     m::DatabaseRefused);
        b::Bytes extra(encoded.begin(), encoded.end());
        extra.push_back(0);
        EXPECT_THROW(m::decode_origin(extra), m::DatabaseRefused);
    }
    const auto encoded = m::encode_certificate(fixture.certificate);
    const auto decoded = m::decode_certificate(fixture.common, encoded);
    EXPECT_EQ(decoded.common, fixture.certificate.common);
    EXPECT_EQ(decoded.opened, fixture.opened);
    EXPECT_EQ(decoded.sealing, fixture.sealing);
    EXPECT_EQ(decoded.seal, fixture.certificate.seal);
    EXPECT_EQ(decoded.number, fixture.certificate.number);
    EXPECT_EQ(decoded.tier, fixture.certificate.tier);
    EXPECT_EQ(decoded.capacity, fixture.certificate.capacity);
    EXPECT_EQ(m::encode_certificate(decoded), encoded);
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        auto damaged = encoded;
        damaged[index] ^= 1;
        EXPECT_THROW(m::decode_certificate(fixture.common, damaged), m::DatabaseRefused) << index;
    }
    EXPECT_THROW(
        m::decode_certificate(fixture.common, b::ByteView(encoded).first(encoded.size() - 1)),
        m::DatabaseRefused);
    auto extra = encoded;
    extra.push_back(0);
    EXPECT_THROW(m::decode_certificate(fixture.common, extra), m::DatabaseRefused);
}

TEST(CheckpointCertificate,
     RecomputedOriginChecksumCannotAuthorizeImpossibleGenerationOrReservedData) {
    CertificateFixture fixture;
    const auto original = m::encode_origin(fixture.opened);
    auto future = original;
    certificate_word(std::span(future).subspan(80, 8),
                     b::NumberAccess::raw(fixture.opened.publication_generation) + 1);
    origin_checksum(future);
    EXPECT_THROW(m::decode_origin(future), m::DatabaseRefused);
    auto nil_owner = original;
    std::fill_n(nil_owner.begin() + 8, 16, std::uint8_t{0});
    origin_checksum(nil_owner);
    EXPECT_THROW(m::decode_origin(nil_owner), m::DatabaseRefused);
    auto invalid_incarnation = original;
    certificate_word(std::span(invalid_incarnation).subspan(72, 8), 0);
    origin_checksum(invalid_incarnation);
    EXPECT_THROW(m::decode_origin(invalid_incarnation), m::DatabaseRefused);
    auto flags = original;
    certificate_word(std::span(flags).subspan(280, 8), 4);
    origin_checksum(flags);
    EXPECT_THROW(m::decode_origin(flags), m::DatabaseRefused);
    auto unused_anchor = original;
    unused_anchor[288] = 1;
    origin_checksum(unused_anchor);
    EXPECT_THROW(m::decode_origin(unused_anchor), m::DatabaseRefused);
    auto reserved = original;
    reserved[480] = 1;
    origin_checksum(reserved);
    EXPECT_THROW(m::decode_origin(reserved), m::DatabaseRefused);
    auto no_journal = fixture.opened;
    no_journal.represented.reset();
    no_journal.replay.reset();
    EXPECT_EQ(m::decode_origin(m::encode_origin(no_journal)), no_journal);
}

TEST(CheckpointCertificate, RecomputedCertificateChecksumCannotChangeOwnershipOrExtentSemantics) {
    CertificateFixture fixture;
    const auto original = m::encode_certificate(fixture.certificate);
    auto wrong_file = original;
    const auto other = certificate_uuid(99);
    std::copy(other.bytes().begin(), other.bytes().end(), wrong_file.begin() + 8);
    certificate_checksum(wrong_file);
    EXPECT_THROW(m::decode_certificate(fixture.common, wrong_file), m::DatabaseRefused);
    auto wrong_number = original;
    certificate_word(std::span(wrong_number).subspan(72, 2), 2);
    certificate_checksum(wrong_number);
    EXPECT_THROW(m::decode_certificate(fixture.common, wrong_number), m::DatabaseRefused);
    auto reserved = original;
    reserved[76] = 1;
    certificate_checksum(reserved);
    EXPECT_THROW(m::decode_certificate(fixture.common, reserved), m::DatabaseRefused);
    auto different_generation = fixture.certificate;
    different_generation.seal.generation = different_generation.seal.generation.next();
    EXPECT_THROW(m::encode_certificate(different_generation), m::DatabaseRefused);
    auto different_origin = fixture.certificate;
    different_origin.sealing.root.file = c::FileId::from_uuid(other);
    EXPECT_THROW(m::encode_certificate(different_origin), m::DatabaseRefused);
    auto later_incarnation = fixture.certificate;
    later_incarnation.sealing.incarnation = later_incarnation.sealing.incarnation.next();
    EXPECT_THROW(m::encode_certificate(later_incarnation), m::DatabaseRefused);
    auto already_used = fixture.certificate;
    already_used.opened = fixture.sealing;
    EXPECT_THROW(m::encode_certificate(already_used), m::DatabaseRefused);
    auto cut_published_body = fixture.certificate;
    cut_published_body.seal.used_end = b::ByteOffset::at(
        b::NumberAccess::raw(fixture.before_sealing.allocation_mark().next_free()) - 1);
    EXPECT_THROW(m::encode_certificate(cut_published_body), m::DatabaseRefused);
    auto cut_with_valid_checksums = original;
    const auto shortened_seal = m::encode_seal(cut_published_body.seal);
    std::copy(shortened_seal.begin(), shortened_seal.end(), cut_with_valid_checksums.begin() + 88);
    certificate_checksum(cut_with_valid_checksums);
    EXPECT_THROW(m::decode_certificate(fixture.common, cut_with_valid_checksums),
                 m::DatabaseRefused);
    auto legacy_owner = fixture.certificate;
    legacy_owner.common.version.major = c::MajorVersion::of(1);
    EXPECT_THROW(m::encode_certificate(legacy_owner), m::DatabaseRefused);
    EXPECT_THROW(m::decode_certificate(legacy_owner.common, original), m::DatabaseRefused);
}

TEST(CheckpointCertificate, ActualLargerSpaceCheckpointCannotEscapeCertificateCapacity) {
    CertificateFixture fixture;
    const auto configured = g::SegmentSize::smallest();
    Heap larger(
        g::SegmentSize::of(b::ByteCount::bytes(b::NumberAccess::raw(configured.bytes()) * 2)));
    auto transaction = larger.begin();
    static_cast<void>(Heap::fixed_ref<std::byte>::allocate(transaction, configured.bytes(),
                                                           b::Alignment::bytes(8)));
    const auto checkpoint = larger.publish(std::move(transaction)).snapshot().checkpoint();
    ASSERT_GT(checkpoint.allocation_mark().next_free(),
              b::ByteOffset::at(b::NumberAccess::raw(configured.bytes())));
    auto certificate = fixture.certificate;
    certificate.sealing.before = checkpoint;
    certificate.sealing.publication_generation = checkpoint.generation().next();
    certificate.seal.generation = certificate.sealing.publication_generation;
    EXPECT_THROW(m::encode_certificate(certificate), m::DatabaseRefused);
    // Make a structurally well-framed outer certificate containing the valid
    // Generations checkpoint, bypassing only the owner encoder's validation.
    auto encoded = m::encode_certificate(fixture.certificate);
    const auto origin = m::encode_origin(certificate.sealing);
    std::copy(origin.begin(), origin.end(), encoded.begin() + 648);
    certificate_checksum(encoded);
    EXPECT_THROW(m::decode_certificate(fixture.common, encoded), m::DatabaseRefused);
}

TEST(CheckpointCertificate, CatalogAdmitsBothSegmentMajorsWithAbsoluteBodyAndFullPhysicalCapacity) {
    CertificateFixture fixture;
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("certificate-segment-majors"));
    c::Catalog<c::CatalogTraits<f::MemoryFolder>> catalog(folder, m::kind_readers());
    const auto capacity = fixture.certificate.capacity;
    const auto expected_body = b::view_of("body at four KiB");
    for (const auto major : {1U, 2U}) {
        auto common = fixture.common;
        common.version.major = c::MajorVersion::of(static_cast<std::uint16_t>(major));
        common.file = c::FileId::from_uuid(certificate_uuid(50 + major));
        common.coordinates = c::Coordinates::segment(fixture.root.set, c::SegmentNumber::of(major));
        auto kind =
            major == 1
                ? m::encode_segment_header(g::SegmentNumber::at(1), g::Tier::of(1), capacity)
                : m::encode_segment_header_v2(g::SegmentNumber::at(2), g::Tier::of(1), capacity);
        auto certificate = fixture.certificate;
        certificate.common = common;
        certificate.number = g::SegmentNumber::at(static_cast<std::uint16_t>(major));
        const auto seal = m::encode_seal(certificate.seal);
        std::copy(seal.begin(), seal.end(), kind.begin() + 32);
        if (major == 2) {
            const auto encoded = m::encode_certificate(certificate);
            std::copy(encoded.begin(), encoded.end(),
                      kind.begin() + static_cast<std::ptrdiff_t>(m::segment_certificate_offset));
        }
        const auto made = catalog.create_file(
            {c::DatabaseStem::from_text("versions"), {common.database, common.unit, {}}}, common,
            kind, [&](auto &file, const auto &layout) {
                EXPECT_LE(b::NumberAccess::raw(layout.body), 4096U);
                file.allocate(capacity.bytes());
                file.write_at(b::ByteOffset::at(4096), expected_body);
            });
        ASSERT_EQ(made.outcome, f::Creation::created);
        auto file = folder.open(made.name);
        EXPECT_EQ(file.length(), capacity.bytes());
        EXPECT_EQ(file.read(b::ByteOffset::at(4096), b::ByteCount::bytes(expected_body.size())),
                  b::Bytes(expected_body.begin(), expected_body.end()));
        const auto header = m::read_segment_header(kind);
        EXPECT_EQ(header.number, certificate.number);
        EXPECT_EQ(header.seal, certificate.seal);
        EXPECT_EQ(header.restart_capable, major == 2);
    }
    const auto inventory = catalog.scan();
    ASSERT_EQ(inventory.databases().size(), 1U);
    // This format fixture contains segment images only, so it is deliberately
    // not an openable database. Catalog must retain precisely that diagnosis,
    // and report neither major as unsupported or damaged.
    const auto problems = inventory.databases().front().problems();
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_EQ(problems.front().kind, c::ProblemKind::missing_root_journal);
    const auto files = inventory.databases().front().files();
    ASSERT_EQ(files.size(), 2U);
    for (const auto &file : files) {
        EXPECT_EQ(file.metadata.check, c::KindCheck::good);
    }
}
} // namespace
