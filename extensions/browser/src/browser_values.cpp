#include <hg/browser/browser_values.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace hg::browser {

namespace {

bool valid_utf8(std::span<const char> bytes) noexcept {
    auto position = std::size_t{};
    while (position < bytes.size()) {
        const auto first = static_cast<unsigned char>(bytes[position]);
        if (first <= 0x7f) {
            ++position;
            continue;
        }
        if (first < 0xc2 || first > 0xf4) {
            return false;
        }

        const auto length = first <= 0xdf ? std::size_t{2} : first <= 0xef ? std::size_t{3} : std::size_t{4};
        if (length > bytes.size() - position) {
            return false;
        }
        for (auto offset = std::size_t{1}; offset < length; ++offset) {
            const auto next = static_cast<unsigned char>(bytes[position + offset]);
            if (next < 0x80 || next > 0xbf) {
                return false;
            }
            if (offset == 1 && ((first == 0xe0 && next < 0xa0) || (first == 0xed && next > 0x9f) ||
                                (first == 0xf0 && next < 0x90) || (first == 0xf4 && next > 0x8f))) {
                return false;
            }
        }
        position += length;
    }
    return true;
}

} // namespace

BrowserAllocationResource::BrowserAllocationResource(std::shared_ptr<std::pmr::memory_resource> upstream,
                                                     std::size_t capacity_limit)
    : upstream_{std::move(upstream)}, capacity_limit_{capacity_limit} {
    if (upstream_ == nullptr) {
        throw std::invalid_argument{"browser allocation resource requires an upstream resource"};
    }
}

void *BrowserAllocationResource::do_allocate(std::size_t bytes, std::size_t alignment) {
    const auto allocation_alignment = std::max(alignment, alignof(AllocationHeader));
    const auto payload_size = std::max(bytes, std::size_t{1});
    if (allocation_alignment - 1 > std::numeric_limits<std::size_t>::max() - sizeof(AllocationHeader) ||
        payload_size > std::numeric_limits<std::size_t>::max() - sizeof(AllocationHeader) -
                           (allocation_alignment - 1)) {
        throw std::bad_alloc{};
    }
    const auto allocation_size = sizeof(AllocationHeader) + (allocation_alignment - 1) + payload_size;

    auto allocated = allocated_capacity_.load(std::memory_order_relaxed);
    while (true) {
        if (allocation_size > capacity_limit_ - allocated) {
            throw std::bad_alloc{};
        }
        if (allocated_capacity_.compare_exchange_weak(allocated, allocated + allocation_size,
                                                      std::memory_order_relaxed)) {
            break;
        }
    }

    void *allocation{};
    try {
        allocation = upstream_->allocate(allocation_size, allocation_alignment);
    } catch (...) {
        allocated_capacity_.fetch_sub(allocation_size, std::memory_order_relaxed);
        throw;
    }

    void *aligned = static_cast<std::byte *>(allocation) + sizeof(AllocationHeader);
    auto available = allocation_size - sizeof(AllocationHeader);
    if (std::align(allocation_alignment, payload_size, aligned, available) == nullptr) {
        upstream_->deallocate(allocation, allocation_size, allocation_alignment);
        allocated_capacity_.fetch_sub(allocation_size, std::memory_order_relaxed);
        throw std::bad_alloc{};
    }

    auto owner = weak_from_this().lock();
    if (owner == nullptr) {
        upstream_->deallocate(allocation, allocation_size, allocation_alignment);
        allocated_capacity_.fetch_sub(allocation_size, std::memory_order_relaxed);
        throw std::logic_error{"browser allocation resource must have shared ownership"};
    }
    auto *user_pointer = static_cast<std::byte *>(aligned);
    auto *header = reinterpret_cast<AllocationHeader *>(user_pointer - sizeof(AllocationHeader));
    std::construct_at(header, AllocationHeader{std::move(owner), allocation, allocation_size, allocation_alignment});
    return user_pointer;
}

