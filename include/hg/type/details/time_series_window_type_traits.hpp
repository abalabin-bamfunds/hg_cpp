#pragma once

#include <hg/time_series/time_series_type_traits.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>
#include <hg/type/details/scalar_type.hpp>
#include <hg/type/details/time_series_type_traits.hpp>
#include <hg/type/time_series_window_type.hpp>
#include <hg/type/size_variable_instance.hpp>
#include <hg/type/type_registry.hpp>

namespace hg::details {

template <typename Item, WindowPeriodArgument Period, WindowPeriodArgument Minimum, auto... Properties>
struct time_series_type_traits<TSW<Item, Period, Minimum, Properties...>> {
    using semantic_type = TimeSeriesWindowType;
    static constexpr bool generic = scalar_declaration_traits<Item>::generic || Period.is_variable() || Minimum.is_variable();
    static constexpr bool supported =
        scalar_declaration_traits<Item>::generic ||
        (scalar_declaration_traits<Item>::supports_time_series && has_cpp_scalar_type<Item>);

    template <typename Scope, std::size_t Index, TimeSeriesTypeRole Role>
    static const TimeSeriesType &get(GuaranteeParameter guarantee) {
        const auto &item = scalar_type_for<Item>();
        const auto period = WindowPeriodParameter{static_cast<WindowPeriod>(Period)};
        const auto minimum = WindowPeriodParameter{static_cast<WindowPeriod>(Minimum)};
        if constexpr (Role == TimeSeriesTypeRole::input || scalar_declaration_traits<Item>::generic) {
            return generic_time_series_window_type(item, period, minimum, guarantee);
        } else if (period.is_resolved() && minimum.is_resolved()) {
            return time_series_window_type(item, *period.value(), *minimum.value(),
                                           guarantee.value().value_or(TimeSeriesGuarantee::ordinary));
        }
        return generic_time_series_window_type(item, period, minimum, guarantee);
    }
};

template <typename Item, WindowPeriodArgument Period, WindowPeriodArgument Minimum, auto... Properties>
struct declaration_variable_traits<TSW<Item, Period, Minimum, Properties...>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        for_each_declaration_variable<Item>(visitor);
        const auto add_period_variable = [&]<WindowPeriodArgument PERIOD>() {
            using Declaration = typename decltype(PERIOD)::source_type;
            if constexpr (size_variable_declaration<Declaration>) {
                visitor.template operator()<Declaration>(PERIOD.size_variable());
            } else if constexpr (window_period_variable_declaration<Declaration>) {
                visitor.template operator()<Declaration>(PERIOD.variable());
            } else if constexpr (std::same_as<Declaration, void> && PERIOD.is_variable()) {
                if (PERIOD.is_size_variable()) {
                    visitor.template operator()<SizeVariable>(PERIOD.size_variable());
                } else {
                    visitor.template operator()<WindowPeriodVariable>(PERIOD.variable());
                }
            }
        };
        add_period_variable.template operator()<Period>();
        add_period_variable.template operator()<Minimum>();
        time_series_properties<Properties...>::for_each_variable(std::forward<Visitor>(visitor));
    }
};

} // namespace hg::details
