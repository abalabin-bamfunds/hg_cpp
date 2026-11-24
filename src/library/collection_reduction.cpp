#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/dict/type.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/set/type.hpp>
#include <hg/time_series/tsw/tsw_input.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>
#include <hg/type/time_series_type.hpp>
#include <hg/type/window_period.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

inline constexpr auto G = guarantee_variable<"COLLECTION_REDUCTION_G">;
inline constexpr auto RESULT_G = guarantee_variable<"COLLECTION_REDUCTION_RESULT_G">;
inline constexpr auto WINDOW_PERIOD = window_period_variable<"COLLECTION_REDUCTION_WINDOW_PERIOD">;
inline constexpr auto WINDOW_MINIMUM = window_period_variable<"COLLECTION_REDUCTION_WINDOW_MINIMUM">;
using KEY = ScalarVariable<"COLLECTION_REDUCTION_KEY", Hashable>;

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

struct min_reduction_overloads {
    // Collection minimum.
    overload<min_, time_series_window_reduction_impl<i64, minimum_reducer<i64>, true>> min_tsw_i64;
    overload<min_, time_series_window_reduction_impl<double, minimum_reducer<double>, true>> min_tsw_double;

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

    template <typename T>
    using min_scalar_dict_required_family = scalar_dict_reduction_impl<T, minimum_reducer<T>, required>;
    template <typename T>
    using min_scalar_dict_optional_family = scalar_dict_reduction_impl<T, minimum_reducer<T>, optional>;

    instantiate_overloads<min_, min_scalar_dict_required_family, i64, double> min_scalar_dict_required;
    instantiate_overloads<min_, min_scalar_dict_optional_family, i64, double> min_scalar_dict_optional;
};

struct max_reduction_overloads {
    // Collection maximum.
    overload<max_, time_series_window_reduction_impl<i64, maximum_reducer<i64>, true>> max_tsw_i64;
    overload<max_, time_series_window_reduction_impl<double, maximum_reducer<double>, true>> max_tsw_double;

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

    template <typename T>
    using max_scalar_dict_required_family = scalar_dict_reduction_impl<T, maximum_reducer<T>, required>;
    template <typename T>
    using max_scalar_dict_optional_family = scalar_dict_reduction_impl<T, maximum_reducer<T>, optional>;

    instantiate_overloads<max_, max_scalar_dict_required_family, i64, double> max_scalar_dict_required;
    instantiate_overloads<max_, max_scalar_dict_optional_family, i64, double> max_scalar_dict_optional;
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
    register_overloads<min_reduction_overloads>();
    register_overloads<max_reduction_overloads>();
    register_overloads<mean_reduction_overloads>();
}

} // namespace hg::operators::details
