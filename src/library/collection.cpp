#include "registration.hpp"
#include "utf8.hpp"

#include <hg/graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/util/occupancy_index.hpp>

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string_view>
#include <type_traits>
#include <vector>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

inline constexpr auto G = guarantee_variable<"G">;
inline constexpr auto GR = guarantee_variable<"GR">;
using K = ScalarVariable<"K", Hashable>;
using VALUE = ScalarVariable<"COLLECTION_VALUE">;
using HASHABLE_VALUE = ScalarVariable<"COLLECTION_HASHABLE_VALUE", EqualityComparable, Hashable>;

struct collection_length_overloads {
    // Length.
    overload<len_> len_tss{
        [](In<TSS<SCALAR, G>> value, Out<TS<i64, G>> output) { output.set(static_cast<i64>(value.size())); }};

    overload<len_> len_tsl{graph(
        require = [](const WiringArguments &arguments) {
            const auto &type = type_cast<TimeSeriesType>(arguments.resolved_type(0));
            return type_cast<TimeSeriesListType>(type.target_type()).item_count() != std::dynamic_extent;
        }, [](wp<TSL<TS_T, SIZE>> value) {
            const auto &type = type_cast<TimeSeriesListType>(value.type().target_type());
            return operators::const_(static_cast<i64>(type.item_count())).as<TS<i64, TimeSeriesGuarantee::const_>>();
        })};

    overload<len_> len_sparse_tsl{node(
        eval = [](In<TSL<TS_T, SIZE, G>> value, Out<TS<i64, G>> output) {
            output.set(static_cast<i64>(value.size()));
        },
        require = [](const WiringArguments &arguments) {
            const auto &type = type_cast<TimeSeriesType>(arguments.resolved_type(0));
            return type_cast<TimeSeriesListType>(type.target_type()).item_count() == std::dynamic_extent;
        })};

    overload<len_> len_tsb{graph([](wp<TSB<SCHEMA>> value) {
        const auto &type = type_cast<TimeSeriesBundleType>(value.type().target_type());
        return operators::const_(static_cast<i64>(type.item_count())).as<TS<i64, TimeSeriesGuarantee::const_>>();
    })};

    overload<len_> len_list{
        [](In<TS<List<SCALAR>, G>> value, Out<TS<i64, G>> output) {
            output.set(static_cast<i64>(value.value_view().size()));
        }};
    overload<len_> len_set{
        [](In<TS<Set<K>, G>> value, Out<TS<i64, G>> output) {
            output.set(static_cast<i64>(value.value_view().size()));
        }};
    overload<len_> len_dict{
        [](In<TS<Dict<K, SCALAR>, G>> value, Out<TS<i64, G>> output) {
            output.set(static_cast<i64>(value.value_view().size()));
        }};
    overload<len_> len_string{[](std::string_view value) { return static_cast<i64>(Utf8View{value}.length()); }};
    overload<len_> len_symbol{[](symbol value) { return static_cast<i64>(Utf8View{value}.length()); }};
};

struct collection_overloads {
    // Collection values.
    static RequirementResult require_values_list_output(const WiringArguments &arguments) {
        const auto *requested = requested_output(arguments);
        const auto *resolved = arguments.resolved_output_type();
        return requested == nullptr || resolved == nullptr || requested->accepts(*resolved)
                   ? accept
                   : reject("values requires an output type compatible with the collection values");
    }

    static RequirementResult require_values_set_output(const WiringArguments &arguments) {
        const auto *requested = requested_output(arguments);
        const auto *resolved = arguments.resolved_output_type();
        if (requested == nullptr || resolved == nullptr || !requested->accepts(*resolved)) {
            return reject("TSD values requires an explicitly selected compatible TSS result");
        }
        return accept;
    }

    overload<values> values_scalar_dict{node(
        eval = [](In<TS<Dict<K, VALUE>, G>> dictionary, Out<TS<List<VALUE>, G>> output) {
            auto values = std::vector<Scalar<VALUE>>{};
            const auto dictionary_values = dictionary.value_view();
            values.reserve(dictionary_values.size());
            dictionary_values.for_each([&](const auto &, const auto &value) { values.push_back(value); });
            output.set(values);
        },
        require = require_values_list_output)};

