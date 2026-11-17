#pragma once
#include <mutex>
#include <gyldan/mapped/types.h>

namespace gyldan::mapped::detail {
static_assert(sizeof(void *) == 8);
static_assert(std::atomic_ref<std::uintptr_t>::is_always_lock_free);

struct AddressRegistration {
    void *context;
    const void *binding;
    SegmentNumber number = SegmentNumber::control();
    std::byte *base;
    std::uint64_t capacity;
    std::atomic<std::uint64_t> end;
};

// The probe's direct 4 MiB lookup, with storage supplied entirely by Files.
// Registry mutation is serialized; admitted reads perform no allocation/OS call.
template <class Reservation> class AddressTable {
    inline static std::atomic<std::uintptr_t *> table_{nullptr};
    inline static std::mutex mutex_;
    inline static std::optional<Reservation> memory_;
    static constexpr auto entries = address_end / slice_bytes;

  public:
    static AddressRegistration *find(const void *address) noexcept {
        const auto at = reinterpret_cast<std::uintptr_t>(address);
        auto *table = table_.load(std::memory_order_acquire);
        if (!table || at >= address_end) {
            return nullptr;
        }
        auto *found = reinterpret_cast<AddressRegistration *>(
            std::atomic_ref<std::uintptr_t>(table[at >> 22]).load(std::memory_order_acquire));
        if (!found || at - reinterpret_cast<std::uintptr_t>(found->base) >= found->capacity) {
            return nullptr;
        }
        return found;
    }

    static void install(AddressRegistration &record) {
        std::lock_guard guard(mutex_);
        if (!memory_) {
            memory_.emplace(
                Reservation::reserve(base::ByteCount::bytes(entries * sizeof(std::uintptr_t))));
            table_.store(reinterpret_cast<std::uintptr_t *>(memory_->base()),
                         std::memory_order_release);
        }
        auto *table = table_.load(std::memory_order_relaxed);
        const auto first = reinterpret_cast<std::uintptr_t>(record.base) >> 22;
        const auto count = (record.capacity + slice_bytes - 1) / slice_bytes;
        for (std::uint64_t i = 0; i < count; ++i) {
            std::atomic_ref<std::uintptr_t>(table[first + i])
                .store(reinterpret_cast<std::uintptr_t>(&record), std::memory_order_release);
        }
    }

    static void remove(AddressRegistration &record) noexcept {
        auto *table = table_.load(std::memory_order_acquire);
        if (!table) {
            return;
        }
        const auto first = reinterpret_cast<std::uintptr_t>(record.base) >> 22;
        const auto count = (record.capacity + slice_bytes - 1) / slice_bytes;
        for (std::uint64_t i = 0; i < count; ++i) {
            std::atomic_ref<std::uintptr_t>(table[first + i]).store(0, std::memory_order_release);
        }
    }
};
} // namespace gyldan::mapped::detail
