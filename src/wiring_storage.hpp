#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <vector>

#include <hg/util/linear_hash_table.hpp>

namespace hg::details {

template <typename T> void reserve_wiring_capacity(std::vector<T> &values, std::size_t required) {
    if (required <= values.capacity()) {
        return;
    }

    const auto capacity = values.capacity();
    const auto increment = std::min(std::max(capacity, std::size_t{1}), values.max_size() - capacity);
    values.reserve(std::max(required, capacity + increment));
}

inline util::linear_hash_table::hash_type wiring_lookup_hash(const void *identity, const void *type) noexcept {
    auto result = std::hash<const void *>{}(identity);
    result ^= std::hash<const void *>{}(type) + 0x9e3779b9 + (result << 6) + (result >> 2);
    return util::linear_hash_table::hash_code(result);
}

} // namespace hg::details