    static const TimeSeriesType *requested_output(const WiringArguments &arguments) {
        const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<OUT>());
        const auto *requested = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
        return requested == nullptr || *requested == nullptr ? nullptr : type_cast<TimeSeriesType>(*requested);
    }

    overload<values> values_tsd_tsl{graph([](wp<TSD<K, TS_T, G>> dictionary) {
        const auto &type = type_cast<TimeSeriesDictionaryType>(dictionary.type().target_type());
        auto &wiring = WiringContext::current().wiring();
        const auto values = wiring.output_item(dictionary, values_item_id, type.values_type());
        return values.as<TSL<TS_T, std::dynamic_extent, G>>();
    })};

    struct values_tsd_reference_tsl_impl {
        In<REF<TSD<K, TS_T, G>, GR>, optional> dictionary;
        In<REF<TSL<TS_T, std::dynamic_extent, G>, GR>, dynamic_binding, optional> values;
        Out<REF<TSL<TS_T, std::dynamic_extent, G>, GR>> output;

        void evaluate() const {
            if (!dictionary.valid()) {
                values.unbind();
                output.invalidate();
                return;
            }

            values.bind(dictionary.values());
            output.copy(values);
        }
    };

    overload<values> values_tsd_reference_tsl{hg::node<values_tsd_reference_tsl_impl>()};

    struct values_tsd_set_impl {
        In<TSD<K, TS<HASHABLE_VALUE, G>, G>, valid_items> dictionary;
        State<Dict<K, HASHABLE_VALUE>> previous_values;
        State<Dict<HASHABLE_VALUE, i64>> value_counts;
        State<Set<HASHABLE_VALUE>> affected_values;
        Out<TSS<HASHABLE_VALUE, G>> output;

        void evaluate() const {
            if (!output.valid()) {
                rebuild();
                return;
            }

            dictionary.for_each_removed_key([&](const auto &key) { remove(key); });
            dictionary.for_each_modified_key_value([&](const auto &key, const auto &item) {
                update(key, item.value_view());
            });
            reconcile_affected_values();
        }

        void on_invalidation() const {
            previous_values->clear();
            value_counts->clear();
            affected_values->clear();
            output.invalidate();
        }

        void rebuild() const {
            output.clear();

            dictionary.for_each_key_value([&](const auto &key, const auto &item) {
                const auto value = item.value_view();
                previous_values->insert_or_assign(key, value);
                increment(value);
                output.insert(value);
            });
        }

        void update(const Scalar<K> &key, const Scalar<HASHABLE_VALUE> &value) const {
            const auto previous = previous_values->value().find(key);
            if (previous && previous->equals(value)) {
                return;
            }

            (void)affected_values->insert(value);
            if (previous) {
                (void)affected_values->insert(*previous);
                decrement(*previous);
            }

            increment(value);
            previous_values->insert_or_assign(key, value);
        }

        void remove(const Scalar<K> &key) const {
            const auto previous = previous_values->value().at(key);
            (void)affected_values->insert(previous);
            decrement(previous);
            (void)previous_values->erase(key);
        }

        void increment(const Scalar<HASHABLE_VALUE> &value) const {
            const auto previous = value_counts->value().find(value);
            const auto count = previous ? previous->value() : i64{};
            const auto next_count = count + 1;
            value_counts->insert_or_assign(value, Scalar<i64>::from(next_count));
        }

        void decrement(const Scalar<HASHABLE_VALUE> &value) const {
            const auto count = value_counts->value().at(value).value();
            if (count == 1) {
                (void)value_counts->erase(value);
                return;
            }

            const auto next_count = count - 1;
            value_counts->insert_or_assign(value, Scalar<i64>::from(next_count));
        }

        void reconcile_affected_values() const {
            const auto counts = value_counts->value();
            affected_values->value().for_each([&](const auto &value) {
                if (counts.contains(value)) {
                    output.insert(value);
                } else {
                    output.erase(value);
                }
            });
            affected_values->clear();
        }
    };

    overload<values> values_tsd_set{graph(
        require = require_values_set_output, [](wp<TSD<K, TS<HASHABLE_VALUE, G>, G>> dictionary) {
            static const auto distinct_values = node<values_tsd_set_impl>();
            return distinct_values(valid_items(dictionary));
        })};

    // Collection item positions.
    overload<index_of> index_of_list_scalar{
        [](In<TS<List<EQUALITY_SCALAR>, G>> values, Scalar<EQUALITY_SCALAR> item, Out<TS<i64, G>> output) {
            const auto items = values.value_view();
            for (auto index = std::size_t{}; index < items.size(); ++index) {
                if (items[index].equals(item)) {
                    output.set(static_cast<i64>(index));
                    return;
                }
            }
            output.set(-1);
        }};

    overload<index_of> index_of_list_series{
        [](In<TS<List<EQUALITY_SCALAR>, G>> values, In<TS<EQUALITY_SCALAR, G>> item, Out<TS<i64, G>> output) {
            const auto items = values.value_view();
            for (auto index = std::size_t{}; index < items.size(); ++index) {
                if (items[index].equals(item.value_view())) {
                    output.set(static_cast<i64>(index));
                    return;
                }
            }
            output.set(-1);
        }};

    overload<index_of> index_of_tsl_scalar{node(
        [](In<TSL<TS<EQUALITY_SCALAR, G>, SIZE, G>> values, Scalar<EQUALITY_SCALAR> item, Out<TS<i64, G>> output) {
            for (auto id = values.next_item_id(0); id != util::occupancy_index::npos;
                 id = values.next_item_id(id + 1)) {
                const auto value = values[id];
                if (value.valid() && value.value_view().equals(item)) {
                    output.set(static_cast<i64>(id));
                    return;
                }
            }
            output.set(-1);
        })};

    overload<index_of> index_of_tsl_series{node(
        [](In<TSL<TS<EQUALITY_SCALAR, G>, SIZE, G>> values, In<TS<EQUALITY_SCALAR, G>> item, Out<TS<i64, G>> output) {
            for (auto id = values.next_item_id(0); id != util::occupancy_index::npos;
                 id = values.next_item_id(id + 1)) {
                const auto value = values[id];
                if (value.valid() && value.value_view().equals(item.value_view())) {
                    output.set(static_cast<i64>(id));
                    return;
                }
            }
            output.set(-1);
        })};

    // Membership.
    struct contains_tss_scalar_definition {
        static constexpr bool uses_cycle_callbacks = true;

        In<REF<TSS<K, G>, G>> collection;
        Scalar<K> key;
        In<TS<bool, G>, optional, dynamic_binding> membership;
        Out<TS<bool, G>> output;

        void evaluate() const {
            membership.bind(collection.membership(key));
            output.copy(membership);
        }

        void on_invalidation() const {
            membership.unbind();
            output.invalidate();
        }
    };

    overload<contains_> contains_tss_scalar{hg::node<contains_tss_scalar_definition>()};

    struct contains_tss_time_series_key_definition {
        static constexpr bool uses_cycle_callbacks = true;

        In<REF<TSS<K, G>, G>> collection;
        In<TS<K, G>> key;
        In<TS<bool, G>, optional, dynamic_binding> membership;
        Out<TS<bool, G>> output;

        void evaluate() const {
            membership.bind(collection.membership(key.value_view()));
            output.copy(membership);
        }

        void on_invalidation() const {
            membership.unbind();
            output.invalidate();
        }
    };

    overload<contains_> contains_tss_time_series_key{hg::node<contains_tss_time_series_key_definition>()};

    template <bool ValidItems> struct contains_tsd_scalar_definition {
        static constexpr bool uses_cycle_callbacks = true;

        In<REF<TSD<K, TS_T, G>, G>> collection;
        Scalar<K> key;
        In<TS<bool, G>, optional, dynamic_binding> membership;
        Out<TS<bool, G>> output;

        void evaluate() const {
            if constexpr (ValidItems) {
                membership.bind(collection.valid_item_membership(key));
            } else {
                membership.bind(collection.membership(key));
            }
            output.copy(membership);
        }

        void on_invalidation() const {
            membership.unbind();
            output.invalidate();
        }
    };

    overload<contains_> contains_tsd_scalar{hg::node<contains_tsd_scalar_definition<false>>()};

    overload<contains_> contains_tsd_physical_scalar{graph([](wp<TSD<K, TS_T, G>> collection, Scalar<K> key) {
        static const auto contains = hg::node<contains_tsd_scalar_definition<false>>();
        return contains(collection, key);
    })};

    overload<contains_> contains_tsd_valid_items_scalar{graph([](wp<TSD<K, TS_T, G>, valid_items> collection,
                                                                   Scalar<K> key) {
        static const auto contains = hg::node<contains_tsd_scalar_definition<true>>();
        return contains(static_cast<WiringPoint>(collection), key);
    })};

    template <bool ValidItems> struct contains_tsd_time_series_key_definition {
        static constexpr bool uses_cycle_callbacks = true;

        In<REF<TSD<K, TS_T, G>, G>> collection;
        In<TS<K, G>> key;
        In<TS<bool, G>, optional, dynamic_binding> membership;
        Out<TS<bool, G>> output;

        void evaluate() const {
            if constexpr (ValidItems) {
                membership.bind(collection.valid_item_membership(key.value_view()));
            } else {
                membership.bind(collection.membership(key.value_view()));
            }
            output.copy(membership);
        }

        void on_invalidation() const {
            membership.unbind();
            output.invalidate();
        }
    };

    overload<contains_> contains_tsd_time_series_key{hg::node<contains_tsd_time_series_key_definition<false>>()};

    overload<contains_> contains_tsd_physical_time_series_key{
        graph([](wp<TSD<K, TS_T, G>> collection, wp<TS<K, G>> key) {
            static const auto contains = hg::node<contains_tsd_time_series_key_definition<false>>();
            return contains(collection, key);
        })};

    overload<contains_> contains_tsd_valid_items_time_series_key{
        graph([](wp<TSD<K, TS_T, G>, valid_items> collection, wp<TS<K, G>> key) {
            static const auto contains = hg::node<contains_tsd_time_series_key_definition<true>>();
            return contains(static_cast<WiringPoint>(collection), key);
        })};

    overload<contains_> contains_list{
        [](In<TS<List<EQUALITY_SCALAR>, G>> collection, In<TS<EQUALITY_SCALAR, G>> item,
           Out<TS<bool, G>> output) {
            const auto values = collection.value_view();
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                if (values[index].equals(item.value_view())) {
                    output.set(true);
                    return;
                }
            }
            output.set(false);
        }};

    overload<contains_> contains_list_scalar{
        [](In<TS<List<EQUALITY_SCALAR>, G>> collection, Scalar<EQUALITY_SCALAR> item,
           Out<TS<bool, G>> output) {
            const auto values = collection.value_view();
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                if (values[index].equals(item)) {
                    output.set(true);
                    return;
                }
            }
            output.set(false);
        }};

    overload<contains_> contains_set{
        [](In<TS<Set<K>, G>> collection, In<TS<K, G>> key, Out<TS<bool, G>> output) {
            output.set(collection.value_view().contains(key.value_view()));
        }};

    overload<contains_> contains_set_scalar{
        [](In<TS<Set<K>, G>> collection, Scalar<K> key, Out<TS<bool, G>> output) {
            output.set(collection.value_view().contains(key));
        }};

    overload<contains_> contains_dict{
        [](In<TS<Dict<K, SCALAR>, G>> collection, In<TS<K, G>> key, Out<TS<bool, G>> output) {
            output.set(collection.value_view().contains(key.value_view()));
        }};

    overload<contains_> contains_dict_scalar{
        [](In<TS<Dict<K, SCALAR>, G>> collection, Scalar<K> key, Out<TS<bool, G>> output) {
            output.set(collection.value_view().contains(key));
        }};

    overload<contains_> contains_string{[](std::string_view value, std::string_view item) {
        return value.contains(item);
    }};
    overload<contains_> contains_symbol{[](symbol value, symbol item) {
        return value.text().contains(item.text());
    }};
};

