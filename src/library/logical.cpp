#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/set/scalar.hpp>
#include <hg/overload.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/util/occupancy_index.hpp>

namespace hg::operators::details {

namespace {

inline constexpr auto G = guarantee_variable<"BOOLEAN_REDUCTION_G">;
using KEY = ScalarVariable<"BOOLEAN_REDUCTION_KEY", Hashable>;

struct logical_overloads {
    // Equality.
    overload<eq> eq_bool{[](bool lhs, bool rhs) { return lhs == rhs; }};
    overload<eq> eq_byte{[](byte lhs, byte rhs) { return lhs == rhs; }};
    overload<eq> eq_impl{[](In<TS<EQUALITY_SCALAR>> lhs, In<TS<EQUALITY_SCALAR>> rhs) {
        return lhs.value_view().equals(rhs.value_view());
    }};

    // Inequality.
    overload<ne> ne_bool{[](bool lhs, bool rhs) { return lhs != rhs; }};
    overload<ne> ne_byte{[](byte lhs, byte rhs) { return lhs != rhs; }};
    overload<ne> ne_impl{[](In<TS<EQUALITY_SCALAR>> lhs, In<TS<EQUALITY_SCALAR>> rhs) {
        return !lhs.value_view().equals(rhs.value_view());
    }};

    // Boolean logic.
    overload<and_> and_impl{[](bool lhs, bool rhs) { return lhs && rhs; }};
    overload<or_> or_impl{[](bool lhs, bool rhs) { return lhs || rhs; }};
    overload<not_> not_impl{[](bool value) { return !value; }};

};

struct boolean_reduction_overloads {
    // all_
    template <InputValidity Validity, auto OUTPUT_G> struct all_tsl_impl {
        In<TSL<TS<bool, G>, SIZE, G>, Validity> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const {
            if constexpr (Validity == optional) {
                if (!values.valid()) {
                    output.set(true);
                    return;
                }
            }
            auto result = true;
            for (auto id = values.next_item_id(0); id != util::occupancy_index::npos;
                 id = values.next_item_id(id + 1)) {
                const auto item = values[id];
                if constexpr (Validity == optional) {
                    if (!item.valid()) {
                        continue;
                    }
                }
                if (!item.value()) {
                    result = false;
                    break;
                }
            }
            output.set(result);
        }
    };

    overload<all_, all_tsl_impl<InputValidity::all_valid, G>> all_tsl_required;
    overload<all_, all_tsl_impl<optional, TimeSeriesGuarantee::ordinary>> all_tsl_optional;

    template <InputValidity Validity, auto OUTPUT_G, auto... PROPERTIES> struct all_tsd_impl {
        In<TSD<KEY, TS<bool, G>, G>, Validity, PROPERTIES...> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const {
            auto result = true;
            values.for_each_value([&](auto item) {
                if constexpr (Validity == optional && !decltype(values)::valid_items) {
                    if (!item.valid()) {
                        return;
                    }
                }
                result = result && item.value();
            });
            output.set(result);
        }
    };

    overload<all_, all_tsd_impl<InputValidity::all_valid, G>> all_tsd_required;
    overload<all_, all_tsd_impl<optional, TimeSeriesGuarantee::ordinary>> all_tsd_optional;
    overload<all_, all_tsd_impl<InputValidity::all_valid, G, valid_items>> all_tsd_valid_items_required;
    overload<all_, all_tsd_impl<optional, TimeSeriesGuarantee::ordinary, valid_items>> all_tsd_valid_items_optional;

    template <InputValidity Validity, auto OUTPUT_G> struct all_tss_impl {
        In<TSS<bool, G>, Validity> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const { output.set(!values.contains(false)); }
    };

    overload<all_, all_tss_impl<InputValidity::all_valid, G>> all_tss_required;
    overload<all_, all_tss_impl<optional, TimeSeriesGuarantee::ordinary>> all_tss_optional;

    template <InputValidity Validity, auto OUTPUT_G, template <typename> typename COLLECTION>
    struct all_scalar_collection_impl {
        In<TS<COLLECTION<bool>, G>, Validity> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const {
            if constexpr (Validity == optional) {
                if (!values.valid()) {
                    output.set(true);
                    return;
                }
            }

            const auto items = values.value_view();
            if constexpr (is_list_v<COLLECTION<bool>>) {
                for (auto index = std::size_t{}; index < items.size(); ++index) {
                    if (!items[index].value()) {
                        output.set(false);
                        return;
                    }
                }
                output.set(true);
            } else {
                output.set(!items.contains(false));
            }
        }
    };

    overload<all_, all_scalar_collection_impl<required, G, List>> all_scalar_list_required;
    overload<all_, all_scalar_collection_impl<optional, TimeSeriesGuarantee::ordinary, List>>
        all_scalar_list_optional;
    overload<all_, all_scalar_collection_impl<required, G, Set>> all_scalar_set_required;
    overload<all_, all_scalar_collection_impl<optional, TimeSeriesGuarantee::ordinary, Set>> all_scalar_set_optional;

