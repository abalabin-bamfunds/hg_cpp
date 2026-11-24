#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace hg {
class ScalarRuntimeType;
}

namespace hg::details {

struct SharedStorageFinalReleaseHook {
    using Callback = void (*)(void *context, const void *storage) noexcept;

    Callback callback;
    void *context;
};

class SharedStorageLifetime;

struct SharedStorageView {
    const void *identity{};
    SharedStorageLifetime *lifetime{};
    const ::hg::ScalarRuntimeType *runtime_type{};
    std::uintptr_t data{};

    explicit operator bool() const noexcept { return identity != nullptr; }
};

// Owns the reference state shared by native storage with runtime-owned destruction.
class SharedStorageLifetime {
  public:
    SharedStorageLifetime(const SharedStorageLifetime &) = delete;
    SharedStorageLifetime &operator=(const SharedStorageLifetime &) = delete;

    SharedStorageLifetime() noexcept = default;

    // The hook must remain valid through its callback. Returns the installed record on collision.
    [[nodiscard]] SharedStorageFinalReleaseHook *
    install_final_release_hook(SharedStorageFinalReleaseHook *hook) noexcept {
        auto *installed = static_cast<SharedStorageFinalReleaseHook *>(nullptr);
        if (final_release_hook_.compare_exchange_strong(installed, hook, std::memory_order_release,
                                                        std::memory_order_acquire)) {
            return hook;
        }
        return installed;
    }

    // The returned hook remains valid while this storage has a retained owner.
    SharedStorageFinalReleaseHook *final_release_hook() const noexcept {
        return final_release_hook_.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool try_retain() noexcept {
        auto count = references_.load(std::memory_order_acquire);
        while (count != 0) {
            if (references_.compare_exchange_weak(count, count + 1, std::memory_order_acquire,
                                                  std::memory_order_relaxed)) {
                return true;
            }
        }
        return false;
    }

    void retain() noexcept {
        references_.fetch_add(1, std::memory_order_relaxed);
    }

    bool is_unique() const noexcept {
        return references_.load(std::memory_order_acquire) == 1 &&
               final_release_hook_.load(std::memory_order_acquire) == nullptr;
    }

    [[nodiscard]] bool release(const void *storage) noexcept {
        if (references_.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            return false;
        }

        if (const auto *hook = final_release_hook_.load(std::memory_order_acquire); hook != nullptr) {
            // A callback may destroy its record, so do not access the hook afterward.
            hook->callback(hook->context, storage);
        }
        return true;
    }

  private:
    std::atomic_size_t references_{1};
    std::atomic<SharedStorageFinalReleaseHook *> final_release_hook_{};
};

} // namespace hg::details
