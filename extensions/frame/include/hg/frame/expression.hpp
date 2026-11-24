#pragma once

#include <hg/frame/column.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/details/graph_signature.hpp>
#include <hg/graph/details/wiring_callable.hpp>
#include <hg/graph/wiring_point.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/graph/type_mapping.hpp>
#include <hg/library/operators.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/scalar/dispatch.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/util/symbol.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace hg::frame {

// Extension-facing writable batch passed to column block functions. Callbacks set one validity bit per output row and
// write values only for valid cells. Bits after the final row are ignored.
template <typename T = void> struct MutableColumnBatch {
    static_assert(cell_type<T>);
    static_assert(!std::same_as<T, string>, "column block functions cannot produce string cells");
    std::span<T> values;
    std::span<std::uint8_t> validity;

    std::size_t size() const noexcept { return values.size(); }
    T value_at(std::size_t position) const noexcept { return values[position]; }
    void set_value(std::size_t position, T value) const noexcept { values[position] = value; }
    bool is_valid(std::size_t position) const noexcept {
        return (validity[position / 8] & (std::uint8_t{1} << (position % 8))) != 0;
    }

    void set_valid(std::size_t position, bool valid) noexcept {
        auto &byte = validity[position / 8];
        const auto mask = std::uint8_t{1} << (position % 8);
        if (valid)
            byte |= mask;
        else
            byte &= static_cast<std::uint8_t>(~mask);
    }
};

template <> struct MutableColumnBatch<bool> {
    std::span<std::uint8_t> values;
    std::uint64_t value_bit_offset{};
    std::span<std::uint8_t> validity;

    MutableColumnBatch(std::span<std::uint8_t> values, std::size_t size, std::uint64_t value_bit_offset,
                       std::span<std::uint8_t> validity) noexcept
        : values{values}, size_{size}, value_bit_offset{value_bit_offset}, validity{validity} {}

    std::size_t size() const noexcept { return size_; }
    bool value_at(std::size_t position) const noexcept {
        const auto bit = value_bit_offset + position;
        return (values[bit / 8] & (std::uint8_t{1} << (bit % 8))) != 0;
    }
    void set_value(std::size_t position, bool value) const noexcept {
        const auto bit = value_bit_offset + position;
        auto &byte = values[bit / 8];
        const auto mask = std::uint8_t{1} << (bit % 8);
        if (value)
            byte |= mask;
        else
            byte &= static_cast<std::uint8_t>(~mask);
    }
    bool is_valid(std::size_t position) const noexcept {
        return (validity[position / 8] & (std::uint8_t{1} << (position % 8))) != 0;
    }
    void set_valid(std::size_t position, bool valid) const noexcept {
        auto &byte = validity[position / 8];
        const auto mask = std::uint8_t{1} << (position % 8);
        if (valid)
            byte |= mask;
        else
            byte &= static_cast<std::uint8_t>(~mask);
    }

  private:
    std::size_t size_{};
};

template <> struct MutableColumnBatch<void> {
    void *values{};
    std::size_t size{};
    std::span<std::uint8_t> validity;

    MutableColumnBatch() = default;
    MutableColumnBatch(void *values, std::size_t size, std::span<std::uint8_t> validity) noexcept
        : values{values}, size{size}, validity{validity} {}
};

// One expression operand is a row-aligned column batch or an always-valid scalar broadcast. Read a column value only
// when is_valid(position) returns true.
template <typename T = void> class ColumnOperandBatch {
    static_assert(cell_type<T>);
    using value_type = cell_value_t<T>;
  public:
    ColumnOperandBatch(ColumnBatch<T> column) : value_{column} {}
    ColumnOperandBatch(value_type scalar) : value_{scalar} {}

    bool is_column() const noexcept { return std::holds_alternative<ColumnBatch<T>>(value_); }
    const ColumnBatch<T> &column() const { return std::get<ColumnBatch<T>>(value_); }
    value_type value(std::size_t position) const {
        const auto *column = std::get_if<ColumnBatch<T>>(&value_);
        return column == nullptr ? std::get<value_type>(value_) : column->value_at(position);
    }
    bool is_valid(std::size_t position) const noexcept {
        const auto *column = std::get_if<ColumnBatch<T>>(&value_);
        return column == nullptr || column->is_valid(position);
    }

  private:
    std::variant<ColumnBatch<T>, value_type> value_;
};

