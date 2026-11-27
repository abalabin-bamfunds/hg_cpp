#include <hg/frame/expression.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/library/operators.hpp>
#include <hg/util/symbol.hpp>

#include "operand_type.hpp"
#include "mixed_expression.hpp"
#include "registration.hpp"

#include <memory>

namespace hg::frame {
namespace {

using namespace hg::literals;

template <template <typename, auto...> typename Field>
using LEFT_EXPRESSION = BundleSchemaVariableDeclaration<"FRAME_LOGICAL_LEFT_EXPRESSION", Field>;
template <template <typename, auto...> typename Field>
using RIGHT_EXPRESSION = BundleSchemaVariableDeclaration<"FRAME_LOGICAL_RIGHT_EXPRESSION", Field>;

using LogicalColumnOperand = Union<"FRAME_LOGICAL_COLUMN", TSC<bool>, TSB<LEFT_EXPRESSION>>;
using LogicalAnyOperand = Union<"FRAME_LOGICAL_ANY", TSC<bool>, TS<bool>, TSB<RIGHT_EXPRESSION>>;

void logical_and(std::span<const row_id_t> rows, const ColumnOperandBatch<bool> &lhs,
                 const ColumnOperandBatch<bool> &rhs, MutableColumnBatch<bool> output) {
    for (auto position = std::size_t{}; position != rows.size(); ++position) {
        const auto lhs_valid = lhs.is_valid(position);
        const auto rhs_valid = rhs.is_valid(position);
        const auto known_false = (lhs_valid && !lhs.value(position)) || (rhs_valid && !rhs.value(position));
        if (known_false) {
            output.set_value(position, false);
            output.set_valid(position, true);
            continue;
        }
        if (lhs_valid && rhs_valid) {
            output.set_value(position, true);
            output.set_valid(position, true);
            continue;
        }
        output.set_valid(position, false);
    }
}

void logical_or(std::span<const row_id_t> rows, const ColumnOperandBatch<bool> &lhs,
                const ColumnOperandBatch<bool> &rhs, MutableColumnBatch<bool> output) {
    for (auto position = std::size_t{}; position != rows.size(); ++position) {
        const auto lhs_valid = lhs.is_valid(position);
        const auto rhs_valid = rhs.is_valid(position);
        const auto known_true = (lhs_valid && lhs.value(position)) || (rhs_valid && rhs.value(position));
        if (known_true) {
            output.set_value(position, true);
            output.set_valid(position, true);
            continue;
        }
        if (lhs_valid && rhs_valid) {
            output.set_value(position, false);
            output.set_valid(position, true);
            continue;
        }
        output.set_valid(position, false);
    }
}

void logical_not(std::span<const row_id_t> rows, const ColumnOperandBatch<bool> &value,
                 MutableColumnBatch<bool> output) {
    for (auto position = std::size_t{}; position != rows.size(); ++position) {
        const auto valid = value.is_valid(position);
        output.set_valid(position, valid);
        if (valid)
            output.set_value(position, !value.value(position));
    }
}

template <typename Operator>
void register_binary_logical_operator(Operator &operation, std::string_view name,
                                      ColumnBlockFunction<bool, bool, bool>::function_type function) {
    const auto graph_name = std::string{"frame_"} + std::string{name};
    const auto column_any_graph = graph(
        "name"_n = util::symbol{graph_name},
        require = [](const WiringArguments &arguments) {
            return details::is_column_operand(arguments.original_type(0), cpp_scalar_type<bool>()) &&
                   details::is_operand(arguments.original_type(1), cpp_scalar_type<bool>());
        },
        [function](wp<LogicalColumnOperand> lhs, wp<LogicalAnyOperand> rhs) {
            return make_column_expression(ColumnBlockFunction<bool, bool, bool>{function}, lhs, rhs);
        });
    operation.overload(column_any_graph);

    const auto time_series_column_graph = graph(
        "name"_n = util::symbol{graph_name + "_time_series_column"},
        require = [](const WiringArguments &arguments) {
            return details::is_column_operand(arguments.original_type(1), cpp_scalar_type<bool>());
        },
        [function](wp<TS<bool>> lhs, wp<LogicalColumnOperand> rhs) {
            return make_column_expression(ColumnBlockFunction<bool, bool, bool>{function}, lhs, rhs);
        });
    operation.overload(time_series_column_graph);

    auto *operation_ptr = std::addressof(operation);
    const auto column_parameter_graph = graph(
        "name"_n = util::symbol{graph_name + "_column_parameter"},
        require = [](const WiringArguments &arguments) {
            return details::is_column_operand(arguments.original_type(0), cpp_scalar_type<bool>());
        },
        [operation_ptr](wp<LogicalColumnOperand> column, bool value) -> wp<TSC<bool>> {
            return (*operation_ptr)(column, operators::const_(value).template as<TS<bool>>()).template as<TSC<bool>>();
        });
    operation.overload(column_parameter_graph);

    const auto parameter_column_graph = graph(
        "name"_n = util::symbol{graph_name + "_parameter_column"},
        require = [](const WiringArguments &arguments) {
            return details::is_column_operand(arguments.original_type(1), cpp_scalar_type<bool>());
        },
        [operation_ptr](bool value, wp<LogicalColumnOperand> column) -> wp<TSC<bool>> {
            return (*operation_ptr)(operators::const_(value).template as<TS<bool>>(), column).template as<TSC<bool>>();
        });
    operation.overload(parameter_column_graph);
}

} // namespace

void details::register_logical_operators() {
    register_column_block_function<bool, bool, bool>();
    register_column_block_function<bool, bool>();
    register_binary_logical_operator(operators::and_, "boolean_and", &logical_and);
    register_binary_logical_operator(operators::or_, "boolean_or", &logical_or);

    const auto not_graph = graph(
        "name"_n = "frame_boolean_not",
        require = [](const WiringArguments &arguments) {
            return details::is_column_operand(arguments.original_type(0), cpp_scalar_type<bool>());
        },
        [](wp<LogicalColumnOperand> value) {
            return make_column_expression(ColumnBlockFunction<bool, bool>{&logical_not}, value);
        });
    operators::not_.overload(not_graph);

    register_overloads<details::MixedBinaryOverloads<operators::and_, details::ExpressionOperation::and_,
                                                      details::MIXED_BOOLEAN_SCALAR,
                                                      details::MIXED_BOOLEAN_SERIES>>();
    register_overloads<details::MixedBinaryOverloads<operators::or_, details::ExpressionOperation::or_,
                                                      details::MIXED_BOOLEAN_SCALAR,
                                                      details::MIXED_BOOLEAN_SERIES>>();
    register_overloads<details::MixedUnaryOverloads<operators::not_, details::ExpressionOperation::not_>>();
}
} // namespace hg::frame
