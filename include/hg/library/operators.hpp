#pragma once

#include <hg/library/export.hpp>

#include <hg/map.hpp>
#include <hg/mesh.hpp>
#include <hg/operators.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/scalar/enum/declaration.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/set/type.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>
#include <hg/time_series/time_series_variable.hpp>
#include <hg/type/scalar_variable.hpp>
#include <hg/type/type_variable.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <string_view>
#include <utility>

namespace hg::details {

struct cast_operator_invocation {
    static WiringAnnotations result_annotations(std::span<const WiringArgument> arguments) noexcept {
        for (const auto &argument : arguments) {
            if (argument.name() == util::symbol{"value"}) {
                return argument.annotations();
            }
        }
        return arguments.empty() ? WiringAnnotations{} : arguments.front().annotations();
    }

    template <typename SelectOverload, typename... Arguments>
    static auto invoke(const TypeMap &, SelectOverload &&select_overload, Arguments &&...arguments) {
        auto result = std::invoke(std::forward<SelectOverload>(select_overload),
                                  std::forward<Arguments>(arguments)...);
        return annotate(std::move(result), std::forward<Arguments>(arguments)...);
    }

    template <typename Result, typename Argument, typename... Arguments>
    static auto annotate(Result &&result, Argument &&argument, Arguments &&...arguments) {
        using Input = hg::details::argument_value_t<Argument>;
        if constexpr (hg::details::is_typed_wiring_point<Input>) {
            using Output = typename hg::details::annotated_wiring_point<
                hg::OUT, Input::validity == optional, Input::valid_items>::type;
            return Output::from_validated(static_cast<WiringPoint>(result));
        } else if constexpr (sizeof...(Arguments) > 0) {
            return annotate(std::forward<Result>(result), std::forward<Arguments>(arguments)...);
        } else {
            return std::forward<Result>(result);
        }
    }
};

} // namespace hg::details

namespace hg::operators {

struct NativeTick {};
inline constexpr NativeTick native_tick{};

enum class DivideByZero : std::int32_t { error = 0, nan, inf, none, zero, one };

} // namespace hg::operators

namespace hg {

template <> struct enum_traits<operators::DivideByZero>
    : enum_members<operators::DivideByZero::error, operators::DivideByZero::nan, operators::DivideByZero::inf,
                   operators::DivideByZero::none, operators::DivideByZero::zero, operators::DivideByZero::one> {
    static constexpr auto names = std::array<std::string_view, 6>{"ERROR", "NAN", "INF", "NONE", "ZERO", "ONE"};
};

} // namespace hg

