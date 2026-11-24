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

struct scalar_set_storage {
    static constexpr bool supports_byte_copy_initialization = true;

    util::occupancy_index positions;
    util::runtime_sparse_bunch items;
    util::linear_hash_table lookup;

    std::size_t size() const noexcept { return positions.size(); }
    bool empty() const noexcept { return positions.empty(); }
    util::occupancy_index::iterator begin() const noexcept { return positions.begin(); }
    util::occupancy_index::iterator end() const noexcept { return positions.end(); }

    const void *item(std::uint32_t position, const util::runtime_item_layout &layout) const noexcept {
        return items.get(position, layout);
    }

    void *item(std::uint32_t position, const util::runtime_item_layout &layout) noexcept {
        return items.get(position, layout);
    }

    template <typename Equal>
    auto find(std::size_t hash, const util::runtime_item_layout &layout, Equal &&equal) const {
        return lookup.find(util::linear_hash_table::hash_code(hash), [&](auto position) {
            return std::invoke(equal, item(position, layout));
        });
    }

    template <typename Construct, typename Destroy>
    void emplace(std::size_t hash, const util::runtime_item_layout &layout, std::pmr::memory_resource &memory,
                 Construct &&construct, Destroy &&destroy) {
        const auto position = positions.acquire(memory);
        auto release_position = util::scope_exit{[&]() noexcept {
            (void)positions.reset(position);
            positions.trim(memory);
        }};

        items.emplace_at_with(position, layout, memory, construct);
        auto release_item = util::scope_exit{[&]() noexcept {
            items.erase_at_with(position, layout, memory, destroy);
        }};

        lookup.insert(util::linear_hash_table::hash_code(hash), position, memory);
        release_item.release();
        release_position.release();
    }

    template <typename Equal, typename Construct, typename Destroy>
    bool insert(std::size_t hash, const util::runtime_item_layout &layout, std::pmr::memory_resource &memory,
                Equal &&equal, Construct &&construct, Destroy &&destroy) {
        if (find(hash, layout, std::forward<Equal>(equal))) {
            return false;
        }

        emplace(hash, layout, memory, std::forward<Construct>(construct), std::forward<Destroy>(destroy));
        return true;
    }

    template <typename Hash, typename Equal, typename Construct, typename Destroy>
    bool insert_constructed(const util::runtime_item_layout &layout, std::pmr::memory_resource &memory,
                            Hash &&hash, Equal &&equal, Construct &&construct, Destroy &&destroy) {
        const auto position = positions.acquire(memory);
        auto release_position = util::scope_exit{[&]() noexcept {
            (void)positions.reset(position);
            positions.trim(memory);
        }};

        items.emplace_at_with(position, layout, memory, construct);
        auto release_item = util::scope_exit{[&]() noexcept {
            items.erase_at_with(position, layout, memory, destroy);
        }};

        const auto *candidate = item(position, layout);
        const auto candidate_hash = std::invoke(hash, candidate);
        if (find(candidate_hash, layout, [&](const void *stored) {
                return std::invoke(equal, stored, candidate);
            })) {
            return false;
        }

        lookup.insert(util::linear_hash_table::hash_code(candidate_hash), position, memory);
        release_item.release();
        release_position.release();
        return true;
    }

    template <typename Destroy, typename Equal>
    bool erase(std::size_t hash, const util::runtime_item_layout &layout, std::pmr::memory_resource &memory,
               Destroy &&destroy, Equal &&equal) {
        const auto position = find(hash, layout, std::forward<Equal>(equal));
        if (!position) {
            return false;
        }

        const auto stored_hash = util::linear_hash_table::hash_code(hash);
        const auto erased = lookup.erase(stored_hash, *position, memory);
        assert(erased);
        items.erase_at_with(*position, layout, memory, std::forward<Destroy>(destroy));
        const auto reset = positions.reset(*position);
        assert(reset);
        positions.trim(memory);
        return true;
    }

    template <typename Destroy>
    void clear(const util::runtime_item_layout &layout, std::pmr::memory_resource &memory, Destroy &&destroy) noexcept {
        lookup.release(memory);
        items.release_with(positions, layout, memory, std::forward<Destroy>(destroy));
        positions.release(memory);
    }

    void swap(scalar_set_storage &other) noexcept {
        positions.swap(other.positions);
        items.swap(other.items);
        lookup.swap(other.lookup);
    }
};

static_assert(util::byte_copy_initializable<scalar_set_storage>);

} // namespace hg::details
