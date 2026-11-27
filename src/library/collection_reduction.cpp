#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/dict/type.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/set/type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsw/tsw_input.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>
#include <hg/type/time_series_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/window_period.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

inline constexpr auto G = guarantee_variable<"COLLECTION_REDUCTION_G">;
inline constexpr auto LHS_G = guarantee_variable<"COLLECTION_REDUCTION_LHS_G">;
inline constexpr auto RHS_G = guarantee_variable<"COLLECTION_REDUCTION_RHS_G">;
inline constexpr auto RESULT_G = guarantee_variable<"COLLECTION_REDUCTION_RESULT_G">;
inline constexpr auto WINDOW_PERIOD = window_period_variable<"COLLECTION_REDUCTION_WINDOW_PERIOD">;
inline constexpr auto WINDOW_MINIMUM = window_period_variable<"COLLECTION_REDUCTION_WINDOW_MINIMUM">;
using KEY = ScalarVariable<"COLLECTION_REDUCTION_KEY", Hashable>;
template <template <typename, auto...> typename Field>
using EXTREMA_POSITIONAL = BundleSchemaVariableDeclaration<"COLLECTION_EXTREMA_POSITIONAL", Field>;
template <template <typename, auto...> typename Field>
using EXTREMA_NAMED = BundleSchemaVariableDeclaration<"COLLECTION_EXTREMA_NAMED", Field>;

TimeSeriesGuarantee result_guarantee(const WiringArguments &arguments) {
    const auto &type = type_cast<TimeSeriesType>(arguments.resolved_type("values"));
    return weakest(*type.guarantee().value(), TimeSeriesGuarantee::final);
}

template <InputValidity Validity>
TimeSeriesGuarantee sum_result_guarantee(const WiringArguments &arguments) {
    if constexpr (Validity == InputValidity::optional) {
        return TimeSeriesGuarantee::ordinary;
    } else {
        const auto &type = type_cast<TimeSeriesType>(arguments.resolved_type("values"));
        return *type.guarantee().value();
    }
}

template <typename T> struct sum_reducer {
    using output_type = T;

    void add(T value) {
        if constexpr (std::same_as<T, i64>) {
            total = static_cast<i64>(static_cast<std::uint64_t>(total) + static_cast<std::uint64_t>(value));
        } else {
            total += value;
        }
    }

    T result() const { return total; }

    T total{};
};

template <typename T> struct minimum_reducer {
    using output_type = T;

    void add(T value) {
        if (!minimum || value < *minimum) {
            minimum = value;
        }
    }

    std::optional<T> result() const { return minimum; }

    std::optional<T> minimum;
};

template <typename T> struct maximum_reducer {
    using output_type = T;

    void add(T value) {
        if (!maximum || value > *maximum) {
            maximum = value;
        }
    }

    std::optional<T> result() const { return maximum; }

    std::optional<T> maximum;
};

template <typename T> struct minimum_view_reducer {
    using output_type = T;

    void add(Scalar<T> value) {
        if (!minimum || value.value() < minimum->value()) {
            minimum = value;
        }
    }

    std::optional<Scalar<T>> result() const { return minimum; }

    std::optional<Scalar<T>> minimum;
};

template <typename T> struct maximum_view_reducer {
    using output_type = T;

    void add(Scalar<T> value) {
        if (!maximum || value.value() > maximum->value()) {
            maximum = value;
        }
    }

    std::optional<Scalar<T>> result() const { return maximum; }

    std::optional<Scalar<T>> maximum;
};

template <typename T, typename REDUCER, InputValidity LHS_VALIDITY, InputValidity RHS_VALIDITY>
struct scalar_pair_reduction_impl {
    In<TS<T, LHS_G>, LHS_VALIDITY> lhs;
    In<TS<T, RHS_G>, RHS_VALIDITY> rhs;
    Out<TS<T, RESULT_G>> output;

    static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
        if constexpr (LHS_VALIDITY == InputValidity::optional || RHS_VALIDITY == InputValidity::optional) {
            return TimeSeriesGuarantee::ordinary;
        }
        const auto &lhs_type = type_cast<TimeSeriesType>(arguments.resolved_type("lhs"));
        const auto &rhs_type = type_cast<TimeSeriesType>(arguments.resolved_type("rhs"));
        return weakest(*lhs_type.guarantee().value(), *rhs_type.guarantee().value());
    }

    void evaluate() const {
        auto reducer = REDUCER{};
        if constexpr (LHS_VALIDITY == InputValidity::optional) {
            if (lhs.valid()) {
                reducer.add(lhs.value_view());
            }
        } else {
            reducer.add(lhs.value_view());
        }
        if constexpr (RHS_VALIDITY == InputValidity::optional) {
            if (rhs.valid()) {
                reducer.add(rhs.value_view());
            }
        } else {
            reducer.add(rhs.value_view());
        }

        const auto result = reducer.result();
        if (result) {
            output.set_value(*result);
        } else {
            output.invalidate();
        }
    }
};

template <typename T> struct mean_reducer {
    using output_type = double;

    void add(T value) {
        total += static_cast<double>(value);
        ++count;
    }

    std::optional<double> result() const {
        if (count == 0) {
            return std::nullopt;
        }
        return total / static_cast<double>(count);
    }

    double total{};
    std::size_t count{};
};

template <InputValidity Validity, typename T, typename Function>
void visit_collection_values(const In<TSL<TS<T, G>, SIZE, G>, Validity> &values, Function &&function) {
    if (!values.valid()) {
        return;
    }

    values.for_each_value([&](auto item) {
        if constexpr (Validity == InputValidity::optional) {
            if (!item.valid()) {
                return;
            }
        }
        function(item.value());
    });
}

template <InputValidity Validity, typename T, typename Function>
void visit_collection_values(const In<TSD<KEY, TS<T, G>, G>, Validity> &values, Function &&function) {
    if (!values.valid()) {
        return;
    }

    values.for_each_value([&](In<TS<T, G>> item) {
        if constexpr (Validity == InputValidity::optional) {
            if (!item.valid()) {
                return;
            }
        }
        function(item.value());
    });
}

template <InputValidity Validity, typename T, typename Function>
void visit_collection_values(const In<TS<Dict<KEY, T>, G>, Validity> &values, Function &&function) {
    if constexpr (Validity == InputValidity::optional) {
        if (!values.valid()) {
            return;
        }
    }

    values.value_view().for_each([&](Scalar<KEY>, Scalar<T> item) { function(item.value()); });
}

template <InputValidity Validity, typename T, typename Function>
void visit_collection_values(const In<TSS<T, G>, Validity> &values, Function &&function) {
    if (!values.valid()) {
        return;
    }

    values.for_each([&](Scalar<T> item) { function(item.value()); });
}