struct scalar_list_overloads {
    using ITEM = ScalarVariable<"SCALAR_LIST_ITEM">;
    using EQUALITY_ITEM = ScalarVariable<"SCALAR_LIST_EQUALITY_ITEM", EqualityComparable>;

    // List addition.
    template <InputValidity VALIDITY, auto OUTPUT_GUARANTEE> struct add_list_list_impl {
        In<TS<List<ITEM>, G>, VALIDITY> lhs;
        In<TS<List<ITEM>, G>, VALIDITY> rhs;
        Out<TS<List<ITEM>, OUTPUT_GUARANTEE>> output;

        void evaluate() const {
            if constexpr (VALIDITY == optional) {
                if (!lhs.valid()) {
                    if (rhs.valid()) {
                        output.copy(rhs);
                    } else {
                        output.set(std::views::empty<Scalar<ITEM>>);
                    }
                    return;
                }

                if (!rhs.valid()) {
                    output.copy(lhs);
                    return;
                }
            }

            const auto lhs_values = lhs.value_view();
            const auto rhs_values = rhs.value_view();
            const auto lhs_size = lhs_values.size();
            auto result = std::views::iota(std::size_t{}, lhs_size + rhs_values.size()) |
                          std::views::transform([lhs_values, rhs_values, lhs_size](std::size_t index) {
                              return index < lhs_size ? lhs_values[index] : rhs_values[index - lhs_size];
                          });
            output.set(result);
        }
    };