template <> class ColumnOperandBatch<void> {
  public:
    ColumnOperandBatch() = default;
    explicit ColumnOperandBatch(ColumnBatch<> column) : value_{column} {}
    explicit ColumnOperandBatch(const void *scalar) : value_{scalar} {}

    bool is_column() const noexcept { return std::holds_alternative<ColumnBatch<>>(value_); }
    const ColumnBatch<> &column() const { return std::get<ColumnBatch<>>(value_); }
    const void *scalar() const { return std::get<const void *>(value_); }

  private:
    std::variant<ColumnBatch<>, const void *> value_;
};

// Extension-facing typed block callback. Inputs are aligned by row ID; output storage is caller-owned.
template <cell_type RESULT, cell_type... ARGS> struct ColumnBlockFunction {
    static_assert(sizeof...(ARGS) == 1 || sizeof...(ARGS) == 2,
                  "column block functions support unary or binary operations");
    using function_type = void (*)(std::span<const row_id_t>, const ColumnOperandBatch<ARGS> &...,
                                   MutableColumnBatch<RESULT>);

    function_type function{};

    ColumnBlockFunction() = default;
    ColumnBlockFunction(function_type function) : function{function} {}

    void operator()(std::span<const row_id_t> ids, const ColumnOperandBatch<ARGS> &...operands,
                    MutableColumnBatch<RESULT> output) const {
        std::invoke(function, ids, operands..., output);
    }

    friend bool operator==(const ColumnBlockFunction &, const ColumnBlockFunction &) = default;
};

using ColumnBlockFunctionEntryPoint = void (*)(Scalar<>, std::span<const row_id_t>,
                                                std::span<const ColumnOperandBatch<>>,
                                                MutableColumnBatch<>);

struct ColumnBlockFunctionAdapter {
    ColumnBlockFunctionEntryPoint call{};
    std::size_t result_size{};
    std::size_t result_alignment{};
    bool packed_result{};
};

} // namespace hg::frame

namespace hg {
template <> ScalarDispatch<frame::ColumnBlockFunctionAdapter> &
ScalarDispatch<frame::ColumnBlockFunctionAdapter>::instance() noexcept;
} // namespace hg

