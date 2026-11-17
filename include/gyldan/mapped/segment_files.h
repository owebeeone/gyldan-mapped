#pragma once
#include <gyldan/generations/bootstrap.h>
#include <gyldan/generations/allocation_index.h>
#include <gyldan/mapped/address_table.h>
#include <gyldan/mapped/segment_protocol.h>

namespace gyldan::mapped {
template <class Folder = files::DiskFolders::folder, class Mapping = files::Mapping,
          class Reservation = files::Reservation, class Boot = files::SystemBoot,
          class Uuids = files::SystemUuidSource>
struct MappedTraits {
    using folder = Folder;
    using mapping = Mapping;
    using reservation = Reservation;
    using boot = Boot;
    using uuids = Uuids;
};

template <class Traits = MappedTraits<>> class SegmentFiles {
    using Folder = typename Traits::folder;
    using File = typename Folder::file;
    using Mapping = typename Traits::mapping;
    using Registry = detail::AddressTable<typename Traits::reservation>;
    using Catalog = catalog::Catalog<catalog::CatalogTraits<Folder>>;
    inline static const std::byte binding_tag_{};

  public:
    struct context;
    struct Located {
        context *space;
        SegmentNumber segment;
        base::ByteOffset offset;
    };

  private:
    enum class JobPhase { none, prepared, queued, working, durable, protection_failed };
    struct Segment {
        File file;
        std::optional<Mapping> mapping;
        catalog::CommonHeader common;
        catalog::HeaderLayout layout;
        files::FileName name;
        files::PhysicalFile physical;
        detail::AddressRegistration registration;
        std::atomic<bool> admitted{false};
        std::atomic<bool> physically_mapped{true};
        std::atomic<bool> immutable{false};
        std::atomic<bool> logically_sealed{false};
        std::atomic<std::uint64_t> sealed_generation{0};
        std::atomic<JobPhase> job{JobPhase::none};
        std::optional<SealRecord> seal;
        std::optional<SealRecord> pending;
        std::mutex job_mutex;
        generations::AllocationIndex allocations;
        Segment(context *state, File opened, Mapping mapped, catalog::CommonHeader header,
                catalog::HeaderLayout positions, files::FileName path, SegmentNumber number,
                std::uint64_t capacity, std::optional<SealRecord> closed)
            : file(std::move(opened)), mapping(std::move(mapped)), common(std::move(header)),
              layout(positions), name(std::move(path)), physical(file.physical()),
              registration{state,    &binding_tag_,
                           number,   mapping->base(),
                           capacity, closed ? detail::raw(closed->used_end) : capacity},
              seal(closed), allocations(base::ByteCount::bytes(capacity)) {
            immutable.store(closed.has_value(), std::memory_order_relaxed);
            logically_sealed.store(closed.has_value(), std::memory_order_relaxed);
            if (closed) {
                sealed_generation.store(detail::raw(closed->generation), std::memory_order_relaxed);
            }
        }
        ~Segment() {
            if (admitted.load(std::memory_order_relaxed)) {
                Registry::remove(registration);
            }
        }
    };

  public:
    struct context {
        generations::SpaceIdentity identity = generations::SpaceIdentity::fresh();
        Folder folder;
        UnitSpec spec;
        Access access;
        typename Traits::boot boot;
        typename Traits::uuids uuids;
        std::array<std::atomic<Segment *>, 65536> slots{};
        std::array<std::atomic<std::byte *>, 65536> bases{};
        std::vector<std::unique_ptr<Segment>> owned;
        std::mutex cold;
        std::optional<catalog::CommonHeader> root_common;
        std::optional<catalog::HeaderLayout> root_layout;
        std::optional<File> root_file;
        std::optional<Mapping> root_mapping;
        std::unique_ptr<detail::AddressRegistration> root_registration;
        std::vector<Segment *> prepared;
        std::optional<AllocationMark> prepared_frontier;
        bool preparing = false;
        std::atomic<bool> quarantined{false};
        std::atomic<std::uint16_t> frontier{0};
        context(Folder source, UnitSpec settings, Access mode, typename Traits::boot boots,
                typename Traits::uuids ids)
            : folder(std::move(source)), spec(std::move(settings)), access(mode),
              boot(std::move(boots)), uuids(std::move(ids)) {}
        ~context() {
            if (root_registration) {
                Registry::remove(*root_registration);
            }
        }
    };

  private:
    std::shared_ptr<context> state_;
    explicit SegmentFiles(std::shared_ptr<context> state) : state_(std::move(state)) {}
    static catalog::CommonHeader header(context *s, bool root, SegmentNumber number) {
        const auto &handle = s->spec.naming.handle;
        return {root ? catalog::FileKind::root() : catalog::FileKind::segment(),
                {catalog::MajorVersion::of(1), catalog::MinorVersion::of(0)},
                catalog::CommonVersion::current(),
                handle.database,
                catalog::FileId::from_uuid(s->uuids.next()),
                handle.unit,
                root ? catalog::FileRole::unit_root : catalog::FileRole::unit_segment,
                root ? catalog::Coordinates::root(s->spec.set)
                     : catalog::Coordinates::segment(
                           s->spec.set, catalog::SegmentNumber::of(detail::raw(number))),
                handle.parents,
                {}};
    }
    static files::FileName name_for(context *s, bool root, SegmentNumber number) {
        // File UUID does not participate in canonical role/coordinate names.
        const auto &h = s->spec.naming.handle;
        catalog::CommonHeader common{
            root ? catalog::FileKind::root() : catalog::FileKind::segment(),
            {catalog::MajorVersion::of(1), catalog::MinorVersion::of(0)},
            catalog::CommonVersion::current(),
            h.database,
            catalog::FileId::from_uuid(h.unit.uuid()),
            h.unit,
            root ? catalog::FileRole::unit_root : catalog::FileRole::unit_segment,
            root ? catalog::Coordinates::root(s->spec.set)
                 : catalog::Coordinates::segment(s->spec.set,
                                                 catalog::SegmentNumber::of(detail::raw(number))),
            h.parents,
            {}};
        return files::FileName::from_native(
            std::string(catalog::name_of(s->spec.naming.stem, common).text()));
    }
    struct HeaderRead {
        catalog::CommonHeader common;
        catalog::HeaderLayout layout;
        base::Bytes kind;
    };
    static HeaderRead read_header(context *s, File &file, bool root, SegmentNumber number) {
        auto bytes = file.read(base::ByteOffset::zero(), catalog::fixed_prefix_size());
        auto readers = kind_readers();
        auto prefix = catalog::probe_header(bytes, readers.registry());
        if (prefix.result.check != catalog::HeaderCheck::good) {
            if (prefix.result.check == catalog::HeaderCheck::not_ours) {
                throw DatabaseRefused(Refusal::not_segment, number);
            }
            if (prefix.result.check == catalog::HeaderCheck::unknown_kind) {
                throw DatabaseRefused(Refusal::other_kind, number);
            }
            if (prefix.result.check == catalog::HeaderCheck::unknown_major) {
                throw DatabaseRefused(Refusal::unsupported_format, number);
            }
            throw DatabaseRefused(Refusal::damaged, number);
        }
        bytes = file.read(base::ByteOffset::zero(), *prefix.required);
        auto decoded = catalog::read_header(bytes, readers.registry());
        if (decoded.check != catalog::HeaderCheck::good) {
            throw DatabaseRefused(Refusal::damaged, number);
        }
        auto common = *decoded.header;
        const auto &handle = s->spec.naming.handle;
        if (common.database != handle.database) {
            throw DatabaseRefused(Refusal::other_database, number);
        }
        if (common.unit != handle.unit || common.parents != handle.parents ||
            common.coordinates.working_set() != s->spec.set) {
            throw DatabaseRefused(Refusal::wrong_working_set, number);
        }
        if (common.kind != (root ? catalog::FileKind::root() : catalog::FileKind::segment()) ||
            common.role !=
                (root ? catalog::FileRole::unit_root : catalog::FileRole::unit_segment)) {
            throw DatabaseRefused(Refusal::other_kind, number);
        }
        if (!root && common.coordinates.segment_number() !=
                         catalog::SegmentNumber::of(detail::raw(number))) {
            throw DatabaseRefused(Refusal::wrong_number, number);
        }
        const auto layout = *decoded.layout;
        if (detail::raw(layout.body) > detail::first_object) {
            throw DatabaseRefused(Refusal::damaged, number);
        }
        return {
            std::move(common), layout,
            base::Bytes(bytes.begin() + static_cast<std::ptrdiff_t>(detail::raw(layout.kind.from)),
                        bytes.end())};
    }
    static auto word(context *s, std::size_t offset) noexcept {
        auto *bytes = s->root_mapping->base() + detail::raw(s->root_layout->kind.from) + offset;
        return std::atomic_ref<std::uint64_t>(*reinterpret_cast<std::uint64_t *>(bytes));
    }
    static void writable(context *s) {
        if (s->access == Access::reader) {
            throw DatabaseRefused(Refusal::read_only);
        }
        if (s->quarantined.load(std::memory_order_acquire)) {
            throw DatabaseRefused(Refusal::publication_quarantined);
        }
    }
    static void attach_root(context *s) {
        auto file = s->folder.open(name_for(s, true, SegmentNumber::control()),
                                   {s->access == Access::reader ? files::FileAccess::read_only
                                                                : files::FileAccess::read_write});
        auto read = read_header(s, file, true, SegmentNumber::control());
        validate_root_header(read.kind, s->spec.tier, s->spec.capacity);
        if (file.length() != Mapping::unit()) {
            throw DatabaseRefused(Refusal::wrong_length);
        }
        auto mapping = Mapping::map(
            file, base::Alignment::bytes(detail::slice_bytes),
            s->access == Access::reader ? files::MappingAccess::read_only
                                        : files::MappingAccess::read_write,
            files::AddressLimit::below(reinterpret_cast<const void *>(detail::address_end)));
        s->root_common = std::move(read.common);
        s->root_layout = read.layout;
        s->root_file.emplace(std::move(file));
        s->root_mapping.emplace(std::move(mapping));
        if (word(s, detail::replaced_offset).load(std::memory_order_acquire) != 0) {
            throw DatabaseRefused(Refusal::replaced);
        }
        if (detail::get(read.kind, detail::ready_offset) > 1) {
            throw DatabaseRefused(Refusal::damaged);
        }
        s->root_registration = std::make_unique<detail::AddressRegistration>();
        s->root_registration->context = s;
        s->root_registration->binding = &binding_tag_;
        s->root_registration->number = SegmentNumber::control();
        s->root_registration->base = s->root_mapping->base();
        s->root_registration->capacity = detail::raw(Mapping::unit());
        s->root_registration->end.store(detail::raw(Mapping::unit()), std::memory_order_relaxed);
        Registry::install(*s->root_registration);
        s->bases[0].store(s->root_mapping->base(), std::memory_order_release);
    }
    static Segment &attach_locked(context *s, SegmentNumber number) {
        auto *existing = s->slots[detail::raw(number)].load(std::memory_order_acquire);
        if (existing && existing->mapping) {
            return *existing;
        }
        auto name = name_for(s, false, number);
        auto inspected = s->folder.open(name, {files::FileAccess::read_only});
        auto read = read_header(s, inspected, false, number);
        auto kind = read_segment_header(read.kind);
        if (kind.number != number) {
            throw DatabaseRefused(Refusal::wrong_number, number);
        }
        if (kind.tier != s->spec.tier || kind.capacity != s->spec.capacity) {
            throw DatabaseRefused(Refusal::damaged, number);
        }
        if (inspected.length() != kind.capacity.bytes()) {
            throw DatabaseRefused(Refusal::wrong_length, number);
        }
        const bool immutable = kind.seal.has_value() ||
                               detail::raw(number) < s->frontier.load(std::memory_order_acquire);
        const bool can_write = s->access != Access::reader && !immutable;
        const auto physical = inspected.physical();
        if (existing &&
            (existing->physical != physical || existing->common.file != read.common.file)) {
            throw DatabaseRefused(Refusal::wrong_number, number);
        }
        auto file = can_write ? s->folder.open(name, {files::FileAccess::read_write})
                              : std::move(inspected);
        if (file.physical() != physical) {
            throw DatabaseRefused(Refusal::damaged, number);
        }
        auto mapping = Mapping::map(
            file, base::Alignment::bytes(detail::slice_bytes),
            can_write ? files::MappingAccess::read_write : files::MappingAccess::read_only,
            files::AddressLimit::below(reinterpret_cast<const void *>(detail::address_end)));
        if (existing) {
            existing->file = std::move(file);
            existing->mapping.emplace(std::move(mapping));
            existing->physically_mapped.store(true, std::memory_order_release);
            existing->registration.base = existing->mapping->base();
            existing->seal = kind.seal;
            if (kind.seal) {
                existing->sealed_generation.store(detail::raw(kind.seal->generation),
                                                  std::memory_order_release);
            }
            existing->registration.end.store(kind.seal ? detail::raw(kind.seal->used_end)
                                                       : detail::raw(kind.capacity),
                                             std::memory_order_release);
            return *existing;
        }
        auto segment = std::make_unique<Segment>(
            s, std::move(file), std::move(mapping), std::move(read.common), read.layout,
            std::move(name), number, detail::raw(kind.capacity), kind.seal);
        segment->immutable.store(immutable, std::memory_order_relaxed);
        segment->logically_sealed.store(immutable, std::memory_order_relaxed);
        auto *result = segment.get();
        s->owned.push_back(std::move(segment));
        s->slots[detail::raw(number)].store(result, std::memory_order_release);
        return *result;
    }
    static void admit(Segment &segment) {
        if (segment.admitted.load(std::memory_order_acquire)) {
            return;
        }
        auto fresh_seal =
            read_seal(segment.file.read(segment.layout.kind.from +
                                            base::ByteCount::bytes(detail::seal_offset),
                                        base::ByteCount::bytes(detail::seal_bytes)),
                      SegmentSize::of(base::ByteCount::bytes(segment.registration.capacity)));
        if (fresh_seal) {
            segment.seal = fresh_seal;
            segment.mapping->make_read_only();
            segment.immutable.store(true, std::memory_order_release);
            segment.logically_sealed.store(true, std::memory_order_release);
            segment.sealed_generation.store(detail::raw(fresh_seal->generation),
                                            std::memory_order_release);
            segment.registration.end.store(detail::raw(fresh_seal->used_end),
                                           std::memory_order_release);
        }
        if (segment.seal) {
            const auto count = detail::raw(segment.seal->used_end) - detail::first_object;
            auto bytes = base::ByteView(reinterpret_cast<const std::uint8_t *>(
                                            segment.mapping->base() + detail::first_object),
                                        static_cast<std::size_t>(count));
            if (base::Crc32c::of(bytes) != segment.seal->checksum) {
                throw DatabaseRefused(Refusal::damaged, segment.registration.number);
            }
        }
        Registry::install(segment.registration);
        segment.admitted.store(true, std::memory_order_release);
        auto *owner = static_cast<context *>(segment.registration.context);
        owner->bases[detail::raw(segment.registration.number)].store(segment.mapping->base(),
                                                                     std::memory_order_release);
    }
    [[noreturn]] static void cleanup_created(context *s, const files::FileName &name,
                                             files::PhysicalFile identity,
                                             std::exception_ptr primary) {
        std::vector<files::IoFailure> failures;
        auto subject = files::IoSubject::file(name.native());
        try {
            if (s->folder.physical(name) == identity) {
                s->folder.remove(name);
                s->folder.sync();
            } else {
                failures.emplace_back(files::IoFault::remove,
                                      std::make_error_code(std::errc::state_not_recoverable),
                                      subject);
            }
        } catch (const files::NotFound &) { /* The owned name is already absent. */
        } catch (const files::IoError &error) {
            failures.push_back(error.failure());
        }
        files::EntryObservation final;
        try {
            final = {files::EntryPresence::present, files::EntryDurability::unknown,
                     s->folder.physical(name)};
        } catch (const files::NotFound &) {
            final = {files::EntryPresence::absent, files::EntryDurability::unknown, {}};
        } catch (const files::IoError &error) {
            failures.push_back(error.failure());
        }
        throw files::CreationFailed(
            primary, std::move(failures),
            {std::move(subject),
             identity,
             {files::EntryPresence::absent, files::EntryDurability::unknown, {}},
             final});
    }

  public:
    static_assert(detail::raw(SegmentSize::unit()) % detail::raw(Mapping::unit()) == 0);
    static_assert(std::atomic_ref<std::uint64_t>::is_always_lock_free);
    static constexpr bool sealing_supported = true;
    static SegmentFiles create_unit(Folder folder, UnitSpec spec, typename Traits::boot boot = {},
                                    typename Traits::uuids uuids = {}) {
        auto s = std::make_shared<context>(std::move(folder), std::move(spec), Access::writer,
                                           std::move(boot), std::move(uuids));
        Catalog catalog(s->folder, kind_readers());
        auto common = header(s.get(), true, SegmentNumber::control());
        auto kind = encode_root_header(s->spec.tier, s->spec.capacity);
        if (s->spec.initial_availability == Availability::rebuilding) {
            detail::put(kind, detail::ready_offset, 0);
            s->access = Access::rebuilding;
        }
        alignas(8)
            std::array<std::byte, detail::first_object + sizeof(generations::AllocationMetadata) +
                                      sizeof(generations::GenerationDescriptor)>
                image{};
        generations::initialize_database_image<SegmentFiles>(
            image, std::span<std::byte>(
                       reinterpret_cast<std::byte *>(kind.data() + detail::publication_offset),
                       sizeof(std::uint64_t)));
        std::optional<files::PhysicalFile> created_identity;
        auto created =
            catalog.create_file(s->spec.naming, common, kind, [&](File &file, const auto &) {
                file.allocate(Mapping::unit());
                file.write_at(base::ByteOffset::at(detail::first_object),
                              base::ByteView(reinterpret_cast<const std::uint8_t *>(
                                                 image.data() + detail::first_object),
                                             image.size() - detail::first_object));
                created_identity = file.physical();
            });
        if (created.outcome != files::Creation::created) {
            throw DatabaseRefused(Refusal::already_there);
        }
        try {
            attach_root(s.get());
        } catch (...) {
            auto primary = std::current_exception();
            if (s->root_registration) {
                Registry::remove(*s->root_registration);
                s->root_registration.reset();
            }
            s->root_mapping.reset();
            s->root_file.reset();
            cleanup_created(s.get(), created.name, *created_identity, primary);
        }
        return SegmentFiles(std::move(s));
    }
    // The caller selects the active set from Shared's activation metadata.
    // Candidate opens are explicitly rebuilding and cannot be offered as current.
    static SegmentFiles open(Folder folder, UnitSpec spec, Access access = Access::reader,
                             typename Traits::boot boot = {}, typename Traits::uuids uuids = {}) {
        auto s = std::make_shared<context>(std::move(folder), std::move(spec), access,
                                           std::move(boot), std::move(uuids));
        try {
            attach_root(s.get());
        } catch (const files::NotFound &) {
            throw DatabaseRefused(Refusal::missing);
        }
        if (access != Access::rebuilding) {
            check_current(s.get());
        }
        Catalog catalog(s->folder, kind_readers());
        auto inventory = catalog.scan();
        if (const auto *database = inventory.database(s->spec.naming.handle.database)) {
            for (const auto &item : database->files()) {
                if (item.header.unit != s->spec.naming.handle.unit ||
                    item.header.role != catalog::FileRole::unit_segment ||
                    item.header.coordinates.working_set() != s->spec.set) {
                    continue;
                }
                const auto number = item.header.coordinates.segment_number();
                if (!number || detail::raw(*number) == 0 || detail::raw(*number) > 65535) {
                    throw DatabaseRefused(Refusal::wrong_number);
                }
                attach_locked(s.get(),
                              SegmentNumber::at(static_cast<std::uint16_t>(detail::raw(*number))));
            }
        }
        if (access != Access::rebuilding) {
            check_current(s.get());
        }
        SegmentFiles result(s);
        if (result.trust() == Trust::trusted && access != Access::rebuilding) {
            auto current = generations::Snapshot<SegmentFiles>::latest(result);
            s->frontier.store(detail::raw(current.allocation_mark().segment()),
                              std::memory_order_release);
            if (access == Access::writer) {
                result.refresh_seals(current.allocation_mark());
            }
        }
        return result;
    }
    std::shared_ptr<context> pin() const noexcept {
        return state_;
    }
    context *context_handle() const noexcept {
        return state_.get();
    }
    static generations::SpaceIdentity identity(context *s) noexcept {
        return s->identity;
    }
    static SegmentSize capacity(context *s) noexcept {
        return s->spec.capacity;
    }
    static auto publication(context *s) noexcept {
        return word(s, detail::publication_offset);
    }
    static void observe_snapshot(context *s, AllocationMark mark) noexcept {
        auto old = s->frontier.load(std::memory_order_relaxed);
        const auto next = detail::raw(mark.segment());
        while (old < next && !s->frontier.compare_exchange_weak(
                                 old, next, std::memory_order_release, std::memory_order_relaxed)) {
        }
    }
    static void check_current(context *s) {
        if (word(s, detail::replaced_offset).load(std::memory_order_acquire) != 0) {
            throw DatabaseRefused(Refusal::replaced);
        }
        const auto readiness = generations::detail::wire(
            word(s, detail::ready_offset).load(std::memory_order_acquire));
        if (readiness > 1) {
            throw DatabaseRefused(Refusal::damaged);
        }
        if (readiness != 1 && s->access != Access::rebuilding) {
            throw DatabaseRefused(Refusal::rebuilding);
        }
    }
    MappingState state(SegmentNumber number) const noexcept {
        if (number == SegmentNumber::control()) {
            return MappingState::mapped;
        }
        auto *segment = state_->slots[detail::raw(number)].load(std::memory_order_acquire);
        return segment && segment->physically_mapped.load(std::memory_order_acquire)
                   ? MappingState::mapped
                   : MappingState::not_mapped;
    }
    static generations::SegmentView view(context *s, SegmentNumber number) {
        if (number == SegmentNumber::control()) {
            return generations::SegmentView::whole(s->root_mapping->base(),
                                                   SegmentSize::of(Mapping::unit()))
                .metadata(number, s->spec.tier, SegmentSize::of(Mapping::unit()));
        }
        auto *segment = s->slots[detail::raw(number)].load(std::memory_order_acquire);
        if (!segment || !segment->admitted.load(std::memory_order_acquire)) {
            std::lock_guard guard(s->cold);
            try {
                segment = &attach_locked(s, number);
                admit(*segment);
            } catch (const files::NotFound &) {
                if (word(s, detail::replaced_offset).load(std::memory_order_acquire) != 0) {
                    throw DatabaseRefused(Refusal::replaced, number);
                }
                throw DatabaseRefused(Refusal::missing, number);
            } catch (...) {
                if (word(s, detail::replaced_offset).load(std::memory_order_acquire) != 0) {
                    throw DatabaseRefused(Refusal::replaced, number);
                }
                throw;
            }
        }
        const auto sealed_generation = segment->sealed_generation.load(std::memory_order_acquire);
        const auto logical = segment->logically_sealed.load(std::memory_order_acquire) ||
                             detail::raw(number) < s->frontier.load(std::memory_order_acquire);
        return generations::SegmentView::bounded(
                   segment->mapping->base(),
                   base::ByteOffset::at(segment->registration.end.load(std::memory_order_acquire)))
            .metadata(
                number, s->spec.tier, s->spec.capacity,
                logical ? generations::Sealing::sealed : generations::Sealing::unsealed,
                logical && sealed_generation
                    ? std::optional(base::NumberAccess::make<GenerationNumber>(sealed_generation))
                    : std::nullopt);
    }
    auto view(SegmentNumber number) const {
        return view(state_.get(), number);
    }
    static std::byte *address(context *s, SegmentNumber number, base::ByteOffset offset) {
        auto *base = s->bases[detail::raw(number)].load(std::memory_order_acquire);
        if (!base) {
            base = view(s, number).base();
        }
        return base + detail::raw(offset);
    }
    catalog::DatabaseId database() const noexcept {
        return state_->spec.naming.handle.database;
    }
    catalog::UnitId unit() const noexcept {
        return state_->spec.naming.handle.unit;
    }
    Standing standing() const noexcept {
        return word(state_.get(), detail::replaced_offset).load(std::memory_order_acquire) == 0
                   ? Standing::current
                   : Standing::replaced;
    }
    // Caller guarantees quiescence of users of this segment's memory.
    void unmap(SegmentNumber number) {
        if (number == SegmentNumber::control()) {
            throw DatabaseRefused(Refusal::not_segment, number);
        }
        auto *s = state_.get();
        std::lock_guard guard(s->cold);
        auto *segment = s->slots[detail::raw(number)].load(std::memory_order_acquire);
        if (!segment || !segment->mapping) {
            return;
        }
        s->bases[detail::raw(number)].store(nullptr, std::memory_order_release);
        if (segment->admitted.exchange(false, std::memory_order_acq_rel)) {
            Registry::remove(segment->registration);
        }
        segment->mapping.reset();
        segment->physically_mapped.store(false, std::memory_order_release);
        segment->allocations.clear();
    }
    generations::SegmentView create_segment(SegmentNumber number, base::ByteCount size) {
        if (!SegmentSize::allows(size) || SegmentSize::of(size) != state_->spec.capacity) {
            throw generations::SegmentRefused(generations::SegmentRefusal::invalid_size);
        }
        try {
            if (view(number).is_known()) {
                throw generations::SegmentRefused(generations::SegmentRefusal::number_taken);
            }
        } catch (const DatabaseRefused &error) {
            if (error.reason() != Refusal::missing) {
                throw;
            }
        }
        prepare_segment(number);
        return view(number);
    }
    static std::optional<Located> locate(const void *address) noexcept {
        auto *found = Registry::find(address);
        if (!found || found->binding != &binding_tag_) {
            return {};
        }
        return Located{static_cast<context *>(found->context), found->number,
                       base::ByteOffset::at(reinterpret_cast<std::uintptr_t>(address) -
                                            reinterpret_cast<std::uintptr_t>(found->base))};
    }
    // Real creation is preparation, outside admitted mutation/publication.
    void prepare_segment(SegmentNumber number) {
        auto *s = state_.get();
        writable(s);
        check_current(s);
        if (number == SegmentNumber::control()) {
            throw generations::SegmentRefused(generations::SegmentRefusal::number_taken);
        }
        std::lock_guard guard(s->cold);
        if (s->slots[detail::raw(number)].load(std::memory_order_acquire)) {
            auto &existing = attach_locked(s, number);
            admit(existing);
            return;
        }
        Catalog catalog(s->folder, kind_readers());
        auto common = header(s, false, number);
        std::optional<files::PhysicalFile> created_identity;
        const auto created = catalog.create_file(
            s->spec.naming, common, encode_segment_header(number, s->spec.tier, s->spec.capacity),
            [&](File &file, const auto &) {
                file.allocate(s->spec.capacity.bytes());
                created_identity = file.physical();
            });
        try {
            auto &attached = attach_locked(s, number);
            admit(attached);
        } catch (...) {
            const auto primary = std::current_exception();
            if (created.outcome != files::Creation::created) {
                std::rethrow_exception(primary);
            }
            auto *attached =
                s->slots[detail::raw(number)].exchange(nullptr, std::memory_order_acq_rel);
            if (attached) {
                std::erase_if(s->owned, [&](const auto &owned) { return owned.get() == attached; });
            }
            cleanup_created(s, created.name, *created_identity, primary);
        }
    }
    static generations::SegmentView create(context *s, SegmentNumber number,
                                           SegmentSize configured) {
        writable(s);
        if (configured != s->spec.capacity) {
            throw generations::SegmentRefused(generations::SegmentRefusal::invalid_size);
        }
        auto *segment = s->slots[detail::raw(number)].load(std::memory_order_acquire);
        if (segment) {
            throw generations::SegmentRefused(generations::SegmentRefusal::number_taken);
        }
        throw DatabaseRefused(Refusal::preparation_required, number);
    }
    void prepare_through(SegmentNumber last) {
        for (std::uint32_t n = 1; n <= detail::raw(last); ++n) {
            prepare_segment(SegmentNumber::at(static_cast<std::uint16_t>(n)));
        }
    }
    static generations::SegmentView allocation_view(context *s, SegmentNumber number) {
        if (s->slots[detail::raw(number)].load(std::memory_order_acquire) == nullptr) {
            return generations::SegmentView::unknown();
        }
        return view(s, number);
    }
    // Exact placement simulation includes the publication descriptor. The
    // caller supplies the whole logical plan before starting application.
    void prepare_for(AllocationMark from,
                     std::span<const generations::AllocationRequest> requests) {
        auto candidate = from;
        const auto fit = [&](generations::AllocationRequest request) {
            const auto alignment = std::max(std::uint64_t{8}, detail::raw(request.alignment));
            if (request.bytes.is_zero() ||
                detail::raw(request.bytes) > detail::raw(state_->spec.capacity) - 8192) {
                throw store::AllocationRefused(store::AllocationFault::too_large);
            }
            if (alignment > 4096) {
                throw store::AllocationRefused(store::AllocationFault::alignment_too_large);
            }
            for (;;) {
                const auto payload = (detail::raw(candidate.next_free()) +
                                      sizeof(generations::AllocationMetadata) + alignment - 1) &
                                     ~(alignment - 1);
                if (payload <= detail::raw(state_->spec.capacity) &&
                    detail::raw(request.bytes) <= detail::raw(state_->spec.capacity) - payload) {
                    candidate = AllocationMark::at(
                        candidate.segment(),
                        base::ByteOffset::at(payload + detail::raw(request.bytes)));
                    return;
                }
                candidate = AllocationMark::at(candidate.segment().next(),
                                               base::ByteOffset::at(detail::first_object));
            }
        };
        for (auto request : requests) {
            fit(request);
        }
        fit({base::ByteCount::of<generations::GenerationDescriptor>(),
             base::Alignment::of<generations::GenerationDescriptor>()});
        prepare_through(candidate.segment());
    }
    static void register_allocation(context *s, SegmentNumber number, base::ByteOffset offset,
                                    base::ByteCount bytes,
                                    generations::AllocationMetadata *header) {
        auto *segment = s->slots[detail::raw(number)].load(std::memory_order_acquire);
        segment->allocations.insert(offset, bytes, header);
    }
    static generations::AllocationMetadata *allocation_at(context *s, SegmentNumber number,
                                                          base::ByteOffset offset) {
        if (number == SegmentNumber::control()) {
            return nullptr;
        }
        auto segment_view = view(s, number);
        auto *segment = s->slots[detail::raw(number)].load(std::memory_order_acquire);
        return segment->allocations.find(segment_view, offset);
    }
    static void prepare_publication(context *s, GenerationNumber generation,
                                    AllocationMark frontier,
                                    std::span<const generations::FrozenExtent> extents) {
        writable(s);
        check_current(s);
        s->prepared.reserve(extents.size());
        s->prepared_frontier = frontier;
        for (auto extent : extents) {
            auto *segment = s->slots[detail::raw(extent.segment)].load(std::memory_order_acquire);
            if (!segment || detail::raw(extent.used_end) < detail::first_object ||
                detail::raw(extent.used_end) > segment->registration.capacity) {
                throw DatabaseRefused(Refusal::damaged, extent.segment);
            }
            if (segment->immutable.load(std::memory_order_acquire)) {
                continue;
            }
            segment->pending = SealRecord{extent.used_end, base::Crc32c::of({}), generation};
            segment->sealed_generation.store(detail::raw(generation), std::memory_order_release);
            s->preparing = true;
            segment->mapping->make_read_only();
            segment->registration.end.store(detail::raw(extent.used_end),
                                            std::memory_order_release);
            segment->immutable.store(true, std::memory_order_release);
            segment->job.store(JobPhase::prepared, std::memory_order_release);
            s->prepared.push_back(segment);
        }
        // Visible frontier changes only after successful publication.
        static_cast<void>(frontier);
    }
    static void publication_succeeded(context *s) noexcept {
        for (auto *segment : s->prepared) {
            segment->logically_sealed.store(true, std::memory_order_release);
            segment->job.store(JobPhase::queued, std::memory_order_release);
        }
        s->prepared.clear();
        s->preparing = false;
        if (s->prepared_frontier) {
            s->frontier.store(detail::raw(s->prepared_frontier->segment()),
                              std::memory_order_release);
        }
    }
    static void abandon_publication(context *s) noexcept {
        if (s->preparing) {
            s->quarantined.store(true, std::memory_order_release);
        }
    }
    generations::SegmentView seal_segment(SegmentNumber number, GenerationNumber generation,
                                          base::ByteOffset used_end) {
        auto *s = state_.get();
        writable(s);
        const auto current = generations::Snapshot<SegmentFiles>::latest(*this);
        if (number == SegmentNumber::control() || number >= current.allocation_mark().segment() ||
            generation > current.generation()) {
            throw DatabaseRefused(Refusal::damaged, number);
        }
        static_cast<void>(view(number));
        std::lock_guard guard(s->cold);
        auto *segment = s->slots[detail::raw(number)].load(std::memory_order_acquire);
        if (detail::raw(used_end) < detail::first_object ||
            detail::raw(used_end) > segment->registration.capacity) {
            throw DatabaseRefused(Refusal::damaged, number);
        }
        if ((segment->seal && segment->seal->used_end != used_end) ||
            (segment->pending && segment->pending->used_end != used_end)) {
            throw DatabaseRefused(Refusal::damaged, number);
        }
        if (!segment->pending && !segment->seal) {
            segment->pending = SealRecord{used_end, base::Crc32c::of({}), generation};
            segment->sealed_generation.store(detail::raw(generation), std::memory_order_release);
            segment->mapping->make_read_only();
            segment->registration.end.store(detail::raw(used_end), std::memory_order_release);
            segment->immutable.store(true, std::memory_order_release);
            segment->logically_sealed.store(true, std::memory_order_release);
            segment->job.store(JobPhase::queued, std::memory_order_release);
        }
        return generations::SegmentView::bounded(segment->mapping->base(), used_end)
            .metadata(number, s->spec.tier, s->spec.capacity, generations::Sealing::sealed,
                      generation);
    }
    std::optional<GenerationNumber> sealed_by(SegmentNumber number) const {
        auto *s = state_.get();
        std::lock_guard guard(s->cold);
        auto &segment = attach_locked(s, number);
        const auto seal =
            read_seal(segment.file.read(segment.layout.kind.from +
                                            base::ByteCount::bytes(detail::seal_offset),
                                        base::ByteCount::bytes(detail::seal_bytes)),
                      s->spec.capacity);
        if (seal) {
            return seal->generation;
        }
        if (segment.pending && segment.job.load(std::memory_order_acquire) >= JobPhase::queued) {
            return segment.pending->generation;
        }
        return {};
    }
    SealCheck check_seal(SegmentNumber number) const {
        auto *s = state_.get();
        std::lock_guard guard(s->cold);
        auto &segment = attach_locked(s, number);
        const auto seal =
            read_seal(segment.file.read(segment.layout.kind.from +
                                            base::ByteCount::bytes(detail::seal_offset),
                                        base::ByteCount::bytes(detail::seal_bytes)),
                      s->spec.capacity);
        if (!seal) {
            return SealCheck::not_sealed;
        }
        const auto count = detail::raw(seal->used_end) - detail::first_object;
        const auto crc = base::Crc32c::of(
            {reinterpret_cast<const std::uint8_t *>(segment.mapping->base() + detail::first_object),
             static_cast<std::size_t>(count)});
        return crc == seal->checksum ? SealCheck::matches : SealCheck::differs;
    }
    SealResult seal_next() {
        auto *s = state_.get();
        if (s->access == Access::reader) {
            throw DatabaseRefused(Refusal::read_only);
        }
        Segment *selected = nullptr;
        bool guard_only = false;
        {
            std::lock_guard guard(s->cold);
            for (const auto &segment : s->owned) {
                auto expected = JobPhase::queued;
                if (segment->job.compare_exchange_strong(expected, JobPhase::working,
                                                         std::memory_order_acq_rel)) {
                    selected = segment.get();
                    break;
                }
                expected = JobPhase::protection_failed;
                if (segment->job.compare_exchange_strong(expected, JobPhase::working,
                                                         std::memory_order_acq_rel)) {
                    selected = segment.get();
                    guard_only = true;
                    break;
                }
            }
        }
        if (!selected) {
            return {SealProgress::idle, {}, {}};
        }
        std::lock_guard job(selected->job_mutex);
        try {
            // Fresh handles make failures retryable without bypassing Files'
            // poisoned-sync rule. Identity is checked before every write.
            auto file = s->folder.open(selected->name, {files::FileAccess::read_write});
            if (file.physical() != selected->physical) {
                throw DatabaseRefused(Refusal::damaged, selected->registration.number);
            }
            if (guard_only) {
                try {
                    file.make_read_only();
                } catch (...) {
                    selected->job.store(JobPhase::protection_failed, std::memory_order_release);
                    return {SealProgress::protection_failed, selected->registration.number,
                            std::current_exception(), selected->seal};
                }
                selected->job.store(JobPhase::durable, std::memory_order_release);
                return {SealProgress::completed, selected->registration.number, {}, selected->seal};
            }
            auto mapping = Mapping::map(file, base::Alignment::bytes(detail::slice_bytes),
                                        files::MappingAccess::read_only);
            struct Image {
                File &file;
                Mapping &mapping;
                void make_read_only() {
                    mapping.make_read_only();
                }
                auto checksum(base::ByteOffset at, base::ByteCount count) {
                    return base::Crc32c::of(
                        {reinterpret_cast<const std::uint8_t *>(mapping.base() + detail::raw(at)),
                         static_cast<std::size_t>(detail::raw(count))});
                }
                void make_durable(base::ByteOffset at, base::ByteCount count) {
                    mapping.make_durable(at, count);
                }
                void write_seal(base::ByteOffset at, base::ByteView bytes) {
                    file.write_at(at, bytes);
                }
                void sync_seal() {
                    file.sync();
                }
                void protect_file() {
                    file.make_read_only();
                }
            } image{file, mapping};
            auto result = finish_seal(image, selected->registration.number,
                                      selected->layout.kind.from +
                                          base::ByteCount::bytes(detail::seal_offset),
                                      *selected->pending);
            selected->seal = result.durable_seal;
            selected->job.store(result.progress == SealProgress::completed
                                    ? JobPhase::durable
                                    : JobPhase::protection_failed,
                                std::memory_order_release);
            return result;
        } catch (...) {
            selected->job.store(guard_only ? JobPhase::protection_failed : JobPhase::queued,
                                std::memory_order_release);
            if (guard_only) {
                return {SealProgress::protection_failed, selected->registration.number,
                        std::current_exception(), selected->seal};
            }
            throw;
        }
    }
    static void refresh_seals(context *s, AllocationMark frontier) {
        writable(s);
        s->frontier.store(detail::raw(frontier.segment()), std::memory_order_release);
        std::lock_guard guard(s->cold);
        for (const auto &segment : s->owned) {
            auto seal =
                read_seal(segment->file.read(segment->layout.kind.from +
                                                 base::ByteCount::bytes(detail::seal_offset),
                                             base::ByteCount::bytes(detail::seal_bytes)),
                          s->spec.capacity);
            if (seal || segment->registration.number < frontier.segment()) {
                if (segment->mapping) {
                    segment->mapping->make_read_only();
                }
                segment->immutable.store(true, std::memory_order_release);
                segment->logically_sealed.store(true, std::memory_order_release);
                if (seal) {
                    segment->registration.end.store(detail::raw(seal->used_end),
                                                    std::memory_order_release);
                }
                if (seal) {
                    segment->sealed_generation.store(detail::raw(seal->generation),
                                                     std::memory_order_release);
                }
            }
        }
    }
    void refresh_seals(AllocationMark frontier) {
        refresh_seals(state_.get(), frontier);
    }
    static void begin_write(context *s, AllocationMark frontier) {
        check_current(s);
        refresh_seals(s, frontier);
    }
    Trust trust() const {
        auto *s = state_.get();
        if (standing() == Standing::replaced) {
            return Trust::not_trusted;
        }
        auto bytes = s->root_file->read(s->root_layout->kind.from +
                                            base::ByteCount::bytes(detail::boot_offset),
                                        base::ByteCount::bytes(detail::boot_bytes));
        if (bytes.size() != detail::boot_bytes || !detail::checksum_good(bytes, 72)) {
            return Trust::not_trusted;
        }
        const auto length = detail::get(bytes, 0);
        if (length == 0 || length > 64) {
            return Trust::not_trusted;
        }
        const auto boot = files::BootIdentity::from_bytes(
            base::ByteView(bytes).subspan(8, static_cast<std::size_t>(length)));
        return boot == s->boot.current() ? Trust::trusted : Trust::not_trusted;
    }
    void record_boot() {
        auto *s = state_.get();
        writable(s);
        const auto boot = s->boot.current();
        base::Bytes bytes(detail::boot_bytes, 0);
        detail::put(bytes, 0, boot.bytes().size());
        std::copy(boot.bytes().begin(), boot.bytes().end(), bytes.begin() + 8);
        detail::checksum(bytes, 72);
        s->root_file->write_at(
            s->root_layout->kind.from + base::ByteCount::bytes(detail::boot_offset), bytes);
    }
    Availability availability() const noexcept {
        return generations::detail::wire(
                   word(state_.get(), detail::ready_offset).load(std::memory_order_acquire)) == 1
                   ? Availability::ready
                   : Availability::rebuilding;
    }
    void mark_rebuilding() {
        writable(state_.get());
        word(state_.get(), detail::ready_offset).store(0, std::memory_order_release);
    }
    enum class Activation { ready, replaced, consumed };
    class ReadyActivation {
        friend class SegmentFiles;
        std::shared_ptr<context> state_;
        explicit ReadyActivation(std::shared_ptr<context> state) : state_(std::move(state)) {}

      public:
        ReadyActivation(const ReadyActivation &) = delete;
        ReadyActivation(ReadyActivation &&) = default;
        Activation publish() && noexcept {
            auto pin = std::move(state_);
            if (!pin) {
                return Activation::consumed;
            }
            auto *s = pin.get();
            if (word(s, detail::replaced_offset).load(std::memory_order_acquire) != 0) {
                return Activation::replaced;
            }
            word(s, detail::ready_offset)
                .store(generations::detail::wire(1), std::memory_order_release);
            return Activation::ready;
        }
    };
    ReadyActivation prepare_ready() {
        writable(state_.get());
        if (word(state_.get(), detail::replaced_offset).load(std::memory_order_acquire) != 0) {
            throw DatabaseRefused(Refusal::replaced);
        }
        if (trust() != Trust::trusted) {
            throw DatabaseRefused(Refusal::damaged);
        }
        static_cast<void>(generations::Snapshot<SegmentFiles>::candidate(*this));
        return ReadyActivation(state_);
    }
    void publish_ready() {
        auto prepared = prepare_ready();
        if (std::move(prepared).publish() != Activation::ready) {
            throw DatabaseRefused(Refusal::replaced);
        }
    }
    void mark_replaced() {
        writable(state_.get());
        word(state_.get(), detail::replaced_offset)
            .store(generations::detail::wire(1), std::memory_order_release);
    }
};
static_assert(generations::DatabaseSpace<SegmentFiles<>>);
static_assert(generations::SealingProvider<SegmentFiles<>>);
} // namespace gyldan::mapped
