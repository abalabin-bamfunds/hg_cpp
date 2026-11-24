#include <hg/time_series/tsl/operators.hpp>

#include <hg/graph.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/operator.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/node.hpp>
#include <hg/time_series/size_variable.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsl/details/wiring.hpp>
#include <hg/time_series/tsl/tsl_input.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/type/time_series_type.hpp>
#include <hg/type/time_series_list_type.hpp>

#include <cstdint>

namespace hg::details {

namespace {

using V = TimeSeriesVariable<"V">;
inline constexpr auto G = guarantee_variable<"G">;

template <typename Item> struct tsl_getitem_time_series {
    In<REF<TSL<Item, SIZE, G>, G>, optional> tsl;
    In<TS<std::int64_t, G>, optional> index;
    In<REF<V, G>, dynamic_binding, optional> item;
    Out<REF<V, G>> output;

    void evaluate() const {
        if (!index.valid() || *index < 0) {
            item.unbind();
            output.invalidate();
            return;
        }

        item.bind(tsl[static_cast<std::size_t>(*index)]);
        output.copy(item);
    }
};

template <typename Item> struct tsl_getitem_scalar_reference {
    In<REF<TSL<Item, SIZE, G>, G>, optional> tsl;
    Scalar<i64> index;
    In<REF<V, G>, dynamic_binding, optional> item;
    Out<REF<V, G>> output;

    void evaluate() const {
        if (index.value() < 0) {
            item.unbind();
            output.invalidate();
            return;
        }

        item.bind(tsl[static_cast<std::size_t>(index.value())]);
        output.copy(item);
    }
};

} // namespace

using namespace hg::literals;

void register_time_series_list_operators(Operator &getitem) {
    getitem.overload(hg::node<tsl_getitem_scalar_reference<V>>());
    getitem.overload(
        hg::graph(
            "name"_n = "tsl_getitem",
            hg::require = [](const WiringArguments &arguments) {
                const auto &type =
                    type_cast<TimeSeriesType>(arguments.resolved_type(0)).dereferenced_type();
                const auto *list = type_cast<TimeSeriesListType>(&type);
                return list != nullptr && list->item_count() != std::dynamic_extent
                           ? accept
                           : reject("the scalar-index TSL getitem wiring requires a fixed TSL");
            },
            [](wp<TSL<TS_T, SIZE>> collection, std::int64_t index) -> wp<TS_T> {
                if (index < 0) {
                    throw WiringError{"time series list index is out of range"};
                }

                return wp<TS_T>{time_series_list_item(collection, static_cast<std::size_t>(index))};
            }));
    getitem.overload(hg::node<tsl_getitem_time_series<V>>());
}

} // namespace hg::details
