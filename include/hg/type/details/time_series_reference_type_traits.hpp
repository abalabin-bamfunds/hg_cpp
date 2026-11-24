#pragma once

#include <hg/time_series/time_series_type.hpp>
#include <hg/type/details/time_series_type_traits.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>

namespace hg::details {

template <typename Target, auto... Properties> struct time_series_type_traits<REF<Target, Properties...>> {
    using semantic_type = TimeSeriesReferenceType;

    static constexpr bool generic = generic_time_series<Target>;
    static constexpr bool supported = supported_time_series<Target>;

    template <typename Scope, std::size_t Index, TimeSeriesTypeRole Role>
    static const TimeSeriesType &get(GuaranteeParameter guarantee) {
        constexpr auto target_role = Role == TimeSeriesTypeRole::input ? Role : TimeSeriesTypeRole::declaration;
        const auto &target = time_series_type_for<Scope, Index, target_role, Target>(TimeSeriesGuarantee::ordinary);

        if constexpr (Role == TimeSeriesTypeRole::output && sizeof...(Properties) == 0) {
            const auto inherited = guarantee.value();
            guarantee = inherited ? strongest(*inherited, TimeSeriesGuarantee::deduplicated)
                                  : TimeSeriesGuarantee::deduplicated;
        }

        if constexpr (Role == TimeSeriesTypeRole::input || generic_time_series<Target>) {
            return generic_time_series_reference_type(target, guarantee);
        }
        return time_series_reference_type(target, guarantee);
    }
};

template <typename Target, auto... Properties> struct declaration_variable_traits<REF<Target, Properties...>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        for_each_declaration_variable<Target>(visitor);
        time_series_properties<Properties...>::for_each_variable(std::forward<Visitor>(visitor));
    }
};

} // namespace hg::details