namespace hg::operators {

using EQUALITY_SCALAR = ScalarVariable<"EQUALITY_SCALAR", EqualityComparable>;
using ORDERED_SCALAR = ScalarVariable<"ORDERED_SCALAR", i64, double, string, date_t, date_time_t, timedelta_t,
                                      time_of_day_t, ENUM>;
using BOOL = ScalarVariable<"BOOL", bool>;
using NUMERIC = ScalarVariable<"NUMERIC", i64, double>;
using TEXT = ScalarVariable<"TEXT", string, symbol>;
using REGEX_PATTERN = ScalarVariable<"REGEX_PATTERN", string, symbol>;
using REGEX_REPLACEMENT = ScalarVariable<"REGEX_REPLACEMENT", string, symbol>;
using REGEX_TEXT = ScalarVariable<"REGEX_TEXT", string, symbol>;
using STRING_SEPARATOR = ScalarVariable<"STRING_SEPARATOR", string, symbol>;
template <template <typename, auto...> typename Field>
using FORMAT_POSITIONAL = BundleSchemaVariableDeclaration<"FORMAT_POSITIONAL", Field>;
template <template <typename, auto...> typename Field>
using FORMAT_NAMED = BundleSchemaVariableDeclaration<"FORMAT_NAMED", Field>;

struct CmpResult {
    static constexpr i64 LT = -1;
    static constexpr i64 EQ = 0;
    static constexpr i64 GT = 1;
};

struct RangeClosed {
    inline static const symbol BOTH{"both"};
    inline static const symbol LEFT{"left"};
    inline static const symbol RIGHT{"right"};
    inline static const symbol NEITHER{"neither"};
};

using SIGNAL = TimeSeriesVariable<"SIGNAL">;
using TRUE_TS = TimeSeriesVariable<"TRUE_TS">;
using FALSE_TS = TimeSeriesVariable<"FALSE_TS">;
using LT_TS = TimeSeriesVariable<"LT_TS">;
using EQ_TS = TimeSeriesVariable<"EQ_TS">;
using GT_TS = TimeSeriesVariable<"GT_TS">;
using K1 = ScalarVariable<"K1", Hashable>;

template <template <typename, auto...> typename Field> struct if_result {
    Field<REF<TS_T>> true_value;
    Field<REF<TS_T>> false_value;
};

template <template <typename, auto...> typename Field> struct SerialisedMessage {
    Field<TS<List<buffer>>> buffers;
    Field<TS<Set<symbol>>> symbols;
};

template <template <typename, auto...> typename Field> struct ReceivedMessage {
    Field<TS<List<buffer>>> buffers;
    Field<TSD<i64, TS<symbol>>> symbols;
};

// Arithmetic and unary operators.
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR, SCALAR) -> SCALAR> add;
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR, SCALAR) -> SCALAR> sub;
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR, SCALAR) -> SCALAR> mul;
extern HG_LIBRARY_EXPORT operator_<auto(NUMERIC, NUMERIC) -> double> div;
extern HG_LIBRARY_EXPORT operator_<auto(NUMERIC, NUMERIC) -> NUMERIC> floordiv;
extern HG_LIBRARY_EXPORT operator_<auto(NUMERIC, NUMERIC) -> NUMERIC> mod;
extern HG_LIBRARY_EXPORT operator_<auto(NUMERIC, NUMERIC) -> NUMERIC> pow;
extern HG_LIBRARY_EXPORT operator_<auto(NUMERIC, NUMERIC) -> OUT> divmod;
extern HG_LIBRARY_EXPORT operator_<auto(i64, i64) -> i64> lshift;
extern HG_LIBRARY_EXPORT operator_<auto(i64, i64) -> i64> rshift;
extern HG_LIBRARY_EXPORT operator_<auto(double) -> double> ln;
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR) -> SCALAR> sign;
extern HG_LIBRARY_EXPORT operator_<auto(double, i64) -> double> round;
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR) -> SCALAR> pos;
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR) -> SCALAR> neg;
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR) -> SCALAR> abs;
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR) -> SCALAR> invert;

// Conversion.
extern HG_LIBRARY_EXPORT operator_<OUT, auto(TS_T) -> OUT,
                                    hg::details::cast_operator_invocation> cast;
extern HG_LIBRARY_EXPORT operator_<OUT, auto(TS_T, bool) -> OUT,
                                    hg::details::cast_operator_invocation> downcast;
extern HG_EXPORT operator_<CONVERT_RESULT, auto(TS_T) -> CONVERT_RESULT> convert;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> TSB<SerialisedMessage>> serialise;
extern HG_LIBRARY_EXPORT operator_<OUT, auto(TSB<ReceivedMessage>) -> OUT> deserialise;
extern HG_LIBRARY_EXPORT operator_<OUT, auto(TS_T) -> OUT> combine;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> OUT> copy_with;
extern HG_LIBRARY_EXPORT operator_<OUT, auto(TS_T, Union<"reset", SIGNAL>) -> OUT> collect;
extern HG_LIBRARY_EXPORT operator_<OUT, auto(TS_T, Union<"reset", SIGNAL>) -> OUT> emit;

// Text.
extern HG_LIBRARY_EXPORT operator_<auto(TEXT, i64, i64) -> string> substr;
extern HG_LIBRARY_EXPORT operator_<auto(TEXT) -> string> lower;
extern HG_LIBRARY_EXPORT operator_<auto(TEXT) -> string> upper;
extern HG_LIBRARY_EXPORT operator_<auto(TEXT) -> string> casefold;
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR) -> string> str_;
extern HG_LIBRARY_EXPORT operator_<auto(string) -> string> format_;
extern HG_LIBRARY_EXPORT operator_<auto(string) -> void> print_;
extern HG_LIBRARY_EXPORT operator_<auto(string) -> void> log_;
extern HG_LIBRARY_EXPORT operator_<auto(REGEX_PATTERN, REGEX_TEXT) -> bool> matches;
extern HG_LIBRARY_EXPORT operator_<auto(REGEX_PATTERN, REGEX_REPLACEMENT, REGEX_TEXT) -> string> replace;
extern HG_LIBRARY_EXPORT operator_<auto(REGEX_PATTERN, REGEX_TEXT) -> OUT> match_;
extern HG_LIBRARY_EXPORT operator_<OUT, auto(TEXT, STRING_SEPARATOR, i64) -> OUT> split;
extern HG_LIBRARY_EXPORT operator_<auto(COLLECTION, STRING_SEPARATOR) -> string> join;