    overload<add, add_list_list_impl<required, G>> add_list_list;
    overload<add, add_list_list_impl<optional, TimeSeriesGuarantee::ordinary>> add_list_list_optional;
    overload<add> add_list_scalar_list{graph(
        [](wp<TS<List<ITEM>, G>> lhs, Scalar<List<ITEM>> rhs) { return operators::add(lhs, operators::const_(rhs)); })};
    overload<add> add_list_scalar_list_optional{graph(
        [](wp<TS<List<ITEM>, G>, optional> lhs, Scalar<List<ITEM>> rhs) {
            return operators::add(lhs, operators::const_(rhs));
        })};

    template <InputValidity VALIDITY, auto OUTPUT_GUARANTEE> struct add_list_item_impl {
        In<TS<List<ITEM>, G>, VALIDITY> lhs;
        In<TS<ITEM, G>, VALIDITY> rhs;
        Out<TS<List<ITEM>, OUTPUT_GUARANTEE>> output;

        void evaluate() const {
            if constexpr (VALIDITY == optional) {
                if (!lhs.valid()) {
                    if (rhs.valid()) {
                        output.set(std::views::single(rhs.value_view()));
                    } else {
                        output.set(std::views::empty<Scalar<ITEM>>);
                    }
                    return;
                }

                if (!rhs.valid()) {
                    output.copy(lhs);
                    return;
                }
            }

            const auto lhs_values = lhs.value_view();
            const auto rhs_value = rhs.value_view();
            const auto lhs_size = lhs_values.size();
            auto result = std::views::iota(std::size_t{}, lhs_size + 1) |
                          std::views::transform([lhs_values, rhs_value, lhs_size](std::size_t index) {
                              return index < lhs_size ? lhs_values[index] : rhs_value;
                          });
            output.set(result);
        }
    };

