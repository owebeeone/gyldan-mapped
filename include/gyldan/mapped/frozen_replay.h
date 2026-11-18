// Recovery allocations live in private, unlinked file mappings. Retained
// sealed images are never made writable and are rebound only after exact
// replay verification. Shared supplies journal provenance and writer authority.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include <gyldan/mapped/segment_files.h>
#include <gyldan/mapped/segment_certificate.h>
#include <gyldan/mapped/physical_recovery_codec.h>

namespace gyldan::mapped {
template <class Traits = MappedTraits<>> class FrozenReplay {
  public:
    using Space = SegmentFiles<Traits>;
    using Folder = typename Traits::folder;
    using File = typename Folder::file;

  private:
    using Mapping = typename Traits::mapping;
    using Context = typename Space::context;
    using Segment = typename Space::Segment;
    using Registry = typename Space::Registry;
    using Catalog = catalog::Catalog<catalog::CatalogTraits<Folder>>;
    enum class Purpose { restart, repair };

    struct State : std::enable_shared_from_this<State> {
        Space original;
        Space working;
        CheckpointOrigin origin;
        Purpose purpose;
        std::optional<SegmentCertificate> target;
        std::map<SegmentNumber, SegmentCertificate> certificates;
        std::map<SegmentNumber, catalog::KnownFile> known;
        bool verified = false;

        State(Space source, CheckpointOrigin start, Purpose use,
              std::optional<SegmentCertificate> damaged)
            : original(source), working(std::move(source)), origin(std::move(start)), purpose(use),
              target(std::move(damaged)) {}

        static void copy(File &destination, const File &source, base::ByteOffset from,
                         base::ByteOffset end) {
            constexpr std::uint64_t window = 64U << 10;
            while (from < end) {
                const auto count =
                    base::ByteCount::bytes(std::min(window, detail::raw(end) - detail::raw(from)));
                const auto bytes = source.read(from, count);
                if (bytes.size() != detail::raw(count)) {
                    throw DatabaseRefused(Refusal::wrong_length);
                }
                destination.write_at(from, bytes);
                from = from + count;
            }
        }

        void inventory() {
            auto *source = original.context_handle();
            Catalog catalog(source->folder, kind_readers());
            const auto inventory = catalog.scan();
            const auto *database = inventory.database(source->spec.naming.handle.database);
            if (!database) {
                throw DatabaseRefused(Refusal::missing);
            }
            for (const auto &item : database->files()) {
                if (item.header.unit != source->spec.naming.handle.unit ||
                    item.header.coordinates.working_set() != source->spec.set ||
                    item.header.role != catalog::FileRole::unit_segment) {
                    continue;
                }
                const auto coordinate = item.header.coordinates.segment_number();
                if (!coordinate || detail::raw(*coordinate) == 0 ||
                    detail::raw(*coordinate) > 65535) {
                    throw DatabaseRefused(Refusal::wrong_number);
                }
                const auto number =
                    SegmentNumber::at(static_cast<std::uint16_t>(detail::raw(*coordinate)));
                if (!known.emplace(number, item).second) {
                    throw DatabaseRefused(Refusal::wrong_number, number);
                }
                auto file = source->folder.open(item.name, {files::FileAccess::read_only});
                if (const auto observed = inspect_certificate(file, item)) {
                    if (observed->sealing.root != origin.root ||
                        observed->sealing.incarnation != origin.incarnation ||
                        (purpose == Purpose::restart &&
                         observed->seal.generation > origin.publication_generation)) {
                        throw DatabaseRefused(Refusal::invalid_lineage);
                    }
                    const auto previous = certificates.find(number);
                    if (previous != certificates.end() &&
                        encode_certificate(previous->second) != encode_certificate(*observed)) {
                        throw DatabaseRefused(Refusal::damaged, number);
                    }
                    certificates.insert_or_assign(number, *observed);
                }
            }
        }

        std::unique_ptr<Segment> retained(Context *context, const SegmentCertificate &certificate) {
            const auto found = known.find(certificate.number);
            if (found == known.end() || found->second.header != certificate.common) {
                throw DatabaseRefused(Refusal::missing, certificate.number);
            }
            auto file = context->folder.open(found->second.name, {files::FileAccess::read_only});
            if (file.physical() != found->second.physical ||
                file.length() != certificate.capacity.bytes()) {
                throw DatabaseRefused(Refusal::damaged, certificate.number);
            }
            const auto observed = inspect_certificate(file, found->second);
            if (!observed || observed->common != certificate.common ||
                observed->number != certificate.number || observed->tier != certificate.tier ||
                observed->capacity != certificate.capacity || observed->seal != certificate.seal ||
                observed->opened != certificate.opened ||
                observed->sealing != certificate.sealing) {
                throw DatabaseRefused(Refusal::damaged, certificate.number);
            }
            auto mapping = Mapping::map(
                file, base::Alignment::bytes(detail::slice_bytes), files::MappingAccess::read_only,
                files::AddressLimit::below(reinterpret_cast<const void *>(detail::address_end)));
            auto result = std::make_unique<Segment>(
                context, std::move(file), std::move(mapping), certificate.common,
                found->second.layout, found->second.name, certificate.number,
                detail::raw(certificate.capacity), certificate.seal);
            Space::admit(*result); // CRC admission occurs before returning any pointer.
            return result;
        }

        void install_slot(Context *context, std::unique_ptr<Segment> segment) {
            auto *value = segment.get();
            const auto index = detail::raw(value->registration.number);
            context->owned.push_back(std::move(segment));
            context->slots[index].store(value, std::memory_order_release);
            context->bases[index].store(value->mapping->base(), std::memory_order_release);
        }

        void ensure(Context *context, SegmentNumber number, const Space *cloned = nullptr) {
            const auto index = detail::raw(number);
            if (auto *existing = context->slots[index].load(std::memory_order_acquire)) {
                Space::admit(*existing);
                return;
            }
            const auto certificate = certificates.find(number);
            const bool has_certificate = certificate != certificates.end();
            const bool damaged_target = target && target->number == number;
            const bool frozen = has_certificate && !damaged_target &&
                                certificate->second.seal.generation < origin.publication_generation;
            if (frozen || (verified && has_certificate && !damaged_target &&
                           certificate->second.seal.generation == origin.publication_generation)) {
                install_slot(context, retained(context, certificate->second));
                return;
            }
            const auto found = known.find(number);
            const Segment *cloned_segment =
                cloned ? cloned->context_handle()->slots[index].load(std::memory_order_acquire)
                       : nullptr;
            auto common = cloned_segment         ? cloned_segment->common
                          : found == known.end() ? Space::header(context, false, number)
                                                 : found->second.header;
            const auto name = cloned_segment         ? cloned_segment->name
                              : found == known.end() ? Space::name_for(context, false, number)
                                                     : found->second.name;
            catalog::HeaderLayout layout{{base::ByteOffset::zero(), base::ByteCount::bytes(0)},
                                         {base::ByteOffset::zero(), base::ByteCount::bytes(0)},
                                         base::ByteOffset::zero()};
            std::optional<File> opened_source;
            const File *copy_from = nullptr;
            std::optional<base::ByteOffset> copied_end;
            if (cloned_segment) {
                copy_from = &cloned_segment->file;
                layout = cloned_segment->layout;
                copied_end = base::ByteOffset::at(detail::raw(context->spec.capacity));
            }
            if (!copy_from && found != known.end()) {
                opened_source.emplace(
                    context->folder.open(found->second.name, {files::FileAccess::read_only}));
                copy_from = &*opened_source;
                if (copy_from->physical() != found->second.physical) {
                    throw DatabaseRefused(Refusal::damaged, number);
                }
                layout = found->second.layout;
                // A healthy sealed body supplies the old prefix. Unsealed or
                // damaged bodies contribute no trusted allocation bytes.
                if (has_certificate && !damaged_target &&
                    (purpose == Purpose::restart || number < target->number)) {
                    auto pin = retained(context, certificate->second);
                    copied_end = certificate->second.seal.used_end;
                }
            }
            const bool preserve_clone_seal =
                cloned_segment &&
                cloned_segment->logically_sealed.load(std::memory_order_acquire) &&
                !(purpose == Purpose::restart && has_certificate &&
                  certificate->second.seal.generation == origin.publication_generation &&
                  Space::current_head(context).generation < origin.publication_generation);
            Catalog scratch(context->folder, kind_readers());
            auto segment =
                scratch.with_temporary_file(context->spec.naming, common, [&](File &temporary) {
                    temporary.allocate(context->spec.capacity.bytes());
                    if (copy_from) {
                        copy(temporary, *copy_from, base::ByteOffset::zero(),
                             cloned_segment ? base::ByteOffset::at(detail::first_object)
                                            : layout.body);
                        if (copied_end) {
                            copy(temporary, *copy_from, base::ByteOffset::at(detail::first_object),
                                 *copied_end);
                        }
                        // Writable replay overlays carry no durable seal claim.
                        if (!preserve_clone_seal) {
                            temporary.write_at(layout.kind.from +
                                                   base::ByteCount::bytes(detail::seal_offset),
                                               base::Bytes(detail::seal_bytes, 0));
                        }
                    } else {
                        const auto encoded = catalog::encode_header(
                            common,
                            encode_segment_header_v2(number, context->spec.tier,
                                                     context->spec.capacity),
                            kind_readers().registry());
                        layout = encoded.layout;
                        temporary.write_at(base::ByteOffset::zero(), encoded.bytes);
                    }
                    auto mapped =
                        Mapping::map(temporary, base::Alignment::bytes(detail::slice_bytes),
                                     files::MappingAccess::read_write,
                                     files::AddressLimit::below(
                                         reinterpret_cast<const void *>(detail::address_end)));
                    return std::make_unique<Segment>(
                        context, std::move(temporary), std::move(mapped), common, layout, name,
                        number, detail::raw(context->spec.capacity), std::nullopt);
                });
            if (cloned_segment) {
                {
                    std::lock_guard seal_guard(cloned_segment->seal_mutex);
                    segment->opened_origin = cloned_segment->opened_origin;
                    segment->sealing_origin = cloned_segment->sealing_origin;
                    if (preserve_clone_seal) {
                        segment->seal = cloned_segment->seal;
                        segment->pending = cloned_segment->pending;
                        segment->job = cloned_segment->job;
                        segment->sealed_generation.store(
                            cloned_segment->sealed_generation.load(std::memory_order_acquire),
                            std::memory_order_relaxed);
                        segment->registration.end.store(
                            cloned_segment->registration.end.load(std::memory_order_acquire),
                            std::memory_order_relaxed);
                    }
                }
                if (preserve_clone_seal) {
                    segment->mapping->make_read_only();
                    segment->immutable.store(true, std::memory_order_relaxed);
                    segment->logically_sealed.store(true, std::memory_order_relaxed);
                }
            }
            Space::admit(*segment);
            install_slot(context, std::move(segment));
        }

        Space clone(const Space *previous = nullptr) {
            auto *source = original.context_handle();
            if (previous && Space::current_head(previous->context_handle()).generation <
                                (purpose == Purpose::restart ? origin.publication_generation
                                                             : target->seal.generation)) {
                verified = false;
            }
            auto context = std::make_shared<Context>(
                source->folder, source->spec, Access::rebuilding, source->boot, source->uuids);
            context->control_only = false;
            context->current_replay = true;
            const auto &root_source = previous ? *previous : original;
            auto *root = root_source.context_handle();
            if (!root->root_file || !root->root_common || !root->root_layout) {
                throw DatabaseRefused(Refusal::missing);
            }
            context->root_common = root->root_common;
            context->root_layout = root->root_layout;
            Catalog scratch(context->folder, kind_readers());
            scratch.with_temporary_file(
                context->spec.naming, *context->root_common, [&](File &temporary) {
                    temporary.allocate(Mapping::unit());
                    copy(temporary, *root->root_file, base::ByteOffset::zero(),
                         base::ByteOffset::at(detail::raw(Mapping::unit())));
                    context->root_mapping =
                        Mapping::map(temporary, base::Alignment::bytes(detail::slice_bytes),
                                     files::MappingAccess::read_write,
                                     files::AddressLimit::below(
                                         reinterpret_cast<const void *>(detail::address_end)));
                    context->root_file.emplace(std::move(temporary));
                });
            Space::word(context.get(), detail::ready_offset).store(0, std::memory_order_relaxed);
            Space::word(context.get(), detail::replaced_offset).store(0, std::memory_order_relaxed);
            for (const auto offset : physical_recovery_offsets) {
                std::memset(context->root_mapping->base() + offset, 0, physical_recovery_bytes);
            }
            if (!previous) {
                const auto old = original.snapshot();
                const RootHead before{old.head().sequence, origin.before.address(),
                                      origin.before.generation(), origin.represented};
                const auto encoded = detail::encode_head(before, context->root_common->file);
                for (const auto offset : detail::head_offsets) {
                    detail::store_head_words(context->root_mapping->base() + offset, encoded);
                }
                Space::word(context.get(), detail::publication_offset)
                    .store(generations::detail::wire(detail::raw(before.sequence)),
                           std::memory_order_relaxed);
            }
            context->root_registration = std::make_unique<detail::AddressRegistration>();
            auto &registration = *context->root_registration;
            registration.context = context.get();
            registration.binding = &Space::binding_tag_;
            registration.number = SegmentNumber::control();
            registration.base = context->root_mapping->base();
            registration.capacity = detail::raw(Mapping::unit());
            registration.end.store(detail::raw(Mapping::unit()), std::memory_order_relaxed);
            Registry::install(registration);
            context->bases[0].store(registration.base, std::memory_order_release);
            const auto weak = this->weak_from_this();
            auto *pointer = context.get();
            context->recovery_prepare = [weak, pointer](SegmentNumber number) {
                const auto owner = weak.lock();
                if (!owner) {
                    throw DatabaseRefused(Refusal::activation_changed);
                }
                owner->ensure(pointer, number);
            };
            context->recovery_checkpoint = [weak, pointer](const auto &before, const auto &after,
                                                           auto used) {
                const auto owner = weak.lock();
                if (!owner) {
                    throw DatabaseRefused(Refusal::activation_changed);
                }
                owner->observe(pointer, before, after, used);
            };
            for (const auto &[number, info] : known) {
                static_cast<void>(info);
                ensure(context.get(), number, previous);
            }
            if (previous) {
                for (const auto &segment : previous->context_handle()->owned) {
                    ensure(context.get(), segment->registration.number, previous);
                }
            }
            return Space(std::move(context));
        }

        void observe(Context *context, const generations::Checkpoint &before,
                     const generations::Checkpoint &after,
                     std::span<const generations::UsedExtent> used) {
            if (verified) {
                return;
            }
            if (after.generation() < origin.publication_generation) {
                return;
            }
            if (after.generation() == origin.publication_generation && before != origin.before) {
                throw DatabaseRefused(Refusal::damaged);
            }
            if (purpose == Purpose::repair) {
                if (after.generation() > target->seal.generation) {
                    throw DatabaseRefused(Refusal::damaged, target->number);
                }
                if (after.generation() == target->seal.generation) {
                    const auto extent =
                        std::ranges::find(used, target->number, &generations::UsedExtent::segment);
                    if (extent == used.end() || extent->end != target->seal.used_end) {
                        throw DatabaseRefused(Refusal::damaged, target->number);
                    }
                    verified = true;
                }
                return;
            }
            if (after.generation() != origin.publication_generation) {
                throw DatabaseRefused(Refusal::damaged);
            }
            std::vector<std::unique_ptr<Segment>> pins;
            for (const auto &[number, certificate] : certificates) {
                if (certificate.seal.generation != origin.publication_generation) {
                    continue;
                }
                const auto extent =
                    std::ranges::find(used, number, &generations::UsedExtent::segment);
                if (extent == used.end() || extent->end != certificate.seal.used_end) {
                    throw DatabaseRefused(Refusal::damaged, number);
                }
                auto pin = retained(context, certificate);
                auto *replayed =
                    context->slots[detail::raw(number)].load(std::memory_order_acquire);
                const auto count = static_cast<std::size_t>(detail::raw(certificate.seal.used_end) -
                                                            detail::first_object);
                if (!replayed ||
                    std::memcmp(replayed->mapping->base() + detail::first_object,
                                pin->mapping->base() + detail::first_object, count) != 0) {
                    throw DatabaseRefused(Refusal::damaged, number);
                }
                pins.push_back(std::move(pin));
            }
            if (pins.empty()) {
                throw DatabaseRefused(Refusal::damaged);
            }
            context->owned.reserve(context->owned.size() + pins.size());
            for (auto &pin : pins) {
                const auto number = pin->registration.number;
                auto *old = context->slots[detail::raw(number)].load(std::memory_order_acquire);
                if (old && old->admitted.exchange(false, std::memory_order_acq_rel)) {
                    Registry::remove(old->registration);
                }
                install_slot(context, std::move(pin));
            }
            verified = true;
        }
    };

    std::shared_ptr<State> state_;

    explicit FrozenReplay(std::shared_ptr<State> state) : state_(std::move(state)) {}

    static FrozenReplay make(Space source, const SegmentCertificate &selected,
                             std::span<const SegmentCertificate> certificates, Purpose purpose) {
        validate_certificate(selected);
        if (selected.sealing.root != source.root_identity() ||
            selected.sealing.incarnation != source.snapshot().lineage().incarnation) {
            throw DatabaseRefused(Refusal::invalid_lineage);
        }
        auto state = std::make_shared<State>(
            std::move(source), purpose == Purpose::restart ? selected.sealing : selected.opened,
            purpose, purpose == Purpose::repair ? std::optional(selected) : std::nullopt);
        for (const auto &certificate : certificates) {
            validate_certificate(certificate);
            if (certificate.sealing.root != selected.sealing.root ||
                certificate.sealing.incarnation != selected.sealing.incarnation ||
                (purpose == Purpose::restart &&
                 certificate.seal.generation > selected.seal.generation) ||
                !state->certificates.emplace(certificate.number, certificate).second) {
                throw DatabaseRefused(Refusal::invalid_lineage);
            }
        }
        if (!state->certificates.contains(selected.number)) {
            state->certificates.emplace(selected.number, selected);
        } else if (encode_certificate(state->certificates.at(selected.number)) !=
                   encode_certificate(selected)) {
            throw DatabaseRefused(Refusal::damaged, selected.number);
        }
        state->inventory();
        state->working = state->clone();
        return FrozenReplay(std::move(state));
    }

  public:
    // Metadata admission and body classification are separate. This reads no
    // model and creates no private file; I/O failures retain their native cause.
    static std::vector<SegmentNumber> damaged_members(Space source,
                                                      std::span<const SegmentCertificate> all) {
        if (all.empty()) {
            return {};
        }
        const auto newest = std::ranges::max_element(
            all, {}, [](const auto &item) { return item.seal.generation; });
        auto state = std::make_shared<State>(std::move(source), newest->sealing, Purpose::restart,
                                             std::nullopt);
        for (const auto &certificate : all) {
            validate_certificate(certificate);
            if (!state->certificates.emplace(certificate.number, certificate).second) {
                throw DatabaseRefused(Refusal::wrong_number, certificate.number);
            }
        }
        state->inventory();
        auto *source_context = state->original.context_handle();
        auto probe =
            std::make_shared<Context>(source_context->folder, source_context->spec, Access::reader,
                                      source_context->boot, source_context->uuids);
        std::vector<SegmentNumber> result;
        for (const auto &[number, certificate] : state->certificates) {
            try {
                static_cast<void>(state->retained(probe.get(), certificate));
            } catch (const DatabaseRefused &error) {
                if (error.reason() != Refusal::damaged && error.reason() != Refusal::wrong_length) {
                    throw;
                }
                result.push_back(number);
            }
        }
        return result;
    }

    static FrozenReplay restart(Space source, const SegmentCertificate &newest,
                                std::span<const SegmentCertificate> all) {
        return make(std::move(source), newest, all, Purpose::restart);
    }

    static FrozenReplay repair(Space source, const SegmentCertificate &target,
                               std::span<const SegmentCertificate> all) {
        return make(std::move(source), target, all, Purpose::repair);
    }

    const CheckpointOrigin &origin() const noexcept {
        return state_->origin;
    }

    Space space() const {
        return state_->working;
    }

    Space writer_space() {
        auto previous = state_->working;
        state_->working = state_->clone(&previous);
        return state_->working;
    }

    std::optional<generations::Checkpoint> checkpoint(const Space &space) const {
        const auto head = space.snapshot().head();
        if (head.generation == state_->origin.before.generation()) {
            return state_->origin.before;
        }
        return generations::Snapshot<Space>::candidate(space).checkpoint();
    }

    void verify_and_rebind() const {
        if (!state_->verified ||
            state_->working.snapshot().head().generation <
                (state_->purpose == Purpose::restart ? state_->origin.publication_generation
                                                     : state_->target->seal.generation)) {
            throw DatabaseRefused(Refusal::damaged);
        }
    }

    // The controller has made this unit unavailable and retains writer,
    // maintenance and seal-job authority. Installing suffix members never
    // releases readiness; the control image is installed last by its owner.
    void install_suffix() {
        if (state_->purpose != Purpose::restart || !state_->verified) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        auto *current = state_->working.context_handle();
        Catalog catalog(current->folder, kind_readers());
        std::map<SegmentNumber, Segment *> final;
        for (const auto &owned : current->owned) {
            final.insert_or_assign(owned->registration.number,
                                   current->slots[detail::raw(owned->registration.number)].load(
                                       std::memory_order_acquire));
        }
        for (const auto &[number, image] : final) {
            const auto retained = state_->certificates.find(number);
            if (retained != state_->certificates.end() &&
                retained->second.seal.generation <= state_->origin.publication_generation) {
                continue;
            }
            if (!image || !image->mapping) {
                throw DatabaseRefused(Refusal::missing, number);
            }
            const auto found = state_->known.find(number);
            if (found != state_->known.end()) {
                const auto inventory = catalog.scan();
                const auto installed = catalog.replace_file(
                    inventory, image->common.database, image->common.file,
                    [&](File &candidate, const catalog::KnownFile &observed) {
                        if (observed.physical != found->second.physical ||
                            observed.header != image->common) {
                            throw DatabaseRefused(Refusal::damaged, number);
                        }
                        candidate.allocate(current->spec.capacity.bytes());
                        State::copy(candidate, image->file, base::ByteOffset::zero(),
                                    base::ByteOffset::at(detail::raw(current->spec.capacity)));
                        if (image->seal) {
                            candidate.sync();
                            candidate.make_read_only();
                        }
                    });
                if (installed.outcome != files::Replacement::replaced) {
                    throw DatabaseRefused(Refusal::activation_changed);
                }
            } else {
                const auto kind =
                    image->file.read(image->layout.kind.from, image->layout.kind.count);
                const auto created = catalog.create_file(
                    current->spec.naming, image->common, kind,
                    [&](File &candidate, const catalog::HeaderLayout &layout) {
                        candidate.allocate(current->spec.capacity.bytes());
                        State::copy(candidate, image->file, layout.body,
                                    base::ByteOffset::at(detail::raw(current->spec.capacity)));
                        if (image->seal) {
                            candidate.sync();
                            candidate.make_read_only();
                        }
                    });
                if (created.outcome != files::Creation::created) {
                    throw DatabaseRefused(Refusal::already_there, number);
                }
            }
        }
    }

    // A provider-owned control replacement consumes this image; Shared never
    // interprets or writes its private mapped header layout.
    const File &control_image() const noexcept {
        return *state_->working.context_handle()->root_file;
    }

    // Install exactly one reconstructed physical member. All immutable logical
    // coordinates/common identity and the full configured capacity survive.
    files::ReplacementReport repair_target() {
        if (state_->purpose != Purpose::repair || !state_->target || !state_->verified) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        const auto &target = *state_->target;
        auto *image = state_->working.context_handle()->slots[detail::raw(target.number)].load(
            std::memory_order_acquire);
        if (!image || !image->mapping) {
            throw DatabaseRefused(Refusal::missing, target.number);
        }
        const auto count =
            static_cast<std::size_t>(detail::raw(target.seal.used_end) - detail::first_object);
        const auto body = base::ByteView(
            reinterpret_cast<const std::uint8_t *>(image->mapping->base() + detail::first_object),
            count);
        if (base::Crc32c::of(body) != target.seal.checksum) {
            throw DatabaseRefused(Refusal::damaged, target.number);
        }
        const auto found = state_->known.find(target.number);
        if (found == state_->known.end()) {
            throw DatabaseRefused(Refusal::missing, target.number);
        }
        Catalog catalog(state_->original.context_handle()->folder, kind_readers());
        const auto inventory = catalog.scan();
        const auto report = catalog.replace_file(
            inventory, target.common.database, target.common.file,
            [&](File &candidate, const catalog::KnownFile &observed) {
                if (observed.physical != found->second.physical ||
                    observed.header != target.common) {
                    throw DatabaseRefused(Refusal::damaged, target.number);
                }
                candidate.allocate(target.capacity.bytes());
                auto original = state_->original.context_handle()->folder.open(
                    observed.name, {files::FileAccess::read_only});
                State::copy(candidate, original, base::ByteOffset::zero(), observed.layout.body);
                candidate.write_at(base::ByteOffset::at(detail::first_object), body);
                candidate.sync();
                candidate.make_read_only();
            });
        if (report.outcome != files::Replacement::replaced) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        return report;
    }
};
} // namespace gyldan::mapped
