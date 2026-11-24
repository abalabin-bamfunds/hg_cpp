#pragma once

#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/details/shared_storage.hpp>
#include <hg/scalar/dict/details/storage.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/util/runtime_bunch.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/tagged_ptr.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>

namespace hg::details {

struct SharedDictStorage {
    explicit SharedDictStorage(ScalarAllocationPool &allocation_pool) noexcept;
    explicit SharedDictStorage(std::pmr::memory_resource &memory) noexcept;

    allocator memory() const noexcept {
        if (auto *allocation_pool = pool()) {
            return allocation_pool->memory();
        }
        return allocator{*allocation_owner.get<std::pmr::memory_resource>()};
    }

    ScalarAllocationPool *pool() const noexcept { return allocation_owner.get<ScalarAllocationPool>(); }

    scalar_dict_storage items;
    SharedStorageLifetime lifetime;
    util::variant_ptr<ScalarAllocationPool, std::pmr::memory_resource> allocation_owner;
};

class SharedDictRuntimeType : public ScalarDictRuntimeType {
  public:
    explicit SharedDictRuntimeType(const ScalarType &type);
    ~SharedDictRuntimeType() override;

    void initialize_runtime_types(const ScalarRuntimeType &key, const ScalarRuntimeType &mapped) noexcept;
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
    bool contains(const void *value, const ScalarData &key) const override;
    ConstItem at(const void *value, const ScalarData &key) const override;
    Item at(void *value, const ScalarData &key) const override;
    void for_each(const void *value, void *context, EntryFunction function) const override;
    std::optional<ConstItem> find(const void *value, const ScalarData &key) const override;
    std::unique_ptr<Cursor> make_cursor(const void *value) const override;
    void insert_or_assign(void *value, const ScalarData &key, const ScalarData &mapped,
                          allocator &memory) const override;
    bool try_emplace_with(void *value, allocator &memory, ScalarConstruction key,
                          ScalarConstruction mapped) const override;
    bool erase(void *value, const ScalarData &key, allocator &memory) const override;
    void clear(void *value, allocator &memory) const noexcept override;
    const ScalarRuntimeType *retain_shared(const ScalarData &value, std::uintptr_t &data) const noexcept override;
    void release_shared(std::uintptr_t data) const noexcept override;

    template <typename KeyLayoutSupplier, typename MappedLayoutSupplier, typename KeyConstructor,
              typename MappedConstructor, typename EntryAdvance, typename KeyHash, typename KeyEqual>
    void construct_entries_with_layout(void *destination, allocator &memory, std::size_t count,
                                       KeyLayoutSupplier &&key_layout_supplier,
                                       MappedLayoutSupplier &&mapped_layout_supplier,
                                       KeyConstructor &&key_constructor,
                                       MappedConstructor &&mapped_constructor,
                                       EntryAdvance &&entry_advance, KeyHash &&key_hash, KeyEqual &&key_equal) const {
        construct_initial_value(destination);
        if (count == 0) {
            return;
        }
        if (count > std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error{"dictionary scalar item count exceeds the supported limit"};
        }

        auto *stored = make_storage(memory);
        auto release_storage = util::scope_exit{[&]() noexcept { release(stored); }};
        auto stored_memory = stored->memory();
        const auto *owner = current_scalar_allocation_owner();
        const auto allocation_context = ScalarAllocationContext{
            stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
            owner == nullptr ? std::size_t{} : owner->node_index};
        const auto &key_layout = std::invoke(key_layout_supplier);
        const auto &mapped_layout = std::invoke(mapped_layout_supplier);
        auto &&construct_key = key_constructor;
        auto &&construct_mapped = mapped_constructor;
        auto &&advance_entry = entry_advance;
        auto &&hash_key = key_hash;
        auto &&equal_key = key_equal;
        for (auto index = std::size_t{}; index < count; ++index) {
            stored->items.try_emplace_constructed(
                key_layout, mapped_layout, stored_memory.memory_resource(),
                [&](void *key) { std::invoke(construct_key, index, key, stored_memory); },
                [&](void *key) noexcept { key_runtime_type().destroy(key, stored_memory); },
                [&](void *mapped) { std::invoke(construct_mapped, index, mapped, stored_memory); },
                [&](void *mapped) noexcept { mapped_runtime_type().destroy(mapped, stored_memory); },
                [&](const void *key) { return std::invoke(hash_key, key); },
                [&](const void *existing, const void *candidate) {
                    return std::invoke(equal_key, existing, candidate);
                });
            std::invoke(advance_entry, index);
        }
        store(destination, stored);
        release_storage.release();
    }

  private:
    ScalarData borrow_shared(const void *value) const noexcept override;
    static SharedDictStorage *storage(const void *value) noexcept;
    static SharedDictStorage *storage(const ScalarData &value) noexcept;
    static const SharedDictStorage *storage(ScalarDataMode mode, std::uintptr_t data) noexcept;
    static void store(void *value, SharedDictStorage *stored) noexcept;
    static void construct_scalar(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                 allocator &memory);
    SharedDictStorage *make_storage(allocator &memory) const;
    SharedDictStorage *make_unique(void *value, allocator &memory) const;
    void replace(void *value, SharedDictStorage *replacement) const noexcept;
    void release(SharedDictStorage *stored) const noexcept;

    const ScalarDictRuntimeType *storage_runtime_type_{};
    const ScalarDictRuntimeType *mutable_runtime_type_{};
};

} // namespace hg::details