    overload<add, add_list_item_impl<required, G>> add_list_item;
    overload<add, add_list_item_impl<optional, TimeSeriesGuarantee::ordinary>> add_list_item_optional;
    overload<add> add_list_scalar_item{graph(
        [](wp<TS<List<ITEM>, G>> lhs, Scalar<ITEM> rhs) { return operators::add(lhs, operators::const_(rhs)); })};
    overload<add> add_list_scalar_item_optional{graph(
        [](wp<TS<List<ITEM>, G>, optional> lhs, Scalar<ITEM> rhs) {
            return operators::add(lhs, operators::const_(rhs));
        })};

    // List repetition.
    template <InputValidity VALIDITY, auto OUTPUT_GUARANTEE> struct mul_list_i64_impl {
        In<TS<List<ITEM>, G>, VALIDITY> lhs;
        In<TS<i64, G>, VALIDITY> rhs;
        Out<TS<List<ITEM>, OUTPUT_GUARANTEE>> output;

        void evaluate() const {
            if constexpr (VALIDITY == optional) {
                if (!rhs.valid()) {
                    return;
                }

                if (!lhs.valid()) {
                    output.set(std::views::empty<Scalar<ITEM>>);
                    return;
                }
            }

            const auto source = lhs.value_view();
            const auto repetitions = rhs.value();
            if (repetitions <= 0 || source.empty()) {
                output.set(std::views::empty<Scalar<ITEM>>);
                return;
            }

            auto result = std::views::iota(i64{}, repetitions) |
                          std::views::transform([source](i64) {
                              return std::views::iota(std::size_t{}, source.size()) |
                                     std::views::transform([source](std::size_t index) { return source[index]; });
                          }) |
                          std::views::join;
            output.set(result);
        }
    };

