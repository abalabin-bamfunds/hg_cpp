#pragma once

#include <hg/allocator.hpp>
#include <hg/browser/browser_types.hpp>
#include <hg/browser/export.hpp>
#include <hg/scalar/bytes_builder.hpp>
#include <hg/scalar/string_builder.hpp>
#include <hg/scalar/value.hpp>

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <variant>
#include <vector>

namespace hg::browser {

struct BrowserLimits {
    std::size_t max_values{4096};
    std::size_t max_retained_capacity{64 * 1024 * 1024};
    std::size_t max_unreleased_cycles{64};
    std::size_t max_unreleased_frame_bytes{32 * 1024 * 1024};
};

class HG_BROWSER_EXPORT BrowserAllocationResource final : public std::pmr::memory_resource,
                                                         public std::enable_shared_from_this<BrowserAllocationResource> {
  public:
    BrowserAllocationResource(std::shared_ptr<std::pmr::memory_resource> upstream, std::size_t capacity_limit);

    std::size_t allocated_capacity() const noexcept { return allocated_capacity_.load(std::memory_order_relaxed); }
    std::size_t capacity_limit() const noexcept { return capacity_limit_; }

  private:
    struct AllocationHeader {
        std::shared_ptr<BrowserAllocationResource> owner;
        void *upstream_pointer;
        std::size_t upstream_size;
        std::size_t upstream_alignment;
    };

    void *do_allocate(std::size_t bytes, std::size_t alignment) override;
    void do_deallocate(void *pointer, std::size_t bytes, std::size_t alignment) noexcept override;
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }

    std::shared_ptr<std::pmr::memory_resource> upstream_;
    const std::size_t capacity_limit_;
    std::atomic_size_t allocated_capacity_{};
};

struct BrowserWritableBytes {
    BrowserValueHandle handle;
    std::span<std::byte> bytes;
};

struct BrowserWritableString {
    BrowserValueHandle handle;
    std::span<char> bytes;
};

class BrowserValues {
  public:
    BrowserValues(std::shared_ptr<const void> lifetime, std::shared_ptr<BrowserAllocationResource> memory,
                  std::size_t max_values = BrowserLimits{}.max_values);
    BrowserValues(const BrowserValues &) = delete;
    BrowserValues &operator=(const BrowserValues &) = delete;

    BrowserValueHandle retain(Scalar<> value);
    BrowserValueHandle retain(ScalarValue<> value);
    BrowserValueHandle retain_borrowed(Scalar<> value, std::shared_ptr<const void> owner);
    Scalar<> get(BrowserValueHandle handle) const;
    BrowserWritableBytes reserve_bytes(std::size_t capacity);
    BrowserWritableString reserve_string(std::size_t capacity);
    BrowserValueHandle seal_bytes(BrowserValueHandle handle, std::size_t length);
    BrowserValueHandle seal_string(BrowserValueHandle handle, std::size_t length);
    bool valid(BrowserValueHandle handle) const noexcept;
    bool release(BrowserValueHandle handle) noexcept;

    std::size_t retained_capacity() const noexcept { return memory_resource_->allocated_capacity(); }
    std::size_t value_count() const noexcept { return active_values_; }
    std::size_t capacity_limit() const noexcept { return memory_resource_->capacity_limit(); }

  private:
    enum class State : std::uint8_t { free, bytes, string, sealed };
    struct Slot {
        State state{State::free};
        struct BorrowedScalar {
            Scalar<> value;
            std::shared_ptr<const void> owner;
        };
        std::variant<std::monostate, BytesBuilder, StringBuilder, ScalarValue<>, ScalarValue<bytes>,
                     ScalarValue<string>, BorrowedScalar> value;
    };

    BrowserValueHandle reserve_slot(State state);
    Slot &slot(BrowserValueHandle handle);
    const Slot &slot(BrowserValueHandle handle) const;
    std::shared_ptr<const void> lifetime_;
    std::shared_ptr<BrowserAllocationResource> memory_resource_;
    allocator memory_;
    std::size_t max_values_;
    std::vector<std::unique_ptr<Slot>> slots_;
    std::vector<std::uint32_t> free_slots_;
    std::size_t active_values_{};
};

} // namespace hg::browser