// Comparisons.
extern HG_LIBRARY_EXPORT operator_<EQUALITY_SCALAR, auto(EQUALITY_SCALAR, EQUALITY_SCALAR) -> bool> eq;
extern HG_LIBRARY_EXPORT operator_<EQUALITY_SCALAR, auto(EQUALITY_SCALAR, EQUALITY_SCALAR) -> bool> ne;
extern HG_LIBRARY_EXPORT operator_<ORDERED_SCALAR, auto(ORDERED_SCALAR, ORDERED_SCALAR) -> bool> lt;
extern HG_LIBRARY_EXPORT operator_<ORDERED_SCALAR, auto(ORDERED_SCALAR, ORDERED_SCALAR) -> bool> le;
extern HG_LIBRARY_EXPORT operator_<ORDERED_SCALAR, auto(ORDERED_SCALAR, ORDERED_SCALAR) -> bool> gt;
extern HG_LIBRARY_EXPORT operator_<ORDERED_SCALAR, auto(ORDERED_SCALAR, ORDERED_SCALAR) -> bool> ge;
extern HG_LIBRARY_EXPORT operator_<ORDERED_SCALAR, auto(ORDERED_SCALAR, ORDERED_SCALAR) -> i64> cmp_;
extern HG_LIBRARY_EXPORT operator_<auto(SCALAR, SCALAR, SCALAR, symbol) -> TS<bool>> in_range;

// Boolean operators.
extern HG_LIBRARY_EXPORT operator_<BOOL, auto(BOOL, BOOL) -> bool> and_;
extern HG_LIBRARY_EXPORT operator_<BOOL, auto(BOOL, BOOL) -> bool> or_;
extern HG_LIBRARY_EXPORT operator_<BOOL, auto(BOOL) -> bool> not_;

// Validity queries.
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> bool> valid;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> bool> all_valid;
extern HG_LIBRARY_EXPORT operator_<auto(TS<SCALAR>) -> const Type *> type_;
extern HG_LIBRARY_EXPORT operator_<auto(TS<bool>, Union<"error_msg", string, TS<string>>) -> void> assert_;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> void> null_sink;
extern HG_LIBRARY_EXPORT operator_<auto(SIGNAL, string) -> void> stop_engine;

// Tick selection.
extern HG_LIBRARY_EXPORT operator_<auto(SIGNAL, TS_T) -> TS_T> sample;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> TS_T> dedup;
extern HG_LIBRARY_EXPORT operator_<auto(TS<bool>, TS_T) -> TSB<if_result>> if_;
extern HG_LIBRARY_EXPORT operator_<auto(TS<bool>, TS_T) -> TS_T> filter_;
extern HG_LIBRARY_EXPORT operator_<auto(TS<bool>) -> TS<bool>> until_true;
extern HG_LIBRARY_EXPORT operator_<auto(TS<bool>, TS_T) -> OUT> freeze;
extern HG_LIBRARY_EXPORT operator_<auto(TS<bool>, TS_T, i64, Union<"reset", SIGNAL>) -> TS_T> gate;
extern HG_LIBRARY_EXPORT operator_<auto(TS<bool>, TS<SCALAR>, timedelta_t, i64) -> TS<List<SCALAR>>> batch;
extern HG_LIBRARY_EXPORT operator_<auto(TSL<TS_T, SIZE>) -> OUT> union_;
extern HG_LIBRARY_EXPORT operator_<auto(TSL<TS_T, SIZE>) -> OUT> intersection;
extern HG_LIBRARY_EXPORT operator_<auto(TSL<TS_T, SIZE>) -> OUT> difference;
extern HG_LIBRARY_EXPORT operator_<auto(TSL<TS_T, SIZE>) -> OUT> symmetric_difference;
extern HG_LIBRARY_EXPORT operator_<auto(TSL<TS_T, SIZE>) -> TS_T> merge;
extern HG_LIBRARY_EXPORT operator_<auto(TSL<TS_T, SIZE>) -> REF<TS_T>> race;
extern HG_LIBRARY_EXPORT operator_<OUT, auto(TS<i64>, TS_T) -> OUT> route_by_index;
extern HG_LIBRARY_EXPORT operator_<auto(TS<bool>, bool) -> TS<bool>> if_true;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T, Union<"n", i64, timedelta_t>) -> OUT> take;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T, Union<"n", i64, timedelta_t>) -> OUT> drop;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T, i64) -> OUT> step;
extern HG_LIBRARY_EXPORT
    operator_<auto(TS_T, Union<"start", i64, timedelta_t>, Union<"stop", i64, timedelta_t>, i64) -> OUT>
        slice_;