    overload<mul, mul_list_i64_impl<required, G>> mul_list_i64;
    overload<mul, mul_list_i64_impl<optional, TimeSeriesGuarantee::ordinary>> mul_list_i64_optional;
    overload<mul> mul_list_scalar_i64{graph(
        [](wp<TS<List<ITEM>, G>> lhs, Scalar<i64> rhs) { return operators::mul(lhs, operators::const_(rhs)); })};
    overload<mul> mul_list_scalar_i64_optional{graph(
        [](wp<TS<List<ITEM>, G>, optional> lhs, Scalar<i64> rhs) {
            return operators::mul(lhs, operators::const_(rhs));
        })};

    // List item removal.
    template <InputValidity VALIDITY, auto OUTPUT_GUARANTEE> struct sub_list_item_impl {
        In<TS<List<EQUALITY_ITEM>, G>, VALIDITY> lhs;
        In<TS<EQUALITY_ITEM, G>, VALIDITY> rhs;
        Out<TS<List<EQUALITY_ITEM>, OUTPUT_GUARANTEE>> output;

        void evaluate() const {
            if constexpr (VALIDITY == optional) {
                if (!lhs.valid()) {
                    output.set(std::views::empty<Scalar<EQUALITY_ITEM>>);
                    return;
                }

                if (!rhs.valid()) {
                    output.copy(lhs);
                    return;
                }
            }

            const auto values = lhs.value_view();
            const auto item = rhs.value_view();
            auto remaining = std::views::iota(std::size_t{}, values.size()) |
                             std::views::filter([values, item](std::size_t index) {
                                 return !(values[index] == item);
                             }) |
                             std::views::transform([values](std::size_t index) { return values[index]; });
            output.set(remaining);
        }
    };

    overload<sub, sub_list_item_impl<required, G>> sub_list_item;
    overload<sub, sub_list_item_impl<optional, TimeSeriesGuarantee::ordinary>> sub_list_item_optional;
    overload<sub> sub_list_scalar_item{graph([](wp<TS<List<EQUALITY_ITEM>, G>> lhs, Scalar<EQUALITY_ITEM> rhs) {
        return operators::sub(lhs, operators::const_(rhs));
    })};
    overload<sub> sub_list_scalar_item_optional{graph(
        [](wp<TS<List<EQUALITY_ITEM>, G>, optional> lhs, Scalar<EQUALITY_ITEM> rhs) {
            return operators::sub(lhs, operators::const_(rhs));
        })};
};

inline constexpr auto RESULT_G = guarantee_variable<"GETITEM_RESULT_G">;

struct scalar_collection_getitem_overloads {
    // Scalar List indexing.
    struct getitem_list_time_series_index {
        In<TS<List<SCALAR>, G>> collection;
        In<TS<i64, G>> key;
        Out<TS<SCALAR, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            const auto &collection_type = type_cast<TimeSeriesType>(arguments.resolved_type("collection"));
            return weakest(*collection_type.guarantee().value(), TimeSeriesGuarantee::final);
        }