template <InputValidity Validity, template <typename> typename COLLECTION, typename T, typename Function>
void visit_collection_values(const In<TS<COLLECTION<T>, G>, Validity> &values, Function &&function) {
    if constexpr (Validity == InputValidity::optional) {
        if (!values.valid()) {
            return;
        }
    }

    const auto items = values.value_view();
    if constexpr (is_list_v<COLLECTION<T>>) {
        for (auto index = std::size_t{}; index < items.size(); ++index) {
            function(items[index].value());
        }
    } else {
        items.for_each([&](Scalar<T> item) { function(item.value()); });
    }
}

template <typename Reducer, InputValidity Validity, typename Collection>
auto calculate_collection_value(const Collection &values) {
    auto reducer = Reducer{};
    visit_collection_values<Validity>(values, [&](auto value) { reducer.add(value); });
    return reducer.result();
}

template <typename T, typename Reducer, bool RequireReady> struct time_series_window_reduction_impl {
    In<TSW<T, WINDOW_PERIOD, WINDOW_MINIMUM, G>, optional> values;
    Out<TS<typename Reducer::output_type, RESULT_G>> output;

    static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
        if constexpr (std::same_as<Reducer, sum_reducer<T>>) {
            return TimeSeriesGuarantee::ordinary;
        }
        return result_guarantee(arguments);
    }

    void evaluate() const {
        if (!values.valid() || (RequireReady && !values.all_valid())) {
            output.invalidate();
            return;
        }

        auto reducer = Reducer{};
        values.for_each_value([&](Scalar<T> value) { reducer.add(value.value()); });
        const auto result = reducer.result();
        if constexpr (requires { result.has_value(); }) {
            if (result) {
                output.set(*result);
            } else {
                output.invalidate();
            }
        } else {
            output.set(result);
        }
    }
};

template <typename T, typename Reducer> struct time_series_window_reduction_default_impl {
    In<TSW<T, WINDOW_PERIOD, WINDOW_MINIMUM, G>, optional> values;
    In<TS<T>, optional> default_value;
    Out<TS<T>> output;

    void evaluate() const {
        if (!values.valid() || !values.all_valid()) {
            output.invalidate();
            return;
        }

        auto reducer = Reducer{};
        values.for_each_value([&](Scalar<T> value) { reducer.add(value.value()); });
        const auto result = reducer.result();
        if (result) {
            if (values.modified() || !output.valid()) {
                output.set(*result);
            }
            return;
        }

        if (default_value.valid()) {
            output.set(default_value.value());
            return;
        }

        output.invalidate();
    }
};

template <typename T, typename Reducer, InputValidity Validity> struct time_series_list_reduction_impl {
    In<TSL<TS<T, G>, SIZE, G>, Validity> values;
    Out<TS<T, RESULT_G>> output;

    static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
        return result_guarantee(arguments);
    }

    void evaluate() const {
        auto reducer = Reducer{};
        if constexpr (Validity == InputValidity::optional) {
            if (values.valid()) {
                values.for_each_value([&](auto item) {
                    if (item.valid()) {
                        reducer.add(item.value_view());
                    }
                });
            }
        } else {
            values.for_each_value([&](auto item) { reducer.add(item.value_view()); });
        }
        const auto result = reducer.result();
        if (result) {
            output.set_value(*result);
        } else {
            output.invalidate();
        }
    }
};

template <typename T, typename Reducer, InputValidity Validity> struct time_series_list_reduction_default_impl {
    In<TSL<TS<T, G>, SIZE, G>, Validity> values;
    In<TS<T>, optional> default_value;
    Out<TS<T>> output;

    void evaluate() const {
        auto reducer = Reducer{};
        if constexpr (Validity != InputValidity::optional) {
            values.for_each_value([&](auto item) {
                reducer.add(item.value_view());
            });
        } else if (values.valid()) {
            values.for_each_value([&](auto item) {
                if (item.valid()) {
                    reducer.add(item.value_view());
                }
            });
        }
        const auto result = reducer.result();
        if (result) {
            if (values.modified() || !output.valid()) {
                output.set_value(*result);
            }
            return;
        }

        if (default_value.valid()) {
            output.set_value(default_value.value_view());
            return;
        }

        output.invalidate();
    }
};

template <template <typename> typename COLLECTION, typename T, typename REDUCER, InputValidity VALIDITY>
struct scalar_collection_reduction_impl {
    In<TS<COLLECTION<T>, G>, VALIDITY> values;
    Out<TS<typename REDUCER::output_type, RESULT_G>> output;

    static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
        if constexpr (std::same_as<REDUCER, sum_reducer<T>>) {
            return sum_result_guarantee<VALIDITY>(arguments);
        } else {
            return result_guarantee(arguments);
        }
    }

    void evaluate() const {
        const auto result = calculate_collection_value<REDUCER, VALIDITY>(values);
        if constexpr (requires { result.has_value(); }) {
            if (result) {
                output.set(*result);
            } else {
                output.invalidate();
            }
        } else {
            output.set(result);
        }
    }
};

template <typename COLLECTION, typename REDUCER, InputValidity VALIDITY> struct collection_reduction_default_impl {
    using T = typename REDUCER::output_type;

    In<COLLECTION, VALIDITY> values;
    In<TS<T>, optional> default_value;
    Out<TS<T>> output;

    void evaluate() const {
        const auto result = calculate_collection_value<REDUCER, VALIDITY>(values);
        if (result) {
            if (values.modified() || !output.valid()) {
                output.set(*result);
            }
            return;
        }

        if (default_value.valid()) {
            output.set(default_value.value());
            return;
        }

        output.invalidate();
    }
};

template <typename T, typename REDUCER, InputValidity VALIDITY> struct scalar_dict_reduction_impl {
    In<TS<Dict<KEY, T>, G>, VALIDITY> values;
    Out<TS<typename REDUCER::output_type, RESULT_G>> output;

    static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
        if constexpr (std::same_as<REDUCER, sum_reducer<T>>) {
            return sum_result_guarantee<VALIDITY>(arguments);
        } else {
            return result_guarantee(arguments);
        }
    }

    void evaluate() const {
        const auto result = calculate_collection_value<REDUCER, VALIDITY>(values);
        if constexpr (requires { result.has_value(); }) {
            if (result) {
                output.set(*result);
            } else {
                output.invalidate();
            }
        } else {
            output.set(result);
        }
    }
};

