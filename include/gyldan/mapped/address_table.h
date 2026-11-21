#pragma once
#include <array>
#include <atomic>
#include <mutex>
#include <gyldan/mapped/types.h>

namespace gyldan::mapped::detail {
static_assert(sizeof(void *) == 8);
static_assert(std::atomic_ref<std::uintptr_t>::is_always_lock_free);
static_assert(std::atomic<std::uintptr_t *>::is_always_lock_free);

struct AddressRegistration {
    void *context;
    const void *binding;
    SegmentNumber number = SegmentNumber::control();
    std::byte *base;
    std::uint64_t capacity;
    std::atomic<std::uint64_t> end;
};

// The probe's direct 4 MiB lookup. Entry storage comes from Files, held by owner nodes that
// are never freed.
// The 2^26 slice entries are held in 64 KiB leaves of 8192 entries, each covering
// 32 GiB of addresses, named by a constant-initialised top array. install() reserves
// every leaf a registration needs before it publishes any entry; a leaf is never freed,
// so lock-free readers never see one released. An address without a leaf finds nothing.
// Registry mutation is serialized; admitted reads perform no allocation/OS call.
template <class Reservation> class AddressTable {
    static constexpr auto entries = address_end / slice_bytes;
    static constexpr std::uint64_t leaf_entries = std::uint64_t{1} << 13;
    static constexpr auto leaf_count = entries / leaf_entries;
    static_assert(entries % leaf_entries == 0);

    // Owns one leaf's storage. Owners are never freed; the list keeps them reachable.
    struct Leaf {
        Reservation memory;
        Leaf *next;
    };

    inline static constinit std::array<std::atomic<std::uintptr_t *>, leaf_count> top_{};
    inline static std::mutex mutex_;
    inline static constinit Leaf *leaves_ = nullptr;

    // Requires mutex_.
    static void reserve_leaf(std::uint64_t leaf) {
        if (top_[leaf].load(std::memory_order_relaxed)) {
            return;
        }
        leaves_ = new Leaf{
            Reservation::reserve(base::ByteCount::bytes(leaf_entries * sizeof(std::uintptr_t))),
            leaves_};
        top_[leaf].store(reinterpret_cast<std::uintptr_t *>(leaves_->memory.base()),
                         std::memory_order_release);
    }

  public:
    static AddressRegistration *find(const void *address) noexcept {
        const auto at = reinterpret_cast<std::uintptr_t>(address);
        if (at >= address_end) {
            return nullptr;
        }
        const auto slice = at >> 22;
        auto *leaf = top_[slice / leaf_entries].load(std::memory_order_acquire);
        if (!leaf) {
            return nullptr;
        }
        auto *found = reinterpret_cast<AddressRegistration *>(
            std::atomic_ref<std::uintptr_t>(leaf[slice % leaf_entries])
                .load(std::memory_order_acquire));
        if (!found || at - reinterpret_cast<std::uintptr_t>(found->base) >= found->capacity) {
            return nullptr;
        }
        return found;
    }

    static void install(AddressRegistration &record) {
        std::lock_guard guard(mutex_);
        const auto first = reinterpret_cast<std::uintptr_t>(record.base) >> 22;
        const auto count = (record.capacity + slice_bytes - 1) / slice_bytes;
        for (std::uint64_t i = 0; i < count; ++i) {
            reserve_leaf((first + i) / leaf_entries);
        }
        for (std::uint64_t i = 0; i < count; ++i) {
            const auto slice = first + i;
            auto *leaf = top_[slice / leaf_entries].load(std::memory_order_relaxed);
            std::atomic_ref<std::uintptr_t>(leaf[slice % leaf_entries])
                .store(reinterpret_cast<std::uintptr_t>(&record), std::memory_order_release);
        }
    }

    static void remove(AddressRegistration &record) noexcept {
        const auto first = reinterpret_cast<std::uintptr_t>(record.base) >> 22;
        const auto count = (record.capacity + slice_bytes - 1) / slice_bytes;
        for (std::uint64_t i = 0; i < count; ++i) {
            const auto slice = first + i;
            auto *leaf = top_[slice / leaf_entries].load(std::memory_order_acquire);
            if (!leaf) {
                continue;
            }
            std::atomic_ref<std::uintptr_t>(leaf[slice % leaf_entries])
                .store(0, std::memory_order_release);
        }
    }
};
} // namespace gyldan::mapped::detail