        void evaluate() const {
            const auto values = collection.value_view();
            const auto index = key.value();
            const auto size = values.size();

            if (index < 0) {
                const auto distance_from_end = static_cast<std::uint64_t>(-(index + 1)) + 1;
                if (distance_from_end > size) {
                    output.invalidate();
                    return;
                }

                output.set_value(values[size - static_cast<std::size_t>(distance_from_end)]);
                return;
            }

            const auto position = static_cast<std::uint64_t>(index);
            if (position >= size) {
                output.invalidate();
                return;
            }

            output.set_value(values[static_cast<std::size_t>(position)]);
        }
    };

    overload<getitem, getitem_list_time_series_index> getitem_list_time_series_index;
    overload<getitem> getitem_list_scalar_index{graph([](wp<TS<List<SCALAR>, G>> collection, i64 key) {
        return operators::getitem(collection, operators::const_(key));
    })};

    // Fixed scalar Tuple indexing.
    struct getitem_tuple_impl {
        In<TS<TUPLE, G>> collection;
        Scalar<i64> key;
        Out<TS<SCALAR, G>> output;

        static const ScalarType *resolve(SCALAR, const WiringArguments &arguments) {
            const auto &collection_type = type_cast<TimeSeriesType>(arguments.resolved_type("collection"));
            const auto &collection_value_type = type_cast<TimeSeriesValueType>(collection_type);
            const auto &tuple_type = type_cast<TupleScalarType>(collection_value_type.value_type());
            const auto key = scalar_cast<i64>(*arguments.scalar("key")).value();
            return &tuple_type.item_type(static_cast<std::size_t>(key));
        }

        void evaluate() const { output.set_value(collection.value_view()[static_cast<std::size_t>(key.value())]); }
    };

    overload<getitem> getitem_tuple_scalar_index{graph([](wp<TS<TUPLE, G>> collection, i64 key) {
        const auto &collection_value_type =
            type_cast<TimeSeriesValueType>(collection.type().dereferenced_type());
        const auto &tuple_type = type_cast<TupleScalarType>(collection_value_type.value_type());
        const auto size = tuple_type.size();

        if (key < 0) {
            const auto distance_from_end = static_cast<std::uint64_t>(-(key + 1)) + 1;
            if (distance_from_end > size) {
                throw WiringError{"scalar Tuple index is out of range"};
            }

            key = static_cast<i64>(size - static_cast<std::size_t>(distance_from_end));
        } else if (static_cast<std::uint64_t>(key) >= size) {
            throw WiringError{"scalar Tuple index is out of range"};
        }

        static const auto select = node<getitem_tuple_impl>();
        return select(collection, key);
    })};

    // Scalar Dict key lookup.
    struct getitem_dict_time_series_key {
        In<TS<Dict<K, SCALAR>, G>> collection;
        In<TS<K, G>> key;
        Out<TS<SCALAR, RESULT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(RESULT_G), const WiringArguments &arguments) {
            const auto &collection_type = type_cast<TimeSeriesType>(arguments.resolved_type("collection"));
            return weakest(*collection_type.guarantee().value(), TimeSeriesGuarantee::final);
        }

        void evaluate() const {
            const auto value = collection.value_view().find(key.value_view());
            if (!value) {
                output.invalidate();
                return;
            }

            output.set_value(*value);
        }
    };

    overload<getitem, getitem_dict_time_series_key> getitem_dict_time_series_key;
    overload<getitem> getitem_dict_scalar_key{graph(
        [](wp<TS<Dict<K, SCALAR>, G>> collection, Scalar<K> key) {
            return operators::getitem(collection, operators::const_(key));
        })};
};

} // namespace

void register_collection_operators() {
    register_overloads<collection_length_overloads>();
    register_overloads<collection_overloads>();
    register_overloads<scalar_list_overloads>();
    register_overloads<scalar_collection_getitem_overloads>();
}

} // namespace hg::operators::details