namespace hg::frame {

class ColumnBlockFunctionType;
const ColumnBlockFunctionType &column_block_function_type(const ScalarType &result_type,
                                                           std::span<const ScalarType *const> operand_types);

template <cell_type RESULT, cell_type... ARGS> struct ColumnBlockFunctionAdapterFactory {
    using Function = ColumnBlockFunction<RESULT, ARGS...>;

    template <cell_type ARG>
    static ColumnOperandBatch<ARG> operand(const ColumnOperandBatch<> &source) {
        if (!source.is_column())
            return ColumnOperandBatch<ARG>{*static_cast<const cell_value_t<ARG> *>(source.scalar())};
        const auto &column = source.column();
        return ColumnOperandBatch<ARG>{column.template as<ARG>()};
    }

    template <std::size_t... INDEX>
    static void invoke(Scalar<> value, std::span<const row_id_t> rows,
                       std::span<const ColumnOperandBatch<>> operands,
                       MutableColumnBatch<> output, std::index_sequence<INDEX...>) {
        const auto function = Scalar<Function>::from(value).value();
        const auto typed_operands = std::tuple{operand<ARGS>(operands[INDEX])...};
        std::apply(
            [&](const auto &...typed) {
                auto typed_output = [&] {
                    if constexpr (std::same_as<RESULT, bool>) {
                        auto *values = static_cast<std::uint8_t *>(output.values);
                        const auto value_bytes = (output.size + 7) / 8;
                        std::memset(values, 0, value_bytes);
                        return MutableColumnBatch<bool>{std::span<std::uint8_t>{values, value_bytes}, output.size, 0,
                                                        output.validity};
                    } else {
                        auto *values = static_cast<RESULT *>(output.values);
                        std::uninitialized_default_construct_n(values, output.size);
                        return MutableColumnBatch<RESULT>{std::span<RESULT>{values, output.size}, output.validity};
                    }
                }();
                function.function(rows, typed...,
                                  typed_output);
            },
            typed_operands);
    }

    static void call(Scalar<> value, std::span<const row_id_t> rows,
                     std::span<const ColumnOperandBatch<>> operands, MutableColumnBatch<> output) {
        invoke(value, rows, operands, output, std::index_sequence_for<ARGS...>{});
    }

};

template <cell_type RESULT, cell_type... ARGS> void register_column_block_function() {
    static_assert(!std::same_as<RESULT, string>, "column block functions cannot produce string cells");
    using Factory = ColumnBlockFunctionAdapterFactory<RESULT, ARGS...>;
    const auto type = std::array<const ScalarType *, sizeof...(ARGS)>{&cpp_scalar_type<ARGS>()...};
    const auto &semantic_type = column_block_function_type(cpp_scalar_type<RESULT>(), type);
    static_cast<void>(ScalarDispatch<ColumnBlockFunctionAdapter>::instance().add(
        semantic_type,
        ColumnBlockFunctionAdapter{&Factory::call, sizeof(RESULT), alignof(RESULT), packed_column_value<RESULT>}));
}

// Compiles an expression bundle selected by HG and returns the expression node's concrete output.
WiringPoint materialize_column_expression(WiringPoint result);

namespace details {
bool is_column_expression_bundle_type(const Type &type);
} // namespace details

class ColumnBlockFunctionType final : public ScalarType {
  public:
    ColumnBlockFunctionType(const ScalarType &result_type, std::vector<const ScalarType *> operand_types)
        : result_type_{result_type}, operand_types_{std::move(operand_types)} {}

    void append_name(std::string &result) const override;
    const ScalarType &result_type() const noexcept { return result_type_; }
    std::span<const ScalarType *const> operand_types() const noexcept { return operand_types_; }
    void for_each_child_type(void *context, ChildVisitor visitor) const override {
        visitor(context, result_type_);
        for (const auto *operand_type : operand_types_) {
            visitor(context, *operand_type);
        }
    }
    bool is_resolved() const noexcept override {
        return result_type_.is_resolved() &&
               std::ranges::all_of(operand_types_, [](const auto *type) { return type->is_resolved(); });
    }
    const Type &resolve(const TypeMap &type_map) const override;

  protected:
    bool do_match(const Type &supplied, TypeMap &type_map) const override;