template <typename T, typename Reducer> struct scalar_variadic_extrema_impl {
    In<TSL<TS<T, G>, SIZE, G>, optional> values;
    Scalar<List<byte>> required_inputs;
    In<TS<T>, optional> default_value;
    Out<TS<T>> output;

    void evaluate() const {
        auto reducer = Reducer{};
        for (auto index = std::size_t{}; index < values.size(); ++index) {
            const auto value = values[index];
            if (value.valid()) {
                reducer.add(value.value_view());
                continue;
            }
            if (required_inputs[index].value() == byte{1}) {
                output.invalidate();
                return;
            }
        }

        const auto result = reducer.result();
        if (result) {
            if (values.modified() || !output.valid()) {
                output.set_value(*result);
            }
        } else if (default_value.valid()) {
            if (values.modified() || default_value.modified() || !output.valid()) {
                output.set_value(default_value.value_view());
            }
        } else {
            output.invalidate();
        }
    }
};

struct extrema_variadic {
    struct Inputs {
        wp<> values;
        std::vector<byte> required_inputs;
        bool all_required{};
    };

    template <typename Values> static Inputs prepare(const Values &values) {
        auto items = std::vector<WiringPoint>{};
        auto required_inputs = std::vector<byte>{};
        auto all_required = true;
        items.reserve(values.size());
        required_inputs.reserve(values.size());
        for (auto index = std::size_t{}; index < values.size(); ++index) {
            const auto argument = values[index];
            if (argument.is_scalar()) {
                items.push_back(static_cast<WiringPoint>(operators::const_(argument)));
            } else {
                items.push_back(argument.time_series());
            }
            const auto required = !argument.requires_optional();
            required_inputs.push_back(required ? byte{1} : byte{0});
            all_required &= required;
        }
        return {tsl(std::span<const WiringPoint>{items}), std::move(required_inputs), all_required};
    }

    template <typename T, template <typename> typename Reducer, typename Operation, typename Values,
              typename Options>
    static wp<> wire_typed(const Values &values, const Options &options, const Operation &operation) {
        auto inputs = prepare(values);
        const auto candidates = wp<TSL<TS<T>, SIZE>>{inputs.values};
        const auto default_value = options.find("default_value");
        if (inputs.all_required) {
            if (default_value) {
                return wp<>{operation("values"_n = candidates, "default_value"_n = *default_value)};
            }
            return wp<>{operation("values"_n = candidates)};
        }

        static const auto implementation = node<scalar_variadic_extrema_impl<T, Reducer<T>>>();
        if (default_value) {
            return wp<>{implementation("values"_n = candidates,
                                       "required_inputs"_n = ScalarValue<List<byte>>{inputs.required_inputs},
                                       "default_value"_n = *default_value)};
        }
        return wp<>{implementation("values"_n = candidates,
                                   "required_inputs"_n = ScalarValue<List<byte>>{inputs.required_inputs},
                                   "default_value"_n = operators::nothing[type<TS<T>>]())};
    }

    template <template <typename> typename Reducer, typename Operation, typename Values, typename Options>
    static wp<> wire(const Values &values, const Options &options, const Operation &operation) {
        const auto *type = scalar_type(values[0].type());
        if (type == &int64_type()) {
            return wire_typed<i64, Reducer>(values, options, operation);
        }
        if (type == &double_type()) {
            return wire_typed<double, Reducer>(values, options, operation);
        }
        if (type == &string_type()) {
            return wire_typed<string, Reducer>(values, options, operation);
        }
        if (type == &date_type()) {
            return wire_typed<date_t, Reducer>(values, options, operation);
        }
        if (type == &evaluation_time_type()) {
            return wire_typed<date_time_t, Reducer>(values, options, operation);
        }
        if (type == &timedelta_type()) {
            return wire_typed<timedelta_t, Reducer>(values, options, operation);
        }
        if (type == &time_of_day_type()) {
            return wire_typed<time_of_day_t, Reducer>(values, options, operation);
        }
        throw WiringError{"min_ and max_ require values with one ordered scalar type"};
    }

    static RequirementResult require(const WiringArguments &arguments) {
        const ScalarType *value_type = nullptr;
        const ScalarType *default_type = nullptr;
        auto value_count = std::size_t{};
        for (auto index = std::size_t{}; index < arguments.size(); ++index) {
            const auto name = arguments.argument_name(index).text();
            const auto *type = scalar_type(arguments.original_type(index));
            if (name == "default_value") {
                if (type == nullptr || !ordered(*type)) {
                    return reject("default_value must have an ordered scalar type");
                }
                default_type = type;
                continue;
            }

            if (!positional(name)) {
                return reject("the only named option for min_ and max_ is default_value");
            }
            if (type == nullptr || !ordered(*type) || (value_type != nullptr && value_type != type)) {
                return reject("min_ and max_ require values with one ordered scalar type");
            }
            value_type = type;
            ++value_count;
        }

        if (value_count == 0) {
            return reject("min_ and max_ require at least one value");
        }
        if (default_type != nullptr && default_type != value_type) {
            return reject("default_value must have the same ordered scalar type as the values");
        }
        return accept;
    }

    static const ScalarType *scalar_type(const Type &type) {
        if (const auto *scalar = type_cast<ScalarType>(&type); scalar != nullptr) {
            return scalar;
        }

        const auto *time_series = type_cast<TimeSeriesType>(&type);
        if (time_series == nullptr) {
            return nullptr;
        }

        const auto *value = type_cast<TimeSeriesValueType>(&time_series->dereferenced_type());
        return value == nullptr ? nullptr : &value->value_type();
    }

    static bool ordered(const ScalarType &type) {
        return &type == &int64_type() || &type == &double_type() || &type == &string_type() ||
               &type == &date_type() || &type == &evaluation_time_type() || &type == &timedelta_type() ||
               &type == &time_of_day_type();
    }

    static bool positional(std::string_view name) {
        if (name.empty()) {
            return false;
        }
        for (const auto character : name) {
            if (character < '0' || character > '9') {
                return false;
            }
        }
        return true;
    }
};

struct sum_reduction_overloads {
    // Collection sum.
    overload<sum_, time_series_window_reduction_impl<i64, sum_reducer<i64>, false>> sum_tsw_i64;
    overload<sum_, time_series_window_reduction_impl<double, sum_reducer<double>, false>> sum_tsw_double;

    template <typename T, InputValidity Validity> struct sum_tsl_impl {
        In<TSL<TS<T, G>, SIZE, G>, Validity> values;
        Out<TS<T, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return sum_result_guarantee<Validity>(arguments);
        }