extern HG_LIBRARY_EXPORT operator_<auto(TS<bool>, TRUE_TS, FALSE_TS) -> OUT> if_then_else;
extern HG_LIBRARY_EXPORT operator_<auto(TS<i64>, LT_TS, EQ_TS, GT_TS) -> OUT> if_cmp;

// Counting and lag.
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> i64> count;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T, Union<"n", i64, timedelta_t>) -> OUT> lag;

// Analytical operators.
extern HG_LIBRARY_EXPORT operator_<auto(TS<NUMERIC>) -> OUT> diff;
extern HG_LIBRARY_EXPORT operator_<auto(NUMERIC, NUMERIC, NUMERIC) -> NUMERIC> clip;
extern HG_LIBRARY_EXPORT operator_<auto(TS<double>, double, i64) -> OUT> ewma;
extern HG_LIBRARY_EXPORT operator_<auto(SIGNAL, i64) -> TS<double>> random;

// Time observations.
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> date_time_t> last_modified_time;
extern HG_LIBRARY_EXPORT operator_<auto(SIGNAL) -> bool> modified;
extern HG_LIBRARY_EXPORT operator_<auto(SIGNAL) -> date_time_t> last_modified_wall_clock_time;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> timedelta_t> elapsed;

// Timed operators.
extern HG_LIBRARY_EXPORT operator_<auto(TS_T, timedelta_t) -> OUT> delay;
extern HG_LIBRARY_EXPORT operator_<auto(timedelta_t, bool, i64) -> TS<bool>> schedule;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T, timedelta_t, bool) -> OUT> throttle;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T, timedelta_t) -> OUT> debounce;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T, timedelta_t) -> TS<bool>> timeout;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T, timedelta_t) -> OUT> resample;
extern HG_LIBRARY_EXPORT
    operator_<OUT, auto(TS<SCALAR>, Union<"period", i64, timedelta_t>, Union<"minimum", i64, timedelta_t>,
                        Union<"reset", SIGNAL>) -> OUT>
        to_window;

// Running numeric aggregates. A valid reset-input tick clears the current aggregate.
extern HG_LIBRARY_EXPORT operator_<auto(TS<NUMERIC>) -> OUT> sums;
extern HG_LIBRARY_EXPORT operator_<auto(TS<NUMERIC>) -> OUT> mins;
extern HG_LIBRARY_EXPORT operator_<auto(TS<NUMERIC>) -> OUT> maxs;
extern HG_LIBRARY_EXPORT operator_<auto(TS<NUMERIC>) -> OUT> means;

// Collection queries.
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> i64> len_;
extern HG_LIBRARY_EXPORT
    operator_<auto(COLLECTION, Union<"key", EQUALITY_SCALAR, TS<EQUALITY_SCALAR>>) -> bool> contains_;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> TS<bool>> is_empty;
extern HG_LIBRARY_EXPORT operator_<auto(COLLECTION) -> TSS<K>> keys_;
extern HG_LIBRARY_EXPORT operator_<OUT, auto(COLLECTION) -> OUT> values;
extern HG_LIBRARY_EXPORT
    operator_<auto(COLLECTION, Union<"item", EQUALITY_SCALAR, TS<EQUALITY_SCALAR>>) -> i64> index_of;
