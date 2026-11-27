#include <hg/frame/expression.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/library/operators.hpp>
#include <hg/util/symbol.hpp>

#include "operand_type.hpp"
#include "mixed_expression.hpp"
#include "registration.hpp"

#include <functional>
#include <string_view>

namespace hg::frame {
namespace {

using namespace hg::literals;

template <template <typename, auto...> typename Field>
using LEFT_EXPRESSION = BundleSchemaVariableDeclaration<"FRAME_COMPARISON_LEFT_EXPRESSION", Field>;
template <template <typename, auto...> typename Field>
using RIGHT_EXPRESSION = BundleSchemaVariableDeclaration<"FRAME_COMPARISON_RIGHT_EXPRESSION", Field>;

template <cell_type T, typename Comparator>
void compare_operands(std::span<const row_id_t> ids, const ColumnOperandBatch<T> &lhs,
                      const ColumnOperandBatch<T> &rhs, MutableColumnBatch<bool> output) {
    for (auto row = std::size_t{}; row != ids.size(); ++row) {
        const auto valid = lhs.is_valid(row) && rhs.is_valid(row);
        output.set_valid(row, valid);
        if (valid)
            output.set_value(row, std::invoke(Comparator{}, lhs.value(row), rhs.value(row)));
    }
}

template <cell_type T, typename Comparator, typename Operator>
void register_comparison(Operator &operation, std::string_view name) {
    using ColumnOperand = Union<"FRAME_COMPARISON_COLUMN", TSC<T>, TSB<LEFT_EXPRESSION>>;
    using AnyOperand = Union<"FRAME_COMPARISON_ANY", TSC<T>, TS<T>, TSB<RIGHT_EXPRESSION>>;

    const auto graph_name = std::string{"frame_"} + std::string{name};
    const auto column_any_graph = graph(
        "name"_n = util::symbol{graph_name},
        require = [](const WiringArguments &arguments) {
            return details::is_column_operand(arguments.original_type(0), cpp_scalar_type<T>()) &&
                   details::is_operand(arguments.original_type(1), cpp_scalar_type<T>());
        },
        [](wp<ColumnOperand> lhs, wp<AnyOperand> rhs) {
            return make_column_expression(ColumnBlockFunction<bool, T, T>{&compare_operands<T, Comparator>}, lhs,
                                          rhs);
        });
    operation.overload(column_any_graph);

    const auto time_series_column_graph = graph(
        "name"_n = util::symbol{graph_name + "_time_series_column"},
        require = [](const WiringArguments &arguments) {
            return details::is_column_operand(arguments.original_type(1), cpp_scalar_type<T>());
        },
        [](wp<TS<T>> lhs, wp<ColumnOperand> rhs) {
            return make_column_expression(ColumnBlockFunction<bool, T, T>{&compare_operands<T, Comparator>}, lhs,
                                          rhs);
        });
    operation.overload(time_series_column_graph);

    const auto column_parameter_graph = graph(
        "name"_n = util::symbol{graph_name + "_column_parameter"},
        require = [](const WiringArguments &arguments) {
            return details::is_column_operand(arguments.original_type(0), cpp_scalar_type<T>());
        },
        [operation_ptr = std::addressof(operation)](wp<ColumnOperand> column, Scalar<T> value) -> wp<TSC<bool>> {
            return (*operation_ptr)(column, operators::const_(value).template as<TS<T>>()).template as<TSC<bool>>();
        });
    operation.overload(column_parameter_graph);

    const auto parameter_column_graph = graph(
        "name"_n = util::symbol{graph_name + "_parameter_column"},
        require = [](const WiringArguments &arguments) {
            return details::is_column_operand(arguments.original_type(1), cpp_scalar_type<T>());
        },
        [operation_ptr = std::addressof(operation)](Scalar<T> value, wp<ColumnOperand> column) -> wp<TSC<bool>> {
            return (*operation_ptr)(operators::const_(value).template as<TS<T>>(), column).template as<TSC<bool>>();
        });
    operation.overload(parameter_column_graph);
}

} // namespace

void details::register_comparison_operators() {
    register_column_block_function<bool, i64, i64>();
    register_column_block_function<bool, double, double>();
    register_column_block_function<bool, date_t, date_t>();
    register_column_block_function<bool, date_time_t, date_time_t>();
    register_column_block_function<bool, string, string>();
    register_column_block_function<bool, symbol, symbol>();

    register_comparison<i64, std::equal_to<>>(operators::eq, "i64_equal");
    register_comparison<i64, std::not_equal_to<>>(operators::ne, "i64_not_equal");
    register_comparison<i64, std::less<>>(operators::lt, "i64_less");
    register_comparison<i64, std::less_equal<>>(operators::le, "i64_less_equal");
    register_comparison<i64, std::greater<>>(operators::gt, "i64_greater");
    register_comparison<i64, std::greater_equal<>>(operators::ge, "i64_greater_equal");

    register_comparison<double, std::equal_to<>>(operators::eq, "double_equal");
    register_comparison<double, std::not_equal_to<>>(operators::ne, "double_not_equal");
    register_comparison<double, std::less<>>(operators::lt, "double_less");
    register_comparison<double, std::less_equal<>>(operators::le, "double_less_equal");
    register_comparison<double, std::greater<>>(operators::gt, "double_greater");
    register_comparison<double, std::greater_equal<>>(operators::ge, "double_greater_equal");

    register_comparison<date_t, std::equal_to<>>(operators::eq, "date_equal");
    register_comparison<date_t, std::not_equal_to<>>(operators::ne, "date_not_equal");
    register_comparison<date_t, std::less<>>(operators::lt, "date_less");
    register_comparison<date_t, std::less_equal<>>(operators::le, "date_less_equal");
    register_comparison<date_t, std::greater<>>(operators::gt, "date_greater");
    register_comparison<date_t, std::greater_equal<>>(operators::ge, "date_greater_equal");

    register_comparison<date_time_t, std::equal_to<>>(operators::eq, "date_time_equal");
    register_comparison<date_time_t, std::not_equal_to<>>(operators::ne, "date_time_not_equal");
    register_comparison<date_time_t, std::less<>>(operators::lt, "date_time_less");
    register_comparison<date_time_t, std::less_equal<>>(operators::le, "date_time_less_equal");
    register_comparison<date_time_t, std::greater<>>(operators::gt, "date_time_greater");
    register_comparison<date_time_t, std::greater_equal<>>(operators::ge, "date_time_greater_equal");

    register_comparison<string, std::equal_to<>>(operators::eq, "string_equal");
    register_comparison<string, std::not_equal_to<>>(operators::ne, "string_not_equal");
    register_comparison<symbol, std::equal_to<>>(operators::eq, "symbol_equal");
    register_comparison<symbol, std::not_equal_to<>>(operators::ne, "symbol_not_equal");

    register_overloads<details::MixedBinaryOverloads<operators::eq, details::ExpressionOperation::eq,
                                                      details::MIXED_COMPARABLE_SCALAR,
                                                      details::MIXED_COMPARABLE_SERIES>>();
    register_overloads<details::MixedBinaryOverloads<operators::ne, details::ExpressionOperation::ne,
                                                      details::MIXED_COMPARABLE_SCALAR,
                                                      details::MIXED_COMPARABLE_SERIES>>();
    register_overloads<details::MixedBinaryOverloads<operators::lt, details::ExpressionOperation::lt,
                                                      details::MIXED_ORDERED_SCALAR,
                                                      details::MIXED_ORDERED_SERIES>>();
    register_overloads<details::MixedBinaryOverloads<operators::le, details::ExpressionOperation::le,
                                                      details::MIXED_ORDERED_SCALAR,
                                                      details::MIXED_ORDERED_SERIES>>();
    register_overloads<details::MixedBinaryOverloads<operators::gt, details::ExpressionOperation::gt,
                                                      details::MIXED_ORDERED_SCALAR,
                                                      details::MIXED_ORDERED_SERIES>>();
    register_overloads<details::MixedBinaryOverloads<operators::ge, details::ExpressionOperation::ge,
                                                      details::MIXED_ORDERED_SCALAR,
                                                      details::MIXED_ORDERED_SERIES>>();
}
} // namespace hg::frame