        void evaluate() const {
            output.set(calculate_collection_value<sum_reducer<T>, Validity>(values));
        }
    };

    template <typename T, InputValidity Validity> struct sum_tsd_impl {
        In<TSD<KEY, TS<T, G>, G>, Validity> values;
        Out<TS<T, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return sum_result_guarantee<Validity>(arguments);
        }

        void evaluate() const {
            output.set(calculate_collection_value<sum_reducer<T>, Validity>(values));
        }
    };

    template <typename T, InputValidity Validity> struct sum_tss_impl {
        In<TSS<T, G>, Validity> values;
        Out<TS<T, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return sum_result_guarantee<Validity>(arguments);
        }

        void evaluate() const {
            output.set(calculate_collection_value<sum_reducer<T>, Validity>(values));
        }
    };

    template <typename T> using sum_tsl_all_valid_family = sum_tsl_impl<T, InputValidity::all_valid>;
    template <typename T> using sum_tsl_optional_family = sum_tsl_impl<T, InputValidity::optional>;
    template <typename T> using sum_tsd_all_valid_family = sum_tsd_impl<T, InputValidity::all_valid>;
    template <typename T> using sum_tsd_optional_family = sum_tsd_impl<T, InputValidity::optional>;
    template <typename T> using sum_tss_all_valid_family = sum_tss_impl<T, InputValidity::all_valid>;
    template <typename T> using sum_tss_optional_family = sum_tss_impl<T, InputValidity::optional>;

    instantiate_overloads<sum_, sum_tsl_all_valid_family, i64, double> sum_tsl_all_valid;
    instantiate_overloads<sum_, sum_tsl_optional_family, i64, double> sum_tsl_optional;
    instantiate_overloads<sum_, sum_tsd_all_valid_family, i64, double> sum_tsd_all_valid;
    instantiate_overloads<sum_, sum_tsd_optional_family, i64, double> sum_tsd_optional;
    instantiate_overloads<sum_, sum_tss_all_valid_family, i64, double> sum_tss_all_valid;
    instantiate_overloads<sum_, sum_tss_optional_family, i64, double> sum_tss_optional;

    template <typename T>
    using sum_scalar_list_required_family =
        scalar_collection_reduction_impl<List, T, sum_reducer<T>, required>;
    template <typename T>
    using sum_scalar_list_optional_family =
        scalar_collection_reduction_impl<List, T, sum_reducer<T>, optional>;
    template <typename T>
    using sum_scalar_set_required_family =
        scalar_collection_reduction_impl<Set, T, sum_reducer<T>, required>;
    template <typename T>
    using sum_scalar_set_optional_family =
        scalar_collection_reduction_impl<Set, T, sum_reducer<T>, optional>;

    instantiate_overloads<sum_, sum_scalar_list_required_family, i64, double> sum_scalar_list_required;
    instantiate_overloads<sum_, sum_scalar_list_optional_family, i64, double> sum_scalar_list_optional;
    instantiate_overloads<sum_, sum_scalar_set_required_family, i64, double> sum_scalar_set_required;
    instantiate_overloads<sum_, sum_scalar_set_optional_family, i64, double> sum_scalar_set_optional;

    template <typename T>
    using sum_scalar_dict_required_family = scalar_dict_reduction_impl<T, sum_reducer<T>, required>;
    template <typename T>
    using sum_scalar_dict_optional_family = scalar_dict_reduction_impl<T, sum_reducer<T>, optional>;

    instantiate_overloads<sum_, sum_scalar_dict_required_family, i64, double> sum_scalar_dict_required;
    instantiate_overloads<sum_, sum_scalar_dict_optional_family, i64, double> sum_scalar_dict_optional;
};

struct min_scalar_overloads {
    template <typename T> using min_pair_impl = scalar_pair_reduction_impl<T, minimum_view_reducer<T>, required,
                                                                           required>;
    template <typename T> using min_pair_lhs_optional_impl =
        scalar_pair_reduction_impl<T, minimum_view_reducer<T>, optional, required>;
    template <typename T> using min_pair_rhs_optional_impl =
        scalar_pair_reduction_impl<T, minimum_view_reducer<T>, required, optional>;
    template <typename T> using min_pair_optional_impl =
        scalar_pair_reduction_impl<T, minimum_view_reducer<T>, optional, optional>;
    instantiate_overloads<min_, min_pair_impl, i64, double, string, date_t, date_time_t, timedelta_t, time_of_day_t>
        min_ts_scalar;
    instantiate_overloads<min_, min_pair_lhs_optional_impl, i64, double, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        min_ts_scalar_lhs_optional;
    instantiate_overloads<min_, min_pair_rhs_optional_impl, i64, double, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        min_ts_scalar_rhs_optional;
    instantiate_overloads<min_, min_pair_optional_impl, i64, double, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        min_ts_scalar_optional;
    overload<min_> min_ts_scalar_unary{graph(
        [](wp<TS<ORDERED_SCALAR>, "values"_n, optional> values) { return values.as<TS<ORDERED_SCALAR>>(); })};

    overload<min_> min_ts_scalar_variadic{graph(
        require = extrema_variadic::require,
        [](wp<TSB<EXTREMA_POSITIONAL>, "values"_n, var_args, required> values,
           wp<TSB<EXTREMA_NAMED>, "options"_n, var_kwargs, optional> options) {
            return extrema_variadic::wire<minimum_view_reducer>(values, options, operators::min_);
        })};

    overload<min_> min_ts_scalar_variadic_optional{graph(
        require = extrema_variadic::require,
        [](wp<TSB<EXTREMA_POSITIONAL>, "values"_n, var_args, optional> values,
           wp<TSB<EXTREMA_NAMED>, "options"_n, var_kwargs, optional> options) {
            return extrema_variadic::wire<minimum_view_reducer>(values, options, operators::min_);
        })};
};

struct min_reduction_overloads {
    // Collection minimum.
    overload<min_, time_series_window_reduction_impl<i64, minimum_reducer<i64>, true>> min_tsw_i64;
    overload<min_, time_series_window_reduction_impl<double, minimum_reducer<double>, true>> min_tsw_double;
    overload<min_, time_series_window_reduction_default_impl<i64, minimum_reducer<i64>>>
        min_tsw_i64_default_value;
    overload<min_, time_series_window_reduction_default_impl<double, minimum_reducer<double>>>
        min_tsw_double_default_value;

    template <typename T, InputValidity Validity> struct min_tsl_impl {
        In<TSL<TS<T, G>, SIZE, G>, Validity> values;
        Out<TS<T, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return result_guarantee(arguments);
        }