  private:
    const ScalarType &result_type_;
    std::vector<const ScalarType *> operand_types_;
};

// Extension-facing schemas preserve immediate operand declarations; they do not recursively embed upstream schemas.
template <typename T> struct column_expression_cell;
template <typename T, auto... Properties> struct column_expression_cell<TS<T, Properties...>> { using type = T; };
template <typename T, auto... Properties> struct column_expression_cell<TSC<T, Properties...>> { using type = T; };
template <typename T> using column_expression_cell_t = typename column_expression_cell<T>::type;

template <typename ARG, cell_type RESULT> struct UnaryColumnExpression {
    template <template <typename, auto...> typename Field> struct schema {
        Field<ARG> arg;
        Field<TS<ColumnBlockFunction<RESULT, column_expression_cell_t<ARG>>, TimeSeriesGuarantee::const_>> compute;
    };
};

template <typename LHS, typename RHS, cell_type RESULT> struct BinaryColumnExpression {
    template <template <typename, auto...> typename Field> struct schema {
        Field<LHS> lhs;
        Field<RHS> rhs;
        Field<TS<ColumnBlockFunction<RESULT, column_expression_cell_t<LHS>, column_expression_cell_t<RHS>>,
                 TimeSeriesGuarantee::const_>> compute;
    };
};

namespace details {

template <cell_type ARG> WiringPoint column_expression_operand_point(WiringPoint point) {
    point = hg::details::WiringRecord::point(*point.record()->source_identity());
    if (TS<ARG>::type().accepts(point.type()))
        return static_cast<WiringPoint>(wp<TS<ARG>>{point});
    if (TSC<ARG>::type().accepts(point.type()))
        return static_cast<WiringPoint>(wp<TSC<ARG>>{point});
    throw WiringError{"column expression operand does not match its callback cell type"};
}

template <cell_type... ARGS>
WiringPoint column_expression_bundle_point(WiringPoint compute, std::array<WiringPoint, sizeof...(ARGS)> operands) {
    auto fields = std::vector<WiringArgument>{};
    fields.reserve(sizeof...(ARGS) + 1);
    auto index = std::size_t{};
    ([&] {
        const auto name = sizeof...(ARGS) == 1 ? std::string_view{"arg"}
                                                : index == 0 ? std::string_view{"lhs"} : std::string_view{"rhs"};
        fields.emplace_back(util::symbol{name}, column_expression_operand_point<ARGS>(operands[index]));
        ++index;
    }(), ...);
    fields.emplace_back(util::symbol{"compute"}, compute);
    return hg::bundle(std::span<const WiringArgument>{fields});
}

} // namespace details

// Creates one deferred column expression from a typed callback and its HG operand points.
template <cell_type RESULT, cell_type... ARGS, typename... OPERANDS>
wp<TSC<RESULT>> make_column_expression(ColumnBlockFunction<RESULT, ARGS...> callback,
                                       wp<OPERANDS>... operands) {
    static_assert(sizeof...(ARGS) == sizeof...(OPERANDS));
    static_assert(sizeof...(ARGS) == 1 || sizeof...(ARGS) == 2);
    using Function = ColumnBlockFunction<RESULT, ARGS...>;
    const auto operand_points = std::array<WiringPoint, sizeof...(OPERANDS)>{static_cast<WiringPoint>(operands)...};
    auto &wiring = operand_points.front().record()->wiring();
    auto result = wiring.template create_wp<TSC<RESULT>>(operands...);
    const auto compute = operators::const_(ScalarValue<Function>{callback})
                             .template as<TS<Function, TimeSeriesGuarantee::const_>>();
    const auto expression_builder = [compute](wp<OPERANDS>... input) {
        const auto input_points = std::array<WiringPoint, sizeof...(OPERANDS)>{static_cast<WiringPoint>(input)...};
        return details::column_expression_bundle_point<ARGS...>(static_cast<WiringPoint>(compute), input_points);
    };
    const auto concrete_builder = [result](wp<OPERANDS>...) { return materialize_column_expression(result); };
    const auto expression_target = expression_builder(operands...);
    using ExpressionBuilder = decltype(expression_builder);
    auto expression_signature =
        hg::details::make_graph_input_signature<ExpressionBuilder>(util::symbol{"materialisation"});
    auto erased_expression_builder = [expression_builder](std::span<const WiringArgument> arguments) {
        return hg::details::invoke_graph_function(expression_builder, arguments);
    };
    static_cast<WiringPoint>(result).add_materialisation_option(
        static_cast<const TimeSeriesType &>(expression_target.type()), 0.0, std::move(expression_signature),
        WiringMaterialisationBuilder{std::move(erased_expression_builder)});
    result.template materialisation_option<TSC<RESULT>>(concrete_builder, 1.0);
    return wp<TSC<RESULT>>{result};
}

class Expression;

namespace details {
enum class ExpressionOperation { add, sub, mul, div, eq, ne, lt, le, gt, ge, and_, or_, not_, convert };

struct ExpressionNode;
struct ExpressionBindingSet;
using ExpressionColumnResolver = std::function<WiringArgument(util::symbol)>;

Expression expression_operation(ExpressionOperation operation, std::span<const Expression> operands,
                                const ScalarType *conversion_target = nullptr);
Expression expression_literal(ScalarValue<> value);
Expression expression_binding(std::size_t index);
WiringPoint make_mixed_expression(ExpressionOperation operation, std::span<const WiringArgument> operands);
bool is_mixed_expression_bundle_type(const Type &type);
WiringPoint bind_expression(const Expression &expression, std::span<const WiringArgument> bindings,
                            const ExpressionColumnResolver &column_resolver);
WiringPoint bind_expression(WiringPoint expression, std::span<const WiringArgument> bindings,
                            const ExpressionColumnResolver &column_resolver);
WiringPoint bind_expression_tree(const Expression &expression, std::span<const WiringArgument> references,
                                 ExpressionBindingSet &binding_set,
                                 const ExpressionColumnResolver &column_resolver, GraphWiring &wiring);
} // namespace details

// An immutable scalar expression. It owns scalar literals and names column and parameter inputs. Binding resolves
// those names in a graph and invokes the corresponding HG operators.
class Expression {
  private:
    explicit Expression(std::shared_ptr<const details::ExpressionNode> node) noexcept : node_{std::move(node)} {}