    template <InputValidity Validity, auto OUTPUT_G> struct all_scalar_dict_impl {
        In<TS<Dict<KEY, bool>, G>, Validity> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const {
            if constexpr (Validity == optional) {
                if (!values.valid()) {
                    output.set(true);
                    return;
                }
            }

            auto result = true;
            values.value_view().for_each([&](Scalar<KEY>, Scalar<bool> value) { result = result && value.value(); });
            output.set(result);
        }
    };

    overload<all_, all_scalar_dict_impl<required, G>> all_scalar_dict_required;
    overload<all_, all_scalar_dict_impl<optional, TimeSeriesGuarantee::ordinary>> all_scalar_dict_optional;

    // any_
    template <InputValidity Validity, auto OUTPUT_G> struct any_tsl_impl {
        In<TSL<TS<bool, G>, SIZE, G>, Validity> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const {
            if constexpr (Validity == optional) {
                if (!values.valid()) {
                    output.set(false);
                    return;
                }
            }
            auto result = false;
            for (auto id = values.next_item_id(0); id != util::occupancy_index::npos;
                 id = values.next_item_id(id + 1)) {
                const auto item = values[id];
                if constexpr (Validity == optional) {
                    if (!item.valid()) {
                        continue;
                    }
                }
                if (item.value()) {
                    result = true;
                    break;
                }
            }
            output.set(result);
        }
    };

    overload<any_, any_tsl_impl<InputValidity::all_valid, G>> any_tsl_required;
    overload<any_, any_tsl_impl<optional, TimeSeriesGuarantee::ordinary>> any_tsl_optional;

    template <InputValidity Validity, auto OUTPUT_G, auto... PROPERTIES> struct any_tsd_impl {
        In<TSD<KEY, TS<bool, G>, G>, Validity, PROPERTIES...> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const {
            auto result = false;
            values.for_each_value([&](auto item) {
                if constexpr (Validity == optional && !decltype(values)::valid_items) {
                    if (!item.valid()) {
                        return;
                    }
                }
                result = result || item.value();
            });
            output.set(result);
        }
    };

    overload<any_, any_tsd_impl<InputValidity::all_valid, G>> any_tsd_required;
    overload<any_, any_tsd_impl<optional, TimeSeriesGuarantee::ordinary>> any_tsd_optional;
    overload<any_, any_tsd_impl<InputValidity::all_valid, G, valid_items>> any_tsd_valid_items_required;
    overload<any_, any_tsd_impl<optional, TimeSeriesGuarantee::ordinary, valid_items>> any_tsd_valid_items_optional;

    template <InputValidity Validity, auto OUTPUT_G> struct any_tss_impl {
        In<TSS<bool, G>, Validity> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const { output.set(values.contains(true)); }
    };

    overload<any_, any_tss_impl<InputValidity::all_valid, G>> any_tss_required;
    overload<any_, any_tss_impl<optional, TimeSeriesGuarantee::ordinary>> any_tss_optional;

    template <InputValidity Validity, auto OUTPUT_G, template <typename> typename COLLECTION>
    struct any_scalar_collection_impl {
        In<TS<COLLECTION<bool>, G>, Validity> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const {
            if constexpr (Validity == optional) {
                if (!values.valid()) {
                    output.set(false);
                    return;
                }
            }

            const auto items = values.value_view();
            if constexpr (is_list_v<COLLECTION<bool>>) {
                for (auto index = std::size_t{}; index < items.size(); ++index) {
                    if (items[index].value()) {
                        output.set(true);
                        return;
                    }
                }
                output.set(false);
            } else {
                output.set(items.contains(true));
            }
        }
    };

    overload<any_, any_scalar_collection_impl<required, G, List>> any_scalar_list_required;
    overload<any_, any_scalar_collection_impl<optional, TimeSeriesGuarantee::ordinary, List>>
        any_scalar_list_optional;
    overload<any_, any_scalar_collection_impl<required, G, Set>> any_scalar_set_required;
    overload<any_, any_scalar_collection_impl<optional, TimeSeriesGuarantee::ordinary, Set>> any_scalar_set_optional;

    template <InputValidity Validity, auto OUTPUT_G> struct any_scalar_dict_impl {
        In<TS<Dict<KEY, bool>, G>, Validity> values;
        Out<TS<bool, OUTPUT_G>> output;

        void evaluate() const {
            if constexpr (Validity == optional) {
                if (!values.valid()) {
                    output.set(false);
                    return;
                }
            }

            auto result = false;
            values.value_view().for_each([&](Scalar<KEY>, Scalar<bool> value) { result = result || value.value(); });
            output.set(result);
        }
    };

    overload<any_, any_scalar_dict_impl<required, G>> any_scalar_dict_required;
    overload<any_, any_scalar_dict_impl<optional, TimeSeriesGuarantee::ordinary>> any_scalar_dict_optional;
};

} // namespace

void register_logical_operators() {
    register_overloads<logical_overloads>();
    register_overloads<boolean_reduction_overloads>();
}

} // namespace hg::operators::details