        void evaluate() const {
            const auto minimum = calculate_collection_value<minimum_reducer<T>, Validity>(values);
            if (minimum) {
                output.set(*minimum);
                return;
            }
            output.invalidate();
        }
    };

    template <typename T, InputValidity Validity> struct min_tsd_impl {
        In<TSD<KEY, TS<T, G>, G>, Validity> values;
        Out<TS<T, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return result_guarantee(arguments);
        }

        void evaluate() const {
            const auto minimum = calculate_collection_value<minimum_reducer<T>, Validity>(values);
            if (minimum) {
                output.set(*minimum);
                return;
            }
            output.invalidate();
        }
    };

    template <typename T, InputValidity Validity> struct min_tss_impl {
        In<TSS<T, G>, Validity> values;
        Out<TS<T, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return result_guarantee(arguments);
        }

        void evaluate() const {
            const auto minimum = calculate_collection_value<minimum_reducer<T>, Validity>(values);
            if (minimum) {
                output.set(*minimum);
                return;
            }
            output.invalidate();
        }
    };

    template <typename T> using min_tsl_all_valid_family = min_tsl_impl<T, InputValidity::all_valid>;
    template <typename T> using min_tsl_optional_family = min_tsl_impl<T, InputValidity::optional>;
    template <typename T> using min_tsd_all_valid_family = min_tsd_impl<T, InputValidity::all_valid>;
    template <typename T> using min_tsd_optional_family = min_tsd_impl<T, InputValidity::optional>;
    template <typename T> using min_tss_all_valid_family = min_tss_impl<T, InputValidity::all_valid>;
    template <typename T> using min_tss_optional_family = min_tss_impl<T, InputValidity::optional>;

    instantiate_overloads<min_, min_tsl_all_valid_family, i64, double> min_tsl_all_valid;
    instantiate_overloads<min_, min_tsl_optional_family, i64, double> min_tsl_optional;
    instantiate_overloads<min_, min_tsd_all_valid_family, i64, double> min_tsd_all_valid;
    instantiate_overloads<min_, min_tsd_optional_family, i64, double> min_tsd_optional;
    instantiate_overloads<min_, min_tss_all_valid_family, i64, double> min_tss_all_valid;
    instantiate_overloads<min_, min_tss_optional_family, i64, double> min_tss_optional;

    template <typename T> using min_tsl_view_all_valid_family =
        time_series_list_reduction_impl<T, minimum_view_reducer<T>, InputValidity::all_valid>;
    template <typename T> using min_tsl_view_optional_family =
        time_series_list_reduction_impl<T, minimum_view_reducer<T>, optional>;
    instantiate_overloads<min_, min_tsl_view_all_valid_family, string, date_t, date_time_t, timedelta_t, time_of_day_t>
        min_tsl_ordered_scalar_all_valid;
    instantiate_overloads<min_, min_tsl_view_optional_family, string, date_t, date_time_t, timedelta_t, time_of_day_t>
        min_tsl_ordered_scalar_optional;

    template <typename T, InputValidity Validity>
    using min_tsl_default_family =
        collection_reduction_default_impl<TSL<TS<T, G>, SIZE, G>, minimum_reducer<T>, Validity>;
    template <typename T, InputValidity Validity>
    using min_tsd_default_family =
        collection_reduction_default_impl<TSD<KEY, TS<T, G>, G>, minimum_reducer<T>, Validity>;
    template <typename T, InputValidity Validity>
    using min_tss_default_family = collection_reduction_default_impl<TSS<T, G>, minimum_reducer<T>, Validity>;

    template <typename T> using min_tsl_default_all_valid_family = min_tsl_default_family<T, InputValidity::all_valid>;
    template <typename T> using min_tsl_default_optional_family = min_tsl_default_family<T, optional>;
    template <typename T> using min_tsd_default_all_valid_family = min_tsd_default_family<T, InputValidity::all_valid>;
    template <typename T> using min_tsd_default_optional_family = min_tsd_default_family<T, optional>;
    template <typename T> using min_tss_default_all_valid_family = min_tss_default_family<T, InputValidity::all_valid>;
    template <typename T> using min_tss_default_optional_family = min_tss_default_family<T, optional>;

    instantiate_overloads<min_, min_tsl_default_all_valid_family, i64, double> min_tsl_default_value_all_valid;
    instantiate_overloads<min_, min_tsl_default_optional_family, i64, double> min_tsl_default_value_optional;
    instantiate_overloads<min_, min_tsd_default_all_valid_family, i64, double> min_tsd_default_value_all_valid;
    instantiate_overloads<min_, min_tsd_default_optional_family, i64, double> min_tsd_default_value_optional;
    instantiate_overloads<min_, min_tss_default_all_valid_family, i64, double> min_tss_default_value_all_valid;
    instantiate_overloads<min_, min_tss_default_optional_family, i64, double> min_tss_default_value_optional;

    template <typename T> using min_tsl_view_default_all_valid_family =
        time_series_list_reduction_default_impl<T, minimum_view_reducer<T>, InputValidity::all_valid>;
    template <typename T> using min_tsl_view_default_optional_family =
        time_series_list_reduction_default_impl<T, minimum_view_reducer<T>, optional>;
    instantiate_overloads<min_, min_tsl_view_default_all_valid_family, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        min_tsl_ordered_scalar_default_value_all_valid;
    instantiate_overloads<min_, min_tsl_view_default_optional_family, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        min_tsl_ordered_scalar_default_value_optional;

    template <typename T>
    using min_scalar_list_required_family =
        scalar_collection_reduction_impl<List, T, minimum_reducer<T>, required>;
    template <typename T>
    using min_scalar_list_optional_family =
        scalar_collection_reduction_impl<List, T, minimum_reducer<T>, optional>;
    template <typename T>
    using min_scalar_set_required_family =
        scalar_collection_reduction_impl<Set, T, minimum_reducer<T>, required>;
    template <typename T>
    using min_scalar_set_optional_family =
        scalar_collection_reduction_impl<Set, T, minimum_reducer<T>, optional>;

    instantiate_overloads<min_, min_scalar_list_required_family, i64, double> min_scalar_list_required;
    instantiate_overloads<min_, min_scalar_list_optional_family, i64, double> min_scalar_list_optional;
    instantiate_overloads<min_, min_scalar_set_required_family, i64, double> min_scalar_set_required;
    instantiate_overloads<min_, min_scalar_set_optional_family, i64, double> min_scalar_set_optional;

    template <typename T, InputValidity Validity>
    using min_scalar_list_default_family =
        collection_reduction_default_impl<TS<List<T>, G>, minimum_reducer<T>, Validity>;
    template <typename T, InputValidity Validity>
    using min_scalar_set_default_family =
        collection_reduction_default_impl<TS<Set<T>, G>, minimum_reducer<T>, Validity>;
    template <typename T> using min_scalar_list_default_required_family = min_scalar_list_default_family<T, required>;
    template <typename T> using min_scalar_list_default_optional_family = min_scalar_list_default_family<T, optional>;
    template <typename T> using min_scalar_set_default_required_family = min_scalar_set_default_family<T, required>;
    template <typename T> using min_scalar_set_default_optional_family = min_scalar_set_default_family<T, optional>;

    instantiate_overloads<min_, min_scalar_list_default_required_family, i64, double>
        min_scalar_list_default_value_required;
    instantiate_overloads<min_, min_scalar_list_default_optional_family, i64, double>
        min_scalar_list_default_value_optional;
    instantiate_overloads<min_, min_scalar_set_default_required_family, i64, double>
        min_scalar_set_default_value_required;
    instantiate_overloads<min_, min_scalar_set_default_optional_family, i64, double>
        min_scalar_set_default_value_optional;

    template <typename T>
    using min_scalar_dict_required_family = scalar_dict_reduction_impl<T, minimum_reducer<T>, required>;
    template <typename T>
    using min_scalar_dict_optional_family = scalar_dict_reduction_impl<T, minimum_reducer<T>, optional>;

    instantiate_overloads<min_, min_scalar_dict_required_family, i64, double> min_scalar_dict_required;
    instantiate_overloads<min_, min_scalar_dict_optional_family, i64, double> min_scalar_dict_optional;

    template <typename T, InputValidity Validity>
    using min_scalar_dict_default_family =
        collection_reduction_default_impl<TS<Dict<KEY, T>, G>, minimum_reducer<T>, Validity>;
    template <typename T> using min_scalar_dict_default_required_family =
        min_scalar_dict_default_family<T, required>;
    template <typename T> using min_scalar_dict_default_optional_family =
        min_scalar_dict_default_family<T, optional>;

    instantiate_overloads<min_, min_scalar_dict_default_required_family, i64, double>
        min_scalar_dict_default_value_required;
    instantiate_overloads<min_, min_scalar_dict_default_optional_family, i64, double>
        min_scalar_dict_default_value_optional;
};