extern HG_LIBRARY_EXPORT operator_<auto(TSD<K, TS<bool>>) -> TSS<K>> keys_where_true;
extern HG_LIBRARY_EXPORT operator_<auto(TSS<K>, TSS<K>) -> TSS<K>> bit_or;
extern HG_LIBRARY_EXPORT operator_<auto(TSS<K>, TSS<K>) -> TSS<K>> bit_and;
extern HG_LIBRARY_EXPORT operator_<auto(TSS<K>, TSS<K>) -> TSS<K>> bit_xor;
extern HG_LIBRARY_EXPORT operator_<auto(TSD<K, TS_T>, TSD<K, TS<K1>>) -> TSD<K1, REF<TS_T>>> rekey;
extern HG_LIBRARY_EXPORT
    operator_<auto(TSD<K, TS_T>, TSD<K, TS<K1>>, bool) -> TSD<K1, TSD<K, REF<TS_T>>>> partition;
extern HG_LIBRARY_EXPORT operator_<auto(TSD<K1, TSD<K, TS_T>>) -> TSD<K, REF<TS_T>>> unpartition;
extern HG_LIBRARY_EXPORT operator_<auto(TSD<K, TS<K1>>, bool) -> TSD<K1, TS<K>>> flip;
extern HG_LIBRARY_EXPORT
    operator_<auto(TSD<K, TSD<K1, TS_T>>, bool) -> TSD<K1, TSD<K, REF<TS_T>>>> flip_keys;
extern HG_LIBRARY_EXPORT operator_<auto(TSD<K, TSD<K1, TS_T>>) -> TSD<Tuple<K, K1>, REF<TS_T>>> collapse_keys;
extern HG_LIBRARY_EXPORT
    operator_<auto(TSD<Tuple<K, K1>, TS_T>, bool) -> TSD<K, TSD<K1, REF<TS_T>>>> uncollapse_keys;

// Collection reductions.
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> OUT> sum_;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> OUT> min_;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> OUT> max_;
extern HG_LIBRARY_EXPORT operator_<auto(TS_T) -> OUT> mean;
extern HG_LIBRARY_EXPORT operator_<auto(COLLECTION) -> OUT> all_;
extern HG_LIBRARY_EXPORT operator_<auto(COLLECTION) -> OUT> any_;

} // namespace hg::operators

namespace hg {

// Nested graph operators.
namespace details {

struct filter_by_operator_implementation {
    template <typename SelectOverload, typename Values, typename Function, typename... Arguments>
    static auto invoke(const TypeMap &, SelectOverload &&select_overload, Values &&values,
                       Function &&function, Arguments &&...arguments) {
        auto select_filter_by_overload =
            [&]<typename PreparedFunction, typename PreparedValues, typename... PreparedArguments>(
                PreparedFunction &&prepared_function, PreparedValues &&prepared_values,
                PreparedArguments &&...prepared_arguments) {
                return std::invoke(std::forward<SelectOverload>(select_overload),
                                   std::forward<PreparedValues>(prepared_values),
                                   std::forward<PreparedFunction>(prepared_function),
                                   std::forward<PreparedArguments>(prepared_arguments)...);
            };

        return map_operator_implementation::invoke(TypeMap{}, select_filter_by_overload,
                                                   std::forward<Function>(function),
                                                   std::forward<Values>(values),
                                                   std::forward<Arguments>(arguments)...);
    }
};

} // namespace details

extern HG_EXPORT operator_<
    auto(GRAPH_T, TSB<details::MAP_POSITIONAL>, TSB<details::MAP_NAMED>) -> TS_T,
    details::map_operator_implementation>
    map;
extern HG_LIBRARY_EXPORT operator_<
    auto(TSD<operators::K, TS_T>, GRAPH_T, TSB<details::MAP_POSITIONAL>, TSB<details::MAP_NAMED>)
        -> TSD<operators::K, REF<TS_T>>,
    details::filter_by_operator_implementation>
    filter_by;
extern HG_EXPORT operator_<
    auto(GRAPH_T, TSB<details::MESH_POSITIONAL>, TSB<details::MESH_NAMED>) -> TS_T,
    details::mesh_operator_implementation>
    mesh;
extern HG_EXPORT operator_<
    auto(TS<SCALAR>, GRAPH_T, TSB<details::SWITCH_POSITIONAL>, TSB<details::SWITCH_NAMED>) -> TS_T,
    details::switch_operator_implementation>
    switch_;

} // namespace hg

namespace hg::operators {

using ::hg::map;
using ::hg::filter_by;
using ::hg::mesh;
using ::hg::switch_;

} // namespace hg::operators
