#pragma once

#include <hg/util/linear_hash_table.hpp>
#include <hg/util/runtime_bunch.hpp>
#include <hg/util/scope_exit.hpp>

#include <cassert>
#include <cstddef>
#include <functional>
#include <memory_resource>
#include <utility>

namespace hg::details {

struct scalar_dict_storage {
    static constexpr bool supports_byte_copy_initialization = true;

    util::occupancy_index positions;
    util::runtime_sparse_bunch keys;
    util::runtime_sparse_bunch values;
    util::linear_hash_table lookup;

    std::size_t size() const noexcept { return positions.size(); }
    bool empty() const noexcept { return positions.empty(); }
    util::occupancy_index::iterator begin() const noexcept { return positions.begin(); }
    util::occupancy_index::iterator end() const noexcept { return positions.end(); }

    const void *key(std::uint32_t position, const util::runtime_item_layout &layout) const noexcept {
        return keys.get(position, layout);
    }

    void *key(std::uint32_t position, const util::runtime_item_layout &layout) noexcept {
        return keys.get(position, layout);
    }

    const void *mapped(std::uint32_t position, const util::runtime_item_layout &layout) const noexcept {
        return values.get(position, layout);
    }

    void *mapped(std::uint32_t position, const util::runtime_item_layout &layout) noexcept {
        return values.get(position, layout);
    }

    template <typename Equal>
    auto find(std::size_t hash, const util::runtime_item_layout &key_layout, Equal &&equal) const {
        return lookup.find(util::linear_hash_table::hash_code(hash), [&](auto position) {
            return std::invoke(equal, key(position, key_layout));
        });
    }

    template <typename KeyConstruct, typename KeyDestroy, typename ValueConstruct, typename ValueDestroy>
    void emplace(std::size_t hash, const util::runtime_item_layout &key_layout,
                 const util::runtime_item_layout &mapped_layout, std::pmr::memory_resource &memory,
                 KeyConstruct &&construct_key, KeyDestroy &&destroy_key, ValueConstruct &&construct_value,
                 ValueDestroy &&destroy_value) {
        const auto position = positions.acquire(memory);
        auto release_position = util::scope_exit{[&]() noexcept {
            (void)positions.reset(position);
            positions.trim(memory);
        }};

        keys.emplace_at_with(position, key_layout, memory, construct_key);
        auto release_key = util::scope_exit{[&]() noexcept {
            keys.erase_at_with(position, key_layout, memory, destroy_key);
        }};
        values.emplace_at_with(position, mapped_layout, memory, construct_value);
        auto release_value = util::scope_exit{[&]() noexcept {
            values.erase_at_with(position, mapped_layout, memory, destroy_value);
        }};

        lookup.insert(util::linear_hash_table::hash_code(hash), position, memory);
        release_value.release();
        release_key.release();
        release_position.release();
    }

    template <typename KeyEqual, typename KeyConstruct, typename KeyDestroy, typename ValueConstruct,
              typename ValueDestroy>
    bool try_emplace(std::size_t hash, const util::runtime_item_layout &key_layout,
                     const util::runtime_item_layout &mapped_layout, std::pmr::memory_resource &memory,
                     KeyEqual &&key_equal, KeyConstruct &&construct_key, KeyDestroy &&destroy_key,
                     ValueConstruct &&construct_value, ValueDestroy &&destroy_value) {
        if (find(hash, key_layout, std::forward<KeyEqual>(key_equal))) {
            return false;
        }

        emplace(hash, key_layout, mapped_layout, memory, std::forward<KeyConstruct>(construct_key),
                std::forward<KeyDestroy>(destroy_key), std::forward<ValueConstruct>(construct_value),
                std::forward<ValueDestroy>(destroy_value));
        return true;
    }

