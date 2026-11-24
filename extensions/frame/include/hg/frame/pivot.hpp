#pragma once

#include <hg/frame/frame.hpp>
#include <hg/scalar/bundle/value.hpp>

namespace hg::frame {

// The absent optional field represents a null category without reserving a value of T.
template <typename T> struct NullableCategory {
    template <template <typename, auto...> typename Field> struct Schema {
        Field<T, optional> value;
    };
};

template <cell_type T> auto category_key(std::optional<cell_value_t<T>> value) {
    using Category = NullableCategory<T>;
    if (value)
        return bundle<Category::template Schema>(*value);
    return bundle<Category::template Schema>();
}

template <cell_type T> auto category_key(cell_value_t<T> value) {
    return category_key<T>(std::optional<cell_value_t<T>>{value});
}

// Generic lookup for wiring-time schemas; type is the axis cell type.
// The two-argument overload uses the active scalar allocation context.
HG_FRAME_EXPORT ScalarValue<> category_key(const ScalarType &type, const std::optional<Scalar<>> &value);
HG_FRAME_EXPORT ScalarValue<> category_key(const ScalarType &type, const std::optional<Scalar<>> &value,
                                           allocator memory);

struct PivotRows {
    std::vector<util::symbol> axes;
    std::vector<std::size_t> levels;
    util::symbol level_column;
};

struct PivotHierarchy {
    util::symbol name;
    std::vector<util::symbol> axes;
    std::vector<std::size_t> levels;
    std::vector<WiringArgument> measures;
};

// A convenience description consumed during wiring. Expressions become ordinary graph dependencies.
struct PivotSpecification {
    std::optional<PivotRows> rows;
    std::vector<PivotHierarchy> columns;
    std::vector<util::symbol> fixed_columns;
    std::vector<WiringArgument> measures;
};

inline PivotRows pivot_rows(std::initializer_list<std::string_view> axes,
                            std::initializer_list<std::size_t> levels, std::string_view level_column) {
    auto result = PivotRows{{}, levels, util::symbol{level_column}};
    for (const auto axis : axes)
        result.axes.emplace_back(axis);
    return result;
}

template <typename... Assignments> auto pivot_measures(Assignments &&...assignments) {
    auto result = hg::details::make_wiring_arguments(std::forward<Assignments>(assignments)...);
    for (auto &argument : result)
        argument = WiringArgument{argument};
    return result;
}

template <typename... Assignments>
auto pivot_columns(std::string_view name, std::initializer_list<std::string_view> axes,
                   std::initializer_list<std::size_t> levels, Assignments &&...assignments) {
    auto result = PivotHierarchy{util::symbol{name}, {}, levels,
                                 pivot_measures(std::forward<Assignments>(assignments)...)};
    for (const auto axis : axes)
        result.axes.emplace_back(axis);
    return result;
}

// Scalar configuration for the registered operator. Measure indices refer to its ordinary expression bundle.
struct PivotColumnConfiguration {
    util::symbol name;
    std::vector<util::symbol> axes;
    std::vector<std::size_t> levels;
    std::vector<util::symbol> measure_names;
    std::vector<std::size_t> measures;
};
struct PivotConfiguration {
    std::optional<PivotRows> rows;
    std::vector<PivotColumnConfiguration> columns;
    std::vector<util::symbol> fixed_columns;
    std::vector<util::symbol> measure_names;
    std::vector<std::size_t> measures;
};

namespace details {
HG_FRAME_EXPORT WiringPoint build_pivot(WiringPoint source, const PivotSpecification &specification);
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto pivot(wp<TSF<Schema, Properties...>> source, const PivotSpecification &specification) {
    return wp<TSF<RESULT>>{details::build_pivot(source, specification)};
}

template <template <template <typename, auto...> typename> typename Schema,
          auto... Properties, auto... ReferenceProperties>
auto pivot(wp<REF<TSF<Schema, Properties...>, ReferenceProperties...>> source,
           const PivotSpecification &specification) {
    return pivot(source.template as<TSF<Schema, Properties...>>(), specification);
}

} // namespace hg::frame

namespace hg::operators {
extern HG_FRAME_EXPORT operator_<OUT, auto(frame::TSF<SCHEMA>, Opaque<frame::PivotConfiguration>,
                                           TSB<AGGREGATIONS>) -> OUT> pivot;
}
