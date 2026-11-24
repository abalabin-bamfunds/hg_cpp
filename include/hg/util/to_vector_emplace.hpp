#pragma once

#include <cstddef>
#include <ranges>
#include <tuple>
#include <utility>
#include <vector>

namespace hg::util {

// Expands each pair or tuple into constructor arguments for an element of the result.
template <typename T, std::ranges::input_range Range>
std::vector<T> to_vector_emplace(Range &&range, std::size_t capacity) {
    auto result = std::vector<T>{};
    result.reserve(capacity);
    for (auto &&value : range) {
        std::apply(
            [&result](auto &&...arguments) {
                result.emplace_back(std::forward<decltype(arguments)>(arguments)...);
            },
            std::forward<decltype(value)>(value));
    }
    return result;
}

// Sized ranges reserve their element count before construction.
template <typename T, std::ranges::input_range Range>
    requires std::ranges::sized_range<Range>
std::vector<T> to_vector_emplace(Range &&range) {
    return to_vector_emplace<T>(std::forward<Range>(range), std::ranges::size(range));
}

} // namespace hg::util