struct min_tss_date_time_reduction_overloads {
    instantiate_overloads<min_, min_reduction_overloads::min_tss_all_valid_family, date_time_t>
        min_tss_date_time_all_valid;
    instantiate_overloads<min_, min_reduction_overloads::min_tss_optional_family, date_time_t>
        min_tss_date_time_optional;
};

struct min_tss_time_of_day_reduction_overloads {
    instantiate_overloads<min_, min_reduction_overloads::min_tss_all_valid_family, time_of_day_t>
        min_tss_time_of_day_all_valid;
    instantiate_overloads<min_, min_reduction_overloads::min_tss_optional_family, time_of_day_t>
        min_tss_time_of_day_optional;
};

struct max_scalar_overloads {
    template <typename T> using max_pair_impl = scalar_pair_reduction_impl<T, maximum_view_reducer<T>, required,
                                                                           required>;
    template <typename T> using max_pair_lhs_optional_impl =
        scalar_pair_reduction_impl<T, maximum_view_reducer<T>, optional, required>;
    template <typename T> using max_pair_rhs_optional_impl =
        scalar_pair_reduction_impl<T, maximum_view_reducer<T>, required, optional>;
    template <typename T> using max_pair_optional_impl =
        scalar_pair_reduction_impl<T, maximum_view_reducer<T>, optional, optional>;
    instantiate_overloads<max_, max_pair_impl, i64, double, string, date_t, date_time_t, timedelta_t, time_of_day_t>
        max_ts_scalar;
    instantiate_overloads<max_, max_pair_lhs_optional_impl, i64, double, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        max_ts_scalar_lhs_optional;
    instantiate_overloads<max_, max_pair_rhs_optional_impl, i64, double, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        max_ts_scalar_rhs_optional;
    instantiate_overloads<max_, max_pair_optional_impl, i64, double, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        max_ts_scalar_optional;
    overload<max_> max_ts_scalar_unary{graph(
        [](wp<TS<ORDERED_SCALAR>, "values"_n, optional> values) { return values.as<TS<ORDERED_SCALAR>>(); })};

    overload<max_> max_ts_scalar_variadic{graph(
        require = extrema_variadic::require,
        [](wp<TSB<EXTREMA_POSITIONAL>, "values"_n, var_args, required> values,
           wp<TSB<EXTREMA_NAMED>, "options"_n, var_kwargs, optional> options) {
            return extrema_variadic::wire<maximum_view_reducer>(values, options, operators::max_);
        })};

    overload<max_> max_ts_scalar_variadic_optional{graph(
        require = extrema_variadic::require,
        [](wp<TSB<EXTREMA_POSITIONAL>, "values"_n, var_args, optional> values,
           wp<TSB<EXTREMA_NAMED>, "options"_n, var_kwargs, optional> options) {
            return extrema_variadic::wire<maximum_view_reducer>(values, options, operators::max_);
        })};
};

struct max_reduction_overloads {
    // Collection maximum.
    overload<max_, time_series_window_reduction_impl<i64, maximum_reducer<i64>, true>> max_tsw_i64;
    overload<max_, time_series_window_reduction_impl<double, maximum_reducer<double>, true>> max_tsw_double;
    overload<max_, time_series_window_reduction_default_impl<i64, maximum_reducer<i64>>>
        max_tsw_i64_default_value;
    overload<max_, time_series_window_reduction_default_impl<double, maximum_reducer<double>>>
        max_tsw_double_default_value;

    template <typename T, InputValidity Validity> struct max_tsl_impl {
        In<TSL<TS<T, G>, SIZE, G>, Validity> values;
        Out<TS<T, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return result_guarantee(arguments);
        }

