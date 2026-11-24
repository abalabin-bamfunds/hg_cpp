#pragma once

#include <hg/allocator.hpp>
#include <hg/scalar/details/shared_storage.hpp>

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <string_view>

namespace hg {

struct string;
class ScalarData;
template <typename T> class ScalarValue;
class StringBuilder;

namespace details {

class ScalarAllocationPool;

// Shared immutable UTF-8 bytes used by the built-in string scalar.
class StringStorage {
  public:
    StringStorage(const StringStorage &) = delete;
    StringStorage &operator=(const StringStorage &) = delete;

    [[nodiscard]] static StringStorage *copy(std::string_view value, allocator &memory);
    [[nodiscard]] static StringStorage *copy(std::string_view value);
    [[nodiscard]] static StringStorage *from(const ScalarData &value) noexcept;

    std::string_view value() const noexcept;
    const char *data() const noexcept;
    std::size_t size() const noexcept { return length_; }
    std::size_t capacity() const noexcept { return capacity_; }
    SharedStorageLifetime &lifetime() noexcept { return lifetime_; }
    void release() noexcept;

  private:
    friend class ::hg::StringBuilder;

    StringStorage(std::pmr::memory_resource &memory, ScalarAllocationPool *owner, std::size_t length,
                  std::size_t capacity) noexcept;

    [[nodiscard]] static StringStorage *create_builder(std::size_t capacity, allocator &memory);
    [[nodiscard]] static StringStorage *grow(StringStorage &source, std::size_t capacity);
    [[nodiscard]] static StringStorage *allocate(std::size_t length, std::size_t capacity, allocator &memory,
                                                 ScalarAllocationPool *owner);
    static void deallocate(StringStorage *storage) noexcept;
    char *mutable_data() noexcept;
    void set_size(std::size_t size);

    SharedStorageLifetime lifetime_;
    std::pmr::memory_resource *memory_;
    ScalarAllocationPool *owner_;
    std::uint32_t length_;
    std::uint32_t capacity_;
};

} // namespace details
} // namespace hg