    template <typename KeyEqual, typename KeyConstruct, typename KeyDestroy, typename ValueConstruct,
              typename ValueDestroy, typename ValueAssign>
    void insert_or_assign(std::size_t hash, const util::runtime_item_layout &key_layout,
                          const util::runtime_item_layout &mapped_layout, std::pmr::memory_resource &memory,
                          KeyEqual &&key_equal, KeyConstruct &&construct_key, KeyDestroy &&destroy_key,
                          ValueConstruct &&construct_value, ValueDestroy &&destroy_value, ValueAssign &&assign_value) {
        if (const auto position = find(hash, key_layout, key_equal)) {
            std::invoke(assign_value, mapped(*position, mapped_layout));
            return;
        }

        emplace(hash, key_layout, mapped_layout, memory, std::forward<KeyConstruct>(construct_key),
                std::forward<KeyDestroy>(destroy_key), std::forward<ValueConstruct>(construct_value),
                std::forward<ValueDestroy>(destroy_value));
    }

    template <typename KeyConstruct, typename KeyDestroy, typename ValueConstruct, typename ValueDestroy,
              typename Hash, typename Equal>
    bool try_emplace_constructed(const util::runtime_item_layout &key_layout,
                                 const util::runtime_item_layout &mapped_layout,
                                 std::pmr::memory_resource &memory, KeyConstruct &&construct_key,
                                 KeyDestroy &&destroy_key, ValueConstruct &&construct_value,
                                 ValueDestroy &&destroy_value, Hash &&hash, Equal &&equal) {
        const auto position = positions.acquire(memory);
        auto release_position = util::scope_exit{[&]() noexcept {
            (void)positions.reset(position);
            positions.trim(memory);
        }};

        keys.emplace_at_with(position, key_layout, memory, construct_key);
        auto release_key = util::scope_exit{[&]() noexcept {
            keys.erase_at_with(position, key_layout, memory, destroy_key);
        }};

        const auto *candidate_key = key(position, key_layout);
        const auto candidate_hash = std::invoke(hash, candidate_key);
        if (find(candidate_hash, key_layout, [&](const void *stored) {
                return std::invoke(equal, stored, candidate_key);
            })) {
            return false;
        }

        values.emplace_at_with(position, mapped_layout, memory, construct_value);
        auto release_value = util::scope_exit{[&]() noexcept {
            values.erase_at_with(position, mapped_layout, memory, destroy_value);
        }};

        lookup.insert(util::linear_hash_table::hash_code(candidate_hash), position, memory);
        release_value.release();
        release_key.release();
        release_position.release();
        return true;
    }

    template <typename KeyDestroy, typename ValueDestroy, typename Equal>
    bool erase(std::size_t hash, const util::runtime_item_layout &key_layout,
               const util::runtime_item_layout &mapped_layout, std::pmr::memory_resource &memory,
               KeyDestroy &&destroy_key, ValueDestroy &&destroy_value, Equal &&equal) {
        const auto position = find(hash, key_layout, std::forward<Equal>(equal));
        if (!position) {
            return false;
        }

        const auto erased = lookup.erase(util::linear_hash_table::hash_code(hash), *position, memory);
        assert(erased);
        values.erase_at_with(*position, mapped_layout, memory, std::forward<ValueDestroy>(destroy_value));
        keys.erase_at_with(*position, key_layout, memory, std::forward<KeyDestroy>(destroy_key));
        const auto reset = positions.reset(*position);
        assert(reset);
        positions.trim(memory);
        return true;
    }

    template <typename KeyDestroy, typename ValueDestroy>
    void clear(const util::runtime_item_layout &key_layout, const util::runtime_item_layout &mapped_layout,
               std::pmr::memory_resource &memory, KeyDestroy &&destroy_key, ValueDestroy &&destroy_value) noexcept {
        lookup.release(memory);
        values.release_with(positions, mapped_layout, memory, std::forward<ValueDestroy>(destroy_value));
        keys.release_with(positions, key_layout, memory, std::forward<KeyDestroy>(destroy_key));
        positions.release(memory);
    }

    void swap(scalar_dict_storage &other) noexcept {
        positions.swap(other.positions);
        keys.swap(other.keys);
        values.swap(other.values);
        lookup.swap(other.lookup);
    }
};

static_assert(util::byte_copy_initializable<scalar_dict_storage>);

} // namespace hg::details