    std::shared_ptr<const details::ExpressionNode> node_;

    friend Expression col(util::symbol name);
    friend Expression param(util::symbol name);
    friend Expression details::expression_operation(details::ExpressionOperation, std::span<const Expression>,
                                                    const ScalarType *);
    friend Expression details::expression_literal(ScalarValue<> value);
    friend Expression details::expression_binding(std::size_t index);
    friend WiringPoint details::bind_expression(const Expression &, std::span<const WiringArgument>,
                                                const details::ExpressionColumnResolver &);
    friend WiringPoint details::bind_expression_tree(const Expression &, std::span<const WiringArgument>,
                                                     details::ExpressionBindingSet &,
                                                     const details::ExpressionColumnResolver &, GraphWiring &);

  public:
    // Engine and extension identity for shared operand reuse. Copies share the root; independent expressions differ.
    const void *identity() const noexcept { return node_.get(); }
};

namespace details {
template <typename T>
concept expression_scalar_argument =
    (hg::details::supported_scalar_argument<T> || hg::details::supported_scalar_value_argument<T>) &&
    (!std::same_as<std::remove_cvref_t<T>, Expression>);
} // namespace details

Expression col(util::symbol name);
Expression col(std::string_view name);
Expression param(util::symbol name);
Expression param(std::string_view name);

// Capture a scalar value in the expression. The value is copied into owned storage.
template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression capture(Argument &&argument) {
    if constexpr (hg::details::supported_scalar_value_argument<Argument>) {
        return details::expression_literal(ScalarValue<>{argument});
    } else {
        return details::expression_literal(ScalarValue<>{std::forward<Argument>(argument)});
    }
}

Expression operator+(const Expression &lhs, const Expression &rhs);
Expression operator-(const Expression &lhs, const Expression &rhs);
Expression operator*(const Expression &lhs, const Expression &rhs);
Expression operator/(const Expression &lhs, const Expression &rhs);
Expression operator==(const Expression &lhs, const Expression &rhs);
Expression operator!=(const Expression &lhs, const Expression &rhs);
Expression operator<(const Expression &lhs, const Expression &rhs);
Expression operator<=(const Expression &lhs, const Expression &rhs);
Expression operator>(const Expression &lhs, const Expression &rhs);
Expression operator>=(const Expression &lhs, const Expression &rhs);
Expression operator&&(const Expression &lhs, const Expression &rhs);
Expression operator||(const Expression &lhs, const Expression &rhs);
Expression operator!(const Expression &value);

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator+(const Expression &lhs, Argument &&rhs) {
    return lhs + capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator+(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) + rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator-(const Expression &lhs, Argument &&rhs) {
    return lhs - capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator-(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) - rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator*(const Expression &lhs, Argument &&rhs) {
    return lhs * capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator*(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) * rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator/(const Expression &lhs, Argument &&rhs) {
    return lhs / capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator/(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) / rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator==(const Expression &lhs, Argument &&rhs) {
    return lhs == capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator==(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) == rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator!=(const Expression &lhs, Argument &&rhs) {
    return lhs != capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator!=(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) != rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator<(const Expression &lhs, Argument &&rhs) {
    return lhs < capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator<(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) < rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator<=(const Expression &lhs, Argument &&rhs) {
    return lhs <= capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator<=(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) <= rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator>(const Expression &lhs, Argument &&rhs) {
    return lhs > capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator>(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) > rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator>=(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) >= rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator>=(const Expression &lhs, Argument &&rhs) {
    return lhs >= capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator&&(const Expression &lhs, Argument &&rhs) {
    return lhs && capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator&&(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) && rhs;
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator||(const Expression &lhs, Argument &&rhs) {
    return lhs || capture(std::forward<Argument>(rhs));
}

template <typename Argument>
    requires details::expression_scalar_argument<Argument>
Expression operator||(Argument &&lhs, const Expression &rhs) {
    return capture(std::forward<Argument>(lhs)) || rhs;
}

// Bind explicit column names and parameters. Every supplied name must be used by the expression.
template <typename... Arguments>
    requires(hg::details::graph_code_argument<Arguments> && ...)
wp<> bind_expression(const Expression &expression, Arguments &&...arguments) {
    auto bindings = hg::details::make_wiring_arguments(std::forward<Arguments>(arguments)...);
    return wp<>{details::bind_expression(expression, bindings, {})};
}

template <typename... Arguments>
    requires(hg::details::graph_code_argument<Arguments> && ...)
wp<> bind_expression(wp<> expression, Arguments &&...arguments) {
    auto bindings = hg::details::make_wiring_arguments(std::forward<Arguments>(arguments)...);
    return wp<>{details::bind_expression(static_cast<WiringPoint>(expression), bindings, {})};
}

// Describe conversion to TARGET in a scalar expression.
template <cell_type TARGET> Expression convert(const Expression &value) {
    const auto operands = std::array{value};
    return details::expression_operation(details::ExpressionOperation::convert, operands,
                                        std::addressof(cpp_scalar_type<TARGET>()));
}

} // namespace hg::frame

namespace hg {

template <> struct scalar_type_traits<frame::Expression> {
    static const ScalarType &type() noexcept;
};

template <> struct scalar_declaration_traits<frame::Expression> {
    static constexpr bool generic = false;
    static constexpr bool is_collection = false;
    static constexpr bool supports_implicit_argument = true;
    static constexpr bool supports_time_series = true;
};

template <frame::cell_type RESULT, frame::cell_type... ARGS>
struct scalar_type_traits<frame::ColumnBlockFunction<RESULT, ARGS...>> {
    static const ScalarType &type() {
        const auto operand_types = std::array<const ScalarType *, sizeof...(ARGS)>{&cpp_scalar_type<ARGS>()...};
        return frame::column_block_function_type(cpp_scalar_type<RESULT>(), operand_types);
    }
};

template <frame::cell_type RESULT, frame::cell_type... ARGS>
struct scalar_declaration_traits<frame::ColumnBlockFunction<RESULT, ARGS...>> {
    static constexpr bool generic = false;
    static constexpr bool is_collection = false;
    static constexpr bool supports_implicit_argument = false;
    static constexpr bool supports_time_series = true;
};

} // namespace hg