        void evaluate() const {
            const auto maximum = calculate_collection_value<maximum_reducer<T>, Validity>(values);
            if (maximum) {
                output.set(*maximum);
                return;
            }
            output.invalidate();
        }
    };

    template <typename T, InputValidity Validity> struct max_tsd_impl {
        In<TSD<KEY, TS<T, G>, G>, Validity> values;
        Out<TS<T, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return result_guarantee(arguments);
        }

        void evaluate() const {
            const auto maximum = calculate_collection_value<maximum_reducer<T>, Validity>(values);
            if (maximum) {
                output.set(*maximum);
                return;
            }
            output.invalidate();
        }
    };

    template <typename T, InputValidity Validity> struct max_tss_impl {
        In<TSS<T, G>, Validity> values;
        Out<TS<T, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return result_guarantee(arguments);
        }

        void evaluate() const {
            const auto maximum = calculate_collection_value<maximum_reducer<T>, Validity>(values);
            if (maximum) {
                output.set(*maximum);
                return;
            }
            output.invalidate();
        }
    };

    template <typename T> using max_tsl_all_valid_family = max_tsl_impl<T, InputValidity::all_valid>;
    template <typename T> using max_tsl_optional_family = max_tsl_impl<T, InputValidity::optional>;
    template <typename T> using max_tsd_all_valid_family = max_tsd_impl<T, InputValidity::all_valid>;
    template <typename T> using max_tsd_optional_family = max_tsd_impl<T, InputValidity::optional>;
    template <typename T> using max_tss_all_valid_family = max_tss_impl<T, InputValidity::all_valid>;
    template <typename T> using max_tss_optional_family = max_tss_impl<T, InputValidity::optional>;

    instantiate_overloads<max_, max_tsl_all_valid_family, i64, double> max_tsl_all_valid;
    instantiate_overloads<max_, max_tsl_optional_family, i64, double> max_tsl_optional;
    instantiate_overloads<max_, max_tsd_all_valid_family, i64, double> max_tsd_all_valid;
    instantiate_overloads<max_, max_tsd_optional_family, i64, double> max_tsd_optional;
    instantiate_overloads<max_, max_tss_all_valid_family, i64, double> max_tss_all_valid;
    instantiate_overloads<max_, max_tss_optional_family, i64, double> max_tss_optional;

    template <typename T> using max_tsl_view_all_valid_family =
        time_series_list_reduction_impl<T, maximum_view_reducer<T>, InputValidity::all_valid>;
    template <typename T> using max_tsl_view_optional_family =
        time_series_list_reduction_impl<T, maximum_view_reducer<T>, optional>;
    instantiate_overloads<max_, max_tsl_view_all_valid_family, string, date_t, date_time_t, timedelta_t, time_of_day_t>
        max_tsl_ordered_scalar_all_valid;
    instantiate_overloads<max_, max_tsl_view_optional_family, string, date_t, date_time_t, timedelta_t, time_of_day_t>
        max_tsl_ordered_scalar_optional;

    template <typename T, InputValidity Validity>
    using max_tsl_default_family =
        collection_reduction_default_impl<TSL<TS<T, G>, SIZE, G>, maximum_reducer<T>, Validity>;
    template <typename T, InputValidity Validity>
    using max_tsd_default_family =
        collection_reduction_default_impl<TSD<KEY, TS<T, G>, G>, maximum_reducer<T>, Validity>;
    template <typename T, InputValidity Validity>
    using max_tss_default_family = collection_reduction_default_impl<TSS<T, G>, maximum_reducer<T>, Validity>;

    template <typename T> using max_tsl_default_all_valid_family = max_tsl_default_family<T, InputValidity::all_valid>;
    template <typename T> using max_tsl_default_optional_family = max_tsl_default_family<T, optional>;
    template <typename T> using max_tsd_default_all_valid_family = max_tsd_default_family<T, InputValidity::all_valid>;
    template <typename T> using max_tsd_default_optional_family = max_tsd_default_family<T, optional>;
    template <typename T> using max_tss_default_all_valid_family = max_tss_default_family<T, InputValidity::all_valid>;
    template <typename T> using max_tss_default_optional_family = max_tss_default_family<T, optional>;

    instantiate_overloads<max_, max_tsl_default_all_valid_family, i64, double> max_tsl_default_value_all_valid;
    instantiate_overloads<max_, max_tsl_default_optional_family, i64, double> max_tsl_default_value_optional;
    instantiate_overloads<max_, max_tsd_default_all_valid_family, i64, double> max_tsd_default_value_all_valid;
    instantiate_overloads<max_, max_tsd_default_optional_family, i64, double> max_tsd_default_value_optional;
    instantiate_overloads<max_, max_tss_default_all_valid_family, i64, double> max_tss_default_value_all_valid;
    instantiate_overloads<max_, max_tss_default_optional_family, i64, double> max_tss_default_value_optional;

    template <typename T> using max_tsl_view_default_all_valid_family =
        time_series_list_reduction_default_impl<T, maximum_view_reducer<T>, InputValidity::all_valid>;
    template <typename T> using max_tsl_view_default_optional_family =
        time_series_list_reduction_default_impl<T, maximum_view_reducer<T>, optional>;
    instantiate_overloads<max_, max_tsl_view_default_all_valid_family, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        max_tsl_ordered_scalar_default_value_all_valid;
    instantiate_overloads<max_, max_tsl_view_default_optional_family, string, date_t, date_time_t, timedelta_t,
                          time_of_day_t>
        max_tsl_ordered_scalar_default_value_optional;

    template <typename T>
    using max_scalar_list_required_family =
        scalar_collection_reduction_impl<List, T, maximum_reducer<T>, required>;
    template <typename T>
    using max_scalar_list_optional_family =
        scalar_collection_reduction_impl<List, T, maximum_reducer<T>, optional>;
    template <typename T>
    using max_scalar_set_required_family =
        scalar_collection_reduction_impl<Set, T, maximum_reducer<T>, required>;
    template <typename T>
    using max_scalar_set_optional_family =
        scalar_collection_reduction_impl<Set, T, maximum_reducer<T>, optional>;

    instantiate_overloads<max_, max_scalar_list_required_family, i64, double> max_scalar_list_required;
    instantiate_overloads<max_, max_scalar_list_optional_family, i64, double> max_scalar_list_optional;
    instantiate_overloads<max_, max_scalar_set_required_family, i64, double> max_scalar_set_required;
    instantiate_overloads<max_, max_scalar_set_optional_family, i64, double> max_scalar_set_optional;

    template <typename T, InputValidity Validity>
    using max_scalar_list_default_family =
        collection_reduction_default_impl<TS<List<T>, G>, maximum_reducer<T>, Validity>;
    template <typename T, InputValidity Validity>
    using max_scalar_set_default_family =
        collection_reduction_default_impl<TS<Set<T>, G>, maximum_reducer<T>, Validity>;
    template <typename T> using max_scalar_list_default_required_family = max_scalar_list_default_family<T, required>;
    template <typename T> using max_scalar_list_default_optional_family = max_scalar_list_default_family<T, optional>;
    template <typename T> using max_scalar_set_default_required_family = max_scalar_set_default_family<T, required>;
    template <typename T> using max_scalar_set_default_optional_family = max_scalar_set_default_family<T, optional>;

    instantiate_overloads<max_, max_scalar_list_default_required_family, i64, double>
        max_scalar_list_default_value_required;
    instantiate_overloads<max_, max_scalar_list_default_optional_family, i64, double>
        max_scalar_list_default_value_optional;
    instantiate_overloads<max_, max_scalar_set_default_required_family, i64, double>
        max_scalar_set_default_value_required;
    instantiate_overloads<max_, max_scalar_set_default_optional_family, i64, double>
        max_scalar_set_default_value_optional;

    template <typename T>
    using max_scalar_dict_required_family = scalar_dict_reduction_impl<T, maximum_reducer<T>, required>;
    template <typename T>
    using max_scalar_dict_optional_family = scalar_dict_reduction_impl<T, maximum_reducer<T>, optional>;

    instantiate_overloads<max_, max_scalar_dict_required_family, i64, double> max_scalar_dict_required;
    instantiate_overloads<max_, max_scalar_dict_optional_family, i64, double> max_scalar_dict_optional;

    template <typename T, InputValidity Validity>
    using max_scalar_dict_default_family =
        collection_reduction_default_impl<TS<Dict<KEY, T>, G>, maximum_reducer<T>, Validity>;
    template <typename T> using max_scalar_dict_default_required_family =
        max_scalar_dict_default_family<T, required>;
    template <typename T> using max_scalar_dict_default_optional_family =
        max_scalar_dict_default_family<T, optional>;

    instantiate_overloads<max_, max_scalar_dict_default_required_family, i64, double>
        max_scalar_dict_default_value_required;
    instantiate_overloads<max_, max_scalar_dict_default_optional_family, i64, double>
        max_scalar_dict_default_value_optional;
};

