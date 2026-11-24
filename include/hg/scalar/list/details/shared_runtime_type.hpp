#pragma once

#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/details/shared_storage.hpp>
#include <hg/scalar/list/details/storage.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/util/runtime_bunch.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/tagged_ptr.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>

namespace hg {

class ListScalarType;

namespace details {

struct SharedListStorage {
    explicit SharedListStorage(ScalarAllocationPool &allocation_pool) noexcept;
    explicit SharedListStorage(std::pmr::memory_resource &memory) noexcept;

    allocator memory() const noexcept {
        if (auto *allocation_pool = pool()) {
            return allocation_pool->memory();
        }
        return allocator{*allocation_owner.get<std::pmr::memory_resource>()};
    }

    ScalarAllocationPool *pool() const noexcept { return allocation_owner.get<ScalarAllocationPool>(); }

    bool append_if_unique(const ScalarRuntimeType &item_runtime_type, const util::runtime_item_layout &layout,
                          ScalarConstruction construction);

    scalar_list_storage items;
    SharedStorageLifetime lifetime;
    util::variant_ptr<ScalarAllocationPool, std::pmr::memory_resource> allocation_owner;
};

class MutableListRuntimeType;

class SharedListRuntimeType : public ScalarListRuntimeType {
  public:
    explicit SharedListRuntimeType(const ScalarType &type);
    ~SharedListRuntimeType() override;

    void initialize_item_runtime_type(const ScalarRuntimeType &item, bool item_copy_is_nothrow = false) noexcept;

    const ScalarRuntimeType &runtime_type_for_mutation() const override;
    void construct_initial_value(void *destination) const noexcept override;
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
    const void *item(const void *value, std::size_t index) const noexcept override;
    void *item(void *value, std::size_t index) const noexcept override;
    const void *view_storage(const ScalarData &value) const noexcept override;
    ScalarData borrow_view(const void *value) const noexcept override;
    SharedStorageView shared_storage(const ScalarData &value) const noexcept override;
    void construct_items_with(void *destination, allocator &memory, std::size_t count,
                              ScalarFieldConstruction construction) const override;

    template <typename LayoutSupplier, typename ItemConstructor>
    void construct_items_with_layout(void *destination, allocator &memory, std::size_t count,
                                     LayoutSupplier &&layout_supplier, ItemConstructor &&constructor) const {
        construct_initial_value(destination);
        if (count == 0) {
            return;
        }
        if (count > std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error{"list scalar item count exceeds the supported limit"};
        }

        auto *pool = static_cast<ScalarAllocationPool *>(nullptr);
        auto storage_memory = memory;
        const auto *current = current_scalar_allocation_owner();
        if (current != nullptr && current->scalar_allocation_pool != nullptr) {
            const auto current_pool_memory = current->scalar_allocation_pool->memory();
            if (&memory.memory_resource() == &current->memory.memory_resource() ||
                &memory.memory_resource() == &current_pool_memory.memory_resource()) {
                pool = current->scalar_allocation_pool;
                storage_memory = current_pool_memory;
            }
        }

        const auto graph = current == nullptr ? nullptr : current->graph;
        const auto node_index = current == nullptr ? std::size_t{} : current->node_index;
        const auto allocation_context = ScalarAllocationContext{storage_memory, pool, graph, node_index};

        auto *bytes = static_cast<std::byte *>(storage_memory.allocate_bytes(sizeof(SharedListStorage),
                                                                             alignof(SharedListStorage)));
        auto *stored = pool == nullptr
                           ? std::construct_at(reinterpret_cast<SharedListStorage *>(bytes),
                                               storage_memory.memory_resource())
                           : std::construct_at(reinterpret_cast<SharedListStorage *>(bytes), *pool);
        auto release_storage = util::scope_exit{[&]() noexcept { release(stored); }};

        const auto &layout = std::invoke(layout_supplier);
        auto &&construct_item = constructor;
        for (auto index = std::size_t{}; index < count; ++index) {
            stored->items.items.emplace_back_with(layout, storage_memory.memory_resource(), [&](void *item) {
                std::invoke(construct_item, index, item, storage_memory);
            });
        }

        store(destination, stored);
        release_storage.release();
    }

    void emplace_back_with(void *value, allocator &memory, ScalarConstruction construction) const override;
    void append(void *value, const ScalarData &item, allocator &memory) const override;
    void set(void *value, std::size_t index, const ScalarData &item) const override;
    void erase(void *value, std::size_t index, allocator &memory) const override;
    void clear(void *value, allocator &memory) const noexcept override;
    const ScalarRuntimeType *retain_shared(const ScalarData &value, std::uintptr_t &data) const noexcept override;
    void release_shared(std::uintptr_t data) const noexcept override;

  private:
    static void construct_scalar(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                 allocator &memory);
    void replace_with(void *value, allocator &memory, std::size_t count,
                      ScalarFieldConstruction construction) const;
    void replace(void *value, SharedListStorage *replacement) const noexcept;
    static void store(void *value, SharedListStorage *stored) noexcept;
    static SharedListStorage *storage(const void *value) noexcept;
    static SharedListStorage *storage(const ScalarData &value) noexcept;
    static const SharedListStorage *storage(ScalarDataMode mode, std::uintptr_t data) noexcept;
    ScalarData borrow_shared(const void *value) const noexcept override;
    void release(SharedListStorage *stored) const noexcept;
    const util::runtime_item_layout &item_layout() const noexcept;

    std::unique_ptr<MutableListRuntimeType> mutable_runtime_type_;
    std::optional<util::runtime_item_layout> item_layout_;
    bool item_copy_is_nothrow_{};
};

} // namespace details
} // namespace hg
