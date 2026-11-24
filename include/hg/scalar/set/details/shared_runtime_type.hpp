#pragma once

#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/details/shared_storage.hpp>
#include <hg/scalar/set/details/storage.hpp>
#include <hg/scalar/set/runtime_type.hpp>
#include <hg/util/runtime_bunch.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/tagged_ptr.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <memory_resource>
#include <stdexcept>

namespace hg::details {

struct SharedSetStorage {
    explicit SharedSetStorage(ScalarAllocationPool &allocation_pool) noexcept;
    explicit SharedSetStorage(std::pmr::memory_resource &memory) noexcept;

    allocator memory() const noexcept {
        if (auto *allocation_pool = pool()) {
            return allocation_pool->memory();
        }
        return allocator{*allocation_owner.get<std::pmr::memory_resource>()};
    }

    ScalarAllocationPool *pool() const noexcept { return allocation_owner.get<ScalarAllocationPool>(); }

    scalar_set_storage items;
    SharedStorageLifetime lifetime;
    util::variant_ptr<ScalarAllocationPool, std::pmr::memory_resource> allocation_owner;
};

class SharedSetRuntimeType : public ScalarSetRuntimeType {
  public:
    explicit SharedSetRuntimeType(const ScalarType &type);
    ~SharedSetRuntimeType() override;

    void initialize_item_runtime_type(const ScalarRuntimeType &item) noexcept;
    const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &) const override;
    const ScalarRuntimeType &runtime_type_for_mutation() const override;
    const void *view_storage(const ScalarData &value) const noexcept override;
    ScalarData borrow_view(const void *value) const noexcept override;
    SharedStorageView shared_storage(const ScalarData &value) const noexcept override;

    void construct_initial_value(void *destination) const noexcept override;
    void construct_from_value(void *destination, const void *value, allocator &memory) const override;
    void do_construct_from_input(void *destination, const ScalarData &value, allocator &memory) const override;
    void copy_construct(void *destination, const void *source, allocator &memory) const override;
    void do_assign_from_input(void *destination, const ScalarData &value) const override;
    bool assign_with(void *destination, ScalarConstruction construction, bool suppress_equal) const override;
    bool try_assign_from_owned(void *destination, void *source, allocator &source_memory,
                               allocator &destination_memory) const noexcept override;
    std::size_t hash(ScalarDataMode mode, std::uintptr_t data) const override;
    bool equals(ScalarDataMode mode, std::uintptr_t data, const ScalarData &other) const override;
    std::size_t hash(const void *value) const override;
    bool equals(const void *value, const ScalarData &other) const override;
    bool equals_same_type(const void *value, const ScalarData &other) const override;
    void destroy(void *value, allocator &memory) const noexcept override;
    std::size_t item_count(const void *value) const noexcept override;
    bool contains(const void *value, const ScalarData &item) const override;
    void for_each(const void *value, void *context, ItemFunction function) const override;
    bool insert(void *value, const ScalarData &item, allocator &memory) const override;
    bool insert_with(void *value, allocator &memory, ScalarConstruction construction) const override;
    bool erase(void *value, const ScalarData &item, allocator &memory) const override;
    void clear(void *value, allocator &memory) const noexcept override;
    const ScalarRuntimeType *retain_shared(const ScalarData &value, std::uintptr_t &data) const noexcept override;
    void release_shared(std::uintptr_t data) const noexcept override;

    template <typename LayoutSupplier, typename ItemConstructor, typename Hash, typename Equal>
    void construct_items_with_layout(void *destination, allocator &memory, std::size_t count,
                                     LayoutSupplier &&layout_supplier, ItemConstructor &&constructor,
                                     Hash &&hash, Equal &&equal) const {
        construct_initial_value(destination);
        if (count == 0) {
            return;
        }
        if (count > std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error{"set scalar item count exceeds the supported limit"};
        }

        auto *stored = make_storage(memory);
        auto release_storage = util::scope_exit{[&]() noexcept { release(stored); }};
        auto stored_memory = stored->memory();
        const auto *owner = current_scalar_allocation_owner();
        const auto allocation_context = ScalarAllocationContext{
            stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
            owner == nullptr ? std::size_t{} : owner->node_index};
        const auto &layout = std::invoke(layout_supplier);
        auto &&construct_item = constructor;
        auto &&hash_item = hash;
        auto &&equal_item = equal;
        for (auto index = std::size_t{}; index < count; ++index) {
            stored->items.insert_constructed(
                layout, stored_memory.memory_resource(), [&](const void *candidate) {
                    return std::invoke(hash_item, candidate);
                },
                [&](const void *existing, const void *candidate) {
                    return std::invoke(equal_item, existing, candidate);
                },
                [&](void *item) { std::invoke(construct_item, index, item, stored_memory); },
                [&](void *item) noexcept { item_runtime_type().destroy(item, stored_memory); });
        }
        store(destination, stored);
        release_storage.release();
    }

  private:
    ScalarData borrow_shared(const void *value) const noexcept override;
    static void construct_scalar(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                 allocator &memory);
    static SharedSetStorage *storage(const void *value) noexcept;
    static SharedSetStorage *storage(const ScalarData &value) noexcept;
    static const SharedSetStorage *storage(ScalarDataMode mode, std::uintptr_t data) noexcept;
    static void store(void *value, SharedSetStorage *stored) noexcept;
    SharedSetStorage *make_storage(allocator &memory) const;
    SharedSetStorage *make_unique(void *value, allocator &memory) const;
    void replace(void *value, SharedSetStorage *replacement) const noexcept;
    void release(SharedSetStorage *stored) const noexcept;

    const ScalarSetRuntimeType *mutable_runtime_type_{};
};

} // namespace hg::details

namespace hg::details {
[[nodiscard]] const ScalarSetRuntimeType &resolve_mutable_set_runtime_type(
    const ScalarType &type, const ScalarRuntimeType &owner, const ScalarRuntimeType &item);
}