void BrowserAllocationResource::do_deallocate(void *pointer, std::size_t, std::size_t) noexcept {
    auto *header = reinterpret_cast<AllocationHeader *>(static_cast<std::byte *>(pointer) - sizeof(AllocationHeader));
    auto owner = std::move(header->owner);
    const auto upstream_pointer = header->upstream_pointer;
    const auto upstream_size = header->upstream_size;
    const auto upstream_alignment = header->upstream_alignment;
    std::destroy_at(header);
    owner->upstream_->deallocate(upstream_pointer, upstream_size, upstream_alignment);
    owner->allocated_capacity_.fetch_sub(upstream_size, std::memory_order_relaxed);
}

BrowserValues::BrowserValues(std::shared_ptr<const void> lifetime,
                             std::shared_ptr<BrowserAllocationResource> memory, std::size_t max_values)
    : lifetime_{std::move(lifetime)}, memory_resource_{std::move(memory)},
      memory_{memory_resource_ == nullptr ? allocator{} : allocator{*memory_resource_}}, max_values_{max_values} {
    if (lifetime_ == nullptr || memory_resource_ == nullptr) {
        throw std::invalid_argument{"browser values require a lifetime owner and allocation resource"};
    }
}

BrowserValueHandle BrowserValues::retain(Scalar<> value) {
    return retain(ScalarValue<>{value, memory_});
}

BrowserValueHandle BrowserValues::retain(ScalarValue<> value) {
    const auto handle = reserve_slot(State::sealed);
    try {
        slot(handle).value.emplace<ScalarValue<>>(std::move(value));
    } catch (...) {
        static_cast<void>(release(handle));
        throw;
    }
    return handle;
}

BrowserValueHandle BrowserValues::retain_borrowed(Scalar<> value, std::shared_ptr<const void> owner) {
    if (owner == nullptr) {
        throw std::invalid_argument{"browser borrowed value requires an owner"};
    }
    const auto handle = reserve_slot(State::sealed);
    try {
        slot(handle).value.emplace<Slot::BorrowedScalar>(Slot::BorrowedScalar{value, std::move(owner)});
    } catch (...) {
        static_cast<void>(release(handle));
        throw;
    }
    return handle;
}

Scalar<> BrowserValues::get(BrowserValueHandle handle) const {
    const auto &stored = slot(handle);
    if (stored.state != State::sealed) {
        throw std::logic_error{"browser value handle does not refer to a sealed value"};
    }
    return std::visit(
        [](const auto &value) -> Scalar<> {
            using Value = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::same_as<Value, ScalarValue<>> || std::same_as<Value, ScalarValue<bytes>> ||
                          std::same_as<Value, ScalarValue<string>>) {
                return Scalar<>::from(value);
            } else if constexpr (std::same_as<Value, Slot::BorrowedScalar>) {
                return value.value;
            } else {
                throw std::logic_error{"browser value slot has no sealed scalar"};
            }
        },
        stored.value);
}

BrowserWritableBytes BrowserValues::reserve_bytes(std::size_t capacity) {
    const auto handle = reserve_slot(State::bytes);
    try {
        auto builder = BytesBuilder{memory_, std::max(capacity, std::size_t{1})};
        auto &stored = slot(handle);
        stored.value.emplace<BytesBuilder>(std::move(builder));
        return {handle, std::get<BytesBuilder>(stored.value).writable_tail()};
    } catch (...) {
        static_cast<void>(release(handle));
        throw;
    }
}

BrowserWritableString BrowserValues::reserve_string(std::size_t capacity) {
    const auto handle = reserve_slot(State::string);
    try {
        auto builder = StringBuilder{memory_, std::max(capacity, std::size_t{1})};
        auto &stored = slot(handle);
        stored.value.emplace<StringBuilder>(std::move(builder));
        return {handle, std::get<StringBuilder>(stored.value).writable_tail()};
    } catch (...) {
        static_cast<void>(release(handle));
        throw;
    }
}