struct max_tss_time_of_day_reduction_overloads {
    instantiate_overloads<max_, max_reduction_overloads::max_tss_all_valid_family, time_of_day_t>
        max_tss_time_of_day_all_valid;
    instantiate_overloads<max_, max_reduction_overloads::max_tss_optional_family, time_of_day_t>
        max_tss_time_of_day_optional;
};

struct mean_reduction_overloads {
    // Collection mean.
    overload<mean, time_series_window_reduction_impl<i64, mean_reducer<i64>, true>> mean_tsw_i64;
    overload<mean, time_series_window_reduction_impl<double, mean_reducer<double>, true>> mean_tsw_double;

    template <typename T, InputValidity Validity> struct mean_tsl_impl {
        In<TSL<TS<T, G>, SIZE, G>, Validity> values;
        Out<TS<double, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return result_guarantee(arguments);
        }

        void evaluate() const {
            const auto mean = calculate_collection_value<mean_reducer<T>, Validity>(values);
            if (mean) {
                output.set(*mean);
                return;
            }
            output.invalidate();
        }
    };

    template <typename T, InputValidity Validity> struct mean_tsd_impl {
        In<TSD<KEY, TS<T, G>, G>, Validity> values;
        Out<TS<double, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return result_guarantee(arguments);
        }

        void evaluate() const {
            const auto mean = calculate_collection_value<mean_reducer<T>, Validity>(values);
            if (mean) {
                output.set(*mean);
                return;
            }
            output.invalidate();
        }
    };

    template <typename T, InputValidity Validity> struct mean_tss_impl {
        In<TSS<T, G>, Validity> values;
        Out<TS<double, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            return result_guarantee(arguments);
        }

        void evaluate() const {
            const auto mean = calculate_collection_value<mean_reducer<T>, Validity>(values);
            if (mean) {
                output.set(*mean);
                return;
            }
            output.invalidate();
        }
    };

    template <typename T> using mean_tsl_all_valid_family = mean_tsl_impl<T, InputValidity::all_valid>;
    template <typename T> using mean_tsl_optional_family = mean_tsl_impl<T, InputValidity::optional>;
    template <typename T> using mean_tsd_all_valid_family = mean_tsd_impl<T, InputValidity::all_valid>;
    template <typename T> using mean_tsd_optional_family = mean_tsd_impl<T, InputValidity::optional>;
    template <typename T> using mean_tss_all_valid_family = mean_tss_impl<T, InputValidity::all_valid>;
    template <typename T> using mean_tss_optional_family = mean_tss_impl<T, InputValidity::optional>;

    instantiate_overloads<mean, mean_tsl_all_valid_family, i64, double> mean_tsl_all_valid;
    instantiate_overloads<mean, mean_tsl_optional_family, i64, double> mean_tsl_optional;
    instantiate_overloads<mean, mean_tsd_all_valid_family, i64, double> mean_tsd_all_valid;
    instantiate_overloads<mean, mean_tsd_optional_family, i64, double> mean_tsd_optional;
    instantiate_overloads<mean, mean_tss_all_valid_family, i64, double> mean_tss_all_valid;
    instantiate_overloads<mean, mean_tss_optional_family, i64, double> mean_tss_optional;

    template <typename T>
    using mean_scalar_list_required_family =
        scalar_collection_reduction_impl<List, T, mean_reducer<T>, required>;
    template <typename T>
    using mean_scalar_list_optional_family =
        scalar_collection_reduction_impl<List, T, mean_reducer<T>, optional>;
    template <typename T>
    using mean_scalar_set_required_family =
        scalar_collection_reduction_impl<Set, T, mean_reducer<T>, required>;
    template <typename T>
    using mean_scalar_set_optional_family =
        scalar_collection_reduction_impl<Set, T, mean_reducer<T>, optional>;

    instantiate_overloads<mean, mean_scalar_list_required_family, i64, double> mean_scalar_list_required;
    instantiate_overloads<mean, mean_scalar_list_optional_family, i64, double> mean_scalar_list_optional;
    instantiate_overloads<mean, mean_scalar_set_required_family, i64, double> mean_scalar_set_required;
    instantiate_overloads<mean, mean_scalar_set_optional_family, i64, double> mean_scalar_set_optional;

    template <typename T>
    using mean_scalar_dict_required_family = scalar_dict_reduction_impl<T, mean_reducer<T>, required>;
    template <typename T>
    using mean_scalar_dict_optional_family = scalar_dict_reduction_impl<T, mean_reducer<T>, optional>;

    instantiate_overloads<mean, mean_scalar_dict_required_family, i64, double> mean_scalar_dict_required;
    instantiate_overloads<mean, mean_scalar_dict_optional_family, i64, double> mean_scalar_dict_optional;
};

} // namespace

void register_collection_reduction_operators() {
    register_overloads<sum_reduction_overloads>();
    register_overloads<min_scalar_overloads>();
    register_overloads<min_reduction_overloads>();
    register_overloads<min_tss_date_time_reduction_overloads>();
    register_overloads<min_tss_time_of_day_reduction_overloads>();
    register_overloads<max_scalar_overloads>();
    register_overloads<max_reduction_overloads>();
    register_overloads<max_tss_time_of_day_reduction_overloads>();
    register_overloads<mean_reduction_overloads>();
}

} // namespace hg::operators::details
