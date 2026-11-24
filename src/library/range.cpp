#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>

#include <string_view>
#include <type_traits>

namespace hg::operators::details {
namespace {

enum class RangeMode { both, left, right, neither };

template <typename T> struct in_range_graph {
    using VALUE = std::conditional_t<std::is_same_v<T, string>, std::string_view, T>;

    wp<TS<T>> value;
    wp<TS<T>> lower;
    wp<TS<T>> upper;
    Scalar<symbol> closed;

    template <RangeMode Mode, typename VALUE_TYPE>
    static bool compare(VALUE_TYPE value, VALUE_TYPE lower, VALUE_TYPE upper) {
        if constexpr (Mode == RangeMode::both) {
            return value >= lower && value <= upper;
        } else if constexpr (Mode == RangeMode::left) {
            return value >= lower && value < upper;
        } else if constexpr (Mode == RangeMode::right) {
            return value > lower && value <= upper;
        } else {
            return value > lower && value < upper;
        }
    }

    template <RangeMode Mode> static bool contains(VALUE value, VALUE lower, VALUE upper) {
        if constexpr (std::is_same_v<T, symbol>) {
            return compare<Mode>(value.text(), lower.text(), upper.text());
        } else {
            return compare<Mode>(value, lower, upper);
        }
    }

    template <RangeMode Mode> static const auto &implementation() {
        static const auto node = ::hg::node([](VALUE value, VALUE lower, VALUE upper) {
            return contains<Mode>(value, lower, upper);
        });
        return node;
    }

    wp<> wire() const {
        if (closed.value() == RangeClosed::BOTH) {
            return wp<>{implementation<RangeMode::both>()(value, lower, upper)};
        } else if (closed.value() == RangeClosed::LEFT) {
            return wp<>{implementation<RangeMode::left>()(value, lower, upper)};
        } else if (closed.value() == RangeClosed::RIGHT) {
            return wp<>{implementation<RangeMode::right>()(value, lower, upper)};
        } else if (closed.value() == RangeClosed::NEITHER) {
            return wp<>{implementation<RangeMode::neither>()(value, lower, upper)};
        }

        throw WiringError{"in_range closed must be one of RangeClosed.BOTH, LEFT, RIGHT, or NEITHER"};
    }
};

struct range_overloads {
    // Closure and scalar type select the implementation while wiring.
    overload<in_range> in_range_i64{graph<in_range_graph<i64>>()};
    overload<in_range> in_range_double{graph<in_range_graph<double>>()};
    overload<in_range> in_range_string{graph<in_range_graph<string>>()};
    overload<in_range> in_range_symbol{graph<in_range_graph<symbol>>()};
    overload<in_range> in_range_date{graph<in_range_graph<date_t>>()};
    overload<in_range> in_range_date_time{graph<in_range_graph<date_time_t>>()};
    overload<in_range> in_range_timedelta{graph<in_range_graph<timedelta_t>>()};
};

} // namespace

void register_range_operators() { register_overloads<range_overloads>(); }

} // namespace hg::operators::details
