// Same logical root, working set and incarnation; a new physical control file.
// Callers retain unit/maintenance/seal-job exclusion and an unavailable old
// root gate from before private replay through atomic Catalog installation.
#pragma once
#include <cstring>
#include <gyldan/mapped/segment_files.h>
#include <gyldan/mapped/physical_recovery_codec.h>

namespace gyldan::mapped {
template <class Traits = MappedTraits<>> class PhysicalRecovery {
  public:
    using Space = SegmentFiles<Traits>;
    using Folder = typename Traits::folder;
    using File = typename Folder::file;

  private:
    using Mapping = typename Traits::mapping;
    using Context = typename Space::context;
    using Registry = detail::AddressTable<typename Traits::reservation>;

    static auto word(Context *context, std::size_t offset) noexcept {
        auto *address =
            context->root_mapping->base() + detail::raw(context->root_layout->kind.from) + offset;
        return std::atomic_ref<std::uint64_t>(*reinterpret_cast<std::uint64_t *>(address));
    }

    static files::FileName control_name(Context *context) {
        if (const auto known = context->bindings.find(0); known != context->bindings.end()) {
            return known->second.name;
        }
        return catalog::FileAccess<Folder>::name_from_ascii(
            catalog::name_of(context->spec.naming.stem, *context->root_common).text());
    }

    static void copy(File &destination, const File &source, base::ByteCount length) {
        constexpr std::uint64_t window = 64U << 10;
        auto at = base::ByteOffset::zero();
        while (detail::raw(at) < detail::raw(length)) {
            const auto count =
                base::ByteCount::bytes(std::min(window, detail::raw(length) - detail::raw(at)));
            const auto bytes = source.read(at, count);
            if (bytes.size() != detail::raw(count)) {
                throw DatabaseRefused(Refusal::wrong_length);
            }
            destination.write_at(at, bytes);
            at = at + count;
        }
    }

  public:
    class Token {
        friend class PhysicalRecovery;
        Space old_;
        Space candidate_;
        RootSnapshot before_;
        files::PhysicalFile old_physical_;
        files::PhysicalFile candidate_physical_;
        PhysicalRecoveryRecord retiring_;
        PhysicalRecoveryRecord ready_;
        std::array<std::uint8_t, physical_recovery_bytes> retiring_bytes_;
        std::array<std::uint8_t, physical_recovery_bytes> ready_bytes_;
        bool candidate_durable_ = false;
        bool old_retired_ = false;

        Token(Space old, Space candidate, RootSnapshot before, files::PhysicalFile original,
              files::PhysicalFile private_image, PhysicalRecoveryRecord retiring,
              PhysicalRecoveryRecord ready)
            : old_(std::move(old)), candidate_(std::move(candidate)), before_(std::move(before)),
              old_physical_(original), candidate_physical_(private_image),
              retiring_(std::move(retiring)), ready_(std::move(ready)),
              retiring_bytes_(encode_physical_recovery(retiring_, before_.identity().file)),
              ready_bytes_(encode_physical_recovery(ready_, before_.identity().file)) {}

      public:
        Token(const Token &) = delete;
        Token &operator=(const Token &) = delete;
        Token(Token &&) = default;
        Token &operator=(Token &&) = delete;

        const PhysicalRecoveryRecord &retiring() const noexcept {
            return retiring_;
        }

        const PhysicalRecoveryRecord &ready() const noexcept {
            return ready_;
        }

        files::PhysicalFile expected_physical() const noexcept {
            return old_physical_;
        }

        bool candidate_durable() const noexcept {
            return candidate_durable_;
        }

        bool old_retired() const noexcept {
            return old_retired_;
        }

        void make_candidate_durable() {
            PhysicalRecovery::make_candidate_durable(*this);
        }

        void retire_old_durable() {
            PhysicalRecovery::retire_old_durable(*this);
        }

        void write_control_to(File &destination) {
            PhysicalRecovery::write_control_to(*this, destination);
        }

        Space control_space(File &destination) {
            return PhysicalRecovery::control_space(*this, destination);
        }
    };

  private:
    static RootSnapshot check_old(const Token &token) {
        auto *old = token.old_.context_handle();
        if (!old->root_file || old->root_file->physical() != token.old_physical_) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        auto named = old->folder.open(control_name(old), {files::FileAccess::read_only});
        if (named.physical() != token.old_physical_) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        const auto current = token.old_.snapshot();
        if (current.common() != token.before_.common() ||
            current.lineage() != token.before_.lineage() ||
            current.head() != token.before_.head() ||
            (current.physical_recovery() != token.before_.physical_recovery() &&
             current.physical_recovery() != std::optional(token.retiring_))) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        return current;
    }

    static RootSnapshot check_candidate(const Token &token) {
        auto *candidate = token.candidate_.context_handle();
        if (!candidate->root_file ||
            candidate->root_file->physical() != token.candidate_physical_) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        const auto current = token.candidate_.snapshot();
        if (current.common() != token.before_.common() ||
            current.lineage() != token.before_.lineage() || current.head() != token.ready_.head ||
            current.lineage().phase != RootPhase::active) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        return current;
    }

  public:
    static Token prepare(Space old, Space candidate,
                         const generations::Checkpoint &final_checkpoint,
                         catalog::FileId source_certificate, base::Uuid nonce) {
        const auto before = old.snapshot();
        const auto after = candidate.snapshot();
        auto *original = old.context_handle();
        auto *private_image = candidate.context_handle();
        if (!original->root_file || !private_image->root_file || !original->root_mapping ||
            !private_image->root_mapping || original == private_image ||
            original->root_file->physical() == private_image->root_file->physical() ||
            before.common() != after.common() || before.lineage() != after.lineage() ||
            before.capacity() != after.capacity() || before.tier() != after.tier() ||
            before.lineage().phase != RootPhase::active ||
            before.availability() != Availability::rebuilding ||
            after.availability() != Availability::rebuilding ||
            (after.standing() != Standing::current &&
             !(before.physical_recovery() &&
               before.physical_recovery()->phase == PhysicalRecoveryPhase::retiring &&
               after.physical_recovery() == before.physical_recovery())) ||
            final_checkpoint.address() != after.head().address ||
            final_checkpoint.generation() != after.head().generation || nonce.is_nil() ||
            source_certificate.uuid().is_nil()) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        auto revision = before.physical_recovery() ? before.physical_recovery()->revision.next()
                                                   : PhysicalRecoveryRevision::first();
        if (before.physical_recovery() &&
            before.physical_recovery()->phase == PhysicalRecoveryPhase::retiring) {
            const auto &previous = *before.physical_recovery();
            if (previous.checkpoint != final_checkpoint ||
                previous.head.anchor != after.head().anchor) {
                throw DatabaseRefused(Refusal::activation_changed);
            }
            if (previous.nonce == nonce) {
                if (previous.source_certificate != source_certificate ||
                    previous.head != after.head()) {
                    throw DatabaseRefused(Refusal::activation_changed);
                }
                revision = previous.revision;
            }
        } else if (before.standing() != Standing::current) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        PhysicalRecoveryRecord retiring{revision,
                                        PhysicalRecoveryPhase::retiring,
                                        nonce,
                                        source_certificate,
                                        final_checkpoint,
                                        after.head()};
        auto ready = retiring;
        ready.revision = ready.revision.next();
        ready.phase = PhysicalRecoveryPhase::ready;
        Token result(old, candidate, before, original->root_file->physical(),
                     private_image->root_file->physical(), retiring, ready);
        static_cast<void>(check_old(result));
        return result;
    }

    static void make_candidate_durable(Token &token) {
        static_cast<void>(check_old(token));
        static_cast<void>(check_candidate(token));
        token.candidate_durable_ = false;
        auto *candidate = token.candidate_.context_handle();
        for (const auto &segment : candidate->owned) {
            if (segment->has_seal() && segment->admitted.load(std::memory_order_acquire)) {
                continue;
            }
            if (segment->mapping) {
                segment->mapping->make_durable(base::ByteOffset::zero(),
                                               segment->mapping->length());
            }
        }
        word(candidate, detail::ready_offset)
            .store(generations::detail::wire(1), std::memory_order_release);
        word(candidate, detail::replaced_offset).store(0, std::memory_order_release);
        candidate->root_mapping->make_durable(base::ByteOffset::zero(),
                                              candidate->root_mapping->length());
        const auto head = detail::encode_head(token.ready_.head, token.before_.identity().file);
        for (const auto offset : detail::head_offsets) {
            candidate->root_file->write_at(base::ByteOffset::at(offset), head);
        }
        token.candidate_.record_boot();
        const auto slot =
            physical_recovery_offsets[detail::physical_recovery_index(token.ready_.revision)];
        candidate->root_file->write_at(base::ByteOffset::at(slot), token.ready_bytes_);
        candidate->root_file->sync();
        const auto current = check_candidate(token);
        if (current.physical_recovery() != std::optional(token.ready_) ||
            current.availability() != Availability::ready ||
            current.standing() != Standing::current || token.candidate_.trust() != Trust::trusted) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        token.candidate_durable_ = true;
    }

    static void retire_old_durable(Token &token) {
        if (!token.candidate_durable_) {
            throw DatabaseRefused(Refusal::activation_not_durable);
        }
        static_cast<void>(check_candidate(token));
        static_cast<void>(check_old(token));
        token.old_retired_ = false;
        auto *old = token.old_.context_handle();
        auto file = old->folder.open(control_name(old), {files::FileAccess::read_write});
        if (file.physical() != token.old_physical_) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        const auto slot =
            physical_recovery_offsets[detail::physical_recovery_index(token.retiring_.revision)];
        // Detective evidence is durable first; a crash may otherwise persist
        // revocation words without explaining the same-set physical retirement.
        file.write_at(base::ByteOffset::at(slot), token.retiring_bytes_);
        file.sync();
        std::memcpy(old->root_mapping->base() + slot, token.retiring_bytes_.data(),
                    token.retiring_bytes_.size());
        word(old, detail::ready_offset).store(0, std::memory_order_release);
        word(old, detail::replaced_offset)
            .store(generations::detail::wire(1), std::memory_order_release);
        old->root_mapping->make_durable(old->root_layout->kind.from +
                                            base::ByteCount::bytes(detail::replaced_offset),
                                        base::ByteCount::bytes(16));
        // Repeat exact metadata after the mapped barrier: file writes and
        // mapped writes are not assumed to supply a coherent live interface.
        file.write_at(base::ByteOffset::at(slot), token.retiring_bytes_);
        base::Bytes flags(16, 0);
        detail::put(flags, 0, 1);
        file.write_at(old->root_layout->kind.from + base::ByteCount::bytes(detail::replaced_offset),
                      flags);
        file.sync();
        const auto retired = check_old(token);
        if (retired.physical_recovery() != std::optional(token.retiring_) ||
            retired.availability() != Availability::rebuilding ||
            retired.standing() != Standing::replaced) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        token.old_retired_ = true;
    }

    static void write_control_to(Token &token, File &destination) {
        if (!token.candidate_durable_ || !token.old_retired_) {
            throw DatabaseRefused(Refusal::activation_not_durable);
        }
        static_cast<void>(check_old(token));
        const auto current = check_candidate(token);
        if (current.physical_recovery() != std::optional(token.ready_) ||
            current.availability() != Availability::ready) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        auto *candidate = token.candidate_.context_handle();
        destination.allocate(candidate->root_file->length());
        copy(destination, *candidate->root_file, candidate->root_file->length());
    }

    static Space control_space(Token &token, File &destination) {
        if (!token.candidate_durable_ || !token.old_retired_) {
            throw DatabaseRefused(Refusal::activation_not_durable);
        }
        auto *image = token.candidate_.context_handle();
        auto context = std::make_shared<Context>(token.old_.context_handle()->folder, image->spec,
                                                 Access::rebuilding, image->boot, image->uuids);
        context->root_common = image->root_common;
        context->root_layout = image->root_layout;
        context->root_file.emplace(destination.pin());
        context->root_mapping.emplace(Mapping::map(
            *context->root_file, base::Alignment::bytes(detail::slice_bytes),
            files::MappingAccess::read_write,
            files::AddressLimit::below(reinterpret_cast<const void *>(detail::address_end))));
        context->root_registration = std::make_unique<detail::AddressRegistration>();
        auto &registration = *context->root_registration;
        registration.context = context.get();
        registration.binding = &Space::binding_tag_;
        registration.number = SegmentNumber::control();
        registration.base = context->root_mapping->base();
        registration.capacity = detail::raw(context->root_mapping->length());
        registration.end.store(registration.capacity, std::memory_order_relaxed);
        Registry::install(registration);
        context->bases[0].store(registration.base, std::memory_order_release);
        context->bindings.emplace(
            std::uint16_t{0}, typename Space::FileBinding{control_name(token.old_.context_handle()),
                                                          context->root_file->physical(),
                                                          context->root_common->file});
        context->frontier.store(detail::raw(token.ready_.checkpoint.allocation_mark().segment()),
                                std::memory_order_relaxed);
        catalog::Catalog<catalog::CatalogTraits<Folder>> catalog(context->folder, kind_readers());
        const auto inventory = catalog.scan();
        const auto *database = inventory.database(context->spec.naming.handle.database);
        if (!database) {
            throw DatabaseRefused(Refusal::missing);
        }
        for (const auto &observed : database->segments(context->spec.naming.handle.unit)) {
            if (observed.header.coordinates.working_set() != context->spec.set) {
                continue;
            }
            auto found = catalog.lookup(inventory, observed.header.database, observed.header.file);
            if (found.state != catalog::LookupState::found || !found.metadata) {
                throw DatabaseRefused(Refusal::activation_changed);
            }
            const auto number = observed.header.coordinates.segment_number();
            if (!number || detail::raw(*number) > std::numeric_limits<std::uint16_t>::max()) {
                throw DatabaseRefused(Refusal::damaged);
            }
            context->bindings.emplace(static_cast<std::uint16_t>(detail::raw(*number)),
                                      typename Space::FileBinding{observed.name, observed.physical,
                                                                  observed.header.file});
        }
        Space result(context);
        const auto captured = result.snapshot();
        if (captured.common() != token.before_.common() ||
            captured.lineage() != token.before_.lineage() ||
            captured.physical_recovery() != std::optional(token.ready_) ||
            captured.head() != token.ready_.head ||
            captured.availability() != Availability::ready ||
            captured.standing() != Standing::current ||
            generations::Snapshot<Space>::candidate(result).checkpoint() !=
                token.ready_.checkpoint) {
            throw DatabaseRefused(Refusal::activation_changed);
        }
        return result;
    }
};
} // namespace gyldan::mapped