BrowserValueHandle BrowserValues::seal_bytes(BrowserValueHandle handle, std::size_t length) {
    auto &stored = slot(handle);
    if (stored.state != State::bytes) {
        throw std::logic_error{"browser byte handle is not writable"};
    }
    auto &builder = std::get<BytesBuilder>(stored.value);
    if (length > builder.writable_tail().size()) {
        throw std::length_error{"browser byte value exceeds its reservation"};
    }
    builder.commit(length);
    auto value = std::move(builder).finish();
    stored.value.emplace<ScalarValue<bytes>>(std::move(value));
    stored.state = State::sealed;
    return handle;
}

BrowserValueHandle BrowserValues::seal_string(BrowserValueHandle handle, std::size_t length) {
    auto &stored = slot(handle);
    if (stored.state != State::string) {
        throw std::logic_error{"browser string handle is not writable"};
    }
    auto &builder = std::get<StringBuilder>(stored.value);
    const auto tail = builder.writable_tail();
    if (length > tail.size()) {
        throw std::length_error{"browser string value exceeds its reservation"};
    }
    if (!valid_utf8(tail.first(length))) {
        throw std::invalid_argument{"browser string value is not valid UTF-8"};
    }
    builder.commit(length);
    auto value = std::move(builder).finish();
    stored.value.emplace<ScalarValue<string>>(std::move(value));
    stored.state = State::sealed;
    return handle;
}

bool BrowserValues::release(BrowserValueHandle handle) noexcept {
    if (handle.slot >= slots_.size()) {
        return false;
    }
    auto &stored = *slots_[handle.slot];
    if (stored.state == State::free) {
        return false;
    }

    stored.value.emplace<std::monostate>();
    stored.state = State::free;
    free_slots_.push_back(handle.slot);
    --active_values_;
    return true;
}

bool BrowserValues::valid(BrowserValueHandle handle) const noexcept {
    return handle.slot < slots_.size() && slots_[handle.slot]->state == State::sealed;
}

BrowserValueHandle BrowserValues::reserve_slot(State state) {
    if (active_values_ >= max_values_) {
        throw std::length_error{"browser value count limit was reached"};
    }

    std::uint32_t index{};
    if (!free_slots_.empty()) {
        index = free_slots_.back();
        free_slots_.pop_back();
    } else {
        if (slots_.size() >= std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error{"browser value handle space was exhausted"};
        }
        const auto required_capacity = slots_.size() + 1;
        if (free_slots_.capacity() < required_capacity) {
            const auto current_capacity = free_slots_.capacity();
            const auto maximum_capacity = static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());
            auto grown_capacity = std::size_t{1};
            if (current_capacity != 0) {
                grown_capacity = current_capacity > maximum_capacity - current_capacity
                                     ? maximum_capacity
                                     : current_capacity * 2;
            }
            free_slots_.reserve(std::max(required_capacity, grown_capacity));
        }
        slots_.push_back(std::make_unique<Slot>());
        index = static_cast<std::uint32_t>(slots_.size() - 1);
    }

    auto &stored = *slots_[index];
    stored.state = state;
    ++active_values_;
    return {index};
}

BrowserValues::Slot &BrowserValues::slot(BrowserValueHandle handle) {
    if (handle.slot >= slots_.size()) {
        throw std::out_of_range{"browser value handle slot is out of range"};
    }
    auto &stored = *slots_[handle.slot];
    if (stored.state == State::free) {
        throw std::invalid_argument{"browser value has been released"};
    }
    return stored;
}

const BrowserValues::Slot &BrowserValues::slot(BrowserValueHandle handle) const {
    if (handle.slot >= slots_.size()) {
        throw std::out_of_range{"browser value handle slot is out of range"};
    }
    const auto &stored = *slots_[handle.slot];
    if (stored.state == State::free) {
        throw std::invalid_argument{"browser value has been released"};
    }
    return stored;
}

} // namespace hg::browser
