#pragma once

#include <hg/literal/sentinel.hpp>
#include <hg/literal/time_series_literal.hpp>
#include <hg/scalar/value.hpp>

#include <deque>
#include <span>
#include <utility>
#include <vector>

namespace hg::details {

class OwnedLiteralStorage {
  public:
    OwnedLiteralStorage() = default;
    OwnedLiteralStorage(const OwnedLiteralStorage &) = delete;
    OwnedLiteralStorage &operator=(const OwnedLiteralStorage &) = delete;

    std::span<const literal::TimeSeriesLiteral>
    copy_sequence(std::span<const literal::TimeSeriesLiteral> source) {
        auto values = std::vector<literal::TimeSeriesLiteral>{};
        values.reserve(source.size());
        for (const auto &value : source) {
            values.emplace_back(copy(value));
        }
        const auto &stored = sequences.emplace_back(std::move(values));
        return std::span<const literal::TimeSeriesLiteral>{stored};
    }

    literal::ScalarLiteral copy(const literal::ScalarLiteral &source) {
        return source.visit(
                         [&](const literal::ScalarLiteralItem &item) { return copy_scalar(item); },
                         [&](std::span<const literal::ScalarLiteral> children) {
                             return literal::ScalarLiteral(copy_sequence(children));
                         })
            .value();
    }

  private:
    literal::ScalarLiteral copy_scalar(const literal::ScalarLiteralItem &source) {
        if (const auto *sentinel = literal::Sentinel::from(source); sentinel != nullptr) {
            return literal::ScalarLiteral(*sentinel);
        }

        if (const auto tagged = literal::TaggedLiteral::from(source)) {
            auto &argument = tagged_arguments.emplace_back(copy(tagged->argument));
            auto &value = tagged_literals.emplace_back(literal::TaggedLiteral{tagged->sentinel, argument});
            return literal::ScalarLiteral(value);
        }

        return source.visit_scalar([&](const auto *scalar) {
            auto memory = allocator{};
            auto &value = scalar_values.emplace_back(*scalar, memory);
            return literal::ScalarLiteral(value);
        }).value();
    }

    std::deque<std::vector<literal::ScalarLiteral>> sequences;
    std::deque<ScalarValue<>> scalar_values;
    std::deque<literal::ScalarLiteral> tagged_arguments;
    std::deque<literal::TaggedLiteral> tagged_literals;
};

} // namespace hg::details
