#pragma once

#include <hg/allocator.hpp>
#include <hg/literal/owned_storage.hpp>
#include <hg/literal/time_series_literal.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/util/lifetimebound.hpp>

#include <concepts>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

namespace hg {

struct GraphRunInput {
    const ScalarRuntimeType &runtime_type;
    std::span<const std::optional<ScalarValue<>>> ticks;
};

class GraphRunLiteralInput {
  public:
    // Tick storage and borrowed scalar sources must survive the enclosing evaluation.
    GraphRunLiteralInput(std::initializer_list<literal::TimeSeriesLiteral> ticks HG_LIFETIMEBOUND) noexcept
        : ticks_{ticks.begin(), ticks.size()} {}

    GraphRunLiteralInput(std::span<const literal::TimeSeriesLiteral> ticks HG_LIFETIMEBOUND) noexcept
        : ticks_{ticks} {}

    GraphRunLiteralInput(const GraphRunLiteralInput &source) : time_series_type{source.time_series_type} {
        if (source.owner_) {
            ticks_ = source.ticks_;
            owner_ = source.owner_;
            return;
        }

        auto owner = std::make_shared<details::OwnedLiteralStorage>();
        ticks_ = owner->copy_sequence(source.ticks_);
        owner_ = std::move(owner);
    }

    GraphRunLiteralInput &operator=(const GraphRunLiteralInput &source) {
        if (this != &source) {
            auto copy = GraphRunLiteralInput{source};
            *this = std::move(copy);
        }
        return *this;
    }

    GraphRunLiteralInput(GraphRunLiteralInput &&source) noexcept
        : time_series_type{source.time_series_type}, ticks_{source.ticks_}, owner_{std::move(source.owner_)} {
        source.ticks_ = {};
        source.time_series_type = nullptr;
    }

    GraphRunLiteralInput &operator=(GraphRunLiteralInput &&source) noexcept {
        if (this != &source) {
            ticks_ = source.ticks_;
            time_series_type = source.time_series_type;
            owner_ = std::move(source.owner_);
            source.ticks_ = {};
            source.time_series_type = nullptr;
        }
        return *this;
    }

    std::span<const literal::TimeSeriesLiteral> ticks() const noexcept { return ticks_; }

    const TimeSeriesType *time_series_type{};

  private:
    std::span<const literal::TimeSeriesLiteral> ticks_;
    std::shared_ptr<const details::OwnedLiteralStorage> owner_;
};

template <std::ranges::view Range> struct GraphRunTicks {
    Range values;
};

template <std::ranges::viewable_range Range>
    requires(!std::same_as<std::remove_cvref_t<Range>, GraphRunLiteralInput>)
[[nodiscard]] auto ticks(Range &&values) {
    return GraphRunTicks<std::views::all_t<Range>>{std::views::all(std::forward<Range>(values))};
}

[[nodiscard]] inline const GraphRunLiteralInput &ticks(
    GraphRunLiteralInput &&input HG_LIFETIMEBOUND) noexcept {
    return input;
}

// Annotates the temporary descriptor in place and returns it by reference for the run_graph call.
template <typename TimeSeries>
[[nodiscard]] const GraphRunLiteralInput &input(GraphRunLiteralInput &&source HG_LIFETIMEBOUND) {
    const auto &type = TimeSeries::type();
    source.time_series_type = &type;
    return source;
}

[[nodiscard]] inline const GraphRunLiteralInput &input(
    const TimeSeriesType &time_series_type, GraphRunLiteralInput &&source HG_LIFETIMEBOUND) {
    source.time_series_type = &time_series_type;
    return source;
}

} // namespace hg
