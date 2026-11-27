#include <hg/frame/frame.hpp>
#include <hg/frame/expression.hpp>
#include <hg/frame/literal.hpp>
#include <hg/scalar/value.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/run_graph.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/queue.hpp>
#include <hg/queue_node.hpp>
#include <hg/graph/runtime_graph_input.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/runtime_graph_evaluator.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/library.hpp>
#include <hg/type/signature.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/time_series/tick_serializer.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory_resource>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;

template <template <typename, auto...> typename Field> struct Quotes {
    Field<hg::i64> size;
    Field<double> bid;
    Field<double> ask;
};

template <template <typename, auto...> typename Field> struct TextColumns {
    Field<string> text;
    Field<symbol> code;
};

template <template <typename, auto...> typename Field> struct PreparedCopyFailureRows {
    Field<i64> id;
    Field<double> number;
    Field<string> text;

    static hg::SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct BatchPayload {
    Field<i64> key;
    Field<i64> sequence;
    Field<bool> enabled;
    Field<double> value;
    Field<string> text;
    Field<symbol> code;

    static hg::SchemaMetadata metadata() { return key_metadata<"key", "sequence">(); }
};

template <template <typename, auto...> typename Field> struct TextKeyedRows {
    Field<string> name;
    Field<symbol> venue;
    Field<string> description;

    static hg::SchemaMetadata metadata() { return key_metadata<"name", "venue">(); }
};

template <template <typename, auto...> typename Field> struct KeyedQuotes {
    Field<i64> id;
    Field<double> price;

    static hg::SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct CompositeKeyRows {
    Field<i64> id;
    Field<i64> sequence;
    Field<double> price;
    Field<i64> value;

    static hg::SchemaMetadata metadata() { return key_metadata<"id", "sequence">(); }
};

template <template <typename, auto...> typename Field> struct RenamedCompositeKeyRows {
    Field<i64> sequence;
    Field<i64> account;
    Field<double> amount;

    static hg::SchemaMetadata metadata() { return key_metadata<"account", "sequence">(); }
};

template <template <typename, auto...> typename Field> struct RenamedKeyedQuotes {
    Field<i64> row_id;
    Field<double> amount;

    static hg::SchemaMetadata metadata() { return key_metadata<"row_id">(); }
};

template <template <typename, auto...> typename Field> struct OtherKeyedQuotes {
    Field<i64> id;
    Field<i64> other_id;
    Field<double> price;

    static hg::SchemaMetadata metadata() { return key_metadata<"other_id">(); }
};

template <template <typename, auto...> typename Field> struct KeyedQuotesBase {
    Field<i64> id;
    Field<double> price;

    static hg::SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field>
struct KeyedQuotesDerived : hg::schema_extends<KeyedQuotesBase, Field> {
    Field<double> bid;
};

template <template <typename, auto...> typename Field> struct UnkeyedQuotesBase {
    Field<i64> id;
    Field<double> price;
};

template <template <typename, auto...> typename Field>
struct KeyedQuotesDerivedFromUnkeyed : hg::schema_extends<UnkeyedQuotesBase, Field> {
    Field<double> bid;

    static hg::SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field>
struct OtherKeyedQuotesDerivedFromUnkeyed : hg::schema_extends<UnkeyedQuotesBase, Field> {
    Field<i64> other_id;
    Field<double> bid;

    static hg::SchemaMetadata metadata() { return key_metadata<"other_id">(); }
};

template <template <typename, auto...> typename Field>
struct ChangedKeyQuotes : hg::schema_extends<KeyedQuotesBase, Field> {
    Field<i64> other_id;
    Field<double> bid;

    static hg::SchemaMetadata metadata() { return key_metadata<"other_id">(); }
};

template <template <typename, auto...> typename Field> struct DoubleKeyQuotes {
    Field<i64> id;
    Field<double> price;

    static hg::SchemaMetadata metadata() { return key_metadata<"price">(); }
};

template <template <typename, auto...> typename Field> struct ReorderedQuotes {
    Field<double> ask;
    Field<i64> size;
    Field<double> bid;
};

template <template <typename, auto...> typename Field> struct ComputedQuote {
    Field<double> mid;
    Field<double> ask;
    Field<double> bid;
};

template <template <typename, auto...> typename Field> struct GenericQuote {
    Field<hg::SCALAR> bid;
};
template <template <typename, auto...> typename Field> struct MixedGenericQuote {
    Field<i64> size;
    Field<SCALAR> bid;
    Field<double> ask;
};
template <template <typename, auto...> typename Field> struct WrongMixedGenericQuote {
    Field<double> size;
    Field<SCALAR> bid;
    Field<double> ask;
};
template <template <typename, auto...> typename Field> struct RepeatedGenericQuote {
    Field<SCALAR> size;
    Field<SCALAR> bid;
    Field<SCALAR> ask;
};
using I64Cell = ScalarVariable<"I64_CELL", i64>;
template <template <typename, auto...> typename Field> struct RepeatedConstrainedGenericQuote {
    Field<SCALAR> size;
    Field<SCALAR> bid;
    Field<I64Cell> ask;
};
template <template <typename, auto...> typename Field> struct ConstrainedGenericQuote {
    Field<i64> size;
    Field<I64Cell> bid;
    Field<double> ask;
};
template <template <typename, auto...> typename Field> struct InheritedGenericQuoteBase {
    Field<i64> size;
    Field<double> bid;
};
template <template <typename, auto...> typename Field>
struct InheritedGenericQuote : schema_extends<InheritedGenericQuoteBase, Field> {
    Field<SCALAR> bid;
    Field<double> ask;
};
template <template <typename, auto...> typename Field> struct InheritedFrameBase {
    Field<hg::i64> size;
    Field<double> bid;
};

template <template <typename, auto...> typename Field>
struct InheritedFrame : hg::schema_extends<InheritedFrameBase, Field> {
    Field<double> bid;
    Field<double> ask;
};

template <typename T> concept complete_type = requires { sizeof(T); };
template <typename Output, typename Argument>
concept accepts_frame_add = requires(const Output &output, const Argument &argument) { output.add(argument); };
template <typename Output, typename Argument>
concept accepts_frame_set = requires(const Output &output, const Argument &argument) { output.set(row_id_t{}, argument); };
template <typename Output, typename Value>
concept accepts_column_set = requires(const Output &output, Value value) { output.set(row_id_t{}, value); };

static_assert(complete_type<Out<TSF<Quotes>>>);
static_assert(complete_type<Out<TSF<Quotes>, hg::frame::view>>);
static_assert(complete_type<Out<TSF<ComputedQuote>, hg::frame::computed<"mid">>>);
static_assert(complete_type<Out<TSF<ComputedQuote>, hg::frame::computed<>>>);
static_assert(complete_type<Out<TSC<hg::i64>>>);
static_assert(complete_type<Out<TSC<hg::i64>, hg::frame::view>>);
static_assert(!complete_type<Out<TS<hg::i64>, hg::frame::view>>);
static_assert(accepts_column_set<Out<TSC<SCALAR>, hg::frame::computed<>>, i64>);
static_assert(accepts_column_set<Out<TSC<SCALAR>, hg::frame::computed<>>, std::optional<i64>>);
static_assert(requires(const Out<TSC<SCALAR>, hg::frame::computed<>> &output) {
    output.template set<string>(row_id_t{}, std::string_view{});
    output.template set<string>(row_id_t{}, std::optional<std::string_view>{});
    output.template set<symbol>(row_id_t{}, symbol{});
    output.template set<symbol>(row_id_t{}, std::optional<symbol>{});
});
static_assert(accepts_frame_add<Out<TSF<Quotes>>, RowPatch<Quotes>>);
static_assert(!accepts_frame_add<Out<TSF<SCHEMA>>, RowPatch<SCHEMA>>);
static_assert(accepts_frame_add<Out<TSF<GenericQuote>>, Row<GenericQuote>>);
static_assert(accepts_frame_add<Out<TSF<GenericQuote>>, RowPatch<GenericQuote>>);
static_assert(accepts_frame_set<Out<TSF<GenericQuote>>, RowPatch<GenericQuote>>);
static_assert(accepts_frame_add<Out<TSF<SCHEMA>>, Row<MixedGenericQuote>>);
static_assert(accepts_frame_add<Out<TSF<SCHEMA>>, RowPatch<MixedGenericQuote>>);
static_assert(accepts_frame_set<Out<TSF<SCHEMA>>, RowPatch<MixedGenericQuote>>);

template <template <typename, auto...> typename Field> struct EmptySchema {};
template <template <typename, auto...> typename Field> struct BidOnly { Field<double> price; };
template <template <typename, auto...> typename Field> struct BooleanFrameCell { Field<bool> value; };
template <template <typename, auto...> typename Field> struct BooleanOperandsFrame {
    Field<bool> lhs;
    Field<bool> rhs;
};

static_assert(scalar_declaration_traits<Column<bool>>::supports_time_series);
static_assert(time_series_type_traits<TSC<bool>>::supported);
static_assert(time_series_type_traits<TSF<BooleanFrameCell>>::supported);

class FailingResource final : public std::pmr::memory_resource {
  public:
    std::size_t attempts{};
    std::size_t allocations{};
    std::size_t deallocations{};
    std::size_t fail_at{};

  private:
    void *do_allocate(std::size_t bytes, std::size_t alignment) override {
        if (++attempts == fail_at)
            throw std::bad_alloc{};
        ++allocations;
        return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }
    void do_deallocate(void *pointer, std::size_t bytes, std::size_t alignment) override {
        ++deallocations;
        std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }
};

void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error{message};
}

void test_frame_schema_role_children() {
    const auto &schema = frame_schema_type<hg::SCHEMA>();
    const auto &frame = frame_type(schema);
    const auto &bundle = generic_time_series_bundle_type(
        schema, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    const auto rejects_mixed_roles = [&](const Type &nested_type) {
        try {
            static_cast<void>(Signature{util::symbol{"frame_schema_role_child"},
                                        {{util::symbol{"nested"}, &nested_type},
                                         {util::symbol{"series"}, &bundle}},
                                        TS<i64>::type()});
        } catch (const std::invalid_argument &) {
            return true;
        }
        return false;
    };

    const auto &column = column_type(frame);
    require(rejects_mixed_roles(column), "ColumnType did not expose its schema-owning cell type");

    const auto &column_series = column_series_type(frame, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    require(rejects_mixed_roles(column_series), "ColumnSeriesType did not expose its schema-owning cell type");

    const auto empty_operands = std::array<const ScalarType *, 0>{};
    const auto &result_schema_function = column_block_function_type(frame, empty_operands);
    require(rejects_mixed_roles(result_schema_function),
            "ColumnBlockFunctionType did not expose its schema-owning result type");

    const auto operands = std::array<const ScalarType *, 1>{&frame};
    const auto &operand_schema_function = column_block_function_type(cpp_scalar_type<i64>(), operands);
    require(rejects_mixed_roles(operand_schema_function),
            "ColumnBlockFunctionType did not expose its schema-owning operand type");
}

void test_scalar_literals_and_content_equality() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    auto memory = allocator{resource};

    auto sizes = ScalarValue<Column<i64>>::from_literal({i64{7}, NULL_VALUE, i64{9}}, memory);
    const auto sizes_view = sizes.view().value();
    require(sizes_view.size() == 3 && sizes_view.cell(0) == 7 && !sizes_view.cell(1) && sizes_view.cell(2) == 9,
            "column literal did not preserve values and nulls");
    auto other_sizes = ScalarValue<Column<i64>>::from_literal({i64{7}, NULL_VALUE, i64{9}}, memory);
    require(sizes.equals(other_sizes.view()), "equal column literals compared unequal");

    const auto distinct_null = literal::Sentinel{symbol{"frame.null"}};
    auto rejected_distinct_sentinel = false;
    try {
        static_cast<void>(ScalarValue<Column<i64>>::from_literal({distinct_null}, memory));
    } catch (const std::invalid_argument &) {
        rejected_distinct_sentinel = true;
    }
    require(rejected_distinct_sentinel, "column literal treated a same-name sentinel as the frame null singleton");

    constexpr auto embedded_nul = std::string_view{"a\0b", 3};
    auto text = ScalarValue<Column<string>>::from_literal({embedded_nul, std::string_view{}, NULL_VALUE}, memory);
    const auto text_cells = text.view().value();
    require(text_cells.cell(0) == embedded_nul && text_cells.cell(0)->size() == 3 &&
                text_cells.cell(1) == std::string_view{} && !text_cells.cell(2),
            "string column literal changed embedded NUL, empty, or null text");

    auto symbols = ScalarValue<Column<symbol>>::from_literal({symbol{}, symbol{""}, NULL_VALUE}, memory);
    const auto symbol_cells = symbols.view().value();
    require(symbol_cells.cell(0).has_value() && !symbol_cells.cell(0)->has_value() &&
                symbol_cells.cell(1).has_value() && symbol_cells.cell(1)->has_value() &&
                symbol_cells.cell(1)->text().empty() && !symbol_cells.cell(2),
            "symbol column literal conflated a missing symbol, an interned empty symbol, and a null cell");

    auto text_frame = ScalarValue<Frame<TextColumns>>::from_literal(
        {{"text", {embedded_nul, std::string_view{}, NULL_VALUE}},
         {"code", {symbol{}, symbol{""}, NULL_VALUE}}},
        memory);
    const auto text_frame_view = text_frame.view().value();
    require(text_frame_view.size() == 3 && text_frame_view.columns().text.cell(0) == embedded_nul &&
                text_frame_view.columns().text.cell(1) == std::string_view{} &&
                !text_frame_view.columns().text.cell(2) &&
                text_frame_view.columns().code.cell(0).has_value() &&
                !text_frame_view.columns().code.cell(0)->has_value() &&
                text_frame_view.columns().code.cell(1)->has_value() &&
                !text_frame_view.columns().code.cell(2),
            "frame literal did not preserve text and symbol values independently of cell validity");

    auto string_allocation_failures = std::size_t{};
    auto string_literal_succeeded = false;
    for (auto failure = std::size_t{1}; !string_literal_succeeded; ++failure) {
        auto attempt_resource = FailingResource{};
        auto attempt_memory = allocator{attempt_resource};
        attempt_resource.fail_at = failure;
        try {
            auto value = ScalarValue<Column<string>>::from_literal(
                {std::string_view{"first owned value"}, std::string_view{"second owned value"}}, attempt_memory);
            require(value.view().value().cell(1) == std::string_view{"second owned value"},
                    "string literal changed during an allocation retry");
            string_literal_succeeded = true;
        } catch (const std::bad_alloc &) {
            ++string_allocation_failures;
        }
        require(attempt_resource.allocations == attempt_resource.deallocations,
                "string column literal leaked allocations during failure or success");
    }
    require(string_allocation_failures != 0,
            "string column literal allocation retry did not exercise rollback");

    auto frame = ScalarValue<Frame<Quotes>>::from_literal(
        {{"ask", {13.5, 14.5}}, {symbol{"size"}, {i64{7}, NULL_VALUE}}, {"bid", {12.5, NULL_VALUE}}},
        memory);
    const auto frame_view = frame.view().value();
    require(frame_view.size() == 2 && frame_view.columns().size.cell(1) == std::nullopt &&
                frame_view.columns().bid.cell(0) == 12.5 && frame_view.columns().ask.cell(1) == 14.5,
            "frame literal did not construct schema-ordered nullable columns");

    auto same_frame = ScalarValue<Frame<Quotes>>{frame.view(), memory};
    require(frame.equals(same_frame.view()), "equal frame values compared unequal");
    const auto shared_source = Scalar<Frame<Quotes>>::from(frame.runtime_type(), frame.view().data());
    auto shared_frame = ScalarValue<Frame<Quotes>>{shared_source};
    require(hg::details::scalar_data(shared_frame).mode() == ScalarDataMode::shared_value,
            "frame scalar copy did not retain shared storage");
    require(frame.equals(shared_frame.view()),
            "frame equality failed for a shared scalar value");

    const auto &empty_schema = static_cast<const Schema &>(frame_schema_type<EmptySchema>());
    const auto no_columns = std::span<const ColumnView<>>{};
    auto empty_two_rows = make_frame_value(memory, empty_schema, 2, no_columns);
    auto empty_three_rows = make_frame_value(memory, empty_schema, 3, no_columns);
    require(!empty_two_rows.equals(empty_three_rows.view()),
            "zero-column frame equality ignored the row count");

    auto nan_left = ScalarValue<Column<double>>::from_literal({std::numeric_limits<double>::quiet_NaN()}, memory);
    auto nan_right = ScalarValue<Column<double>>::from_literal({std::numeric_limits<double>::quiet_NaN()}, memory);
    require(!nan_left.equals(nan_right.view()) && !nan_left.equals(nan_left.view()),
            "column equality treated NaN cells as equal");

    const auto empty_literal = literal::ScalarLiteral{};
    auto empty_column = ScalarValue<Column<i64>>::from_literal(empty_literal, memory);
    auto empty_frame = ScalarValue<Frame<EmptySchema>>::from_literal(empty_literal, memory);
    require(empty_column.view().value().size() == 0 && empty_frame.view().value().size() == 0 &&
                empty_frame.view().value().schema().field_count() == 0,
            "empty column or frame literal did not construct an empty value");

    auto different_frame = ScalarValue<Frame<Quotes>>::from_literal(
        {{"size", {i64{7}, NULL_VALUE}}, {"bid", {12.5, NULL_VALUE}}, {"ask", {13.5, 99.5}}}, memory);
    require(!frame.equals(different_frame.view()) && !different_frame.equals(frame.view()),
            "frame equality treated different column values as equal");
}

void test_runtime_schema_and_malformed_frame_literals() {
    const auto fields = std::array{
        SchemaField{util::symbol{"number"}, &cpp_scalar_type<i64>()},
        SchemaField{util::symbol{"price"}, &cpp_scalar_type<double>()},
    };
    const auto &schema = anonymous_schema(fields);
    const auto &runtime = frame_snapshot_runtime_type(frame_type(schema));
    auto memory_resource = FailingResource{};
    auto memory = allocator{memory_resource};

    const auto base_fields = std::array{SchemaField{util::symbol{"id"}, &cpp_scalar_type<i64>()},
                                        SchemaField{util::symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &keyed_base = hg::schema(util::symbol{"RuntimeKeyBase"}, hg::new_runtime_schema_id(), nullptr,
                                        base_fields, key_metadata<"id">());
    const auto mid_fields = std::array{SchemaField{util::symbol{"other_id"}, &cpp_scalar_type<i64>()},
                                     SchemaField{util::symbol{"bid"}, &cpp_scalar_type<double>()}};
    const auto &changed_key_mid = hg::schema(util::symbol{"RuntimeChangedKeyMid"}, hg::new_runtime_schema_id(),
                                             std::addressof(keyed_base), mid_fields, key_metadata<"other_id">());
    const auto leaf_fields = std::array{SchemaField{util::symbol{"ask"}, &cpp_scalar_type<double>()}};
    const auto &keyed_leaf = hg::schema(util::symbol{"RuntimeKeyLeaf"}, hg::new_runtime_schema_id(),
                                        std::addressof(changed_key_mid), leaf_fields);
    auto inherited_key_change_rejected = false;
    try {
        static_cast<void>(frame_type(keyed_leaf));
    } catch (const std::invalid_argument &) {
        inherited_key_change_rejected = true;
    }
    require(inherited_key_change_rejected,
            "runtime frame schema chain hid an inherited key change behind an intermediate schema");

    {
        auto value = ScalarValue<>::from_literal(runtime, {{"price", {12.5, 13.5}}, {"number", {i64{7}, NULL_VALUE}}},
                                                 memory);
        const auto erased_scalar = value.view();
        const auto frame = Scalar<Frame<SCHEMA>>::from(erased_scalar).value();
        require(frame.size() == 2 && frame.schema().field_count() == 2 && frame.column("number").cell<i64>(0) == 7 &&
                    !frame.column("number").cell<i64>(1) && frame.column("price").cell<double>(1) == 13.5,
                "runtime-schema frame literal lost its schema, values, or nulls");
    }

    const auto rejects = [&](const literal::ScalarLiteral &literal) {
        try {
            static_cast<void>(ScalarValue<Frame<Quotes>>::from_literal(literal, memory));
        } catch (const std::invalid_argument &) {
            return true;
        }
        return false;
    };
    require(rejects({{"size"}}), "frame literal accepted an entry without a column");
    require(rejects({{"unknown", {i64{1}}}, {"bid", {12.5}}, {"ask", {13.5}}}),
            "frame literal accepted an unknown column");
    require(rejects({{"size", {i64{1}}}, {"bid", {12.5}}}),
            "frame literal accepted a missing column");
    require(rejects({{"size", {i64{1}}}, {"bid", {12.5}}, {"bid", {13.5}}, {"ask", {14.5}}}),
            "frame literal accepted a duplicate column");
    require(rejects({{"size", {12.5}}, {"bid", {12.5}}, {"ask", {13.5}}}),
            "frame literal accepted a cell with the wrong type");
    require(rejects({{"size", {i64{1}, i64{2}}}, {"bid", {12.5}}, {"ask", {13.5, 14.5}}}),
            "frame literal accepted columns with different lengths");

    auto malformed_resource = FailingResource{};
    auto malformed_memory = allocator{malformed_resource};
    auto malformed_rejected = false;
    try {
        static_cast<void>(ScalarValue<Frame<Quotes>>::from_literal(
            {{"size", {i64{1}, i64{2}}}, {"bid", {12.5}}, {"ask", {13.5, 14.5}}}, malformed_memory));
    } catch (const std::invalid_argument &) {
        malformed_rejected = true;
    }
    require(malformed_rejected && malformed_resource.allocations == malformed_resource.deallocations,
            "malformed frame literal leaked column allocations");
    require(memory_resource.allocations == memory_resource.deallocations,
            "runtime-schema frame literal leaked allocations");

    auto allocation_failures = std::size_t{};
    auto succeeded = false;
    for (auto failure = std::size_t{1};; ++failure) {
        auto attempt_resource = FailingResource{};
        auto attempt_memory = allocator{attempt_resource};
        attempt_resource.fail_at = failure;
        try {
            auto frame = ScalarValue<Frame<Quotes>>::from_literal(
                {{"size", {i64{1}, i64{2}}}, {"bid", {12.5, 13.5}}, {"ask", {14.5, 15.5}}}, attempt_memory);
            require(frame.view().value().size() == 2, "frame literal changed values during allocation retry");
            succeeded = true;
        } catch (const std::bad_alloc &) {
            ++allocation_failures;
        }
        require(attempt_resource.allocations == attempt_resource.deallocations,
                "frame literal leaked allocations during failure or success");
        if (succeeded)
            break;
    }
    require(allocation_failures != 0, "frame literal allocation retry did not exercise rollback");
}

void test_frame_literals_as_ordinary_time_series_inputs() {
    using namespace hg::literals;

    const auto copy_column = node([](In<TS<Column<i64>>> input, Out<TS<Column<i64>>> output) {
        output.set_value(input.value_view());
    });
    const auto column_result = hg::run_graph(
        copy_column, hg::input<TS<Column<i64>>>({{i64{1}, i64{2}}, {i64{3}, NULL_VALUE}}));
    auto first_column = ScalarValue<Column<i64>>::from_literal({i64{1}, i64{2}});
    auto second_column = ScalarValue<Column<i64>>::from_literal({i64{3}, NULL_VALUE});
    require(column_result.equals<Column<i64>>({first_column.view().value(), second_column.view().value()}),
            "ordinary TS<Column> literal inputs produced incorrect results");
    require(column_result.equals({{i64{1}, i64{2}}, {i64{3}, NULL_VALUE}}),
            "ordinary TS<Column> literal result comparison failed");

    const auto copy_frame = node([](In<TS<Frame<Quotes>>> input, Out<TS<Frame<Quotes>>> output) {
        output.set_value(input.value_view());
    });
    const auto frame_result = hg::run_graph(
        copy_frame,
        hg::input<TS<Frame<Quotes>>>({{{"size", {i64{1}}}, {"bid", {10.0}}, {"ask", {12.0}}},
                                           {{"ask", {20.0}}, {"size", {i64{2}}}, {"bid", {20.0}}}}));
    auto first_frame = ScalarValue<Frame<Quotes>>::from_literal(
        {{"size", {i64{1}}}, {"bid", {10.0}}, {"ask", {12.0}}});
    auto second_frame = ScalarValue<Frame<Quotes>>::from_literal(
        {{"ask", {20.0}}, {"size", {i64{2}}}, {"bid", {20.0}}});
    require(frame_result.equals<Frame<Quotes>>({first_frame.view().value(), second_frame.view().value()}),
            "ordinary TS<Frame> literal inputs produced incorrect results");
    require(frame_result.equals({{{"size", {i64{1}}}, {"bid", {10.0}}, {"ask", {12.0}}},
                                 {{"ask", {20.0}}, {"size", {i64{2}}}, {"bid", {20.0}}}}),
            "ordinary TS<Frame> literal result comparison failed");
}

void test_base_and_derived_frame_equality() {
    using namespace hg::frame;

    auto memory = allocator{};
    const auto make_derived = [&](double ask) {
        auto frame_value = Frame<InheritedFrame>{InheritedFrame<Column>{
            InheritedFrameBase<Column>{Column<i64>{{i64{5}}}, Column<double>{{12.5}}}, Column<double>{{13.5}},
            Column<double>{{ask}}}};
        auto view = FrameView<InheritedFrame>{frame_value};
        const auto scalar = Scalar<Frame<InheritedFrame>>::from(
            frame::details::frame_view_scalar_runtime_type<InheritedFrame>(), std::addressof(view));
        return ScalarValue<Frame<InheritedFrame>>{scalar, memory};
    };

    auto derived = make_derived(21.5);
    auto equal_derived = make_derived(21.5);
    auto changed_derived = make_derived(22.5);
    const auto derived_scalar = derived.view();
    const auto equal_derived_scalar = equal_derived.view();
    const auto changed_derived_scalar = changed_derived.view();
    const auto base_scalar = Scalar<Frame<InheritedFrameBase>>::from(derived_scalar);
    const auto equal_base_scalar = Scalar<Frame<InheritedFrameBase>>::from(equal_derived_scalar);
    const auto changed_base_scalar = Scalar<Frame<InheritedFrameBase>>::from(changed_derived_scalar);
    require(base_scalar.value().schema().field_count() == 3 && derived.equals(base_scalar) &&
                base_scalar.equals(derived.view()) && equal_derived.equals(base_scalar) &&
                base_scalar.equals(equal_derived.view()),
            "base and derived frame runtimes compared equal values as different");
    require(!derived.equals(changed_base_scalar) && !changed_base_scalar.equals(derived.view()),
            "base and derived frame equality ignored a derived-only field change");
    auto copied_base = ScalarValue<Frame<InheritedFrameBase>>{base_scalar, memory};
    const auto copied_base_scalar = copied_base.view();
    const auto copied_base_view = Scalar<Frame<InheritedFrameBase>>::from(copied_base_scalar).value();
    require(copied_base_view.schema().field_count() == 3 && derived.equals(copied_base_scalar) &&
                copied_base_scalar.equals(derived.view()),
            "owning copy through a base frame view lost the actual derived schema");

    auto base_frame = Frame<InheritedFrameBase>{InheritedFrameBase<Column>{
        Column<i64>{{i64{5}}}, Column<double>{{12.5}}}};
    auto base_frame_view = FrameView<InheritedFrameBase>{base_frame};
    auto base_value = ScalarValue<Frame<InheritedFrameBase>>{base_frame_view, memory};
    require(!derived.equals(base_value.view()) && !base_value.equals(derived.view()),
            "frame equality ignored a different actual schema");
}

template <typename Function>
void with_native_storage(const SchemaType &schema, allocator memory, Function &&function) {
    const auto &layout = hg::frame::details::native_frame_layout(schema);
    auto *allocation = ::operator new(layout.size, std::align_val_t{layout.alignment});
    auto *storage = std::construct_at(static_cast<NativeFrameStorage *>(allocation));
    storage->initialize(layout);
    auto release = util::scope_exit{[&]() noexcept {
        storage->release(memory);
        std::destroy_at(storage);
        ::operator delete(allocation, std::align_val_t{layout.alignment});
    }};
    std::invoke(std::forward<Function>(function), *storage);
}

template <template <template <typename, auto...> typename> typename Schema, typename Function>
void with_runtime_view_storage(allocator memory, Function &&function) {
    const auto &type = frame_time_series_type<Schema>(TimeSeriesGuarantee::ordinary);
    const auto &runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_view_time_series_runtime_type<Schema>(type));
    auto *allocation = ::operator new(runtime.value_size(), std::align_val_t{runtime.value_alignment()});
    runtime.construct_initial_value(allocation);
    auto release = util::scope_exit{[&]() noexcept {
        runtime.destroy_value(allocation, memory);
        ::operator delete(allocation, std::align_val_t{runtime.value_alignment()});
    }};
    std::invoke(std::forward<Function>(function), *static_cast<RuntimeFrameViewOutputStorage *>(allocation),
                runtime);
}

template <typename Predicate> auto runtime_filter_evaluator(Predicate &predicate) {
    return [&predicate](const RowSet &rows, auto &&consume) {
        auto ids = std::vector<row_id_t>{};
        ids.reserve(rows.count());
        rows.each([&](row_id_t id) { ids.push_back(id); });
        auto values = std::vector<std::uint8_t>((ids.size() + 7) / 8);
        for (auto position = std::size_t{}; position != ids.size(); ++position)
            if (std::invoke(predicate, ids[position]))
                values[position / 8] |= std::uint8_t{1} << (position % 8);
        const auto batch = ColumnBatch<bool>{0, ids.size(), values.data(), 0, ColumnBatchValidity::all_valid()};
        std::invoke(std::forward<decltype(consume)>(consume), std::span<const row_id_t>{ids}, batch);
    };
}

auto changed_predicate_rows(const FrameReadStorage &input, std::size_t index) {
    auto rows = std::vector<row_id_t>{};
    if (const auto *modified = input.modified_at(index); modified != nullptr)
        for (auto id : *modified)
            rows.push_back(id);
    return rows;
}

template <typename Predicate>
bool bind_filter(RuntimeFrameViewOutputStorage &output, const FrameReadStorage &input,
                 std::span<const std::size_t> source_indices, std::size_t predicate_index,
                 Predicate &predicate, EvaluationTime time, allocator memory) {
    const auto changed = changed_predicate_rows(input, predicate_index);
    const auto evaluator = runtime_filter_evaluator(predicate);
    return output.bind_filter(input, source_indices, false, changed, evaluator, time, memory);
}

struct FrameReadBindings {
    FrameReadStorage source;
    RowSet visible_rows{};
    bool override_visible_rows{};
    std::optional<std::size_t> overridden_index;
    FrameColumnReadBinding overridden_binding;
    mutable std::size_t column_reads{};

    static FrameColumnReadBinding column(const void *context, std::size_t index) {
        const auto &bindings = *static_cast<const FrameReadBindings *>(context);
        ++bindings.column_reads;
        if (bindings.overridden_index == index)
            return bindings.overridden_binding;
        auto result = bindings.source.column(index);
        if (bindings.override_visible_rows) {
            result.visible_rows = bindings.visible_rows;
            result.coverage = bindings.visible_rows;
        }
        return result;
    }

    void apply(FrameReadStorage &input) {
        source = input;
        input.columns_context = this;
        input.column_binding = &column;
    }
};

template <template <template <typename, auto...> typename> typename Schema>
FrameReadStorage native_frame_input(const NativeFrame<Schema> &source) {
    auto input = frame::details::frame_read_storage(source.core(), std::addressof(source.core()), nullptr);
    input.valid = true;
    input.modified = source.change_time() != MIN_DT;
    input.last_updated = source.change_time();
    return input;
}

struct RowTraversalCounter {
    const NativeRows *rows{};
    mutable std::size_t traversals{};

    RowSet row_set() const noexcept {
        return RowSet{this,
                      rows,
                      rows->identity(),
                      [](const void *context) noexcept {
                          return static_cast<const RowTraversalCounter *>(context)->rows->size();
                      },
                      [](const void *context, row_id_t id) noexcept {
                          return static_cast<const RowTraversalCounter *>(context)->rows->contains(id);
                      },
                      [](const void *context, std::size_t position) {
                          return static_cast<const RowTraversalCounter *>(context)->rows->id_at(position);
                      },
                      [](const void *context, void *target, RowSet::visit_function visit) {
                          const auto &counter = *static_cast<const RowTraversalCounter *>(context);
                          ++counter.traversals;
                          for (auto slot : counter.rows->live_slots())
                              visit(target, counter.rows->id_at_slot(slot));
                      }};
    }
};

struct TwoMapRowSet {
    const NativeRows *rows{};
    std::array<row_id_t, 4> ids{};
    const NativeRowSlots *first_map{};
    const NativeRowSlots *second_map{};

    RowSet row_set() const noexcept {
        return RowSet{
            .context = this,
            .native_rows = nullptr,
            .identity = rows->identity(),
            .size = [](const void *) noexcept { return std::size_t{4}; },
            .contains = [](const void *context, row_id_t id) noexcept {
                return static_cast<const TwoMapRowSet *>(context)->rows->contains(id);
            },
            .id_at = [](const void *context, std::size_t position) {
                return static_cast<const TwoMapRowSet *>(context)->ids.at(position);
            },
            .for_each = [](const void *context, void *target, RowSet::visit_function visit) {
                for (const auto id : static_cast<const TwoMapRowSet *>(context)->ids)
                    visit(target, id);
            },
            .for_each_span = [](const void *context, void *target, RowSet::span_visit_function visit) {
                const auto &source = *static_cast<const TwoMapRowSet *>(context);
                const auto first = RowSetSpan{std::span<const row_id_t>{source.ids}.first(2), source.first_map,
                                              source.first_map->slot_of(source.ids[0])};
                const auto second = RowSetSpan{std::span<const row_id_t>{source.ids}.subspan(2), source.second_map,
                                               source.second_map->slot_of(source.ids[2])};
                visit(target, first);
                visit(target, second);
            }};
    }
};

void test_native_frame_composite_keys() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = FailingResource{};
    const auto memory = allocator{resource};
    with_native_storage(frame_schema_type<CompositeKeyRows>(), memory, [&](NativeFrameStorage &storage) {
        const auto add = [&](std::optional<i64> id, std::optional<i64> sequence, std::optional<double> price, i64 value,
                             EvaluationTime time) {
            const auto cell = std::optional<i64>{value};
            const auto values = std::array<const void *, 4>{std::addressof(id), std::addressof(sequence),
                                                            std::addressof(price), std::addressof(cell)};
            return storage.add(values, time, memory);
        };
        const auto first_time = MIN_DT + EvaluationTime::duration{1};
        const auto first = add(std::nullopt, 0, 0.0, 10, first_time);

        const auto first_key = std::array{KeyValue{std::monostate{}}, KeyValue{i64{0}}};
        require(storage.find_key(first_key) == first,
                "composite frame key did not match a null and integer component");

        const auto second = add(std::nullopt, 1, 1.0, 20, first_time);
        require(second != first && storage.find_key(first_key) == first,
                "composite frame key treated a nullable component as the whole key");

        auto duplicate_rejected = false;
        try {
            static_cast<void>(add(std::nullopt, 0, 2.0, 30, first_time));
        } catch (const std::invalid_argument &) {
            duplicate_rejected = true;
        }
        const auto other_key = std::array{KeyValue{std::monostate{}}, KeyValue{i64{1}}};
        require(duplicate_rejected && storage.size() == 2 && storage.find_key(first_key) == first &&
                    storage.find_key(other_key) == second,
                "duplicate composite key changed rows or damaged key lookup");

        const auto changed_sequence = std::optional<i64>{7};
        const auto changed_key_patch = std::array<frame::details::NativeFrameCellPatch, 4>{
            frame::details::NativeFrameCellPatch{},
            frame::details::NativeFrameCellPatch{.changed = true, .value = std::addressof(changed_sequence)},
            frame::details::NativeFrameCellPatch{}, frame::details::NativeFrameCellPatch{}};
        auto key_change_rejected = false;
        try {
            static_cast<void>(storage.set(first, changed_key_patch, first_time, memory));
        } catch (const std::invalid_argument &) {
            key_change_rejected = true;
        }
        const auto id_column = static_cast<const ColumnStorage<i64> *>(storage.column_storage(0));
        require(key_change_rejected && id_column->native->cell(storage.rows(), first) == std::nullopt &&
                    storage.find_key(first_key) == first,
                "rejected key-column update changed row values or damaged key lookup");

        const auto second_time = first_time + EvaluationTime::duration{1};
        require(storage.erase(first, second_time, memory), "keyed frame row could not be removed");
        const auto retained = storage.removed_key(first);
        require(retained.size() == 2 && std::holds_alternative<std::monostate>(retained[0]) &&
                    std::get<i64>(retained[1]) == 0 && !storage.find_key(first_key),
                "removed frame row did not retain its key or leave the live lookup");

        const auto replacement = add(std::nullopt, 0, -0.0, 40, second_time);
        require(replacement != first && storage.find_key(first_key) == replacement &&
                    storage.removed_key(first).size() == 2 && storage.removed().contains(first) &&
                    storage.added().contains(replacement),
                "same-cycle reinsert did not preserve the removed ID and publish a new live ID");

        const auto transient = add(i64{9}, i64{9}, 9.0, 90, second_time);
        const auto transient_key = std::array{KeyValue{i64{9}}, KeyValue{i64{9}}};
        require(storage.erase(transient, second_time, memory) && !storage.removed().contains(transient) &&
                    storage.removed_key(transient).empty() && !storage.find_key(transient_key),
                "same-cycle add/remove published a removal or retained a transient key");

        require(storage.erase(second, second_time, memory), "second keyed frame row could not be removed");
        const auto added_after_gap = add(i64{10}, i64{10}, 10.0, 100, second_time);
        const auto added_after_gap_key = std::array{KeyValue{i64{10}}, KeyValue{i64{10}}};
        require(storage.find_key(first_key) == replacement && storage.find_key(added_after_gap_key) == added_after_gap &&
                    storage.removed_key(first).size() == 2 && storage.removed_key(second).size() == 2,
                "keyed frame compaction setup did not retain removed keys around live rows");

        storage.compact(memory);
        require(storage.rows().slot_of(replacement) == 0 && storage.rows().slot_of(added_after_gap) == 1 &&
                    storage.find_key(first_key) == replacement && storage.find_key(added_after_gap_key) == added_after_gap &&
                    storage.removed().contains(first) && storage.removed().contains(second) &&
                    storage.removed_key(first).size() == 2 && storage.removed_key(second).size() == 2 &&
                    std::get<i64>(storage.removed_key(first)[1]) == 0 &&
                    std::get<i64>(storage.removed_key(second)[1]) == 1,
                "keyed frame compaction damaged live lookup or retained removed keys");

        storage.clear(second_time + EvaluationTime::duration{1}, memory);
        require(storage.removed().contains(replacement) && storage.removed_key(replacement).size() == 2 &&
                    storage.removed_key(first).empty(),
                "clear did not retain current removals and expire the previous cycle's keys");
        storage.clear(second_time + EvaluationTime::duration{2}, memory);
        require(storage.removed_key(replacement).empty(), "removed frame key survived into the next cycle");
    });
    require(resource.allocations == resource.deallocations,
            "native keyed frame storage leaked allocations");
}

void test_native_frame_compaction_prepares_later_fields_before_moving_each_range() {
    using namespace hg;
    using namespace hg::frame;

    constexpr auto last_id = row_id_t{450};
    constexpr auto first_move = row_id_t{1};
    constexpr auto first_anchor = row_id_t{3};
    constexpr auto last_move = row_id_t{447};
    constexpr auto last_anchor = row_id_t{449};
    auto allocation_failures = std::size_t{};
    auto failed_after_prior_range = false;
    auto failed_in_second_field = false;
    auto succeeded = false;

    for (auto failure = std::size_t{1}; !succeeded; ++failure) {
        auto resource = FailingResource{};
        const auto memory = allocator{resource};
        with_native_storage(frame_schema_type<Quotes>(), memory, [&](NativeFrameStorage &storage) {
            const auto first_time = MIN_DT + EvaluationTime::duration{1};
            for (auto id = row_id_t{}; id <= last_id; ++id) {
                const auto size = id == first_move ? std::optional<i64>{10}
                                                   : id == last_move ? std::optional<i64>{447} : std::nullopt;
                const auto bid = id == first_move ? std::optional<double>{1.5}
                                                  : id == last_move ? std::optional<double>{447.5} : std::nullopt;
                const auto ask = std::optional<double>{};
                const auto values = std::array<const void *, 3>{std::addressof(size), std::addressof(bid),
                                                                std::addressof(ask)};
                require(storage.add(values, first_time, memory) == id,
                        "frame compaction setup did not allocate sequential row IDs");
            }

            const auto second_time = first_time + EvaluationTime::duration{1};
            for (auto id = row_id_t{}; id <= last_id; ++id) {
                const auto retained = id == first_move || (id >= first_anchor && id < first_anchor + 3) ||
                                      id == last_move || (id >= last_anchor && id <= last_anchor + 1);
                if (!retained)
                    require(storage.erase(id, second_time, memory),
                            "frame compaction setup could not erase an unused row");
            }

            const auto &rows = storage.rows().slots();
            const auto revision = rows.layout_revision();
            resource.fail_at = resource.attempts + failure;
            try {
                storage.compact(memory);
                succeeded = true;
            } catch (const std::bad_alloc &) {
                ++allocation_failures;
                resource.fail_at = 0;

                const auto *size_cells = static_cast<const NativeColumnData<i64> *>(storage.native_field(0));
                const auto *bid_cells = static_cast<const NativeColumnData<double> *>(storage.native_field(1));
                const auto *ask_cells = static_cast<const NativeColumnData<double> *>(storage.native_field(2));
                const auto first_range_committed = rows.layout_revision() != revision;
                failed_after_prior_range = failed_after_prior_range ||
                                           (first_range_committed && rows.slot_of(first_move) == 2 &&
                                            rows.slot_of(last_move) == last_move);
                failed_in_second_field = failed_in_second_field ||
                                         (first_range_committed && size_cells->valid_cells().size() == 449 &&
                                          bid_cells->valid_cells().size() == 448);
                require(storage.size() == 7 && rows.contains(first_move) && rows.contains(last_move) &&
                            rows.contains(last_anchor + 1),
                        "failed frame compaction damaged row lookup");
                require(storage.removed().count() == last_id + 1 - storage.size(),
                        "failed frame compaction changed removal deltas");
                require(size_cells->cell(storage.rows(), first_move) == i64{10} &&
                            size_cells->cell(storage.rows(), last_move) == i64{447} &&
                            bid_cells->cell(storage.rows(), first_move) == 1.5 &&
                            bid_cells->cell(storage.rows(), last_move) == 447.5 &&
                            !ask_cells->cell(storage.rows(), first_move),
                        "failed frame compaction damaged earlier or null fields");

                storage.compact(memory);
            }

            const auto *size_cells = static_cast<const NativeColumnData<i64> *>(storage.native_field(0));
            const auto *bid_cells = static_cast<const NativeColumnData<double> *>(storage.native_field(1));
            const auto *ask_cells = static_cast<const NativeColumnData<double> *>(storage.native_field(2));
            auto expected_ids = std::array<row_id_t, 7>{first_move, first_anchor, first_anchor + 1, first_anchor + 2,
                                                        last_move, last_anchor, last_anchor + 1};
            for (auto position = std::size_t{}; position != expected_ids.size(); ++position)
                require(storage.id_at(position) == expected_ids[position],
                        "frame compaction changed row order after failure or retry");
            require(rows.slot_of(first_move) == 2 && rows.slot_of(last_move) == 448 &&
                        rows.slot_of(last_anchor) == 449 && rows.slot_of(last_anchor + 1) == 450 &&
                        size_cells->cell(storage.rows(), first_move) == i64{10} &&
                        size_cells->cell(storage.rows(), last_move) == i64{447} &&
                        bid_cells->cell(storage.rows(), first_move) == 1.5 &&
                        bid_cells->cell(storage.rows(), last_move) == 447.5 &&
                        !ask_cells->cell(storage.rows(), first_move),
                    "frame compaction or retry damaged row-to-cell mappings");
        });
        require(resource.allocations == resource.deallocations,
                "failed frame compaction or its retry leaked native storage");
    }
    require(allocation_failures != 0 && failed_after_prior_range && failed_in_second_field,
            "frame compaction failure injection missed a later-field preparation after an earlier range moved");
}

void test_zero_column_frame_compaction_uses_only_row_mappings() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    const auto &schema = static_cast<const Schema &>(frame_schema_type<EmptySchema>());
    with_native_storage(schema, memory, [&](NativeFrameStorage &storage) {
        const auto first_time = MIN_DT + EvaluationTime::duration{1};
        const auto values = std::span<const void *const>{};
        auto ids = std::array<row_id_t, 8>{};
        for (auto &id : ids)
            id = storage.add(values, first_time, memory);

        const auto second_time = first_time + EvaluationTime::duration{1};
        for (const auto position : std::array<std::size_t, 3>{1, 3, 5})
            require(storage.erase(ids[position], second_time, memory),
                    "zero-column frame compaction setup could not erase a row");

        const auto revision = storage.rows().slots().layout_revision();
        storage.compact(memory);
        require(storage.rows().size() == 5 && storage.rows().id_at(0) == ids[0] &&
                    storage.rows().id_at(1) == ids[2] && storage.rows().id_at(2) == ids[4] &&
                    storage.rows().id_at(3) == ids[6] && storage.rows().id_at(4) == ids[7] &&
                    storage.rows().slots().layout_revision() == revision + 1,
                "zero-column frame compaction did not pack and preserve its row mapping");
    });
}

void test_frame_key_schema_validation() {
    using namespace hg;
    using namespace hg::frame;

    auto inherited_change_rejected = false;
    try {
        auto frame = NativeFrame<ChangedKeyQuotes>{};
        static_cast<void>(frame);
    } catch (const std::invalid_argument &) {
        inherited_change_rejected = true;
    }
    require(inherited_change_rejected,
            "direct native frame construction accepted an inherited key change");

    auto static_double_key_rejected = false;
    try {
        static_cast<void>(frame_type(frame_schema_type<DoubleKeyQuotes>()));
    } catch (const std::invalid_argument &) {
        static_double_key_rejected = true;
    }
    require(static_double_key_rejected, "static frame schema accepted a double key column");

    auto native_double_key_rejected = false;
    try {
        auto frame = NativeFrame<DoubleKeyQuotes>{};
        static_cast<void>(frame);
    } catch (const std::invalid_argument &) {
        native_double_key_rejected = true;
    }
    require(native_double_key_rejected, "direct native frame construction accepted a double key column");

    const auto fields = std::array{SchemaField{util::symbol{"id"}, &cpp_scalar_type<i64>()},
                                  SchemaField{util::symbol{"other_id"}, &cpp_scalar_type<i64>()},
                                  SchemaField{util::symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &unkeyed = anonymous_schema(fields);
    const auto &unkeyed_type = frame_type(unkeyed);
    const auto &keyed_runtime = anonymous_schema(fields, key_metadata<"id">());
    const auto &different_key_runtime = anonymous_schema(fields, key_metadata<"other_id">());
    const auto &keyed_type = frame_type(keyed_runtime);
    const auto &different_key_type = frame_type(different_key_runtime);
    auto unkeyed_parameter = TypeMap{};
    require(unkeyed_type.match(keyed_type, unkeyed_parameter),
            "unkeyed frame parameter rejected a keyed frame with matching fields");
    auto keyed_parameter = TypeMap{};
    require(!keyed_type.match(unkeyed_type, keyed_parameter),
            "keyed frame parameter accepted an unkeyed frame schema");
    auto different_key_parameter = TypeMap{};
    require(!keyed_type.match(different_key_type, different_key_parameter),
            "runtime frame schemas with different key metadata matched");

    const auto &double_key_runtime = anonymous_schema(fields, key_metadata<"price">());
    auto runtime_double_key_rejected = false;
    try {
        static_cast<void>(frame_type(double_key_runtime));
    } catch (const std::invalid_argument &) {
        runtime_double_key_rejected = true;
    }
    require(runtime_double_key_rejected, "runtime frame schema accepted a double key column");

    auto runtime_series_double_key_rejected = false;
    try {
        static_cast<void>(frame_series_type(double_key_runtime, TimeSeriesGuarantee::ordinary));
    } catch (const std::invalid_argument &) {
        runtime_series_double_key_rejected = true;
    }
    require(runtime_series_double_key_rejected, "runtime frame time-series schema accepted a double key column");
}

void test_frame_scalar_key_validation() {
    using namespace hg;
    using namespace hg::frame;

    auto single_key_rejected = false;
    try {
        auto value = Frame<KeyedQuotes>{KeyedQuotes<Column>{.id = Column<i64>{{3, 3}},
                                                            .price = Column<double>{{10.0, 11.0}}}};
        static_cast<void>(value);
    } catch (const std::invalid_argument &) {
        single_key_rejected = true;
    }
    require(single_key_rejected, "raw Frame construction accepted duplicate keys");

    auto explicit_size_rejected = false;
    try {
        auto value = Frame<KeyedQuotes>{KeyedQuotes<Column>{.id = Column<i64>{{4, 4}},
                                                            .price = Column<double>{{10.0, 11.0}}},
                                         2};
        static_cast<void>(value);
    } catch (const std::invalid_argument &) {
        explicit_size_rejected = true;
    }
    require(explicit_size_rejected, "explicit-size Frame construction accepted duplicate keys");

    auto all_null_key_rejected = false;
    try {
        auto value = Frame<CompositeKeyRows>{CompositeKeyRows<Column>{
            .id = Column<i64>{{std::nullopt, std::nullopt}},
            .sequence = Column<i64>{{std::nullopt, std::nullopt}},
            .price = Column<double>{{10.0, 11.0}},
            .value = Column<i64>{{1, 2}}}};
        static_cast<void>(value);
    } catch (const std::invalid_argument &) {
        all_null_key_rejected = true;
    }
    require(all_null_key_rejected, "raw Frame construction accepted duplicate all-null composite keys");

    auto invalid_default_schema_rejected = false;
    try {
        auto value = Frame<DoubleKeyQuotes>{};
        static_cast<void>(value);
    } catch (const std::invalid_argument &) {
        invalid_default_schema_rejected = true;
    }
    require(invalid_default_schema_rejected, "default Frame construction bypassed key schema validation");

    const auto fields = std::array{SchemaField{util::symbol{"id"}, &cpp_scalar_type<i64>()},
                                  SchemaField{util::symbol{"sequence"}, &cpp_scalar_type<i64>()},
                                  SchemaField{util::symbol{"price"}, &cpp_scalar_type<double>()},
                                  SchemaField{util::symbol{"value"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id", "sequence">());
    auto ids = Column<i64>{{std::nullopt, std::nullopt}};
    auto sequences = Column<i64>{{std::nullopt, std::nullopt}};
    auto prices = Column<double>{{10.0, 11.0}};
    auto values = Column<i64>{{1, 2}};
    const auto columns = std::array<ColumnView<>, 4>{ColumnView<i64>{ids}, ColumnView<i64>{sequences},
                                                     ColumnView<double>{prices}, ColumnView<i64>{values}};
    auto resource = std::pmr::monotonic_buffer_resource{};
    auto memory = allocator{resource};
    auto runtime_duplicate_rejected = false;
    try {
        static_cast<void>(make_frame_value(memory, schema, 2, columns));
    } catch (const std::invalid_argument &) {
        runtime_duplicate_rejected = true;
    }
    require(runtime_duplicate_rejected, "runtime Frame value construction accepted duplicate all-null keys");
}

void test_native_frame_key_insert_rolls_back() {
    using namespace hg;
    using namespace hg::frame;

    auto failures = std::size_t{};
    auto succeeded = false;
    for (auto failure = std::size_t{1}; !succeeded; ++failure) {
        auto resource = FailingResource{};
        const auto memory = allocator{resource};
        resource.fail_at = failure;
        with_native_storage(frame_schema_type<KeyedQuotes>(), memory, [&](NativeFrameStorage &storage) {
            const auto id = std::optional<i64>{7};
            const auto price = std::optional<double>{12.5};
            const auto values = std::array<const void *, 2>{std::addressof(id), std::addressof(price)};
            const auto key = std::array{KeyValue{i64{7}}};
            try {
                static_cast<void>(storage.add(values, MIN_DT + EvaluationTime::duration{1}, memory));
                succeeded = true;
                require(storage.size() == 1 && storage.find_key(key).has_value(),
                        "keyed frame insert lost a row after allocation retry");
            } catch (const std::bad_alloc &) {
                ++failures;
                require(storage.size() == 0 && !storage.find_key(key) && storage.changed().empty(),
                        "failed keyed frame insert left a row, key, or row delta behind");

                resource.fail_at = 0;
                const auto inserted = storage.add(values, MIN_DT + EvaluationTime::duration{2}, memory);
                require(storage.find_key(key) == inserted,
                        "keyed frame insert retry found a stale partial key entry");
            }
        });
        require(resource.allocations == resource.deallocations,
                "keyed frame allocation failure leaked storage");
    }
    require(failures != 0, "keyed frame insert allocation retry did not exercise rollback");
}

void test_native_frame_selected_batch_updates_and_erase() {
    using namespace hg;
    using namespace hg::frame;

    auto memory = allocator{};
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto update_time = first_time + EvaluationTime::duration{1};
    const auto no_op_time = update_time + EvaluationTime::duration{1};
    with_native_storage(frame_schema_type<Quotes>(), memory, [&](NativeFrameStorage &storage) {
        auto ids = std::array<row_id_t, 4>{};
        for (auto position = std::size_t{}; position != ids.size(); ++position) {
            const auto size = std::optional<i64>{static_cast<i64>(position)};
            const auto bid = std::optional<double>{static_cast<double>(10 + position)};
            const auto ask = std::optional<double>{static_cast<double>(20 + position)};
            const auto values = std::array<const void *, 3>{std::addressof(size), std::addressof(bid),
                                                            std::addressof(ask)};
            ids[position] = storage.add(values, first_time, memory);
        }

        const auto destinations = std::array{ids[0], ids[1], ids[2], ids[0]};
        const auto first_bid_values = std::array{100.0, 101.0, 102.0, 103.0};
        const auto second_bid_values = std::array{200.0, 201.0, 202.0, 203.0};
        const auto ask_values = std::array{30.0, 31.0, 32.0, 33.0};
        const auto ask_validity = std::array<std::uint8_t, 1>{0b00000010};
        const auto bid_positions_a = std::array<std::size_t, 2>{0, 2};
        const auto bid_positions_b = std::array<std::size_t, 2>{2, 0};
        const auto ask_positions = std::array<std::size_t, 2>{1, 3};
        const auto batches = std::array{
            FrameColumnBatch{1, ColumnBatch<double>{0, destinations.size(), first_bid_values.data(),
                                                   ColumnBatchValidity::all_valid()},
                             std::span<const std::size_t>{bid_positions_a}},
            FrameColumnBatch{1, ColumnBatch<double>{0, destinations.size(), second_bid_values.data(),
                                                   ColumnBatchValidity::all_valid()},
                             std::span<const std::size_t>{bid_positions_b}},
            FrameColumnBatch{2, ColumnBatch<double>{0, destinations.size(), ask_values.data(),
                                                   ColumnBatchValidity::from_bitmap(ask_validity.data(), 0)},
                             std::span<const std::size_t>{ask_positions}},
        };
        require(storage.set_batch(batches, destinations, update_time, memory),
                "frame selected batch did not apply any selected cells");
        const auto *bid = static_cast<const NativeColumnData<double> *>(storage.native_field(1));
        const auto *ask = static_cast<const NativeColumnData<double> *>(storage.native_field(2));
        require(bid->cell(storage.rows(), ids[0]) == 200.0 && bid->cell(storage.rows(), ids[1]) == 11.0 &&
                    bid->cell(storage.rows(), ids[2]) == 202.0 && ask->cell(storage.rows(), ids[1]) == 31.0 &&
                    !ask->cell(storage.rows(), ids[0]) && ask->cell(storage.rows(), ids[2]) == 22.0 &&
                    storage.changed().count() == 3 && storage.changed_columns().contains(1) &&
                    storage.changed_columns().contains(2),
                "frame selected batches ignored selection, null validity, or descriptor order");

        const auto empty_positions = std::array<std::size_t, 0>{};
        const auto no_values = ColumnBatch<double>{0, destinations.size(), nullptr,
                                                   ColumnBatchValidity::all_valid()};
        const auto empty_batch = std::array{
            FrameColumnBatch{1, no_values, std::span<const std::size_t>{empty_positions}}};
        require(!storage.set_batch(empty_batch, destinations, no_op_time, memory) &&
                    storage.change_time() == update_time && bid->cell(storage.rows(), ids[0]) == 200.0,
                "empty frame selection wrote cells or advanced the delta time");

        const auto invalid_positions = std::array<std::size_t, 1>{destinations.size()};
        const auto invalid_batch = std::array{
            FrameColumnBatch{1, ColumnBatch<double>{0, destinations.size(), first_bid_values.data(),
                                                   ColumnBatchValidity::all_valid()},
                             std::span<const std::size_t>{invalid_positions}},
        };
        auto rejected = false;
        try {
            static_cast<void>(storage.set_batch(invalid_batch, destinations, no_op_time, memory));
        } catch (const std::out_of_range &) {
            rejected = true;
        }
        require(rejected && storage.change_time() == update_time && bid->cell(storage.rows(), ids[0]) == 200.0,
                "frame batch position validation mutated the output before rejecting the batch");

        const auto removed = std::array{ids[1], ids[3], ids[3]};
        require(storage.erase_batch(removed, no_op_time, memory) && storage.size() == 2 &&
                    storage.removed().contains(ids[1]) && storage.removed().contains(ids[3]) &&
                    !storage.contains(ids[1]) && !storage.contains(ids[3]),
                "frame erase_batch failed to remove its live rows exactly once");
    });

    with_native_storage(frame_schema_type<Quotes>(), memory, [&](NativeFrameStorage &storage) {
        auto ids = std::vector<row_id_t>{};
        ids.reserve(300);
        for (auto position = std::size_t{}; position != 300; ++position) {
            const auto size = std::optional<i64>{static_cast<i64>(position)};
            const auto bid = std::optional<double>{static_cast<double>(position)};
            const auto ask = std::optional<double>{};
            const auto values = std::array<const void *, 3>{std::addressof(size), std::addressof(bid),
                                                            std::addressof(ask)};
            ids.push_back(storage.add(values, first_time, memory));
        }
        auto destinations = ids;
        destinations[129] = ids[1];
        auto values = std::vector<double>(destinations.size());
        for (auto position = std::size_t{}; position != values.size(); ++position)
            values[position] = static_cast<double>(1000 + position);
        const auto positions = std::array<std::size_t, 4>{129, 1, 256, 0};
        const auto batches = std::array{FrameColumnBatch{
            1, ColumnBatch<double>{0, destinations.size(), values.data(), ColumnBatchValidity::all_valid()},
            std::span<const std::size_t>{positions}}};
        require(storage.set_batch(batches, destinations, update_time, memory),
                "frame selected batch did not apply selections across its row-slot map");
        const auto *bid = static_cast<const NativeColumnData<double> *>(storage.native_field(1));
        require(bid->cell(storage.rows(), ids[1]) == values[1] &&
                    bid->cell(storage.rows(), ids[256]) == values[256] &&
                    bid->cell(storage.rows(), ids[0]) == values[0] &&
                    bid->cell(storage.rows(), ids[2]) == 2.0 && storage.changed().count() == 3,
                "frame selected batch reordered disjoint positions across the slot-map capacity");
    });
}

void test_native_frame_add_batch_string_ownership_rolls_back() {
    using namespace hg;
    using namespace hg::frame;

    const auto key_text = std::string(4096, 'k');
    const auto venue = symbol{"NASDAQ"};
    const auto other_venue = symbol{"NYSE"};
    const auto description = std::string(8192, 'd');
    const auto other_description = std::string(8192, 'e');
    const auto key = std::array<KeyValue, 2>{KeyValue{ScalarValue<string>{std::string_view{key_text}}},
                                             KeyValue{venue}};
    const auto other_key = std::array<KeyValue, 2>{KeyValue{ScalarValue<string>{std::string_view{key_text}}},
                                                   KeyValue{other_venue}};
    auto failures = std::size_t{};
    auto succeeded = false;
    for (auto failure = std::size_t{1}; !succeeded; ++failure) {
        auto resource = FailingResource{};
        const auto memory = allocator{resource};
        resource.fail_at = failure;
        with_native_storage(frame_schema_type<TextKeyedRows>(), memory, [&](NativeFrameStorage &storage) {
            auto ids = std::array<row_id_t, 2>{no_row, no_row};
            {
                const auto erase_batch = []<cell_type Cell>(const ColumnBatch<Cell> &batch) {
                    return ColumnBatch<>{batch.first_slot, batch.size, batch.values, batch.value_bit_offset,
                                         packed_column_value<Cell> ? std::size_t{1}
                                                                   : sizeof(cell_stored_t<Cell>) * 8,
                                         batch.valid};
                };
                const auto names = Column<string>{
                    std::vector<std::optional<std::string_view>>{std::string_view{key_text},
                                                                 std::string_view{key_text}}};
                const auto venues = Column<symbol>{std::vector<std::optional<symbol>>{venue, other_venue}};
                const auto descriptions = Column<string>{
                    std::vector<std::optional<std::string_view>>{std::string_view{description},
                                                                 std::string_view{other_description}}};
                auto name_batch = ColumnBatch<string>{};
                auto venue_batch = ColumnBatch<symbol>{};
                auto description_batch = ColumnBatch<string>{};
                names.view().batches([&](const auto &batch) { name_batch = batch; });
                venues.view().batches([&](const auto &batch) { venue_batch = batch; });
                descriptions.view().batches([&](const auto &batch) { description_batch = batch; });
                const auto batches = std::array{erase_batch(name_batch), erase_batch(venue_batch),
                                                erase_batch(description_batch)};

                try {
                    storage.add_batch(batches, ids, MIN_DT + EvaluationTime::duration{1}, memory);
                    succeeded = true;
                } catch (const std::bad_alloc &) {
                    ++failures;
                    require(storage.size() == 0 && !storage.valid() && !storage.find_key(key) &&
                                !storage.find_key(other_key) && storage.changed().empty() && storage.added().empty() &&
                                storage.changed_columns().empty(),
                            "failed string-keyed batch insert left row, key, or change state");
                    resource.fail_at = 0;
                    ids.fill(no_row);
                    storage.add_batch(batches, ids, MIN_DT + EvaluationTime::duration{2}, memory);
                    require(ids == std::array<row_id_t, 2>{0, 1},
                            "string-keyed batch retry did not reuse its rolled-back row IDs");
                }
            }

            const auto *name_column = static_cast<const ColumnStorage<string> *>(storage.column_storage(0));
            const auto *venue_column = static_cast<const ColumnStorage<symbol> *>(storage.column_storage(1));
            const auto *description_column = static_cast<const ColumnStorage<string> *>(storage.column_storage(2));
            require(storage.size() == 2 && storage.contains(ids[0]) && storage.contains(ids[1]) &&
                        storage.changed().contains(ids[0]) && storage.changed().contains(ids[1]) &&
                        storage.find_key(key) == ids[0] && storage.find_key(other_key) == ids[1] &&
                        name_column->native->cell(storage.rows(), ids[0]) == std::string_view{key_text} &&
                        name_column->native->cell(storage.rows(), ids[1]) == std::string_view{key_text} &&
                        venue_column->native->cell(storage.rows(), ids[0]) == venue &&
                        venue_column->native->cell(storage.rows(), ids[1]) == other_venue &&
                        description_column->native->cell(storage.rows(), ids[0]) == std::string_view{description} &&
                        description_column->native->cell(storage.rows(), ids[1]) ==
                            std::string_view{other_description},
                    "string-keyed batch insert did not own long key and payload values");
        });
        require(resource.allocations == resource.deallocations,
                "string-keyed batch allocation failure leaked storage");
    }
    require(failures != 0, "string-keyed batch allocation retry did not exercise rollback");
}

void test_native_frame_add_batch_duplicate_string_keys_rolls_back() {
    using namespace hg;
    using namespace hg::frame;

    const auto first_name = std::string(4096, 'a');
    const auto second_name = std::string(4096, 'b');
    const auto venue = symbol{"NYSE"};
    const auto first_description = std::string(4096, 'x');
    const auto second_description = std::string(4096, 'y');
    const auto first_key = std::array<KeyValue, 2>{KeyValue{ScalarValue<string>{std::string_view{first_name}}},
                                                   KeyValue{venue}};
    const auto second_key = std::array<KeyValue, 2>{KeyValue{ScalarValue<string>{std::string_view{second_name}}},
                                                    KeyValue{venue}};
    auto resource = FailingResource{};
    const auto memory = allocator{resource};
    with_native_storage(frame_schema_type<TextKeyedRows>(), memory, [&](NativeFrameStorage &storage) {
        const auto erase_batch = []<cell_type Cell>(const ColumnBatch<Cell> &batch) {
            return ColumnBatch<>{batch.first_slot, batch.size, batch.values, batch.value_bit_offset,
                                 packed_column_value<Cell> ? std::size_t{1}
                                                           : sizeof(cell_stored_t<Cell>) * 8,
                                 batch.valid};
        };
        {
            const auto duplicate_names = Column<string>{std::vector<std::optional<std::string_view>>{
                std::string_view{first_name}, std::string_view{first_name}}};
            const auto duplicate_venues = Column<symbol>{std::vector<std::optional<symbol>>{venue, venue}};
            const auto descriptions = Column<string>{std::vector<std::optional<std::string_view>>{
                std::string_view{first_description}, std::string_view{second_description}}};
            auto name_batch = ColumnBatch<string>{};
            auto venue_batch = ColumnBatch<symbol>{};
            auto description_batch = ColumnBatch<string>{};
            duplicate_names.view().batches([&](const auto &batch) { name_batch = batch; });
            duplicate_venues.view().batches([&](const auto &batch) { venue_batch = batch; });
            descriptions.view().batches([&](const auto &batch) { description_batch = batch; });
            const auto batches = std::array{erase_batch(name_batch), erase_batch(venue_batch),
                                            erase_batch(description_batch)};
            auto ids = std::array<row_id_t, 2>{no_row, no_row};
            auto duplicate_rejected = false;
            try {
                storage.add_batch(batches, ids, MIN_DT + EvaluationTime::duration{1}, memory);
            } catch (const std::invalid_argument &) {
                duplicate_rejected = true;
            }
            require(duplicate_rejected, "string-keyed batch insert accepted duplicate keys within one batch");
            require(storage.size() == 0 && !storage.valid() && !storage.find_key(first_key) &&
                        storage.changed().empty() && storage.added().empty() && storage.changed_columns().empty(),
                    "duplicate string-keyed batch left rows, keys, or change state");
        }
        {
            const auto names = Column<string>{std::vector<std::optional<std::string_view>>{
                std::string_view{first_name}, std::string_view{second_name}}};
            const auto venues = Column<symbol>{std::vector<std::optional<symbol>>{venue, venue}};
            const auto descriptions = Column<string>{std::vector<std::optional<std::string_view>>{
                std::string_view{first_description}, std::string_view{second_description}}};
            auto name_batch = ColumnBatch<string>{};
            auto venue_batch = ColumnBatch<symbol>{};
            auto description_batch = ColumnBatch<string>{};
            names.view().batches([&](const auto &batch) { name_batch = batch; });
            venues.view().batches([&](const auto &batch) { venue_batch = batch; });
            descriptions.view().batches([&](const auto &batch) { description_batch = batch; });
            const auto batches = std::array{erase_batch(name_batch), erase_batch(venue_batch),
                                            erase_batch(description_batch)};
            auto ids = std::array<row_id_t, 2>{no_row, no_row};
            storage.add_batch(batches, ids, MIN_DT + EvaluationTime::duration{2}, memory);
            require(ids == std::array<row_id_t, 2>{0, 1},
                    "valid string-keyed batch retry did not reuse rolled-back row IDs");
        }
        require(storage.size() == 2 && storage.find_key(first_key) == 0 && storage.find_key(second_key) == 1 &&
                    storage.changed().contains(0) && storage.changed().contains(1),
                "valid string-keyed batch retry did not index its rows");
    });
    require(resource.allocations == resource.deallocations,
            "duplicate string-keyed batch rollback leaked storage");
}

void test_native_frame_add_batch_reuses_noncontiguous_slots() {
    using namespace hg;
    using namespace hg::frame;

    auto memory_resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{memory_resource};
    with_native_storage(frame_schema_type<TextColumns>(), memory, [&](NativeFrameStorage &storage) {
        const auto null_text = std::optional<std::string_view>{};
        const auto null_code = std::optional<symbol>{};
        const auto values = std::array<const void *, 2>{std::addressof(null_text), std::addressof(null_code)};
        auto original_ids = std::array<row_id_t, 30>{};
        for (auto &id : original_ids)
            id = storage.add(values, MIN_DT + EvaluationTime::duration{1}, memory);

        const auto time = MIN_DT + EvaluationTime::duration{2};
        for (const auto position : std::array<std::size_t, 4>{6, 7, 8, 10})
            require(storage.erase(original_ids[position], time, memory),
                    "owned frame batch setup could not erase a row slot");

        auto ids = std::array<row_id_t, 4>{no_row, no_row, no_row, no_row};
        {
            const auto text_values = std::array{
                std::string(256, 'a'), std::string(256, 'b'), std::string(256, 'c'), std::string(256, 'd')};
            const auto codes = std::array{symbol{"NASDAQ"}, symbol{"NYSE"}, symbol{"CME"}, symbol{"LSE"}};
            const auto texts = Column<string>{std::vector<std::optional<std::string_view>>{
                std::string_view{text_values[0]}, std::string_view{text_values[1]},
                std::string_view{text_values[2]}, std::string_view{text_values[3]}}};
            const auto symbols = Column<symbol>{std::vector<std::optional<symbol>>{
                codes[0], std::nullopt, codes[2], codes[3]}};
            auto text_batch = ColumnBatch<string>{};
            auto symbol_batch = ColumnBatch<symbol>{};
            texts.view().batches([&](const auto &batch) { text_batch = batch; });
            symbols.view().batches([&](const auto &batch) { symbol_batch = batch; });
            const auto erase_batch = []<cell_type Cell>(const ColumnBatch<Cell> &batch) {
                return ColumnBatch<>{batch.first_slot, batch.size, batch.values, batch.value_bit_offset,
                                    packed_column_value<Cell> ? std::size_t{1}
                                                              : sizeof(cell_stored_t<Cell>) * 8,
                                    batch.valid};
            };
            const auto batches = std::array{erase_batch(text_batch), erase_batch(symbol_batch)};
            require(storage.add_batch(batches, ids, time, memory), "owned frame batch did not add rows");
        }

        const auto *text_column = static_cast<const ColumnStorage<string> *>(storage.column_storage(0));
        const auto *symbol_column = static_cast<const ColumnStorage<symbol> *>(storage.column_storage(1));
        const auto expected_slots = std::array<row_id_t, 4>{6, 7, 8, 10};
        auto values_match = storage.size() == 30;
        for (auto position = std::size_t{}; position != ids.size(); ++position) {
            const auto expected_text = std::string(256, static_cast<char>('a' + position));
            values_match = values_match && storage.rows().contains(ids[position]) &&
                           storage.rows().slot_of(ids[position]) == expected_slots[position] &&
                           text_column->native->cell(storage.rows(), ids[position]) ==
                               std::string_view{expected_text};
        }
        require(values_match && symbol_column->native->cell(storage.rows(), ids[0]) == symbol{"NASDAQ"} &&
                    !symbol_column->native->cell(storage.rows(), ids[1]) &&
                    symbol_column->native->cell(storage.rows(), ids[2]) == symbol{"CME"} &&
                    symbol_column->native->cell(storage.rows(), ids[3]) == symbol{"LSE"},
                "owned frame batch damaged strings, symbols, or reused slot mappings");
    });
}

void test_native_frame_key_removal_retention_rolls_back() {
    using namespace hg;
    using namespace hg::frame;

    auto failures = std::size_t{};
    auto succeeded = false;
    for (auto failure = std::size_t{1}; !succeeded; ++failure) {
        auto resource = FailingResource{};
        const auto memory = allocator{resource};
        with_native_storage(frame_schema_type<KeyedQuotes>(), memory, [&](NativeFrameStorage &storage) {
            const auto id_value = std::optional<i64>{7};
            const auto price = std::optional<double>{12.5};
            const auto values = std::array<const void *, 2>{std::addressof(id_value), std::addressof(price)};
            const auto id = storage.add(values, MIN_DT + EvaluationTime::duration{1}, memory);
            const auto key = std::array{KeyValue{i64{7}}};
            resource.fail_at = resource.attempts + failure;

            try {
                require(storage.erase(id, MIN_DT + EvaluationTime::duration{2}, memory),
                        "keyed frame row could not be removed during allocation retry");
                succeeded = true;
            } catch (const std::bad_alloc &) {
                ++failures;
                require(storage.rows().contains(id) && !storage.removed().contains(id) &&
                            storage.removed_key(id).empty() && storage.find_key(key) == id,
                        "failed key retention changed row membership or key lookup");

                resource.fail_at = 0;
                require(storage.erase(id, MIN_DT + EvaluationTime::duration{2}, memory) &&
                            storage.removed().contains(id) && storage.removed_key(id).size() == 1,
                        "key removal retry failed after retention allocation rollback");
            }
            if (succeeded)
                require(!storage.rows().contains(id) && storage.removed().contains(id) &&
                            storage.removed_key(id).size() == 1,
                        "successful key removal did not retain its delta key");
        });
        require(resource.allocations == resource.deallocations,
                "key retention allocation failure leaked frame storage");
    }
    require(failures != 0, "key retention allocation retry did not exercise rollback");
}

void test_runtime_native_storage_mixed_and_zero_column_schemas() {
    using namespace hg;
    using namespace hg::frame;

    const auto mixed_fields = std::array{
        SchemaField{util::symbol{"number"}, &cpp_scalar_type<i64>()},
        SchemaField{util::symbol{"price"}, &cpp_scalar_type<double>()},
    };
    const auto &mixed_schema = anonymous_schema(mixed_fields);
    auto resource = FailingResource{};
    const auto memory = allocator{resource};
    with_native_storage(mixed_schema, memory, [&](NativeFrameStorage &storage) {
        const auto number = std::optional<i64>{42};
        const auto price = std::optional<double>{};
        const auto values = std::array<const void *, 2>{std::addressof(number), std::addressof(price)};
        const auto time = MIN_DT + EvaluationTime::duration{1};
        const auto id = storage.add(values, time, memory);
        const auto number_storage = static_cast<const ColumnStorage<i64> *>(storage.column_storage(0));
        const auto price_storage = static_cast<const ColumnStorage<double> *>(storage.column_storage(1));
        require(number_storage->native->cell(storage.rows(), id) == number &&
                    price_storage->native->cell(storage.rows(), id) == price,
                "runtime mixed schema lost its typed values or nulls");
        require(storage.changed_columns().contains(0) && storage.changed_columns().contains(1),
                "runtime mixed schema did not publish both columns");
    });

    const auto empty_fields = std::array<SchemaField, 0>{};
    const auto &empty_schema = anonymous_schema(empty_fields);
    with_native_storage(empty_schema, memory, [&](NativeFrameStorage &storage) {
        const auto id = storage.add({}, MIN_DT + EvaluationTime::duration{1}, memory);
        require(storage.size() == 1 && storage.contains(id) && storage.changed().contains(id),
                "zero-column runtime frame lost row membership");
        require(storage.changed_columns().empty(), "zero-column runtime frame published a column");
        require(storage.erase(id, MIN_DT + EvaluationTime::duration{2}, memory) && storage.size() == 0 &&
                    storage.removed().contains(id),
                "zero-column runtime frame could not remove row membership");
    });
}

void test_native_storage_validates_row_and_patch_shape_before_mutation() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = FailingResource{};
    const auto memory = allocator{resource};
    with_native_storage(frame_schema_type<BidOnly>(), memory, [&](NativeFrameStorage &storage) {
        const auto first_time = MIN_DT + EvaluationTime::duration{1};
        auto rejected_row = false;
        try {
            storage.add({}, first_time, memory);
        } catch (const std::invalid_argument &) {
            rejected_row = true;
        }
        require(rejected_row && storage.size() == 0 && storage.change_time() == MIN_DT &&
                    storage.changed_columns().empty(),
                "invalid raw row shape mutated native frame state");

        const auto value = std::optional<double>{9.5};
        const auto values = std::array<const void *, 1>{std::addressof(value)};
        const auto id = storage.add(values, first_time, memory);
        auto rejected_patch = false;
        try {
            storage.set(id, {}, first_time + EvaluationTime::duration{1}, memory);
        } catch (const std::invalid_argument &) {
            rejected_patch = true;
        }
        const auto column = static_cast<const ColumnStorage<double> *>(storage.column_storage(0));
        require(rejected_patch && storage.change_time() == first_time && storage.changed().contains(id) &&
                    column->native->cell(storage.rows(), id) == value,
                "invalid raw patch shape changed frame deltas or values");

        const auto replacement = std::optional<double>{12.5};
        const auto patch = std::array<hg::frame::details::NativeFrameCellPatch, 1>{
            hg::frame::details::NativeFrameCellPatch{.changed = true, .value = std::addressof(replacement)}};
        const auto update_time = first_time + EvaluationTime::duration{1};
        require(storage.set(id, patch, update_time, memory) && storage.modified(0)->contains(id),
                "valid raw patch did not publish its row change");
        auto rejected_missing_row = false;
        try {
            static_cast<void>(storage.set(no_row, patch, update_time + EvaluationTime::duration{1}, memory));
        } catch (const std::out_of_range &) {
            rejected_missing_row = true;
        }
        require(rejected_missing_row && storage.change_time() == update_time && storage.changed().contains(id) &&
                    storage.modified(0)->contains(id) && storage.changed_columns().contains(0) &&
                    column->native->cell(storage.rows(), id) == replacement,
                "missing raw patch row changed the previous cycle's deltas or values");
    });
}

void test_native_storage_changed_columns_beyond_inline_capacity() {
    using namespace hg;
    using namespace hg::frame;

    auto names = std::vector<std::string>{};
    auto fields = std::vector<SchemaField>{};
    names.reserve(57);
    fields.reserve(57);
    for (auto index = std::size_t{}; index != 57; ++index) {
        names.push_back("column_" + std::to_string(index));
        const auto *type = index % 2 == 0 ? &cpp_scalar_type<i64>() : &cpp_scalar_type<double>();
        fields.push_back({util::symbol{names.back()}, type});
    }
    const auto &schema = anonymous_schema(fields);
    auto resource = FailingResource{};
    const auto memory = allocator{resource};
    with_native_storage(schema, memory, [&](NativeFrameStorage &storage) {
        auto integers = std::vector<std::optional<i64>>(29);
        auto doubles = std::vector<std::optional<double>>(28);
        auto values = std::vector<const void *>{};
        values.reserve(57);
        for (auto index = std::size_t{}; index != 57; ++index) {
            if (index % 2 == 0) {
                integers[index / 2] = static_cast<i64>(index);
                values.push_back(std::addressof(integers[index / 2]));
            } else {
                doubles[index / 2] = static_cast<double>(index) + 0.5;
                values.push_back(std::addressof(doubles[index / 2]));
            }
        }

        resource.fail_at = resource.attempts + 1;
        auto allocation_failed = false;
        try {
            storage.add(values, MIN_DT + EvaluationTime::duration{1}, memory);
        } catch (const std::bad_alloc &) {
            allocation_failed = true;
        }
        require(allocation_failed && storage.size() == 0 && storage.change_time() == MIN_DT &&
                    storage.changed_columns().empty(),
                "changed-column allocation failure published a partial frame row");

        resource.fail_at = 0;
        const auto time = MIN_DT + EvaluationTime::duration{1};
        const auto id = storage.add(values, time, memory);
        require(storage.size() == 1 && storage.changed_columns().contains(0) &&
                    storage.changed_columns().contains(55) && storage.changed_columns().contains(56),
                "changed-column index did not publish columns beyond inline capacity");

        const auto updated = std::optional<i64>{5600};
        auto patches = std::vector<hg::frame::details::NativeFrameCellPatch>(57);
        patches[56] = {.changed = true, .value = std::addressof(updated)};
        const auto update_time = time + EvaluationTime::duration{1};
        require(storage.set(id, patches, update_time, memory) && storage.modified(56)->contains(id) &&
                    storage.changed_columns().contains(56),
                "changed-column index did not retain a high-column modification");

        const auto &series_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
        const auto &runtime = frame_time_series_runtime_type<SCHEMA>(series_type);
        const auto &field_layout = storage.layout().fields[56];
        const auto &item_layout = runtime.item_layout(56);
        const auto *frame_bytes = reinterpret_cast<const std::byte *>(std::addressof(storage));
        const auto child = runtime.item(std::addressof(storage), 56);
        require(runtime.item_count(std::addressof(storage)) == 57 &&
                    item_layout.last_updated_offset == field_layout.child_state_offset &&
                    item_layout.value_offset == field_layout.column_storage_offset &&
                    std::addressof(child.last_updated) ==
                        reinterpret_cast<const TimeSeriesState *>(frame_bytes + field_layout.child_state_offset) &&
                    child.value == storage.column_storage(56) && child.last_updated.time() == update_time,
                "high-column runtime item does not address its native child state and value");

        const auto high_column = static_cast<const ColumnStorage<i64> *>(child.value);
        require(high_column->native->cell(storage.rows(), id) == updated &&
                    runtime.item_updated(TimeSeriesState{update_time}, std::addressof(storage), 56) &&
                    !runtime.item_updated(TimeSeriesState{update_time}, std::addressof(storage), 55),
                "high-column runtime item update does not match the stored cell");

        auto updated_items = std::vector<item_id_t>{};
        runtime.for_each_updated_item(
            TimeSeriesState{update_time}, std::addressof(storage), std::addressof(updated_items),
            [](void *context, item_id_t item) { static_cast<std::vector<item_id_t> *>(context)->push_back(item); });
        require(updated_items == std::vector<item_id_t>{56},
                "high-column updated-item iteration disagrees with the changed-column index");

        auto modified_items = std::vector<TimeSeriesRuntimeType::ModifiedItem>{};
        runtime.for_each_modified_item(
            TimeSeriesState{time}, std::addressof(storage), update_time, std::addressof(modified_items),
            [](void *context, TimeSeriesRuntimeType::ModifiedItem item) {
                static_cast<std::vector<TimeSeriesRuntimeType::ModifiedItem> *>(context)->push_back(item);
            });
        require(modified_items.size() == 1 && modified_items[0].id == 56 &&
                    modified_items[0].runtime_type == std::addressof(child.runtime_type) &&
                    modified_items[0].last_updated == std::addressof(child.last_updated) &&
                    modified_items[0].value == child.value,
                "high-column modified-item iteration disagrees with the runtime child view");
    });
    require(resource.allocations == resource.deallocations,
            "runtime schema native frame leaked allocations after wide-column tests");
}

void test_shared_rows_and_column_changes() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto frame = NativeFrame<Quotes>{};
    auto release = util::scope_exit{[&]() noexcept { frame.release(memory); }};
    const auto &layout = hg::frame::details::native_frame_layout<Quotes>();
    const auto &runtime = frame_time_series_runtime_type<Quotes>(
        frame_time_series_type<Quotes>(TimeSeriesGuarantee::ordinary));
    const auto &field_layout = layout.fields[1];
    const auto &item_layout = runtime.item_layout(1);
    require(item_layout.last_updated_offset == field_layout.child_state_offset &&
                item_layout.value_offset == field_layout.column_storage_offset,
            "TSF child offsets differ from the native field layout");
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto id = frame.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                           .ask = std::nullopt},
                              first_time, memory);

    const auto child = runtime.item(&frame.core(), 1);
    const auto *frame_bytes = reinterpret_cast<const std::byte *>(std::addressof(frame.core()));
    require(std::addressof(child.last_updated) ==
                reinterpret_cast<const TimeSeriesState *>(frame_bytes + field_layout.child_state_offset) &&
                child.value == frame.core().column_storage(1),
            "TSF runtime child does not address the native field storage");

    require(frame.size() == 1 && frame.contains(id), "frame did not add one row");
    require(frame.cell<0>(id) == 5 && frame.cell<1>(id) == 10.5 && !frame.cell<2>(id),
            "frame columns do not share the inserted row");
    auto changed = std::vector<row_id_t>{};
    frame.for_each_changed([&](row_id_t value) { changed.push_back(value); });
    require(changed == std::vector<row_id_t>{id}, "frame-wide changed iteration duplicated membership changes");

    auto bid_patch = Quotes<PatchCell>{};
    bid_patch.bid = 11.25;
    const auto second_time = first_time + EvaluationTime::duration{1};
    frame.set(id, bid_patch, second_time, memory);
    require(frame.modified<1>().contains(id) && !frame.modified<2>().contains(id),
            "frame did not record the changed column");

    const auto third_time = second_time + EvaluationTime::duration{1};
    auto ask_patch = Quotes<PatchCell>{};
    ask_patch.ask = std::nullopt;
    frame.set(id, ask_patch, third_time, memory);
    require(frame.modified<1>().empty() && frame.modified<2>().contains(id),
            "column modification state survived another column's later epoch");
    require(!frame.cell<2>(id), "explicit null update did not clear the cell");

    const auto second = frame.add(Quotes<Cell>{.size = Cell<i64>{6}, .bid = Cell<double>{std::nullopt},
                                                .ask = Cell<double>{12.0}},
                                  third_time, memory);
    changed.clear();
    frame.for_each_changed([&](row_id_t value) { changed.push_back(value); });
    require(changed == std::vector<row_id_t>{id, second}, "changed iteration did not emit the union once");
    require(frame.erase(id, third_time, memory), "frame row erase failed");
    require(!frame.contains(id), "erased frame row is still live");
    auto removed = std::vector<row_id_t>{};
    frame.for_each_removed([&](row_id_t value) { removed.push_back(value); });
    require(removed == std::vector<row_id_t>{id}, "frame removal delta is incorrect");
}

void test_failed_multicolumn_insert_cleanup() {
    using namespace hg;
    using namespace hg::frame;

    const auto time = MIN_DT + EvaluationTime::duration{1};
    auto failures = std::size_t{};
    for (auto failure = std::size_t{1};; ++failure) {
        FailingResource resource;
        auto succeeded = false;
        {
            const auto memory = allocator{resource};
            auto frame = NativeFrame<Quotes>{};
            auto release = util::scope_exit{[&]() noexcept { frame.release(memory); }};
            resource.fail_at = resource.attempts + failure;
            try {
                frame.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                       .ask = Cell<double>{12.5}},
                          time, memory);
                succeeded = true;
            } catch (const std::bad_alloc &) {
                ++failures;
                require(frame.size() == 0 && frame.rows().added().empty() && frame.changed_columns().empty(),
                        "failed multi-column insert left a partial row or publication");
            }
        }
        require(resource.allocations == resource.deallocations, "failed multi-column insert leaked storage");
        if (succeeded)
            break;
    }
    require(failures > 1, "multi-column insert did not exercise failures after the first allocation");
}

void test_recycled_rows_reuse_physical_slots() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto column = NativeColumn<i64>{};
    auto release = util::scope_exit{[&]() noexcept { column.release(memory); }};
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto first = column.add(10, first_time, memory);
    const auto second = column.add(20, first_time, memory);
    const auto slot_for = [&](row_id_t id) {
        auto slot = no_row;
        column.for_each_batch([&](const auto &batch) {
            for (auto position = std::size_t{}; position != batch.ids.size(); ++position)
                if (batch.ids[position] == id)
                    slot = batch.cells.first_slot + static_cast<row_id_t>(position);
        });
        require(slot != no_row, "live row did not appear in a native batch");
        return slot;
    };
    const auto first_slot = slot_for(first);

    const auto second_time = first_time + EvaluationTime::duration{1};
    require(column.erase(first, second_time, memory), "slot reuse test could not erase the first row");
    const auto third = column.add(30, second_time, memory);
    require(third != first && slot_for(third) == first_slot,
            "same-cycle row addition did not reuse the physical slot with a fresh row ID");

    auto rows = std::vector<std::pair<row_id_t, std::optional<i64>>>{};
    column.for_each_batch([&](const auto &batch) {
        require(batch.ids.size() == batch.cells.size, "column batch IDs and cells have different lengths");
        for (auto position = std::size_t{}; position != batch.cells.size; ++position) {
            const auto value = batch.cells.is_valid(position)
                                   ? std::optional<i64>{batch.cells.values[position]}
                                   : std::nullopt;
            rows.emplace_back(batch.ids[position], value);
        }
    });
    require(rows == std::vector<std::pair<row_id_t, std::optional<i64>>>{{third, 30}, {second, 20}},
            "reused physical slot batch did not align row IDs and values");

    const auto third_time = second_time + EvaluationTime::duration{1};
    require(column.erase(third, third_time, memory), "slot reuse test could not erase the replacement row");
    const auto fourth = column.add(40, third_time, memory);
    require(fourth == first && slot_for(fourth) == first_slot,
            "a row ID was not recycled after its removal cycle while reusing its slot");

    rows.clear();
    column.for_each_batch([&](const auto &batch) {
        require(batch.ids.size() == batch.cells.size, "recycled ID batch has mismatched lengths");
        for (auto position = std::size_t{}; position != batch.cells.size; ++position) {
            const auto value = batch.cells.is_valid(position)
                                   ? std::optional<i64>{batch.cells.values[position]}
                                   : std::nullopt;
            rows.emplace_back(batch.ids[position], value);
        }
    });
    require(rows == std::vector<std::pair<row_id_t, std::optional<i64>>>{{fourth, 40}, {second, 20}},
            "recycled row ID batch did not align with its current value");

    auto churn = NativeColumn<i64>{};
    auto release_churn = util::scope_exit{[&]() noexcept { churn.release(memory); }};
    auto current = churn.add(0, first_time, memory);
    for (auto cycle = std::uint32_t{1}; cycle <= 256; ++cycle) {
        const auto time = first_time + EvaluationTime::duration{cycle};
        require(churn.erase(current, time, memory), "bounded churn could not erase its live row");
        current = churn.add(static_cast<i64>(cycle), time, memory);
        require(churn.size() == 1 && churn.live_slots().extent() == 1,
                "bounded row churn expanded physical slot storage");
        require(churn.id_at(0) == current && churn.cell(current) == static_cast<i64>(cycle),
                "bounded row churn lost row and cell alignment");
        auto batch_rows = std::size_t{};
        churn.for_each_batch([&](const auto &batch) {
            require(batch.ids.size() == batch.cells.size && batch.cells.size == 1 &&
                        batch.ids[0] == current && batch.cells.is_valid(0) &&
                        batch.cells.values[0] == static_cast<i64>(cycle),
                    "bounded row churn batch lost ID and value alignment");
            ++batch_rows;
        });
        require(batch_rows == 1, "bounded row churn did not export exactly one batch");
    }
}

void test_failed_value_insert_rolls_back_reused_slot() {
    using namespace hg;
    using namespace hg::frame;

    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    auto failures = std::size_t{};
    for (auto failure = std::size_t{1};; ++failure) {
        FailingResource resource;
        auto succeeded = false;
        {
            const auto memory = allocator{resource};
            auto frame = NativeFrame<BidOnly>{};
            auto release = util::scope_exit{[&]() noexcept { frame.release(memory); }};
            const auto first = frame.add(BidOnly<Cell>{.price = Cell<double>{std::nullopt}}, first_time, memory);
            const auto second = frame.add(BidOnly<Cell>{.price = Cell<double>{std::nullopt}}, first_time, memory);
            const auto second_time = first_time + EvaluationTime::duration{1};
            require(frame.erase(first, second_time, memory), "reused-slot failure test could not erase a row");

            resource.fail_at = resource.attempts + failure;
            try {
                frame.add(BidOnly<Cell>{.price = Cell<double>{42.0}}, second_time, memory);
                succeeded = true;
            } catch (const std::bad_alloc &) {
                ++failures;
                require(frame.size() == 1 && !frame.contains(first) && frame.contains(second) &&
                            !frame.cell<0>(second) && frame.rows().added().empty() &&
                            frame.rows().removed().contains(first) && frame.changed_columns().contains(0),
                        "failed value insertion corrupted rows or deltas after slot reuse");
            }
        }
        require(resource.allocations == resource.deallocations,
                "reused-slot insertion failure leaked frame storage");
        if (succeeded)
            break;
    }
    require(failures > 0, "reused-slot value insertion did not exercise an allocation failure");
}

void test_frame_scalar_views_and_snapshots() {
    using namespace hg;
    using namespace hg::frame;

    auto columns = Quotes<Column>{.size = Column<i64>{{i64{5}, i64{6}}},
                                  .bid = Column<double>{{10.5, 11.5}},
                                  .ask = Column<double>{{std::nullopt, 12.5}}};
    auto immutable = Frame<Quotes>{std::move(columns)};
    require(immutable.size() == 2, "immutable frame has wrong row count");
    auto immutable_view = FrameView<Quotes>{immutable};
    auto scalar = Scalar<Frame<Quotes>>::from(frame::details::frame_view_scalar_runtime_type<Quotes>(),
                                               std::addressof(immutable_view));
    const auto view = scalar.value();
    require(view.size() == 2 && view.columns().size.cell(1) == 6 && view.columns().bid.cell(0) == 10.5 &&
                !view.columns().ask.cell(0),
            "immutable frame scalar view lost columns, values, or nulls");
    require(&cpp_scalar_type<Frame<Quotes>>() == &cpp_scalar_type<Frame<Quotes>>(),
            "frame schema scalar identity is not canonical");
    require(TypeRegistry::instance().contains(cpp_scalar_type<Frame<Quotes>>()),
            "frame scalar semantic type was not registered");
    const auto &series_type = frame_time_series_type<Quotes>(TimeSeriesGuarantee::ordinary);
    require(&series_type == &frame_time_series_type<Quotes>(TimeSeriesGuarantee::ordinary),
            "frame schema time series identity is not canonical");
    require(TypeRegistry::instance().contains(series_type), "frame time series semantic type was not registered");
    const auto scalar_type_name = cpp_scalar_type<Frame<Quotes>>().format_name();
    require(scalar_type_name == "Frame<Quotes>", "frame scalar type formatted with the wrong name");
    const auto series_type_name = series_type.format_name();
    require(series_type_name == "TSF<Quotes>", "frame time series type formatted with the wrong name");
    require(&frame_time_series_runtime_type<Quotes>(series_type) ==
                &frame_time_series_runtime_type<Quotes>(series_type),
            "frame schema runtime identity is not canonical");

    auto empty = Frame<EmptySchema>{EmptySchema<Column>{}, 4};
    auto empty_view = FrameView<EmptySchema>{empty};
    auto empty_scalar = Scalar<Frame<EmptySchema>>::from(
        frame::details::frame_view_scalar_runtime_type<EmptySchema>(), std::addressof(empty_view));
    require(empty_scalar.value().size() == 4, "zero-column scalar frame lost its row count");

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto native = NativeFrame<Quotes>{};
    auto release = util::scope_exit{[&]() noexcept { native.release(memory); }};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto id = native.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                            .ask = Cell<double>{std::nullopt}},
                              time, memory);
    const auto &native_runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_time_series_runtime_type<Quotes>(series_type));
    auto native_scalar = Scalar<Frame<Quotes>>::from(native_runtime.scalar_runtime_type(),
                                                      std::addressof(native.core()));
    const auto snapshot_time = time + EvaluationTime::duration{1};
    FailingResource failing_memory;
    auto failing_allocator = allocator{failing_memory};
    auto succeeded = false;
    for (auto failure = std::size_t{1};; ++failure) {
        FailingResource attempt_memory;
        auto attempt_allocator = allocator{attempt_memory};
        attempt_memory.fail_at = attempt_memory.attempts + failure;
        try {
            auto owned = ScalarValue<Frame<Quotes>>{native_scalar, attempt_allocator};
            succeeded = true;
        } catch (const std::bad_alloc &) {
            require(attempt_memory.allocations == attempt_memory.deallocations,
                    "failed frame snapshot leaked an allocation");
        }
        require(attempt_memory.allocations == attempt_memory.deallocations,
                "frame snapshot cleanup leaked an allocation");
        if (succeeded)
            break;
    }

    {
        auto stable = ScalarValue<Frame<Quotes>>{native_scalar, failing_allocator};
        auto bid_patch = Quotes<PatchCell>{};
        bid_patch.bid = 99.0;
        native.set(id, bid_patch, snapshot_time, memory);
        require(stable.view().value().columns().bid.cell(0) == 10.5,
                "owning frame scalar changed after native row mutation");
    }
    require(failing_memory.allocations == failing_memory.deallocations, "owning frame snapshot leaked allocations");

    auto snapshot_allocator = allocator{};
    auto nested_snapshot = ScalarValue<List<Frame<Quotes>>>{std::array{native_scalar}, snapshot_allocator};
    const auto nested_bid = nested_snapshot.view()[0].value().columns().bid.cell(0);
    const auto nested_snapshot_time = snapshot_time + EvaluationTime::duration{1};
    native.set(id, Quotes<PatchCell>{.bid = 88.5}, nested_snapshot_time, memory);
    require(nested_snapshot.view()[0].value().columns().bid.cell(0) == nested_bid,
            "frame snapshot in standalone list changed after native row mutation");

    auto retained_snapshot = ScalarValue<Frame<Quotes>>{native_scalar, snapshot_allocator};
    const auto retained_view = retained_snapshot.view().value();
    const auto retained_source = scalar_storage_traits<Frame<Quotes>>::borrow_value(retained_view);
    const auto *retained_owner = frame::details::frame_snapshot_owner(retained_source);
    auto retained_copy = FrameSnapshotStorage{};
    const auto &snapshot_runtime = frame_snapshot_runtime_type(frame_type(frame_schema_type<Quotes>()));
    snapshot_runtime.construct_from_input(std::addressof(retained_copy), retained_source, snapshot_allocator);
    require(retained_owner != nullptr && retained_copy.owner == retained_owner,
            "frame snapshot construction did not retain its existing owner");
    auto *assignment_pool = hg::details::ScalarAllocationPool::create(snapshot_allocator);
    auto release_assignment_pool = util::scope_exit{[&]() noexcept { assignment_pool->release(); }};
    {
        const auto allocation_context = hg::details::ScalarAllocationContext{
            snapshot_allocator, *assignment_pool, std::addressof(retained_copy), 0};
        snapshot_runtime.assign_from_input(std::addressof(retained_copy), retained_source);
    }
    require(retained_copy.owner == retained_owner,
            "frame snapshot self-assignment did not retain its owner before releasing it");
    snapshot_runtime.destroy(std::addressof(retained_copy), snapshot_allocator);

    FailingResource pooled_memory;
    auto pooled_allocator = allocator{pooled_memory};
    auto *allocation_pool = hg::details::ScalarAllocationPool::create(pooled_allocator);
    auto release_allocation_pool = util::scope_exit{[&]() noexcept { allocation_pool->release(); }};
    {
        const auto allocation_context = hg::details::ScalarAllocationContext{
            pooled_allocator, *allocation_pool, std::addressof(native), 0};
        auto pool_allocator = allocation_pool->memory();
        auto context_allocator_snapshot = ScalarValue<Frame<Quotes>>{native_scalar, pooled_allocator};
        auto pool_allocator_snapshot = ScalarValue<Frame<Quotes>>{native_scalar, pool_allocator};
        allocation_pool->release();
        release_allocation_pool.release();
        require(pooled_memory.allocations > pooled_memory.deallocations,
                "frame snapshots did not retain their matching scalar allocation pool");
    }
    require(pooled_memory.allocations == pooled_memory.deallocations,
            "frame snapshots did not release their retained scalar allocation pool");

    require(cpp_scalar_type<Frame<Quotes>>().accepts(cpp_scalar_type<Frame<EmptySchema>>()) == false,
            "frame semantic types with distinct schemas matched");

    const auto &generic_frame_type = frame_type(frame_schema_type<hg::SCHEMA>());
    const auto &concrete_frame_type = frame_type(frame_schema_type<Quotes>());
    const auto generic_frame_name = generic_frame_type.format_name();
    require(generic_frame_name == "Frame<SCHEMA>", "generic frame type formatted with the wrong name");
    auto frame_type_map = TypeMap{};
    require(generic_frame_type.match(concrete_frame_type, frame_type_map),
            "generic frame schema did not capture a concrete schema");
    require(!generic_frame_type.match(frame_type(frame_schema_type<EmptySchema>()), frame_type_map),
            "a repeated frame schema variable matched a different schema");
    require(&generic_frame_type.resolve(frame_type_map) == &concrete_frame_type,
            "generic frame schema did not resolve to the captured schema");

    using GENERIC_FRAME_CELL = ScalarVariable<"FRAME_TEMPLATE_CELL">;
    using GENERIC_FRAME_UNUSED = ScalarVariable<"FRAME_TEMPLATE_UNUSED">;
    const auto template_primary = new_runtime_schema_id();
    const auto generic_template_fields = std::array{
        SchemaField{util::symbol{"value"}, &GENERIC_FRAME_CELL::type()}};
    const auto &generic_template_schema = schema(
        util::symbol{"GenericFrame"},
        TemplateSchemaIdentity{template_primary, {&GENERIC_FRAME_CELL::type(), &GENERIC_FRAME_UNUSED::type()}},
        nullptr, generic_template_fields);
    const auto generic_integer_fields = std::array{SchemaField{util::symbol{"value"}, &int64_type()}};
    const auto &integer_string_schema = schema(
        util::symbol{"GenericFrame"}, TemplateSchemaIdentity{template_primary, {&int64_type(), &string_type()}},
        nullptr, generic_integer_fields);
    const auto &integer_double_schema = schema(
        util::symbol{"GenericFrame"}, TemplateSchemaIdentity{template_primary, {&int64_type(), &double_type()}},
        nullptr, generic_integer_fields);
    const auto &generic_template_frame = frame_type(generic_template_schema);
    const auto &integer_string_frame = frame_type(integer_string_schema);
    const auto &integer_double_frame = frame_type(integer_double_schema);
    auto generic_template_type_map = TypeMap{};
    require(generic_template_frame.match(integer_string_frame, generic_template_type_map),
            "a partial generic frame schema did not match its template specialization");
    require(!generic_template_frame.match(integer_double_frame, generic_template_type_map),
            "a partial generic frame schema ignored a template argument unused by fields");
    require(generic_template_frame.match(integer_string_frame, generic_template_type_map),
            "a failed partial generic frame match changed the captured template arguments");

    const auto anonymous_fields = std::array{SchemaField{util::symbol{"value"}, &cpp_scalar_type<i64>()}};
    const auto &anonymous_schema = hg::anonymous_schema(anonymous_fields);
    require(&anonymous_schema == &hg::anonymous_schema(anonymous_fields),
            "equivalent anonymous schema descriptors were not canonical");
    require(&frame_type(anonymous_schema) == &frame_type(hg::anonymous_schema(anonymous_fields)),
            "frame types over canonical anonymous schemas were not canonical");
    require(&frame_series_type(anonymous_schema, TimeSeriesGuarantee::ordinary) ==
                &frame_series_type(hg::anonymous_schema(anonymous_fields), TimeSeriesGuarantee::ordinary),
            "frame series types over canonical anonymous schemas were not canonical");

    const auto optional_fields = std::array{SchemaField{util::symbol{"optional"}, &cpp_scalar_type<i64>(), true}};
    const auto &optional_schema = hg::anonymous_schema(optional_fields);
    auto optional_frame_rejected = false;
    auto optional_series_rejected = false;
    try {
        static_cast<void>(frame_type(optional_schema));
    } catch (const std::invalid_argument &) {
        optional_frame_rejected = true;
    }
    try {
        static_cast<void>(frame_series_type(optional_schema, TimeSeriesGuarantee::ordinary));
    } catch (const std::invalid_argument &) {
        optional_series_rejected = true;
    }
    require(optional_frame_rejected && optional_series_rejected,
            "frame scalar or time series accepted an optional column field");

    using OPTIONAL_CELL = ScalarVariable<"FRAME_OPTIONAL_CELL">;
    const auto optional_unresolved_fields = std::array{SchemaField{
        util::symbol{"optional_unresolved"}, &cpp_scalar_type<OPTIONAL_CELL>(), true}};
    const auto &optional_unresolved_schema = hg::anonymous_schema(optional_unresolved_fields);
    auto optional_unresolved_frame_rejected = false;
    auto optional_unresolved_series_rejected = false;
    try {
        static_cast<void>(frame_type(optional_unresolved_schema));
    } catch (const std::invalid_argument &) {
        optional_unresolved_frame_rejected = true;
    }
    try {
        static_cast<void>(frame_series_type(optional_unresolved_schema, TimeSeriesGuarantee::ordinary));
    } catch (const std::invalid_argument &) {
        optional_unresolved_series_rejected = true;
    }
    require(optional_unresolved_frame_rejected && optional_unresolved_series_rejected,
            "frame scalar or time series accepted an optional field with an unresolved scalar type");

    const auto non_scalar_fields = std::array{SchemaField{
        util::symbol{"nested"}, &column_time_series_type<i64>(TimeSeriesGuarantee::ordinary), false}};
    const auto &non_scalar_schema = hg::anonymous_schema(non_scalar_fields);
    auto non_scalar_frame_rejected = false;
    auto non_scalar_series_rejected = false;
    try {
        static_cast<void>(frame_type(non_scalar_schema));
    } catch (const std::invalid_argument &) {
        non_scalar_frame_rejected = true;
    }
    try {
        static_cast<void>(frame_series_type(non_scalar_schema, TimeSeriesGuarantee::ordinary));
    } catch (const std::invalid_argument &) {
        non_scalar_series_rejected = true;
    }
    require(non_scalar_frame_rejected && non_scalar_series_rejected,
            "frame scalar or time series accepted a non-scalar field");

    const auto &generic_series_type = frame_series_type(frame_schema_type<hg::SCHEMA>(),
                                                        TimeSeriesGuarantee::ordinary);
    const auto generic_series_name = generic_series_type.format_name();
    require(generic_series_name == "TSF<SCHEMA>", "generic frame time series type formatted with the wrong name");
    auto series_type_map = TypeMap{};
    require(generic_series_type.match(series_type, series_type_map),
            "generic frame series schema did not capture a concrete schema");
    require(&generic_series_type.resolve(series_type_map) == &series_type,
            "generic frame series schema did not resolve to the captured schema");

    const auto &inherited_base_series =
        frame_series_type(frame_schema_type<InheritedFrameBase>(), TimeSeriesGuarantee::ordinary);
    const auto &inherited_derived_series =
        frame_series_type(frame_schema_type<InheritedFrame>(), TimeSeriesGuarantee::ordinary);
    auto inherited_match_map = TypeMap{};
    require(inherited_base_series.match(inherited_derived_series, inherited_match_map),
            "inherited TSF did not match its named base schema");
    auto reverse_inherited_match_map = TypeMap{};
    require(!inherited_derived_series.match(inherited_base_series, reverse_inherited_match_map),
            "inherited TSF accepted its base schema as a derived schema");
    auto unrelated_schema_match_map = TypeMap{};
    require(!inherited_base_series.match(series_type, unrelated_schema_match_map),
            "inherited TSF accepted an unrelated named schema with matching fields");

    const auto integer_fields =
        std::array{SchemaField{util::symbol{"value"}, &cpp_scalar_type<i64>(), false}};
    const auto double_fields =
        std::array{SchemaField{util::symbol{"value"}, &cpp_scalar_type<double>(), false}};
    const auto &integer_schema = hg::anonymous_schema(integer_fields);
    const auto &double_schema = hg::anonymous_schema(double_fields);
    const auto &integer_series = frame_series_type(integer_schema, TimeSeriesGuarantee::ordinary);
    const auto &double_series = frame_series_type(double_schema, TimeSeriesGuarantee::ordinary);
    auto mismatched_cell_type_map = TypeMap{};
    require(!integer_series.match(double_series, mismatched_cell_type_map),
            "TSF matched anonymous schemas with incompatible column cell types");

    const auto &ordinary_series = frame_series_type(frame_schema_type<Quotes>(), TimeSeriesGuarantee::ordinary);
    for (const auto limit : {TimeSeriesGuarantee::final, TimeSeriesGuarantee::const_}) {
        auto rejected_guarantee = false;
        try {
            static_cast<void>(frame_series_type(frame_schema_type<Quotes>(), limit));
        } catch (const std::invalid_argument &) {
            rejected_guarantee = true;
        }
        require(rejected_guarantee, "TSF accepted a nonordinary guarantee");

        const auto &limited = dynamic_cast<const FrameSeriesType &>(
            ordinary_series.with_guarantee_limit(limit));
        require(std::addressof(limited) == std::addressof(ordinary_series),
                "TSF guarantee limit strengthened its canonical ordinary type");
        require(limited.guarantee().value() == TimeSeriesGuarantee::ordinary,
                "TSF guarantee limit changed its ordinary frame guarantee");
        for (auto index = std::size_t{}; index != limited.item_count(); ++index) {
            const auto &column = dynamic_cast<const ColumnSeriesType &>(limited.item_type(index));
            require(column.guarantee().value() == TimeSeriesGuarantee::ordinary,
                    "TSF guarantee limit changed its ordinary child TSC guarantee");
        }
    }

    auto shared_schema_type_map = TypeMap{};
    require(generic_frame_type.match(concrete_frame_type, shared_schema_type_map),
            "generic frame scalar did not capture a shared schema");
    require(generic_series_type.match(series_type, shared_schema_type_map),
            "generic frame time series did not reuse the scalar schema capture");
    require(&generic_series_type.resolve(shared_schema_type_map) == &series_type,
            "generic frame time series resolved to a different schema than the scalar");
    const auto &shared_schema_variable = dynamic_cast<const Variable &>(generic_frame_type.schema_type());
    const auto *captured_schema = shared_schema_type_map.find(shared_schema_variable);
    const auto &mismatched_series_type = frame_series_type(frame_schema_type<EmptySchema>(),
                                                           TimeSeriesGuarantee::ordinary);
    require(!generic_series_type.match(mismatched_series_type, shared_schema_type_map),
            "generic frame time series accepted a different schema in a shared type map");
    require(shared_schema_type_map.find(shared_schema_variable) == captured_schema,
            "a failed time series match changed the shared scalar schema capture");

    const auto &anonymous_series_type = frame_series_type(anonymous_schema, TimeSeriesGuarantee::ordinary);
    auto anonymous_type_map = TypeMap{};
    require(generic_frame_type.match(frame_type(anonymous_schema), anonymous_type_map) &&
                generic_series_type.match(anonymous_series_type, anonymous_type_map),
            "Frame and TSF did not share an anonymous runtime schema capture");
    require(&generic_frame_type.resolve(anonymous_type_map) == &frame_type(anonymous_schema) &&
                &generic_series_type.resolve(anonymous_type_map) == &anonymous_series_type,
            "Frame and TSF did not resolve to the shared anonymous runtime schema");

    const auto &empty_series_type = frame_series_type(frame_schema_type<EmptySchema>(),
                                                      TimeSeriesGuarantee::ordinary);
    require(generic_series_type.item_count() == std::dynamic_extent && empty_series_type.item_count() == 0,
            "unknown frame schema arity was confused with an empty schema");

    constexpr auto FRAME_GUARANTEE = guarantee_variable<"FRAME_SCHEMA_GUARANTEE">;
    const auto guarantee_parameter = hg::details::guarantee_parameter<FRAME_GUARANTEE>();
    const auto &schema_and_guarantee_type = frame_series_type(frame_schema_type<hg::SCHEMA>(), guarantee_parameter);
    auto guarantee_type_map = TypeMap{};
    require(schema_and_guarantee_type.match(series_type, guarantee_type_map),
            "frame series schema and guarantee variables did not match");
    require(&schema_and_guarantee_type.resolve(guarantee_type_map) == &series_type,
            "frame series schema and guarantee variables did not resolve");

    static const auto minimum_deduplicated =
        GuaranteeVariable{util::symbol{"FRAME_SCHEMA_MIN_DEDUPLICATED"}, TimeSeriesGuarantee::deduplicated};
    const auto &constrained_series_type = frame_series_type(
        frame_schema_type<hg::SCHEMA>(), GuaranteeParameter{minimum_deduplicated});
    const auto &schema_variable = dynamic_cast<const Variable &>(constrained_series_type.schema_type());
    auto rollback_type_map = TypeMap{};
    require(!constrained_series_type.match(series_type, rollback_type_map),
            "a frame guarantee variable matched below its minimum guarantee");
    require(rollback_type_map.find(schema_variable) == nullptr,
            "failed frame series matching retained a schema variable mapping");
    require(rollback_type_map.find(minimum_deduplicated) == nullptr,
            "failed frame series matching retained a guarantee variable mapping");
}

void test_runtime_frame_value_factory() {
    using GenericFrame = Frame<hg::SCHEMA>;
    using GenericValue = ScalarValue<GenericFrame>;

    const auto fields = std::array{SchemaField{util::symbol{"value"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields);
    auto source = std::optional<GenericValue>{};
    auto memory_resource = FailingResource{};
    auto memory = allocator{memory_resource};
    {
        auto column = Column<i64>{{11, 22, 33}};
        const auto columns = std::array{ColumnView<>{column.view()}};
        static_assert(std::same_as<decltype(make_frame_value(memory, schema, 3, columns)), GenericValue>);
        source.emplace(make_frame_value(memory, schema, 3, columns));
    }

    const auto view = source->view().value();
    require(view.size() == 3 && view.schema().field_count() == 1 &&
                view.schema().field(0).name == util::symbol{"value"} &&
                view.column("value").view<i64>().cell(0) == 11 &&
                view.column("value").view<i64>().cell(2) == 33,
            "runtime-schema frame value lost its schema, values, or source independence");

    const auto empty_fields = std::array<SchemaField, 0>{};
    const auto &empty_schema = anonymous_schema(empty_fields);
    auto empty = std::optional<GenericValue>{};
    empty.emplace(make_frame_value(memory, empty_schema, 5, std::span<const ColumnView<>>{}));
    require(empty->view().value().size() == 5 && empty->view().value().schema().field_count() == 0,
            "zero-column frame value lost its nonzero row count or schema");

    const auto mixed_fields = std::array{
        SchemaField{util::symbol{"number"}, &cpp_scalar_type<i64>()},
        SchemaField{util::symbol{"price"}, &cpp_scalar_type<double>()},
    };
    const auto &mixed_schema = anonymous_schema(mixed_fields);
    auto numbers = Column<i64>{{11, std::nullopt}};
    auto prices = Column<double>{{std::nullopt, 2.5}};
    const auto mixed_columns = std::array{ColumnView<>{numbers.view()}, ColumnView<>{prices.view()}};
    auto mixed = std::optional<GenericValue>{make_frame_value(memory, mixed_schema, 2, mixed_columns)};
    const auto mixed_view = mixed->view().value();
    require(mixed_view.column("number").cell<i64>(0) == 11 && !mixed_view.column("number").cell<i64>(1) &&
                !mixed_view.column("price").cell<double>(0) && mixed_view.column("price").cell<double>(1) == 2.5,
            "runtime-schema frame factory changed mixed numeric values or nulls");

    const auto rejects_columns = [&](const hg::Schema &target_schema, std::size_t row_count,
                                     std::span<const ColumnView<>> values) {
        try {
            static_cast<void>(make_frame_value(memory, target_schema, row_count, values));
        } catch (const std::invalid_argument &) {
            return true;
        }
        return false;
    };
    const auto wrong_count = std::array{ColumnView<>{numbers.view()}};
    require(rejects_columns(mixed_schema, 2, wrong_count),
            "runtime-schema frame factory accepted a mismatched column count");
    const auto wrong_type = std::array{ColumnView<>{prices.view()}, ColumnView<>{prices.view()}};
    require(rejects_columns(mixed_schema, 2, wrong_type),
            "runtime-schema frame factory accepted a mismatched column type");
    auto short_prices = Column<double>{{2.5}};
    const auto wrong_length = std::array{ColumnView<>{numbers.view()}, ColumnView<>{short_prices.view()}};
    require(rejects_columns(mixed_schema, 2, wrong_length),
            "runtime-schema frame factory accepted columns with different lengths");

    source.reset();
    mixed.reset();
    empty.reset();
    require(memory_resource.allocations == memory_resource.deallocations,
            "runtime-schema frame values did not release successful allocations");

    auto failures = std::size_t{};
    auto succeeded = false;
    for (auto failure = std::size_t{1};; ++failure) {
        auto attempt_resource = FailingResource{};
        auto attempt_memory = allocator{attempt_resource};
        attempt_resource.fail_at = failure;
        try {
            auto column = Column<i64>{{7, 9}};
            const auto columns = std::array{ColumnView<>{column.view()}};
            auto value = make_frame_value(attempt_memory, schema, 2, columns);
            require(value.view().value().column("value").view<i64>().cell(1) == 9,
                    "runtime-schema frame value changed during allocation retry");
            succeeded = true;
        } catch (const std::bad_alloc &) {
            ++failures;
        }
        require(attempt_resource.allocations == attempt_resource.deallocations,
                "runtime-schema frame value factory leaked during allocation failure or success");
        if (succeeded)
            break;
    }
    require(failures > 0, "runtime-schema frame value factory did not exercise allocation rollback");
}

void test_scalar_variable_frame_input() {
    using namespace hg;
    using namespace hg::frame;

    const auto &generic_schema = frame_schema_type<GenericQuote>();
    auto type_map = TypeMap{};
    type_map.set(hg::details::scalar_variable_instance<SCALAR>(), &cpp_scalar_type<double>());
    const auto &schema = dynamic_cast<const hg::Schema &>(generic_schema.resolve(type_map));
    auto column = Column<double>{{12.5}};
    const auto columns = std::array{ColumnView<>{column.view()}};
    auto memory = allocator{};
    auto source = make_frame_value(memory, schema, 1, columns);
    auto erased_source = ScalarValue<>{source};
    auto ticks = std::vector<std::optional<ScalarValue<>>>{};
    ticks.emplace_back(std::in_place, erased_source.view());
    const auto inputs = std::array{hg::GraphRunInput{erased_source.runtime_type(), ticks}};

    const auto read = node([](In<TS<Frame<GenericQuote>>> input, Out<TS<double>> output) {
        const auto value = input.value_view().value();
        const auto bid = value.columns().bid.view<double>();
        require(bid.cell(0) == value.column("bid").view<double>().cell(0),
                "generic frame view field did not expose its resolved cell type");
        try {
            static_cast<void>(value.columns().bid.view<i64>());
            throw std::runtime_error{"generic frame view accepted the wrong cell type"};
        } catch (const std::invalid_argument &) {
        }
        output.set(bid.cell(0).value());
    });
    using namespace hg::literals;
    const auto graph = hg::graph("name"_n = "generic_quote_input", [&](wp<TS<Frame<SCHEMA>>> input) {
        return read(input);
    });
    const auto result = hg::run_graph(graph, std::span<const hg::GraphRunInput>{inputs});

    require(result.equals<double>({12.5}),
            "generic frame input did not read a scalar-variable field by name");
}

void test_inherited_frame_fields_and_views() {
    using namespace hg;
    using namespace hg::frame;
    using Reflection = hg::details::hierarchical_scalar_schema_reflection<InheritedFrame>;

    static_assert(Reflection::field_count == 3);
    static_assert(Reflection::field_name<0>() == "size");
    static_assert(Reflection::field_name<1>() == "bid");
    static_assert(Reflection::field_name<2>() == "ask");
    require(Reflection::field_index("bid") == 1,
            "inherited frame reflection did not preserve the shadowed field's logical position");

    auto immutable = Frame<InheritedFrame>{InheritedFrame<Column>{
        InheritedFrameBase<Column>{Column<i64>{{5, 6}}, Column<double>{{99.0, 100.0}}},
        Column<double>{{12.5, 23.0}}, Column<double>{{std::nullopt, 21.5}}}};
    auto immutable_copy = Frame<InheritedFrame>{immutable};
    auto immutable_view = FrameView<InheritedFrame>{immutable_copy};
    const auto immutable_fields = Reflection::fields(immutable_view.columns());
    require(immutable_view.size() == 2 && std::get<0>(immutable_fields).cell(1) == 6 &&
                std::get<1>(immutable_fields).cell(0) == 12.5 && !std::get<2>(immutable_fields).cell(0),
            "inherited scalar frame construction or copy exposed the hidden base field");

    auto memory = allocator{};
    auto source = NativeFrame<InheritedFrame>{};
    auto source_release = util::scope_exit{[&]() noexcept { source.release(memory); }};

    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto first = source.add(
        InheritedFrame<Cell>{InheritedFrameBase<Cell>{Cell<i64>{5}, Cell<double>{99.0}},
                             Cell<double>{12.5}, Cell<double>{std::nullopt}},
        first_time, memory);
    const auto second = source.add(
        InheritedFrame<Cell>{InheritedFrameBase<Cell>{Cell<i64>{6}, Cell<double>{100.0}},
                             Cell<double>{23.0}, Cell<double>{21.5}},
        first_time, memory);
    require(source.cell<0>(first) == 5 && source.cell<1>(first) == 12.5 && !source.cell<2>(first) &&
                source.cell<0>(second) == 6 && source.cell<1>(second) == 23.0 && source.cell<2>(second) == 21.5,
            "inherited native frame rows lost base, direct, or null cells");

    const auto &series_type = frame_time_series_type<InheritedFrame>(TimeSeriesGuarantee::ordinary);
    const auto &native_runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_time_series_runtime_type<InheritedFrame>(series_type));
    auto scalar = Scalar<Frame<InheritedFrame>>::from(native_runtime.scalar_runtime_type(),
                                                       std::addressof(source.core()));
    auto stable = ScalarValue<Frame<InheritedFrame>>{scalar, memory};
    auto base_scalar = Scalar<Frame<InheritedFrameBase>>::from(native_runtime.scalar_runtime_type(),
                                                                std::addressof(source.core()));
    const auto base_view = base_scalar.value();
    require(base_view.columns().size.cell(0) == 5 && base_view.columns().bid.cell(0) == 12.5 &&
                base_view.schema().field_count() == 3 && !base_view.column("ask").view<double>().cell(0),
            "base scalar view did not expose its declared and retained derived fields");
    auto stable_base = ScalarValue<Frame<InheritedFrameBase>>{base_scalar, memory};

    auto derived_snapshot = ScalarValue<Frame<InheritedFrame>>{scalar, memory};
    const auto derived_snapshot_view = derived_snapshot.view();
    const auto base_annotation = Scalar<Frame<InheritedFrameBase>>::from(derived_snapshot_view);
    auto retained_base_snapshot = ScalarValue<Frame<InheritedFrameBase>>{base_annotation, memory};
    const auto *derived_snapshot_owner =
        frame::details::frame_snapshot_owner(hg::details::scalar_data(derived_snapshot));
    const auto *base_snapshot_owner =
        frame::details::frame_snapshot_owner(hg::details::scalar_data(retained_base_snapshot));
    require(derived_snapshot_owner != nullptr && base_snapshot_owner == derived_snapshot_owner &&
                retained_base_snapshot.view().value().schema().field_count() == 3,
            "base annotation did not retain the derived snapshot owner and schema");

    auto patch = InheritedFrame<PatchCell>{InheritedFrameBase<PatchCell>{PatchCell<i64>{}, PatchCell<double>{99.5}},
                                           PatchCell<double>{std::nullopt}, PatchCell<double>{15.5}};
    const auto second_time = first_time + EvaluationTime::duration{1};
    require(source.set(first, patch, second_time, memory), "inherited native frame rejected a row patch");
    require(source.cell<0>(first) == 5 && !source.cell<1>(first) && source.cell<2>(first) == 15.5 &&
                stable.view().value().columns().bid.cell(0) == 12.5,
            "inherited native frame patch or scalar snapshot used the shadowed base field");
    const auto stable_base_view = stable_base.view().value();
    require(stable_base_view.schema().field_count() == 3 &&
                stable_base_view.columns().bid.cell(0) == 12.5 &&
                !stable_base_view.column("ask").view<double>().cell(0),
            "base scalar copy lost its derived-only column after source mutation");
    require(source.changed_columns().contains(1) && source.changed_columns().contains(2),
            "inherited native frame patch did not publish logical column ordinals");

    auto input = native_frame_input(source);
    auto predicate = [&](row_id_t id) { return source.cell<1>(id).value_or(0.0) > 10.0; };
    const auto predicate_index = input.field_index(util::symbol{"bid"});
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    const auto bid_field = std::array{predicate_index};
    with_runtime_view_storage<InheritedFrame>(memory, [&](auto &filter, const auto &) {
        require(bind_filter(filter, input, all_fields, predicate_index, predicate, second_time, memory),
                "inherited frame filter did not bind its logical predicate field");
        require(!filter.selected_rows.contains(first) && filter.selected_rows.contains(second),
                "inherited frame filter selected rows using the shadowed base field");

        with_runtime_view_storage<BidOnly>(memory, [&](auto &projection, const auto &runtime) {
            require(projection.bind_projection(input, bid_field, second_time, memory),
                    "inherited frame projection did not bind a direct field");
            auto projected = runtime.input_storage(std::addressof(projection));
            require(projected.generic_column(0).template view<double>().cell(1) == 23.0,
                    "inherited frame projection read the wrong direct field");

            const auto third_time = second_time + EvaluationTime::duration{1};
            const auto ask_field = std::array{input.field_index(util::symbol{"ask"})};
            require(projection.bind_projection(input, ask_field, third_time, memory),
                    "inherited frame projection did not rebind to another logical field");
            projected = runtime.input_storage(std::addressof(projection));
            require(projected.generic_column(0).template view<double>().cell(1) == 21.5,
                    "inherited frame projection rebind exposed a hidden base field");
        });

        with_runtime_view_storage<InheritedFrameBase>(memory, [&](auto &base_filter, const auto &runtime) {
            require(bind_filter(base_filter, input, {}, predicate_index, predicate, second_time, memory),
                    "base-schema filter did not map its declared fields to the derived input schema");
            const auto output = runtime.input_storage(std::addressof(base_filter));
            require(output.schema->field_count() == 2 && output.size == 1 &&
                        base_filter.selected_rows.contains(second) && !base_filter.selected_rows.contains(first) &&
                        output.generic_column(1).template view<double>().cell(0) == 23.0,
                    "base-schema filter did not retain its output field count or select the derived bid column");
        });

        const auto third_time = second_time + EvaluationTime::duration{1};
        require(source.erase(second, third_time, memory), "inherited native frame could not remove a row");
        input = native_frame_input(source);
        require(bind_filter(filter, input, all_fields, predicate_index, predicate, third_time, memory) &&
                    filter.removed_rows.contains(second),
                "inherited frame filter did not forward row removal");
    });
}

void test_scalar_frame_time_series_graph() {
    using namespace hg;
    using namespace hg::frame;

    using FrameValue = Frame<Quotes>;
    using Columns = Quotes<Column>;
    const auto first = FrameValue{Columns{.size = Column<i64>{{i64{5}}}, .bid = Column<double>{{10.5}},
                                          .ask = Column<double>{{std::nullopt}}}};
    const auto second = FrameValue{Columns{.size = Column<i64>{{i64{6}}}, .bid = Column<double>{{11.5}},
                                           .ask = Column<double>{{12.5}}}};
    const auto copy = hg::node([](In<TS<FrameValue>> input, Out<TS<FrameValue>> output) {
        const auto value = input.value();
        const auto scalar = Scalar<FrameValue>::from(frame::details::frame_view_scalar_runtime_type<Quotes>(),
                                                      std::addressof(value));
        output.set_value(scalar);
    });
    const auto graph = [&](wp<TS<FrameValue>> input) { return copy(input); };
    const auto result = hg::run_graph(graph, std::vector{first, second});
    require(result.size() == 2 && result[0] && result[1], "TS<Frame> graph lost scalar frame values");
    require(result[0]->view().value().columns().bid.cell(0) == 10.5 &&
                !result[0]->view().value().columns().ask.cell(0) &&
                result[1]->view().value().columns().size.cell(0) == 6,
            "TS<Frame> graph changed the scalar frame data");
}

struct frame_writer_state {
    row_id_t row{no_row};
};

struct borrowed_frame_observation {
    const TimeSeriesRuntimeType *runtime_type{};
    bool zero_copy_source{};
    bool zero_copy_column{};
    bool modified{};
    EvaluationTime last_updated{MIN_DT};
    std::vector<row_id_t> rows;
    std::vector<row_id_t> changed;
    std::vector<row_id_t> size_modified;
    std::vector<row_id_t> bid_modified;
    std::vector<row_id_t> ask_modified;
    std::vector<std::optional<i64>> sizes;
    std::vector<std::optional<double>> bids;
    std::vector<std::optional<double>> asks;
};

struct borrowed_frame_sink {
    In<TSF<Quotes>, optional> input;

    void evaluate() const {
        const auto scalar = input.value_view();
        auto observation = borrowed_frame_observation{
            .runtime_type = std::addressof(input.runtime_type()),
            .zero_copy_source = input.input_data().data() == expected_data &&
                                scalar.data() == expected_data,
            .zero_copy_column = false,
            .modified = input.modified(),
            .last_updated = input.last_updated(),
        };
        auto frame = scalar.value();
        frame.columns().bid.batches([&](const auto &batch) {
            if (batch.values != nullptr && expected_bid_values != nullptr)
                observation.zero_copy_column = batch.values == expected_bid_values;
        });
        input.for_each_row([&](row_id_t id, std::size_t) {
            observation.rows.push_back(id);
            observation.sizes.push_back(input.cell<0>(id));
            observation.bids.push_back(input.cell<1>(id));
            observation.asks.push_back(input.cell<2>(id));
        });
        input.for_each_changed([&](row_id_t id) { observation.changed.push_back(id); });
        input.for_each_modified<0>([&](row_id_t id) { observation.size_modified.push_back(id); });
        input.for_each_modified<1>([&](row_id_t id) { observation.bid_modified.push_back(id); });
        input.for_each_modified<2>([&](row_id_t id) { observation.ask_modified.push_back(id); });
        observations.push_back(std::move(observation));
    }

    inline static const double *expected_bid_values{};
    inline static const void *expected_data{};
    inline static std::vector<borrowed_frame_observation> observations;
};

struct borrowed_frame_runner {
    In<TSF<Quotes>, optional> input;
    In<TSF<Quotes>, optional> source;

    void start(EvaluationContext *context) const {
        auto &parent = context->runtime_graph();
        evaluator = parent.allocation().new_object<RuntimeGraphEvaluator>();
        evaluator->bind_owner(parent, context->node_index());
        child = parent.allocation().new_object<RuntimeGraph>(*compiled_graph, parent.allocation(), *evaluator,
                                                             context->node_index());

        const auto data = input.input_data();
        const auto inputs = std::array{RuntimeGraphInput{std::addressof(data.last_updated_ref()), data.data(),
                                                         std::addressof(data.runtime_type()),
                                                         RuntimeGraphInputChange::unchanged}};
        auto child_context = context->child(*child, inputs.data());
        child->start(child_context, inputs.data());
    }

    void evaluate(EvaluationContext *context) const {
        const auto input_data = input.input_data();
        borrowed_frame_sink::expected_data = input_data.data();
        const auto source_value = source.value_view().value();
        source_value.columns().bid.batches([&](const auto &batch) {
            if (batch.values != nullptr)
                borrowed_frame_sink::expected_bid_values = batch.values;
        });

        auto change = RuntimeGraphInputChange::unchanged;
        if (input.became_invalid())
            change = RuntimeGraphInputChange::invalidation;
        else if (input.became_valid())
            change = RuntimeGraphInputChange::revalidation;
        else if (input.modified())
            change = RuntimeGraphInputChange::update;

        const auto inputs = std::array{RuntimeGraphInput{std::addressof(input_data.last_updated_ref()),
                                                         input_data.data(),
                                                         std::addressof(input_data.runtime_type()), change}};
        auto child_context = context->child(*child, inputs.data());
        child->evaluate(child_context, inputs.data());
    }

    void stop(EvaluationContext *context) const noexcept {
        if (child == nullptr)
            return;

        const auto data = input.input_data();
        const auto inputs = std::array{RuntimeGraphInput{std::addressof(data.last_updated_ref()), data.data(),
                                                         std::addressof(data.runtime_type()),
                                                         RuntimeGraphInputChange::unchanged}};
        auto child_context = context->child(*child, inputs.data());
        child->stop(child_context, inputs.data());
        child->finalize(child_context);
        context->runtime_graph().allocation().delete_object(child);
        child = nullptr;
        context->runtime_graph().allocation().delete_object(evaluator);
        evaluator = nullptr;
    }

    inline static const CompiledGraph *compiled_graph{};
    inline static RuntimeGraphEvaluator *evaluator{};
    inline static RuntimeGraph *child{};
};

CompiledGraph make_borrowed_frame_graph() {
    auto wiring = GraphWiring{};
    const auto input = wiring.borrowed_input(TSF<Quotes>::type());
    const auto sink = node<borrowed_frame_sink>();
    {
        auto context = WiringContext{wiring};
        sink(input);
    }
    wiring.finalize();
    return CompiledGraph{wiring};
}

struct frame_observation {
    bool valid{};
    bool became_valid{};
    bool became_invalid{};
    bool modified{};
    std::size_t size{};
    std::vector<row_id_t> rows;
    std::vector<row_id_t> changed;
    std::vector<row_id_t> removed;
    std::vector<row_id_t> bid_modified;
};

struct column_observation {
    bool valid{};
    bool became_valid{};
    bool became_invalid{};
    bool modified{};
    bool zero_copy{};
    std::size_t size{};
    std::vector<row_id_t> rows;
    std::vector<row_id_t> changed;
    std::vector<row_id_t> removed;
};

struct tsf_writer {
    In<TS<i64>> command;
    State<frame_writer_state> state;
    Out<TSF<Quotes>> output;

    void evaluate() const {
        switch (*command) {
        case 0:
            output.clear();
            return;
        case 1:
            state->row = output.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                                 .ask = Cell<double>{std::nullopt}});
            return;
        case 2: {
            output.set(state->row, RowPatch<Quotes>{.bid = 11.5});
            return;
        }
        case 3: {
            auto patch = Quotes<PatchCell>{};
            patch.ask = 12.5;
            output.set(state->row, patch);
            return;
        }
        case 4:
            output.set(state->row, Quotes<PatchCell>{});
            return;
        case 5:
            require(output.erase(state->row), "TSF writer could not remove its row");
            return;
        case 6:
            output.invalidate();
            return;
        case 7:
            output.clear();
            return;
        case 8: {
            const auto temporary = output.add(Quotes<Cell>{.size = Cell<i64>{8}, .bid = Cell<double>{8.5},
                                                            .ask = Cell<double>{std::nullopt}});
            require(output.erase(temporary), "TSF writer could not erase a new row");
            return;
        }
        default:
            throw std::runtime_error{"unknown TSF test command"};
        }
    }
};

void test_tsf_owned_batch_output() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> bids;
    };
    auto observations = std::vector<observation>{};
    auto row = no_row;
    const auto write = node([&](In<TS<i64>> command, Out<TSF<Quotes>> output) {
        if (*command == 0) {
            row = output.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                          .ask = Cell<double>{11.5}});
            return;
        }
        if (*command == 1) {
            const auto ids = std::array{row, row};
            const auto values = std::array{20.0, 30.0};
            const auto positions = std::array<std::size_t, 2>{1, 0};
            const auto batches = std::array{FrameColumnBatch{
                1, ColumnBatch<double>{0, ids.size(), values.data(), ColumnBatchValidity::all_valid()},
                std::span<const std::size_t>{positions}}};
            output.set_batch(batches, ids);
            return;
        }
        if (*command == 2) {
            const auto ids = std::array{row, row};
            require(output.erase_batch(ids), "owned TSF erase_batch did not remove its row");
            return;
        }
        throw std::runtime_error{"unknown owned TSF batch command"};
    });
    const auto observe = node([&](In<TSF<Quotes>> input) {
        auto result = observation{};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.bids.push_back(input.cell<1>(id));
        });
        observations.push_back(std::move(result));
    });
    const auto graph = [&](wp<TS<i64>> command) { return observe(write(command)); };
    const auto commands = std::array<i64, 3>{0, 1, 2};
    static_cast<void>(run_graph(graph, commands));
    require(observations.size() == commands.size() && observations[0].rows.size() == 1 &&
                observations[0].bids == std::vector<std::optional<double>>{10.5} &&
                observations[1].rows == observations[0].rows &&
                observations[1].bids == std::vector<std::optional<double>>{20.0} &&
                observations[2].rows.empty(),
            "owned TSF batch updates or erasure produced the wrong row values");
}

struct inherited_tsf_writer {
    In<TS<i64>> command;
    State<frame_writer_state> state;
    Out<TSF<InheritedFrame>> output;

    void evaluate() const {
        switch (*command) {
        case 0:
            output.clear();
            return;
        case 1:
            state->row = output.add(InheritedFrame<Cell>{
                InheritedFrameBase<Cell>{Cell<i64>{5}, Cell<double>{99.0}}, Cell<double>{12.5},
                Cell<double>{std::nullopt}});
            return;
        case 2: {
            auto patch = InheritedFrame<PatchCell>{InheritedFrameBase<PatchCell>{PatchCell<i64>{},
                                                                                 PatchCell<double>{99.5}},
                                                        PatchCell<double>{std::nullopt}, PatchCell<double>{15.5}};
            output.set(state->row, patch);
            return;
        }
        case 3:
            require(output.erase(state->row), "inherited TSF writer could not remove its row");
            return;
        default:
            throw std::runtime_error{"unknown inherited TSF test command"};
        }
    }
};

struct runtime_schema_tsf_writer_state {
    row_id_t first{no_row};
    row_id_t second{no_row};
    row_id_t generic{no_row};
    row_id_t generic_partial{no_row};
    row_id_t inherited{no_row};
};

struct runtime_schema_tsf_writer {
    In<TS<Frame<SCHEMA>>> schema_seed;
    In<TS<i64>> command;
    State<runtime_schema_tsf_writer_state> state;
    Out<TSF<SCHEMA>> output;

    void evaluate() const {
        require(output.schema().field_count() == 3 && output.schema().field(0).name == util::symbol{"size"} &&
                    output.schema().field(1).name == util::symbol{"bid"} &&
                    output.schema().field(2).name == util::symbol{"ask"},
                "runtime-schema TSF output did not expose its resolved schema");
        static_cast<void>(schema_seed);

        switch (*command) {
        case 0:
            return;
        case 1: {
            const auto size = i64{5};
            const auto bid = 10.5;
            const auto size_scalar = Scalar<i64>::from(size);
            const auto bid_scalar = Scalar<double>::from(bid);
            const auto row = std::array<std::optional<Scalar<>>, 3>{
                Scalar<>::from(size_scalar), Scalar<>::from(bid_scalar), std::nullopt};
            state->first = output.add(row);
            return;
        }
        case 2: {
            const auto bid = 11.5;
            const auto typed_bid = Scalar<double>::from(bid);
            const auto patch = std::array{
                std::pair{util::symbol{"bid"},
                          std::optional<Scalar<>>{Scalar<>::from(typed_bid)}}};
            output.set(state->first, patch);
            return;
        }
        case 3:
            state->second = output.add(ReorderedQuotes<Cell>{.ask = Cell<double>{21.0}, .size = Cell<i64>{8},
                                                             .bid = Cell<double>{20.5}});
            return;
        case 4:
            output.set(state->second, RowPatch<ReorderedQuotes>{.bid = std::nullopt});
            return;
        case 5: {
            const auto wrong_count = std::array<std::optional<Scalar<>>, 1>{};
            auto rejected = false;
            try {
                static_cast<void>(output.add(wrong_count));
            } catch (const std::invalid_argument &) {
                rejected = true;
            }
            require(rejected, "runtime-schema TSF output accepted a row with the wrong field count");
            return;
        }
        case 6:
            output.set(state->first, std::span<const std::pair<util::symbol, std::optional<Scalar<>>>>{});
            return;
        case 7: {
            const auto patch = std::array{
                std::pair{util::symbol{"bid"}, std::optional<Scalar<>>{}}};
            output.set(state->first, patch);
            return;
        }
        case 8: {
            const auto wrong_size_value = 5.0;
            const auto bid_value = 12.5;
            const auto wrong_size = Scalar<double>::from(wrong_size_value);
            const auto bid = Scalar<double>::from(bid_value);
            const auto wrong_type = std::array<std::optional<Scalar<>>, 3>{
                Scalar<>::from(wrong_size), Scalar<>::from(bid), std::nullopt};
            auto type_rejected = false;
            try {
                static_cast<void>(output.add(wrong_type));
            } catch (const std::invalid_argument &) {
                type_rejected = true;
            }
            auto name_rejected = false;
            try {
                const auto unknown_name = std::array{
                    std::pair{util::symbol{"unknown"}, std::optional<Scalar<>>{}}};
                output.set(state->first, unknown_name);
            } catch (const std::out_of_range &) {
                name_rejected = true;
            }
            auto duplicate_rejected = false;
            try {
                const auto generic_bid = Scalar<>::from(bid);
                const auto duplicate = std::array{
                    std::pair{util::symbol{"bid"}, std::optional<Scalar<>>{generic_bid}},
                    std::pair{util::symbol{"bid"}, std::optional<Scalar<>>{}},
                };
                output.set(state->first, duplicate);
            } catch (const std::invalid_argument &) {
                duplicate_rejected = true;
            }
            require(type_rejected && name_rejected && duplicate_rejected,
                    "runtime-schema TSF output accepted a wrong type, unknown name, or duplicate patch field");
            return;
        }
        case 9:
            static_cast<void>(output.add(RowPatch<Quotes>{.bid = 30.5}));
            return;
        case 10:
            static_cast<void>(output.add(RowPatch<Quotes>{}));
            return;
        case 11: {
            const auto bid = 40.5;
            const auto typed_bid = Scalar<double>::from(bid);
            const auto generic_bid = Scalar<>::from(typed_bid);
            state->generic = output.add(MixedGenericQuote<Cell>{
                .size = Cell<i64>{9}, .bid = Cell<SCALAR>{generic_bid}, .ask = Cell<double>{41.5}});
            return;
        }
        case 12: {
            const auto bid = 42.5;
            const auto typed_bid = Scalar<double>::from(bid);
            const auto generic_bid = Scalar<>::from(typed_bid);
            output.set(state->generic, RowPatch<MixedGenericQuote>{.bid = PatchCell<SCALAR>{generic_bid}});
            return;
        }
        case 13:
            output.set(state->generic, RowPatch<MixedGenericQuote>{.bid = std::nullopt});
            return;
        case 14: {
            const auto bid = 50.5;
            const auto typed_bid = Scalar<double>::from(bid);
            const auto generic_bid = Scalar<>::from(typed_bid);
            state->generic_partial = output.add(RowPatch<MixedGenericQuote>{
                .bid = PatchCell<SCALAR>{generic_bid}});
            return;
        }
        case 15:
            static_cast<void>(output.add(RowPatch<MixedGenericQuote>{}));
            return;
        case 16: {
            const auto wrong_bid = i64{60};
            const auto typed_bid = Scalar<i64>::from(wrong_bid);
            const auto generic_bid = Scalar<>::from(typed_bid);
            auto rejected = false;
            try {
                static_cast<void>(output.add(MixedGenericQuote<Cell>{
                    .size = Cell<i64>{10}, .bid = Cell<SCALAR>{generic_bid}, .ask = Cell<double>{61.5}}));
            } catch (const std::invalid_argument &) {
                rejected = true;
            }
            require(rejected, "runtime-schema TSF writer accepted a generic cell with the wrong runtime type");
            return;
        }
        case 17: {
            const auto bid = 62.5;
            const auto typed_bid = Scalar<double>::from(bid);
            const auto generic_bid = Scalar<>::from(typed_bid);
            auto rejected = false;
            try {
                output.set(state->generic, RowPatch<WrongMixedGenericQuote>{
                    .bid = PatchCell<SCALAR>{generic_bid}});
            } catch (const std::invalid_argument &) {
                rejected = true;
            }
            require(rejected, "generic patch skipped validation of an omitted concrete source field");
            return;
        }
        case 18:
            output.set(state->generic_partial, RowPatch<MixedGenericQuote>{});
            return;
        case 19: {
            const auto bid = 65.5;
            const auto ask = 66.5;
            const auto typed_bid = Scalar<double>::from(bid);
            const auto typed_ask = Scalar<double>::from(ask);
            const auto generic_bid = Scalar<>::from(typed_bid);
            const auto generic_ask = Scalar<>::from(typed_ask);
            auto rejected = false;
            try {
                static_cast<void>(output.add(RepeatedGenericQuote<Cell>{
                    .size = Cell<SCALAR>{std::nullopt}, .bid = Cell<SCALAR>{generic_bid},
                    .ask = Cell<SCALAR>{generic_ask}}));
            } catch (const std::invalid_argument &) {
                rejected = true;
            }
            require(rejected, "repeated generic field variable matched different output field types");
            return;
        }
        case 20: {
            auto rejected = false;
            try {
                output.set(state->generic, RowPatch<ConstrainedGenericQuote>{.ask = PatchCell<double>{70.5}});
            } catch (const std::invalid_argument &) {
                rejected = true;
            }
            require(rejected, "constrained generic field matched an incompatible output field type");
            return;
        }
        case 21: {
            const auto wrong_bid = i64{75};
            const auto typed_bid = Scalar<i64>::from(wrong_bid);
            const auto generic_bid = Scalar<>::from(typed_bid);
            auto rejected = false;
            try {
                output.set(state->generic, RowPatch<MixedGenericQuote>{
                    .size = PatchCell<i64>{100}, .bid = PatchCell<SCALAR>{generic_bid}});
            } catch (const std::invalid_argument &) {
                rejected = true;
            }
            require(rejected, "generic patch accepted a wrong later cell after decoding an earlier valid cell");
            return;
        }
        case 22: {
            const auto bid = 71.5;
            const auto typed_bid = Scalar<double>::from(bid);
            const auto generic_bid = Scalar<>::from(typed_bid);
            state->inherited = output.add(InheritedGenericQuote<Cell>{
                InheritedGenericQuoteBase<Cell>{Cell<i64>{70}, Cell<double>{99.0}},
                Cell<SCALAR>{generic_bid}, Cell<double>{72.5}});
            return;
        }
        case 23: {
            const auto bid = 73.5;
            const auto typed_bid = Scalar<double>::from(bid);
            const auto generic_bid = Scalar<>::from(typed_bid);
            auto patch = InheritedGenericQuote<PatchCell>{
                InheritedGenericQuoteBase<PatchCell>{PatchCell<i64>{}, PatchCell<double>{98.5}},
                PatchCell<SCALAR>{generic_bid}, PatchCell<double>{}};
            output.set(state->inherited, patch);
            return;
        }
        case 24: {
            const auto sizes = std::array<i64, 1>{80};
            const auto bids = std::array<double, 1>{81.5};
            auto ids = std::array<row_id_t, 1>{no_row};
            const auto batches = std::array{
                ColumnBatch<>{0, 1, sizes.data(), 0, sizeof(i64) * 8, ColumnBatchValidity::all_valid()},
                ColumnBatch<>{0, 1, bids.data(), 0, sizeof(double) * 8, ColumnBatchValidity::all_valid()},
                ColumnBatch<>{0, 1, static_cast<const void *>(nullptr), 0, sizeof(double) * 8,
                              ColumnBatchValidity::all_invalid()},
            };
            output.add_batch(batches, ids);
            return;
        }
        default:
            throw std::runtime_error{"unknown runtime-schema TSF test command"};
        }
    }
};

struct tsf_switchable_projection {
    In<TSF<Quotes>> input;
    In<TS<i64>> selection;
    Out<TSF<BidOnly>, view> output;

    void evaluate() const {
        if (*selection == 0)
            output.bind_projection(input, std::array<std::size_t, 1>{1});
        else
            output.bind_projection(input, columns<"ask">());
    }
};

struct filter_writer_state {
    row_id_t first{no_row};
    row_id_t first_identity{no_row};
    row_id_t second{no_row};
};

struct filter_writer {
    In<TS<i64>> command;
    State<filter_writer_state> state;
    Out<TSF<Quotes>> output;

    void evaluate() const {
        switch (*command) {
        case 0:
            output.clear();
            return;
        case 1:
            state->first = output.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                                   .ask = Cell<double>{10.0}});
            state->first_identity = state->first;
            return;
        case 2:
            state->second = output.add(Quotes<Cell>{.size = Cell<i64>{8}, .bid = Cell<double>{20.5},
                                                    .ask = Cell<double>{20.0}});
            return;
        case 3:
            output.set(state->first, Quotes<PatchCell>{.bid = 11.5});
            return;
        case 4:
            output.set(state->first, Quotes<PatchCell>{.size = 3});
            return;
        case 5:
            output.set(state->first, Quotes<PatchCell>{.size = 8});
            return;
        case 6:
            require(output.erase(state->first), "filter writer could not remove its first row");
            return;
        case 7:
            state->first = output.add(Quotes<Cell>{.size = Cell<i64>{9}, .bid = Cell<double>{12.5},
                                                   .ask = Cell<double>{12.0}});
            require(state->first == state->first_identity, "filter writer did not reuse a retired row ID");
            return;
        case 8:
            output.invalidate();
            return;
        case 9:
            output.clear();
            return;
        case 10:
            output.set(state->second, Quotes<PatchCell>{.bid = 14.0});
            return;
        case 11:
            output.set(state->second, Quotes<PatchCell>{.bid = 22.0});
            return;
        case 12:
            static_cast<void>(output.add(Quotes<Cell>{.size = Cell<i64>{10}, .bid = Cell<double>{std::nullopt},
                                                       .ask = Cell<double>{std::nullopt}}));
            return;
        case 13:
            static_cast<void>(output.add(Quotes<Cell>{.size = Cell<i64>{11}, .bid = Cell<double>{30.0},
                                                       .ask = Cell<double>{std::nullopt}}));
            return;
        default:
            throw std::runtime_error{"unknown filter writer command"};
        }
    }
};

std::vector<row_id_t> counted_filter_rows;

void count_filter_predicate(std::span<const row_id_t> ids, const ColumnOperandBatch<i64> &column,
                            const ColumnOperandBatch<i64> &threshold, MutableColumnBatch<bool> output) {
    counted_filter_rows.insert(counted_filter_rows.end(), ids.begin(), ids.end());
    for (auto position = std::size_t{}; position != ids.size(); ++position) {
        const auto valid = column.is_valid(position) && threshold.is_valid(position);
        output.set_valid(position, valid);
        if (valid)
            output.set_value(position, column.value(position) > threshold.value(position));
    }
}

struct wide_column_writer_state {
    std::array<row_id_t, 257> rows{};
};

struct wide_column_writer {
    In<TS<i64>> command;
    State<wide_column_writer_state> state;
    Out<TSF<Quotes>> output;

    void evaluate() const {
        if (*command == 0) {
            for (auto index = std::size_t{}; index != 257; ++index) {
                const auto bid = index == 126 || index == 128 ? Cell<double>{std::nullopt}
                                                               : Cell<double>{static_cast<double>(index * 10)};
                const auto ask = index == 127 || index == 129 ? Cell<double>{std::nullopt}
                                                               : Cell<double>{static_cast<double>(index) + 0.5};
                state->rows[index] = output.add(Quotes<Cell>{.size = Cell<i64>{static_cast<i64>(index)},
                                                             .bid = bid, .ask = ask});
            }
            return;
        }
        if (*command == 1) {
            output.set(state->rows[128], Quotes<PatchCell>{.bid = 1280.0});
            return;
        }
        throw std::runtime_error{"unknown wide column writer command"};
    }
};

void test_double_column_addition_updates_and_nulls() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        bool valid{};
        bool became_valid{};
        bool became_invalid{};
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> values;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
    };

    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSC<double>, optional> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(), .became_valid = input.became_valid(),
                                  .became_invalid = input.became_invalid()};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.values.push_back(input.cell(id));
        });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        return observe(operators::add(select_column<"bid">(frame), select_column<"ask">(frame)), tick);
    };

    const auto commands = std::array<i64, 10>{0, 1, 2, 10, 3, 6, 7, 8, 9, 1};
    const auto ticks = std::array<i64, 10>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    static_cast<void>(hg::run_graph(graph, commands, ticks));

    require(observations.size() == commands.size(), "double column addition observer missed a cycle");
    require(observations[0].valid && observations[0].rows.empty(),
            "double column addition did not materialize an empty row domain");
    require(observations[1].rows == std::vector<row_id_t>{0} &&
                observations[1].values == std::vector<std::optional<double>>{20.5} &&
                observations[1].changed == std::vector<row_id_t>{0},
            "double column addition did not compute the first row");
    require(observations[2].rows == std::vector<row_id_t>{0, 1} &&
                observations[2].values == std::vector<std::optional<double>>{20.5, 40.5} &&
                observations[2].changed == std::vector<row_id_t>{1},
            "double column addition did not compute an added row");
    require(observations[3].values == std::vector<std::optional<double>>{20.5, 34.0} &&
                observations[3].changed == std::vector<row_id_t>{1},
            "double column addition did not propagate a sparse operand update");
    require(observations[4].values == std::vector<std::optional<double>>{21.5, 34.0} &&
                observations[4].changed == std::vector<row_id_t>{0},
            "double column addition did not update the changed row alone");
    require(observations[5].rows == std::vector<row_id_t>{1} &&
                observations[5].removed == std::vector<row_id_t>{0},
            "double column addition did not propagate row removal");
    require(observations[6].rows == std::vector<row_id_t>{0, 1} &&
                observations[6].values == std::vector<std::optional<double>>{24.5, 34.0} &&
                observations[6].changed == std::vector<row_id_t>{0},
            "double column addition did not recompute after row identity reuse");
    require(!observations[7].valid && observations[7].became_invalid,
            "double column addition did not invalidate its output with its inputs");
    require(observations[8].valid && observations[8].became_valid && observations[8].rows.empty(),
            "double column addition did not revalidate its output after an empty source bind");
    require(observations[9].rows == std::vector<row_id_t>{0} &&
                observations[9].values == std::vector<std::optional<double>>{20.5} &&
                observations[9].changed == std::vector<row_id_t>{0},
            "double column addition did not rebuild after revalidation");
}

void test_double_column_addition_crosses_scratch_batch_boundaries() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        std::vector<std::optional<double>> values;
        std::vector<row_id_t> changed;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<wide_column_writer>();
    const auto observe = node([&](In<TSC<double>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{};
        input.for_each_row([&](row_id_t id, std::size_t) { result.values.push_back(input.cell(id)); });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto sum = operators::add(select_column<"bid">(frame), select_column<"ask">(frame));
        return observe(operators::add(sum, sum), tick);
    };

    const auto commands = std::array<i64, 2>{0, 1};
    const auto ticks = std::array<i64, 2>{0, 1};
    static_cast<void>(hg::run_graph(graph, commands, ticks));

    require(observations.size() == commands.size(), "wide column addition observer missed a cycle");
    require(observations[0].values.size() == 257 && observations[0].values[125] == 2751.0 &&
                !observations[0].values[126] && !observations[0].values[127] &&
                !observations[0].values[128] && !observations[0].values[129] &&
                observations[0].values[130] == 2861.0 && observations[0].values[256] == 5633.0,
            "column addition mishandled values or nulls across scratch batch boundaries");
    require(observations[1].values.size() == 257 && observations[1].values[128] == 2817.0 &&
                observations[1].changed == std::vector<row_id_t>{128},
            "column addition did not propagate one sparse update across a scratch batch boundary");
}

void test_double_column_subtraction_order_nulls_and_updates() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        std::array<std::vector<std::optional<double>>, 4> values;
        std::array<std::vector<row_id_t>, 4> changed;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<wide_column_writer>();
    const auto observe = node([&](In<TSC<double>> column_minus_parameter, In<TSC<double>> parameter_minus_column,
                                  In<TSC<double>> constant_minus_column, In<TSC<double>> column_minus_constant,
                                  In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{};
        const auto collect = [&](const auto &input, auto &values, auto &changed) {
            input.for_each_row([&](row_id_t id, std::size_t) { values.push_back(input.cell(id)); });
            input.for_each_changed([&](row_id_t id) { changed.push_back(id); });
        };
        collect(column_minus_parameter, result.values[0], result.changed[0]);
        collect(parameter_minus_column, result.values[1], result.changed[1]);
        collect(constant_minus_column, result.values[2], result.changed[2]);
        collect(column_minus_constant, result.values[3], result.changed[3]);
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<double>> parameter, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto difference = operators::sub(select_column<"bid">(frame), select_column<"ask">(frame));
        return observe(operators::sub(difference, parameter), operators::sub(parameter, difference),
                       operators::sub(3.0, difference), operators::sub(difference, 3.0), tick);
    };

    const auto commands = std::array<std::optional<i64>, 4>{0, 1, std::nullopt, std::nullopt};
    const auto parameters = std::array<std::optional<double>, 4>{2.0, std::nullopt, std::nullopt, 3.0};
    const auto ticks = std::array<i64, 4>{0, 1, 2, 3};
    static_cast<void>(hg::run_graph(graph, commands, parameters, ticks));

    require(observations.size() == commands.size(), "column subtraction observer missed a cycle");
    const auto &initial = observations[0].values;
    require(initial[0].size() == 257 && initial[0][0] == -2.5 && initial[1][0] == 2.5 &&
                initial[2][0] == 3.5 && initial[3][0] == -3.5 && initial[0][130] == 1167.5 &&
                initial[1][130] == -1167.5 && initial[0][256] == 2301.5 && initial[1][256] == -2301.5,
            "column subtraction did not preserve operand order across block boundaries");
    for (auto row = std::size_t{126}; row != 130; ++row)
        for (const auto &values : initial)
            require(!values[row], "column subtraction did not propagate a null operand");

    const auto &sparse = observations[1];
    require(sparse.values[0][128] == 1149.5 && sparse.values[1][128] == -1149.5 &&
                sparse.values[2][128] == -1148.5 && sparse.values[3][128] == 1148.5 &&
                std::ranges::all_of(sparse.changed, [](const auto &rows) {
                    return rows == std::vector<row_id_t>{128};
                }),
            "column subtraction did not update one changed row sparsely");
    require(std::ranges::all_of(observations[2].changed, [](const auto &rows) { return rows.empty(); }),
            "unchanged subtraction inputs published output changes");

    const auto &parameter_update = observations[3];
    require(parameter_update.values[0][0] == -3.5 && parameter_update.values[1][0] == 3.5 &&
                parameter_update.values[0][128] == 1148.5 && parameter_update.values[1][128] == -1148.5 &&
                parameter_update.changed[0].size() == 257 && parameter_update.changed[1].size() == 257 &&
                parameter_update.changed[2].empty() && parameter_update.changed[3].empty(),
            "column subtraction did not recompute broadcast parameter outputs on a parameter tick");
}

void test_double_column_addition_accepts_projected_columns_with_shared_selection() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> values;
        std::vector<row_id_t> changed;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSC<double>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.values.push_back(input.cell(id));
        });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto filtered = filter(frame, col("size") > i64{4});
        const auto projected = project<BidOnly, "bid">(filtered);
        const auto sum = operators::add(select_column<"price">(projected), select_column<"ask">(filtered));
        return observe(operators::add(sum, sum), tick);
    };

    const auto commands = std::array<i64, 4>{0, 1, 2, 3};
    const auto ticks = std::array<i64, 4>{0, 1, 2, 3};
    static_cast<void>(hg::run_graph(graph, commands, ticks));

    require(observations.size() == commands.size() && observations[1].rows == std::vector<row_id_t>{0} &&
                observations[1].values == std::vector<std::optional<double>>{41.0} &&
                observations[2].rows == std::vector<row_id_t>{0, 1} &&
                observations[2].values == std::vector<std::optional<double>>{41.0, 81.0} &&
                observations[3].values == std::vector<std::optional<double>>{43.0, 81.0} &&
                observations[3].changed == std::vector<row_id_t>{0},
            "column addition did not reuse a computed expression over one filtered selection");
}

void test_double_column_addition_rejects_different_domains_and_membership() {
    using namespace hg;
    using namespace hg::frame;

    const auto observe = node([](In<TSC<double>>, In<TS<i64>> tick, Out<TS<i64>> output) { output.set(*tick); });
    const auto first_writer = node<filter_writer>();
    const auto second_writer = node<filter_writer>();
    const auto domain_graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto first = first_writer(command);
        const auto second = second_writer(command);
        return observe(operators::add(select_column<"bid">(first), select_column<"bid">(second)), tick);
    };

    auto domain_rejected = false;
    try {
        static_cast<void>(hg::run_graph(domain_graph, std::array<i64, 1>{1}, std::array<i64, 1>{1}));
    } catch (const std::invalid_argument &) {
        domain_rejected = true;
    }
    require(domain_rejected, "column addition accepted inputs from different row domains");

    const auto write = node<filter_writer>();
    const auto membership_graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto filtered = filter(frame, col("size") > i64{4});
        return observe(operators::add(select_column<"bid">(frame), select_column<"bid">(filtered)), tick);
    };
    auto membership_rejected = false;
    try {
        static_cast<void>(hg::run_graph(membership_graph, std::array<i64, 1>{1}, std::array<i64, 1>{1}));
    } catch (const std::invalid_argument &) {
        membership_rejected = true;
    }
    require(membership_rejected, "column addition accepted a native column and filter with equal contents");

    const auto distinct_filters_write = node<filter_writer>();
    const auto distinct_filters_graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = distinct_filters_write(command);
        const auto first = filter(frame, col("size") > i64{4});
        const auto second = filter(frame, col("size") > i64{3});
        return observe(operators::add(select_column<"bid">(first), select_column<"ask">(second)), tick);
    };
    auto distinct_filters_rejected = false;
    try {
        static_cast<void>(hg::run_graph(distinct_filters_graph, std::array<i64, 1>{1},
                                              std::array<i64, 1>{1}));
    } catch (const std::invalid_argument &) {
        distinct_filters_rejected = true;
    }
    require(distinct_filters_rejected,
            "column addition accepted distinct filters with equal contents");
}

void test_double_column_addition_rejects_mixed_integer_columns() {
    using namespace hg;
    using namespace hg::frame;

    auto rejected = false;
    try {
        auto wiring = GraphWiring{};
        auto context = WiringContext{wiring};
        const auto integer_column = wiring.borrowed_input(TSC<i64>::type());
        const auto double_column = wiring.borrowed_input(TSC<double>::type());
        static_cast<void>(operators::add(integer_column, double_column));
    } catch (const WiringError &) {
        rejected = true;
    }
    require(rejected, "column addition promoted a mixed i64 and double operand pair");
}

void test_double_column_addition_leaves_scalar_addition_to_hg() {
    using namespace hg;

    auto wiring = GraphWiring{};
    auto context = WiringContext{wiring};
    const auto lhs = wiring.borrowed_input(TS<double>::type());
    const auto rhs = wiring.borrowed_input(TS<double>::type());
    const auto result = operators::add(lhs, rhs);

    require(std::addressof(result.type()) == std::addressof(TS<double>::type()),
            "frame column addition claimed an ordinary TS<double> addition");
}

void test_double_column_addition_broadcasts_owned_scalar_values() {
    using namespace hg;

    struct observation {
        std::vector<std::optional<double>> column_plus_scalar;
        std::vector<std::optional<double>> scalar_plus_column;
        std::vector<row_id_t> column_plus_scalar_changed;
        std::vector<row_id_t> scalar_plus_column_changed;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSC<double>> lhs, In<TSC<double>> rhs, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto result = observation{};
        lhs.for_each_row([&](row_id_t id, std::size_t) { result.column_plus_scalar.push_back(lhs.cell(id)); });
        rhs.for_each_row([&](row_id_t id, std::size_t) { result.scalar_plus_column.push_back(rhs.cell(id)); });
        lhs.for_each_changed([&](row_id_t id) { result.column_plus_scalar_changed.push_back(id); });
        rhs.for_each_changed([&](row_id_t id) { result.scalar_plus_column_changed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto column = select_column<"bid">(frame);
        return observe(operators::add(column, 2.0), operators::add(2.0, column), tick);
    };

    const auto commands = std::array<i64, 3>{1, 2, 10};
    const auto ticks = std::array<i64, 3>{0, 1, 2};
    static_cast<void>(hg::run_graph(graph, commands, ticks));

    require(observations.size() == commands.size(), "scalar column addition observer missed a cycle");
    require(observations[0].column_plus_scalar == std::vector<std::optional<double>>{12.5} &&
                observations[0].scalar_plus_column == std::vector<std::optional<double>>{12.5},
            "column scalar addition did not retain a temporary scalar value");
    require(observations[1].column_plus_scalar == std::vector<std::optional<double>>{12.5, 22.5} &&
                observations[1].scalar_plus_column == std::vector<std::optional<double>>{12.5, 22.5} &&
                observations[1].column_plus_scalar_changed == std::vector<row_id_t>{1} &&
                observations[1].scalar_plus_column_changed == std::vector<row_id_t>{1},
            "column scalar addition did not sparsely update a new row");
    require(observations[2].column_plus_scalar == std::vector<std::optional<double>>{12.5, 16.0} &&
                observations[2].scalar_plus_column == std::vector<std::optional<double>>{12.5, 16.0} &&
                observations[2].column_plus_scalar_changed == std::vector<row_id_t>{1} &&
                observations[2].scalar_plus_column_changed == std::vector<row_id_t>{1},
            "column scalar addition did not update a modified row");
}

void test_double_column_addition_parameter_updates_recompute_rows() {
    using namespace hg;

    struct observation {
        std::vector<std::optional<double>> values;
        std::vector<row_id_t> changed;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSC<double>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{};
        input.for_each_row([&](row_id_t id, std::size_t) { result.values.push_back(input.cell(id)); });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<double>> parameter, wp<TS<i64>> tick) {
        const auto frame = write(command);
        return observe(operators::add(select_column<"bid">(frame), parameter), tick);
    };

    const auto commands = std::array<std::optional<i64>, 5>{1, 2, std::nullopt, 10, std::nullopt};
    const auto parameters = std::array<std::optional<double>, 5>{2.0, std::nullopt, 5.0, 7.0, std::nullopt};
    const auto ticks = std::array<i64, 5>{0, 1, 2, 3, 4};
    static_cast<void>(hg::run_graph(graph, commands, parameters, ticks));

    require(observations.size() == commands.size(), "parameterized column addition observer missed a cycle");
    require(observations[0].values == std::vector<std::optional<double>>{12.5} &&
                observations[0].changed == std::vector<row_id_t>{0},
            "parameterized column addition did not compute the first row");
    require(observations[1].values == std::vector<std::optional<double>>{12.5, 22.5} &&
                observations[1].changed == std::vector<row_id_t>{1},
            "column-only update did not recompute only the added row");
    require(observations[2].values == std::vector<std::optional<double>>{15.5, 25.5} &&
                observations[2].changed == std::vector<row_id_t>{0, 1},
            "parameter-only update did not recompute every visible row");
    require(observations[3].values == std::vector<std::optional<double>>{17.5, 21.0} &&
                observations[3].changed == std::vector<row_id_t>{0, 1},
            "simultaneous parameter and column updates did not recompute every visible row");
    require(observations[4].values == std::vector<std::optional<double>>{17.5, 21.0} &&
                observations[4].changed.empty(),
            "an unchanged parameter and column set produced output changes");
}

struct invalidating_double_source {
    In<TS<double>> value;
    In<TS<bool>> invalidate;
    Out<TS<double>> output;

    void evaluate() const {
        if (*invalidate) {
            output.invalidate();
            return;
        }
        output.copy(value);
    }
};

void test_double_column_addition_parameter_invalidation_and_revalidation() {
    using namespace hg;

    struct observation {
        bool valid{};
        bool became_valid{};
        bool became_invalid{};
        std::vector<std::optional<double>> values;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto parameter_source = node<invalidating_double_source>();
    const auto observe = node([&](In<TSC<double>, optional> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(), .became_valid = input.became_valid(),
                                  .became_invalid = input.became_invalid()};
        input.for_each_row([&](row_id_t id, std::size_t) { result.values.push_back(input.cell(id)); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<double>> value, wp<TS<bool>> invalidate,
                           wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto parameter = parameter_source(value, invalidate);
        const auto stable_parameter = operators::const_(10.0).as<TS<double>>();
        const auto first_sum = operators::add(select_column<"bid">(frame), parameter);
        return observe(operators::add(first_sum, stable_parameter), tick);
    };

    const auto commands = std::array<std::optional<i64>, 4>{1, std::nullopt, std::nullopt, std::nullopt};
    const auto values = std::array<double, 4>{2.0, 3.0, 3.0, 4.0};
    const auto invalidations = std::array<bool, 4>{false, true, false, false};
    const auto ticks = std::array<i64, 4>{0, 1, 2, 3};
    static_cast<void>(hg::run_graph(graph, commands, values, invalidations, ticks));

    require(observations.size() == commands.size(), "parameter validity observer missed a cycle");
    require(observations[0].valid && observations[0].values == std::vector<std::optional<double>>{22.5},
            "parameterized column addition did not become valid with two scalar inputs");
    require(!observations[1].valid && observations[1].became_invalid,
            "parameter invalidation did not invalidate column addition output");
    require(observations[2].valid && observations[2].became_valid &&
                observations[2].values == std::vector<std::optional<double>>{23.5},
            "parameter revalidation did not rebuild column addition output");
    require(observations[3].valid && observations[3].values == std::vector<std::optional<double>>{24.5},
            "column addition did not update after parameter revalidation");
}

void test_double_column_addition_deduplicates_repeated_parameter_inputs() {
    using namespace hg;

    const auto consume = node([](In<TSC<double>>) {});
    const auto frame_source = node([](Out<TSF<Quotes>> output) {
        static_cast<void>(output.add(Quotes<Cell>{.size = Cell<i64>{1}, .bid = Cell<double>{10.0},
                                                  .ask = Cell<double>{std::nullopt}}));
    });
    const auto parameter_source = node([](Out<TS<double>> output) { output.set(2.0); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        const auto column = select_column<"bid">(frame_source());
        const auto parameter = parameter_source();
        const auto first = operators::add(column, parameter);
        consume(operators::add(first, parameter));
    }
    wiring.finalize();

    auto parameter_snapshot_size = std::size_t{};
    for (const auto &candidate : wiring.nodes()) {
        const auto &signature = candidate.signature();
        if (signature.parameters.size() != 1 || signature.parameters[0].name.text() != "parameters" ||
            signature.output == nullptr)
            continue;
        const auto *bundle = type_cast<TimeSeriesBundleType>(signature.parameters[0].type);
        if (bundle != nullptr)
            parameter_snapshot_size = bundle->item_count();
    }
    require(parameter_snapshot_size == 1, "repeated scalar expression inputs were not deduplicated");
}

void test_bound_column_expression_owns_captures_and_binds_parameters() {
    using namespace hg;
    using namespace hg::literals;

    struct observation {
        std::vector<std::optional<double>> named_parameter;
        std::vector<std::optional<double>> captured_time_series;
        std::vector<std::optional<double>> captured_scalar;
        std::vector<std::optional<double>> captured_time_series_minus_parameter;
        std::vector<std::optional<double>> captured_parameter_minus_time_series;
        std::vector<std::optional<double>> captured_scalar_minus_column;
        std::vector<std::optional<double>> captured_column_minus_scalar;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSC<double>> named, In<TSC<double>> captured_series,
                                  In<TSC<double>> captured_scalar,
                                  In<TSC<double>> captured_time_series_minus_parameter,
                                  In<TSC<double>> captured_parameter_minus_time_series,
                                  In<TSC<double>> captured_scalar_minus_column,
                                  In<TSC<double>> captured_column_minus_scalar, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto result = observation{};
        named.for_each_row([&](row_id_t id, std::size_t) { result.named_parameter.push_back(named.cell(id)); });
        captured_series.for_each_row(
            [&](row_id_t id, std::size_t) { result.captured_time_series.push_back(captured_series.cell(id)); });
        captured_scalar.for_each_row(
            [&](row_id_t id, std::size_t) { result.captured_scalar.push_back(captured_scalar.cell(id)); });
        captured_time_series_minus_parameter.for_each_row([&](row_id_t id, std::size_t) {
            result.captured_time_series_minus_parameter.push_back(captured_time_series_minus_parameter.cell(id));
        });
        captured_parameter_minus_time_series.for_each_row([&](row_id_t id, std::size_t) {
            result.captured_parameter_minus_time_series.push_back(captured_parameter_minus_time_series.cell(id));
        });
        captured_scalar_minus_column.for_each_row([&](row_id_t id, std::size_t) {
            result.captured_scalar_minus_column.push_back(captured_scalar_minus_column.cell(id));
        });
        captured_column_minus_scalar.for_each_row([&](row_id_t id, std::size_t) {
            result.captured_column_minus_scalar.push_back(captured_column_minus_scalar.cell(id));
        });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<double>> parameter, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto named = wp<TSC<double>>{
            bind_expression(frame, col("bid") + param("offset"), "offset"_n = parameter)};
        const auto direct_capture = wp<TSC<double>>{bind_expression(frame, col("ask") + parameter)};
        const auto scalar_capture = [&] {
            const auto scalar = ScalarValue<double>{3.0};
            return col("bid") + col("ask") - col("ask") + capture(scalar);
        }();
        const auto captured_scalar = wp<TSC<double>>{bind_expression(frame, scalar_capture)};
        const auto time_series_minus_parameter =
            wp<TSC<double>>{bind_expression(frame, col("ask") - parameter)};
        const auto parameter_minus_time_series =
            wp<TSC<double>>{bind_expression(frame, parameter - col("ask"))};
        const auto scalar_minus_column = wp<TSC<double>>{bind_expression(frame, 20.0 - col("ask"))};
        const auto column_minus_scalar = wp<TSC<double>>{bind_expression(frame, col("ask") - 3.0)};
        return observe(named, direct_capture, captured_scalar, time_series_minus_parameter,
                       parameter_minus_time_series, scalar_minus_column, column_minus_scalar, tick);
    };

    const auto commands = std::array<std::optional<i64>, 3>{1, 2, std::nullopt};
    const auto parameters = std::array<std::optional<double>, 3>{2.0, std::nullopt, 5.0};
    const auto ticks = std::array<i64, 3>{0, 1, 2};
    static_cast<void>(hg::run_graph(graph, commands, parameters, ticks));

    require(observations.size() == commands.size(), "bound column expression observer missed a cycle");
    require(observations[0].named_parameter == std::vector<std::optional<double>>{12.5} &&
                observations[0].captured_time_series == std::vector<std::optional<double>>{12.0} &&
                observations[0].captured_scalar == std::vector<std::optional<double>>{13.5} &&
                observations[0].captured_time_series_minus_parameter == std::vector<std::optional<double>>{8.0} &&
                observations[0].captured_parameter_minus_time_series == std::vector<std::optional<double>>{-8.0} &&
                observations[0].captured_scalar_minus_column == std::vector<std::optional<double>>{10.0} &&
                observations[0].captured_column_minus_scalar == std::vector<std::optional<double>>{7.0},
            "bound column expression did not read its parameter and owned captures");
    require(observations[1].named_parameter == std::vector<std::optional<double>>{12.5, 22.5} &&
                observations[1].captured_time_series == std::vector<std::optional<double>>{12.0, 22.0} &&
                observations[1].captured_scalar == std::vector<std::optional<double>>{13.5, 23.5} &&
                observations[1].captured_time_series_minus_parameter == std::vector<std::optional<double>>{8.0, 18.0} &&
                observations[1].captured_parameter_minus_time_series ==
                    std::vector<std::optional<double>>{-8.0, -18.0} &&
                observations[1].captured_scalar_minus_column == std::vector<std::optional<double>>{10.0, 0.0} &&
                observations[1].captured_column_minus_scalar == std::vector<std::optional<double>>{7.0, 17.0},
            "bound column expression did not update captured inputs for an added row");
    require(observations[2].named_parameter == std::vector<std::optional<double>>{15.5, 25.5} &&
                observations[2].captured_time_series == std::vector<std::optional<double>>{15.0, 25.0} &&
                observations[2].captured_scalar == std::vector<std::optional<double>>{13.5, 23.5} &&
                observations[2].captured_time_series_minus_parameter ==
                    std::vector<std::optional<double>>{5.0, 15.0} &&
                observations[2].captured_parameter_minus_time_series ==
                    std::vector<std::optional<double>>{-5.0, -15.0} &&
                observations[2].captured_scalar_minus_column == std::vector<std::optional<double>>{10.0, 0.0} &&
                observations[2].captured_column_minus_scalar == std::vector<std::optional<double>>{7.0, 17.0},
            "bound column expression did not recompute named parameters or retain a temporary scalar capture");
}

std::size_t counted_column_expression_calls{};
std::size_t counted_column_expression_rows{};
std::size_t double_column_materializer_rows{};
std::size_t mixed_i64_parameter_calls{};
std::size_t mixed_double_parameter_calls{};

void add_i64_parameter_to_double(std::span<const row_id_t> ids, const ColumnOperandBatch<i64> &column,
                                 const ColumnOperandBatch<i64> &parameter,
                                 MutableColumnBatch<double> output) {
    ++mixed_i64_parameter_calls;
    for (auto row = std::size_t{}; row != ids.size(); ++row) {
        const auto valid = column.is_valid(row) && parameter.is_valid(row);
        output.set_valid(row, valid);
        if (valid)
            output.values[row] = static_cast<double>(column.value(row) + parameter.value(row));
    }
}

void add_double_parameter(std::span<const row_id_t> ids, const ColumnOperandBatch<double> &column,
                          const ColumnOperandBatch<double> &parameter, MutableColumnBatch<double> output) {
    ++mixed_double_parameter_calls;
    for (auto row = std::size_t{}; row != ids.size(); ++row) {
        const auto valid = column.is_valid(row) && parameter.is_valid(row);
        output.set_valid(row, valid);
        if (valid)
            output.values[row] = column.value(row) + parameter.value(row);
    }
}

void test_mixed_column_expression_fuses_and_collects_parameters() {
    using namespace hg;

    register_column_block_function<double, i64, i64>();
    register_column_block_function<double, double, double>();

    auto observations = std::vector<std::vector<std::optional<double>>>{};
    const auto write = node<filter_writer>();
    const auto make_result = [](auto frame, auto integer_parameter, auto double_parameter) {
        const auto integer_expression = make_column_expression(
            ColumnBlockFunction<double, i64, i64>{&add_i64_parameter_to_double},
            select_column<"size">(frame), integer_parameter);
        const auto double_expression = make_column_expression(
            ColumnBlockFunction<double, double, double>{&add_double_parameter},
            select_column<"bid">(frame), double_parameter);
        return operators::add(integer_expression, double_expression);
    };
    const auto observe = node([&](In<TSC<double>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto values = std::vector<std::optional<double>>{};
        input.for_each_row([&](row_id_t id, std::size_t) { values.push_back(input.cell(id)); });
        observations.push_back(std::move(values));
        output.set(*tick);
    });
    const auto command_source = node([](Out<TS<i64>>) {});
    const auto integer_source = node([](Out<TS<i64>>) {});
    const auto double_source = node([](Out<TS<double>>) {});
    const auto consume = node([](In<TSC<double>>) {});

    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        const auto frame = write(command_source());
        consume(make_result(frame, integer_source(), double_source()));
    }
    wiring.finalize();
    const auto &nodes = wiring.nodes();
    const auto expression_nodes = static_cast<std::size_t>(std::ranges::count_if(
        nodes, [](const auto &candidate) {
            const auto &signature = candidate.signature();
            return signature.parameters.size() == 3 && signature.parameters[0].name.text() == "expression" &&
                   signature.parameters[1].name.text() == "columns" &&
                   signature.parameters[2].name.text() == "parameters" && signature.output != nullptr &&
                   signature.output == std::addressof(TSC<double>::type());
        }));
    require(expression_nodes == 1, "mixed column expression did not fuse into one expression computation");

    auto parameter_collectors = std::size_t{};
    for (const auto &candidate : nodes) {
        const auto &signature = candidate.signature();
        if (signature.parameters.size() != 1 || signature.parameters[0].name.text() != "parameters" ||
            signature.output == nullptr)
            continue;
        const auto *output_type = type_cast<TimeSeriesType>(signature.output);
        if (output_type == nullptr)
            continue;
        const auto *value = dynamic_cast<const TimeSeriesValueType *>(
            std::addressof(output_type->dereferenced_type()));
        if (value == nullptr)
            continue;
        const auto *bundle = dynamic_cast<const ResolvedHierarchicalScalarType *>(
            std::addressof(value->value_type()));
        if (bundle == nullptr)
            continue;
        ++parameter_collectors;
        require(bundle->field_count() == 2 && bundle->field(0).type == std::addressof(cpp_scalar_type<i64>()) &&
                    bundle->field(1).type == std::addressof(cpp_scalar_type<double>()),
                "mixed column expression collector did not preserve both parameter types in one snapshot");
    }
    require(parameter_collectors == 1,
            "mixed column expression did not use one heterogeneous parameter collector");

    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> integer_parameter, wp<TS<double>> double_parameter,
                           wp<TS<i64>> tick) {
        const auto frame = write(command);
        return observe(make_result(frame, integer_parameter, double_parameter), tick);
    };

    mixed_i64_parameter_calls = 0;
    mixed_double_parameter_calls = 0;
    const auto commands = std::array<i64, 1>{1};
    const auto integer_parameters = std::array<i64, 1>{7};
    const auto double_parameters = std::array{0.5};
    const auto ticks = std::array<i64, 1>{0};
    static_cast<void>(hg::run_graph(graph, commands, integer_parameters, double_parameters, ticks));

    require(observations == std::vector<std::vector<std::optional<double>>>{{23.0}} &&
                mixed_i64_parameter_calls == 1 && mixed_double_parameter_calls == 1,
            "fused mixed column expression did not evaluate both typed parameters on their shared row domain");
}

void count_column_expression(std::span<const row_id_t> ids, const ColumnOperandBatch<double> &lhs,
                             const ColumnOperandBatch<double> &rhs, MutableColumnBatch<double> output) {
    ++counted_column_expression_calls;
    counted_column_expression_rows += ids.size();
    for (auto row = std::size_t{}; row != ids.size(); ++row) {
        const auto valid = lhs.is_valid(row) && rhs.is_valid(row);
        output.set_valid(row, valid);
        if (valid)
            output.values[row] = lhs.value(row) + rhs.value(row);
    }
}

struct double_column_materializer {
    In<TSC<double>> lhs;
    In<TSC<double>> rhs;
    Out<TSC<double>, computed<>> output;

    void evaluate() const {
        static_cast<void>(output.bind(lhs));
        lhs.for_each_row([&](row_id_t id, std::size_t) {
            ++double_column_materializer_rows;
            const auto left = lhs.cell(id);
            const auto right = rhs.cell(id);
            output.set(id, left && right ? std::optional<double>{*left + *right} : std::nullopt);
        });
    }
};

void test_double_column_addition_reuses_expression_and_sparse_rows() {
    using namespace hg;
    using namespace hg::literals;
    using namespace hg::frame;

    using Expression = TSB<BinaryColumnExpression<TSC<double>, TSC<double>, double>::template schema>;

    const auto deferred_add = graph("name"_n = "test_counted_column_add", [](wp<TSC<double>> lhs,
                                                                              wp<TSC<double>> rhs) {
        auto &wiring = WiringContext::current().wiring();
        auto result = wiring.create_wp<TSC<double>>(lhs, rhs);
        result.materialisation_option<Expression>([](wp<TSC<double>> left, wp<TSC<double>> right) {
            return bundle<Expression>(
                "lhs"_n = left,
                "rhs"_n = right,
                "compute"_n = operators::const_(
                                 ScalarValue<ColumnBlockFunction<double, double, double>>{
                                     ColumnBlockFunction<double, double, double>{&count_column_expression}})
                                 .as<TS<ColumnBlockFunction<double, double, double>, TimeSeriesGuarantee::const_>>());
        }, 0.0);
        return result;
    });

    struct observation {
        std::vector<std::optional<double>> values;
        std::size_t callback_calls{};
        std::size_t callback_rows{};
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSC<double>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{.callback_calls = counted_column_expression_calls,
                                  .callback_rows = counted_column_expression_rows};
        input.for_each_row([&](row_id_t id, std::size_t) { result.values.push_back(input.cell(id)); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto expression = deferred_add(select_column<"bid">(frame), select_column<"ask">(frame));
        const auto selected = WiringContext::current().wiring().materialisation_form(expression, Expression::type());
        const auto expression_bundle = wp<Expression>{selected};
        return observe(operators::add(expression_bundle, expression_bundle), tick);
    };

    counted_column_expression_calls = 0;
    counted_column_expression_rows = 0;
    double_column_materializer_rows = 0;
    const auto commands = std::array<i64, 4>{0, 1, 2, 10};
    const auto ticks = std::array<i64, 4>{0, 1, 2, 3};
    static_cast<void>(hg::run_graph(graph, commands, ticks));

    require(observations.size() == commands.size(), "column expression observer missed a cycle");
    require(observations[0].callback_calls == 0 && observations[0].callback_rows == 0,
            "column expression evaluated an empty row set");
    require(observations[1].values == std::vector<std::optional<double>>{41.0} &&
                observations[1].callback_calls == 1 && observations[1].callback_rows == 1,
            "column addition did not evaluate one shared expression row once");
    require(observations[2].values == std::vector<std::optional<double>>{41.0, 81.0} &&
                observations[2].callback_calls == 2 && observations[2].callback_rows == 2,
            "column addition did not evaluate only the added expression row");
    require(observations[3].values == std::vector<std::optional<double>>{41.0, 68.0} &&
                observations[3].callback_calls == 3 && observations[3].callback_rows == 3,
            "column addition did not evaluate only the modified expression row");
}

void test_double_column_addition_reuses_forced_materialisation_form() {
    using namespace hg;
    using namespace hg::literals;
    using namespace hg::frame;

    using Expression = TSB<BinaryColumnExpression<TSC<double>, TSC<double>, double>::template schema>;

    const auto concrete_materializer = node<double_column_materializer>();
    const auto deferred_add = graph("name"_n = "test_forced_counted_column_add",
                                    [&concrete_materializer](wp<TSC<double>> lhs, wp<TSC<double>> rhs) {
        auto &wiring = WiringContext::current().wiring();
        auto result = wiring.create_wp<TSC<double>>(lhs, rhs);
        result.materialisation_option<Expression>([](wp<TSC<double>> left, wp<TSC<double>> right) {
            return bundle<Expression>(
                "lhs"_n = left,
                "rhs"_n = right,
                "compute"_n = operators::const_(
                                 ScalarValue<ColumnBlockFunction<double, double, double>>{
                                     ColumnBlockFunction<double, double, double>{&count_column_expression}})
                                 .as<TS<ColumnBlockFunction<double, double, double>, TimeSeriesGuarantee::const_>>());
        }, 0.0);
        result.materialisation_option<TSC<double>>([&concrete_materializer](wp<TSC<double>> left,
                                                                            wp<TSC<double>> right) {
            return concrete_materializer(left, right);
        }, 1.0);
        return result;
    });

    const auto force_concrete = node([](In<TSC<double>>) {});
    struct observation {
        std::vector<std::optional<double>> values;
        std::size_t callback_calls{};
        std::size_t callback_rows{};
        std::size_t materializer_rows{};
    };
    auto observations = std::vector<observation>{};
    const auto observe = node([&](In<TSC<double>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{.callback_calls = counted_column_expression_calls,
                                  .callback_rows = counted_column_expression_rows,
                                  .materializer_rows = double_column_materializer_rows};
        input.for_each_row([&](row_id_t id, std::size_t) { result.values.push_back(input.cell(id)); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto write = node<filter_writer>();
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto expression = deferred_add(select_column<"bid">(frame), select_column<"ask">(frame));
        const auto selected = WiringContext::current().wiring().materialisation_form(expression, Expression::type());
        const auto expression_bundle = wp<Expression>{selected};
        const auto result = operators::add(operators::add(expression_bundle, expression_bundle),
                                           select_column<"bid">(frame));
        force_concrete(expression);
        return observe(result, tick);
    };

    counted_column_expression_calls = 0;
    counted_column_expression_rows = 0;
    double_column_materializer_rows = 0;
    const auto commands = std::array<i64, 4>{0, 1, 2, 10};
    const auto ticks = std::array<i64, 4>{0, 1, 2, 3};
    static_cast<void>(hg::run_graph(graph, commands, ticks));

    require(observations.size() == commands.size(), "forced materialisation observer missed a cycle");
    require(observations[0].values.empty() && observations[0].callback_calls == 0 &&
                observations[0].callback_rows == 0,
            "forced materialisation evaluated an empty row set");
    require(observations[1].values == std::vector<std::optional<double>>{51.5} &&
                observations[1].callback_calls == 0 && observations[1].callback_rows == 0 &&
                observations[1].materializer_rows == 1,
            "selected expression form repeated its forced concrete materialisation");
    require(observations[2].values == std::vector<std::optional<double>>{51.5, 101.5} &&
                observations[2].callback_calls == 0 && observations[2].callback_rows == 0 &&
                observations[2].materializer_rows == 3,
            "selected expression form repeated its forced concrete materialisation for an added row");
    require(observations[3].values == std::vector<std::optional<double>>{51.5, 82.0} &&
                observations[3].callback_calls == 0 && observations[3].callback_rows == 0 &&
                observations[3].materializer_rows == 5,
            "selected expression form repeated its forced concrete materialisation for a changed row");
}

void test_double_column_arithmetic_fusion_and_forced_materialization() {
    using namespace hg;
    using namespace hg::literals;
    using namespace hg::frame;

    const auto source = node([](Out<TSF<Quotes>>) {});
    const auto consume = node([](In<TSC<double>>) {});
    const auto count_expression_nodes = [&](auto build) {
        auto wiring = GraphWiring{};
        {
            auto context = WiringContext{wiring};
            const auto frame = source();
            const auto bid = select_column<"bid">(frame);
            const auto ask = select_column<"ask">(frame);
            const auto middle = operators::add(bid, ask);
            build(middle, bid);
        }
        wiring.finalize();
        const auto nodes = wiring.nodes();
        const auto parameter_inputs = static_cast<std::size_t>(std::ranges::count_if(
            nodes, [](const auto &candidate) {
                const auto &signature = candidate.signature();
                return std::ranges::any_of(signature.parameters, [](const auto &parameter) {
                    return parameter.name.text() == "parameters";
                });
            }));
        require(parameter_inputs != 0, "column expression topology did not expose its parameter input");
        const auto parameter_updates = static_cast<std::size_t>(std::ranges::count_if(
            nodes, [](const auto &candidate) {
                const auto &signature = candidate.signature();
                if (signature.parameters.size() != 1 || signature.parameters[0].name.text() != "parameters" ||
                    signature.output == nullptr)
                    return false;
                const auto *output = type_cast<TimeSeriesType>(signature.output);
                if (output == nullptr)
                    return false;
                const auto *value = dynamic_cast<const TimeSeriesValueType *>(
                    std::addressof(output->dereferenced_type()));
                return value != nullptr &&
                       dynamic_cast<const ResolvedHierarchicalScalarType *>(std::addressof(value->value_type())) !=
                           nullptr;
            }));
        require(parameter_updates == 0, "pure column expressions created a parameter update node");
        return static_cast<std::size_t>(std::ranges::count_if(nodes, [](const auto &candidate) {
            const auto &signature = candidate.signature();
            return signature.parameters.size() == 3 && signature.parameters[0].name.text() == "expression" &&
                   signature.parameters[1].name.text() == "columns" &&
                   signature.parameters[2].name.text() == "parameters" && signature.output != nullptr &&
                   signature.output == std::addressof(TSC<double>::type());
        }));
    };

    require(count_expression_nodes([&](auto middle, auto bid) { consume(middle + bid); }) == 1,
            "column addition did not fuse an unforced expression chain");
    require(count_expression_nodes([&](auto middle, auto bid) { consume(middle - bid + bid); }) == 1,
            "mixed column arithmetic did not fuse an unforced expression chain");
    require(count_expression_nodes([&](auto middle, auto bid) {
                consume(middle);
                consume(operators::sub(middle, bid));
            }) == 2,
            "column subtraction did not reuse a forced concrete intermediate");
    require(count_expression_nodes([&](auto middle, auto) {
                consume(middle);
                consume(operators::add(middle, middle));
            }) == 2,
            "column addition did not reuse one forced intermediate for both operands");
}

void test_double_column_addition_preserves_null_cells() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> values;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSC<double>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.values.push_back(input.cell(id));
        });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        return observe(operators::add(select_column<"bid">(frame), select_column<"ask">(frame)), tick);
    };

    const auto commands = std::array<i64, 3>{0, 12, 13};
    const auto ticks = std::array<i64, 3>{0, 1, 2};
    static_cast<void>(hg::run_graph(graph, commands, ticks));

    require(observations.size() == commands.size(), "nullable column addition observer missed a cycle");
    require(observations[1].rows == std::vector<row_id_t>{0} &&
                observations[1].values == std::vector<std::optional<double>>{std::nullopt},
            "column addition did not preserve an all-null result cell");
    require(observations[2].rows == std::vector<row_id_t>{0, 1} &&
                observations[2].values == std::vector<std::optional<double>>{std::nullopt, std::nullopt},
            "column addition did not preserve nulls when one operand is valid");
}

struct computed_frame_writer_state {
    row_id_t first{no_row};
};

struct computed_frame_writer {
    In<TS<i64>> command;
    State<computed_frame_writer_state> state;
    Out<TSF<Quotes>> output;

    void evaluate() const {
        switch (*command) {
        case 0:
            output.clear();
            return;
        case 1:
            state->first = output.add(
                Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.0}, .ask = Cell<double>{12.0}});
            return;
        case 2:
            output.set(state->first, RowPatch<Quotes>{.bid = 12.0});
            return;
        case 3:
            static_cast<void>(output.add(RowPatch<Quotes>{}));
            return;
        case 4:
        case 5:
        case 11:
            return;
        case 6:
            require(output.erase(state->first), "computed TSF writer could not remove its first row");
            return;
        case 7: {
            const auto recycled = output.add(
                Quotes<Cell>{.size = Cell<i64>{9}, .bid = Cell<double>{30.0}, .ask = Cell<double>{32.0}});
            require(recycled == state->first, "computed TSF writer did not reuse its retired row ID");
            return;
        }
        case 8:
            output.invalidate();
            return;
        case 9:
            output.clear();
            return;
        case 10:
            static_cast<void>(output.add(
                Quotes<Cell>{.size = Cell<i64>{11}, .bid = Cell<double>{40.0}, .ask = Cell<double>{42.0}}));
            return;
        case 12:
            state->first = output.add(
                Quotes<Cell>{.size = Cell<i64>{13}, .bid = Cell<double>{50.0}, .ask = Cell<double>{std::nullopt}});
            return;
        case 13:
            output.set(state->first, RowPatch<Quotes>{.ask = 54.0});
            return;
        default:
            throw std::runtime_error{"unknown computed TSF writer command"};
        }
    }
};

struct computed_quote_node {
    In<TSF<Quotes>> input;
    In<TS<i64>> command;
    Out<TSF<ComputedQuote>, frame::computed<"mid">> output;

    void evaluate() const {
        static_cast<void>(command);
        if (*command != 5)
            output.bind(input);
        if (!input.valid())
            return;

        auto ids = std::vector<row_id_t>{};
        auto values = std::vector<double>{};
        auto valid = std::vector<std::uint8_t>{};
        input.for_each_row([&](row_id_t id, std::size_t position) {
            if (position % 8 == 0)
                valid.push_back(0);
            ids.push_back(id);
            const auto bid = input.cell<1>(id);
            const auto ask = input.cell<2>(id);
            if (bid && ask) {
                values.push_back((*bid + *ask) / 2.0);
                valid.back() |= std::uint8_t{1} << (position % 8);
            } else {
                values.push_back(0.0);
            }
        });

        if (*command == 11) {
            require(!ids.empty(), "computed TSF batch validation test has no source row");
            const auto invalid_ids = std::array{ids.front(), no_row};
            const auto invalid_values = std::array{999.0, 1000.0};
            auto rejected = false;
            try {
                output.template set_batch<"mid">(
                    invalid_ids,
                    ColumnBatch<double>{0, invalid_ids.size(), invalid_values.data(),
                                        ColumnBatch<double>::Validity::all_valid()});
            } catch (const std::out_of_range &) {
                rejected = true;
            }
            require(rejected, "computed TSF batch accepted a row outside its source domain");
            return;
        }

        if (*command == 3) {
            output.template set_batch<"mid">(
                ids, ColumnBatch<double>{0, ids.size(), nullptr, ColumnBatch<double>::Validity::all_invalid()});
            return;
        }
        output.template set_batch<"mid">(
            ids, ColumnBatch<double>{0, ids.size(), values.empty() ? nullptr : values.data(),
                                     ColumnBatch<double>::Validity::from_bitmap(valid.data(), 0)});
    }
};

struct computed_bid_aggregate {
    In<TSF<ComputedQuote>> input;
    Scalar<string> field;
    Out<TSF<ComputedQuote>, frame::computed<>> output;

    inline static std::size_t runtime_selections{};

    static const TimeSeriesRuntimeType &output_runtime_type(const WiringArguments &arguments) {
        ++runtime_selections;
        const auto selected_name = scalar_cast<string>(*arguments.scalar("field")).value();
        const auto names = std::array{util::symbol{selected_name}};
        return frame_computed_time_series_runtime_type(*arguments.resolved_output_type(), names);
    }

    void evaluate() const {
        static_cast<void>(field);
        output.bind(input);
        if (!input.valid())
            return;
        input.for_each_row([&](row_id_t id, std::size_t) {
            if (const auto bid = input.cell<2>(id))
                output.set(util::symbol{"bid"}, id, *bid + 10.0);
        });
    }
};

struct frame_command_source {
    int slot;
    Out<TS<i64>> output;

    void evaluate() const { output.set(commands[slot]); }

    inline static std::array<i64, 1> commands{1};
};

struct frame_trigger_source {
    Out<TS<i64>> output;

    void evaluate() const { output.set(1); }
};

struct frame_runtime_capture {
    In<TSF<Quotes>> frame;
    In<TS<i64>> trigger;

    void evaluate() const {
        static_cast<void>(trigger);
        captured_bid = frame.value_view().value().columns().bid.cell(0).value_or(-1.0);
    }

    inline static double captured_bid{};
};

struct frame_view_runtime_capture {
    In<TSF<Quotes>> frame;
    In<TS<i64>> trigger;

    void evaluate() const {
        static_cast<void>(trigger);
        const auto value = frame.value_view().value();
        captured_size = value.size();
        captured_bid = value.columns().bid.cell(0).value_or(-1.0);
    }

    inline static std::size_t captured_size{};
    inline static double captured_bid{};
};

void test_compiled_graph_runtime_storage_is_independent() {
    using namespace hg;
    using namespace hg::frame;

    const auto command = node<frame_command_source>();
    const auto trigger = node<frame_trigger_source>();
    const auto write = node<tsf_writer>();
    const auto capture = node<frame_runtime_capture>();
    const auto capture_view = node<frame_view_runtime_capture>();
    GraphWiring wiring;
    auto command_identity = std::optional<NodeCallIdentity>{};
    auto trigger_identity = std::optional<NodeCallIdentity>{};
    {
        WiringContext context{wiring};
        const auto command_input = command(0);
        const auto trigger_input = trigger();
        command_identity = wiring.node_call_identity(static_cast<WiringPoint>(command_input));
        trigger_identity = wiring.node_call_identity(static_cast<WiringPoint>(trigger_input));
        const auto frame = write(command_input);
        capture(frame, trigger_input);
        capture_view(filter(frame, col("size") > i64{4}), trigger_input);
    }

    wiring.finalize();
    const auto command_index = wiring.node_index(*command_identity);
    const auto trigger_index = wiring.node_index(*trigger_identity);
    const auto compiled = CompiledGraph{wiring};
    auto first_global_state = GlobalState{};
    auto second_global_state = GlobalState{};
    auto first = RuntimeGraph{compiled, first_global_state};
    auto second = RuntimeGraph{compiled, second_global_state};
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    first.start(first_time);
    auto stop_first = util::scope_exit{[&]() noexcept { first.stop(); }};
    second.start(first_time);
    auto stop_second = util::scope_exit{[&]() noexcept { second.stop(); }};
    first.schedule(command_index);
    first.schedule(trigger_index);
    second.schedule(command_index);
    second.schedule(trigger_index);
    first.evaluate(first_time);
    second.evaluate(first_time);
    require(frame_runtime_capture::captured_bid == 10.5, "runtime frame did not publish its initial row");
    require(frame_view_runtime_capture::captured_size == 1 && frame_view_runtime_capture::captured_bid == 10.5,
            "runtime filtered frame did not publish its initial row");

    frame_command_source::commands[0] = 2;
    const auto second_time = first_time + EvaluationTime::duration{1};
    first.schedule(command_index);
    first.evaluate(second_time);
    require(frame_runtime_capture::captured_bid == 11.5, "first runtime frame did not apply its row patch");
    require(frame_view_runtime_capture::captured_size == 1 && frame_view_runtime_capture::captured_bid == 11.5,
            "first runtime filtered view did not apply its row patch");

    const auto third_time = second_time + EvaluationTime::duration{1};
    second.schedule(trigger_index);
    second.evaluate(third_time);
    require(frame_runtime_capture::captured_bid == 10.5,
            "one runtime graph's frame mutation changed another runtime graph's frame");
    require(frame_view_runtime_capture::captured_size == 1 && frame_view_runtime_capture::captured_bid == 10.5,
            "one runtime graph's filtered view mutation changed another runtime graph's view");
}

void test_tsf_graph_behavior() {
    using namespace hg;
    using namespace hg::frame;

    auto observations = std::vector<frame_observation>{};
    auto column_observations = std::vector<column_observation>{};
    auto bid_consumer_observations = std::vector<column_observation>{};
    auto ask_consumer_observations = std::vector<column_observation>{};
    auto filtered_bid_consumer_observations = std::vector<column_observation>{};
    auto filtered_ask_consumer_observations = std::vector<column_observation>{};
    auto frame_consumer_observations = std::vector<frame_observation>{};
    const auto write = node<tsf_writer>();
    const auto observe = node([&](In<TSF<Quotes>, optional> input, In<TS<i64>> tick,
                                  Out<TS<Frame<Quotes>>> snapshot) {
        static_cast<void>(tick);
        auto result = frame_observation{.valid = input.valid(),
                                        .became_valid = input.became_valid(),
                                        .became_invalid = input.became_invalid(),
                                        .modified = input.modified(),
                                        .size = input.size()};
        input.for_each_row([&](row_id_t id, std::size_t) { result.rows.push_back(id); });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        input.for_each_modified<1>([&](row_id_t id) { result.bid_modified.push_back(id); });
        if (input.valid())
            snapshot.set_value(input.value_view());
        observations.push_back(std::move(result));
    });
    const auto observe_column = node([&](In<TSC<double>, optional> input, In<TS<i64>> tick) {
        static_cast<void>(tick);
        auto result = column_observation{.valid = input.valid(),
                                         .became_valid = input.became_valid(),
                                         .became_invalid = input.became_invalid(),
                                         .modified = input.modified(),
                                         .size = input.size()};
        input.for_each_row([&](row_id_t id, std::size_t) { result.rows.push_back(id); });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        auto native_values = std::vector<const double *>{};
        input.for_each_batch([&](const auto &batch) { native_values.push_back(batch.cells.values); });
        auto scalar_values = std::vector<const double *>{};
        if (input.valid())
            input.value_view().value().batches([&](const auto &batch) { scalar_values.push_back(batch.values); });
        result.zero_copy = native_values == scalar_values;
        column_observations.push_back(std::move(result));
    });
    const auto observe_child = [](auto &consumer_observations) {
        return node([&consumer_observations](In<TSC<double>, optional> input) {
            auto result = column_observation{.valid = input.valid(),
                                             .became_valid = input.became_valid(),
                                             .became_invalid = input.became_invalid(),
                                             .modified = input.modified(),
                                             .size = input.size()};
            input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
            input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
            consumer_observations.push_back(std::move(result));
        });
    };
    const auto observe_bid = observe_child(bid_consumer_observations);
    const auto observe_ask = observe_child(ask_consumer_observations);
    const auto observe_filtered_bid = observe_child(filtered_bid_consumer_observations);
    const auto observe_filtered_ask = observe_child(filtered_ask_consumer_observations);
    const auto observe_frame = node([&](In<TSF<Quotes>, optional> input) {
        const auto read_storage = input.extension_descriptor();
        require(read_storage.source_runtime == std::addressof(input.runtime_type()),
                "TSF shared read storage lost its runtime binding");
        if (input.valid()) {
            auto bid = ColumnView<double>{};
            read_storage.bind_column_view(util::symbol{"bid"}, bid);
            require(bid.size() == input.size(), "TSF shared read storage returned the wrong column size");
            if (input.size() != 0)
                require(bid.cell(0) == input.cell<1>(read_storage.rows.at(0)),
                        "TSF shared read storage bound the wrong native column");
        }
        auto result = frame_observation{.valid = input.valid(),
                                        .became_valid = input.became_valid(),
                                        .became_invalid = input.became_invalid(),
                                        .modified = input.modified(),
                                        .size = input.size()};
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        frame_consumer_observations.push_back(std::move(result));
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        observe_column(select_column<"bid">(frame), tick);
        observe_bid(select_column<"bid">(frame));
        observe_ask(select_column<"ask">(frame));
        const auto filtered = filter(frame, col("size") > i64{4});
        observe_filtered_bid(select_column<"bid">(filtered));
        observe_filtered_ask(select_column<"ask">(filtered));
        observe_frame(frame);
        return observe(frame, tick);
    };
    const auto commands = std::array<i64, 9>{0, 1, 2, 3, 4, 5, 6, 7, 8};
    const auto ticks = std::array<i64, 9>{0, 1, 2, 3, 4, 5, 6, 7, 8};
    const auto snapshots = hg::run_graph(graph, commands, ticks);

    require(observations.size() == commands.size(), "TSF observer did not run for every cycle");
    if (column_observations.size() != commands.size())
        throw std::runtime_error{"TSF column observer did not run for every cycle: " +
                                 std::to_string(column_observations.size()) + " of " +
                                 std::to_string(commands.size())};
    require(bid_consumer_observations.size() == 7 && ask_consumer_observations.size() == 7,
            "column consumers ran for an empty patch or missed a column publication");
    require(filtered_bid_consumer_observations.size() == 6 && filtered_ask_consumer_observations.size() == 6,
            "no-tick consumers missed filtered column membership or payload publications");
    require(filtered_bid_consumer_observations[1].changed == observations[1].rows &&
                filtered_bid_consumer_observations[2].changed == observations[1].rows &&
                filtered_ask_consumer_observations[1].changed == observations[1].rows &&
                filtered_ask_consumer_observations[2].changed == observations[1].rows &&
                filtered_bid_consumer_observations[3].removed == observations[1].rows &&
                filtered_ask_consumer_observations[3].removed == observations[1].rows &&
                filtered_bid_consumer_observations[4].became_invalid &&
                filtered_ask_consumer_observations[4].became_invalid,
            "filtered column consumers did not follow membership, payload, and validity changes");
    require(frame_consumer_observations.size() == 8,
            "frame-only consumer ran for an empty patch or missed a frame publication");
    for (const auto &entry : column_observations)
        require(entry.zero_copy, "TSF child and scalar column views did not share cell storage");
    require(observations[0].valid && observations[0].became_valid && observations[0].modified &&
                observations[0].size == 0 && observations[0].changed.empty(),
            "TSF clear did not publish a valid empty frame");
    require(observations[1].valid && observations[1].size == 1 && observations[1].rows.size() == 1 &&
                observations[1].changed == observations[1].rows && observations[1].bid_modified.empty(),
            "TSF row insertion did not publish row membership");
    require(observations[2].valid && observations[2].changed == observations[1].rows &&
                observations[2].bid_modified == observations[1].rows,
            "TSF column modification was not visible in the frame delta");
    require(observations[3].valid && observations[3].changed == observations[1].rows &&
                observations[3].bid_modified.empty(),
            "TSF modification tracking leaked across columns");
    require(observations[4].valid && !observations[4].modified && observations[4].size == 1 &&
                observations[4].changed.empty() && observations[4].removed.empty(),
            "TSF omitted patch published an unchanged frame");
    require(observations[5].valid && observations[5].size == 0 && observations[5].removed == observations[1].rows &&
                observations[5].changed.empty(),
            "TSF row removal did not publish its removal delta");
    require(!observations[6].valid && observations[6].became_invalid && observations[6].size == 0 &&
                observations[6].changed.empty() && observations[6].removed.empty(),
            "TSF invalidation exposed stale row deltas");
    require(observations[7].valid && observations[7].became_valid && observations[7].size == 0 &&
                observations[7].changed.empty(),
            "TSF empty revalidation did not publish a valid frame");
    require(observations[8].valid && observations[8].modified && observations[8].size == 0 &&
                observations[8].changed.empty() && observations[8].removed.empty(),
            "TSF add-then-erase did not publish an empty frame with canceled row deltas");

    require(column_observations[0].valid && column_observations[0].became_valid &&
                column_observations[0].modified && column_observations[0].size == 0,
            "TSF column did not become a valid empty series with its frame");
    require(column_observations[1].valid && column_observations[1].size == 1 &&
                column_observations[1].changed == observations[1].rows,
            "TSF child did not observe added row membership");
    require(column_observations[2].valid && column_observations[2].changed == observations[1].rows,
            "TSF child did not observe its changed cell");
    require(column_observations[3].valid && !column_observations[3].modified &&
                column_observations[3].changed.empty(),
            "TSF child notified after a different column changed");
    require(column_observations[4].valid && !column_observations[4].modified &&
                column_observations[4].changed.empty(),
            "TSF child notified for an omitted row patch");
    require(column_observations[5].valid && column_observations[5].removed == observations[1].rows,
            "TSF child did not observe removed row membership");
    require(!column_observations[6].valid && column_observations[6].became_invalid &&
                column_observations[6].changed.empty() && column_observations[6].removed.empty(),
            "TSF invalidation did not reach its wired child");
    require(column_observations[7].valid && column_observations[7].became_valid &&
                column_observations[7].size == 0,
            "TSF revalidation did not reach its wired child");
    require(column_observations[8].valid && column_observations[8].modified &&
                column_observations[8].changed.empty() && column_observations[8].removed.empty(),
            "TSF child did not receive add-then-erase publication");

    require(bid_consumer_observations[2].modified &&
                bid_consumer_observations[2].changed == observations[1].rows &&
                ask_consumer_observations[2].modified &&
                ask_consumer_observations[2].changed == observations[1].rows,
            "column consumers missed their respective bid and ask patches");
    require(bid_consumer_observations[3].removed == observations[1].rows &&
                ask_consumer_observations[3].removed == observations[1].rows,
            "column consumers did not resume on row removal after selective column updates");
    require(frame_consumer_observations[2].modified && frame_consumer_observations[3].modified,
            "frame-only consumer missed a column patch");

    require(snapshots.size() == commands.size() && snapshots[0] && snapshots[1] && snapshots[2] && snapshots[3] &&
                snapshots[4] && snapshots[5] && snapshots[7] && snapshots[8],
            "TSF did not export valid whole-frame scalar snapshots");
    require(snapshots[0]->view().value().size() == 0 &&
                snapshots[1]->view().value().columns().bid.cell(0) == 10.5 &&
                snapshots[2]->view().value().columns().bid.cell(0) == 11.5 &&
                !snapshots[2]->view().value().columns().ask.cell(0) &&
                snapshots[3]->view().value().columns().ask.cell(0) == 12.5 &&
                snapshots[4]->view().value().columns().bid.cell(0) == 11.5 &&
                snapshots[5]->view().value().size() == 0 && snapshots[7]->view().value().size() == 0 &&
                snapshots[8]->view().value().size() == 0,
            "TSF scalar snapshots changed after later row mutations");
}

struct frame_literal_observation {
    bool valid{};
    bool became_valid{};
    bool became_invalid{};
    bool modified{};
    std::size_t size{};
    std::vector<row_id_t> rows;
    std::vector<row_id_t> changed;
    std::vector<row_id_t> removed;
    std::vector<row_id_t> key_modified;
    std::vector<row_id_t> price_modified;
    std::vector<std::optional<double>> prices;
};

void test_tsf_literal_updates() {
    using namespace hg;
    using namespace hg::frame;

    auto observations = std::vector<frame_literal_observation>{};
    const auto observe = node([&](In<TSF<KeyedQuotes>, optional> input, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto result = frame_literal_observation{.valid = input.valid(),
                                                .became_valid = input.became_valid(),
                                                .became_invalid = input.became_invalid(),
                                                .modified = input.modified(),
                                                .size = input.size()};
        const auto prices = input.column("price").input<double>();
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.prices.push_back(prices.cell(id));
        });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        input.for_each_modified<0>([&](row_id_t id) { result.key_modified.push_back(id); });
        input.for_each_modified<1>([&](row_id_t id) { result.price_modified.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<KeyedQuotes>> input, wp<TS<i64>> tick) { return observe(input, tick); };
    const auto result = hg::run_graph(
        graph,
        hg::input(TSF<KeyedQuotes>::type(),
                       {literal::TimeSeriesLiteral{}, {{{"id", i64{1}}, {"price", 10.0}}},
                        {{{"id", i64{1}}, {"price", 11.0}}}, {{{"id", i64{2}}}},
                        {{{"id", i64{1}}}}, literal::TimeSeriesLiteral{},
                        {literal::REMOVE({{"id", i64{1}}}), {{"id", i64{1}}, {"price", 12.0}}},
                        {literal::REMOVE({{"id", i64{99}}})}, literal::SKIP, literal::INVALID,
                        literal::TimeSeriesLiteral{}}),
        hg::input(TS<i64>::type(),
                       {i64{0}, i64{1}, i64{2}, i64{3}, i64{4}, i64{5}, i64{6}, i64{7}, i64{8}, i64{9},
                        i64{10}}));

    require(result.equals<i64>({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10}) && observations.size() == 11,
            "TSF literal test graph missed an observation cycle");
    require(observations[0].valid && observations[0].became_valid && observations[0].size == 0,
            "empty TSF literal did not establish a valid empty frame");
    require(observations[1].valid && observations[1].size == 1 &&
                observations[1].rows == std::vector<row_id_t>{0} &&
                observations[1].changed == std::vector<row_id_t>{0} && observations[1].prices[0] == 10.0,
            "keyed TSF literal did not insert a row");
    require(observations[2].valid && observations[2].size == 1 &&
                observations[2].changed == std::vector<row_id_t>{0} &&
                observations[2].key_modified.empty() &&
                observations[2].price_modified == std::vector<row_id_t>{0} &&
                observations[2].prices[0] == 11.0,
            "keyed TSF literal did not patch only the supplied data column");
    require(observations[3].valid && observations[3].size == 2 &&
                observations[3].rows == std::vector<row_id_t>{0, 1} &&
                observations[3].prices[1] == std::nullopt,
            "keyed TSF literal did not insert omitted data columns as null");
    require(!observations[4].modified && observations[4].changed.empty() &&
                observations[4].key_modified.empty() && observations[4].size == 2,
            "key-only keyed TSF literal published a row modification");
    require(!observations[5].modified && observations[5].changed.empty() && observations[5].size == 2,
            "empty TSF literal cleared an already valid nonempty frame");
    require(observations[6].valid && observations[6].size == 2 &&
                observations[6].removed == std::vector<row_id_t>{0} &&
                observations[6].changed == std::vector<row_id_t>{2} &&
                std::ranges::is_permutation(observations[6].rows, std::array<row_id_t, 2>{1, 2}) &&
                observations[6].prices[std::ranges::find(observations[6].rows, row_id_t{2}) -
                                       observations[6].rows.begin()] == 12.0,
            "same-tick key removal and reinsertion did not preserve the removed row identity");
    require(!observations[7].modified && observations[7].removed.empty() && observations[7].size == 2,
            "keyed TSF literal published a missing-key removal");
    require(!observations[8].modified && observations[8].size == 2,
            "SKIP changed the TSF literal output");
    require(!observations[9].valid && observations[9].became_invalid && observations[9].size == 0,
            "INVALID did not invalidate the TSF literal output");
    require(observations[10].valid && observations[10].became_valid && observations[10].size == 0,
            "empty TSF literal did not revalidate the output");
}

void test_tsf_literal_uses_actual_derived_schema() {
    using namespace hg;
    using namespace hg::frame;

    auto observed_prices = std::vector<std::optional<double>>{};
    auto observed_bids = std::vector<std::optional<double>>{};
    const auto observe = node([&](In<TSF<KeyedQuotesBase>, optional> input, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        static_cast<void>(tick);
        if (input.valid()) {
            const auto prices = input.column("price").input<double>();
            const auto bids = input.column("bid").input<double>();
            input.for_each_row([&](row_id_t id, std::size_t) {
                observed_prices.push_back(prices.cell(id));
                observed_bids.push_back(bids.cell(id));
            });
        }
        output.set(static_cast<i64>(observed_prices.size()));
    });
    const auto graph = [&](wp<TSF<KeyedQuotesBase>> input, wp<TS<i64>> tick) { return observe(input, tick); };
    const auto &derived_runtime = frame_time_series_runtime_type<KeyedQuotesDerived>(TSF<KeyedQuotesDerived>::type());
    const auto result = hg::run_graph(
        graph,
        hg::input(derived_runtime.type(),
                       {literal::TimeSeriesLiteral{}, {{{"id", i64{5}}, {"price", 10.0}, {"bid", 20.0}}},
                        {{{"id", i64{5}}, {"price", 11.0}}}}),
        hg::input(TS<i64>::type(), {i64{0}, i64{1}, i64{2}}));

    require(result.size() == 3 && observed_prices == std::vector<std::optional<double>>{10.0, 11.0} &&
                observed_bids == std::vector<std::optional<double>>{20.0, 20.0},
            "TSF literal did not use the actual Derived schema through a Base input");
}

void test_tsf_literal_unkeyed_append_and_typed_output() {
    using namespace hg;
    using namespace hg::frame;

    auto sizes = std::vector<std::size_t>{};
    auto row_ids = std::vector<std::vector<row_id_t>>{};
    const auto observe = node([&](In<TSF<Quotes>, optional> input, Out<TS<i64>> output) {
        sizes.push_back(input.size());
        auto rows = std::vector<row_id_t>{};
        input.for_each_row([&](row_id_t id, std::size_t) { rows.push_back(id); });
        row_ids.push_back(std::move(rows));
        output.set(static_cast<i64>(input.size()));
    });
    const auto graph = [&](wp<TSF<Quotes>> input) { return observe(input); };
    const auto &runtime = frame_time_series_runtime_type<Quotes>(TSF<Quotes>::type());
    const auto result = hg::run_graph(
        graph, hg::input(runtime.type(), {{{{"bid", 10.5}}}, {{{"ask", 12.5}}}}));
    require(result.size() == 2 && sizes == std::vector<std::size_t>{1, 2} &&
                row_ids == std::vector<std::vector<row_id_t>>{{0}, {0, 1}},
            "unkeyed TSF literal did not append rows with consecutive row ids");

    auto observed_prices = std::vector<std::optional<double>>{};
    const auto write = node([](In<TS<i64>> tick, Out<TSF<KeyedQuotes>> output) {
        if (*tick == 1)
            output.apply({{{"id", i64{9}}, {"price", 15.5}}});
    });
    const auto sink = node([&](In<TSF<KeyedQuotes>> input, Out<TS<i64>> output) {
        input.for_each_row([&](row_id_t id, std::size_t) {
            observed_prices.push_back(input.column("price").input<double>().cell(id));
        });
        output.set(static_cast<i64>(input.size()));
    });
    const auto typed_graph = [&](wp<TS<i64>> tick) { return sink(write(tick)); };
    const auto typed_result = hg::run_graph(typed_graph, {0, 1});
    require(typed_result.size() == 2 && observed_prices == std::vector<std::optional<double>>{15.5},
            "typed TSF output apply did not apply a frame literal");
}

void test_tsf_literal_anonymous_composite_key() {
    using namespace hg;
    using namespace hg::frame;

    const auto fields = std::array{
        SchemaField{util::symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{util::symbol{"sequence"}, &cpp_scalar_type<i64>()},
        SchemaField{util::symbol{"value"}, &cpp_scalar_type<double>()},
    };
    const auto &schema = anonymous_schema(fields, key_metadata<"id", "sequence">());
    const auto &series_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto &runtime = frame_time_series_runtime_type<SCHEMA>(series_type);

    auto observations = std::vector<std::pair<std::size_t, std::vector<std::optional<double>>>>{};
    const auto observe = node([&](In<TSF<SCHEMA>, optional> input, Out<TS<i64>> output) {
        auto values = std::vector<std::optional<double>>{};
        const auto column = input.column("value").input<double>();
        input.for_each_row([&](row_id_t id, std::size_t) { values.push_back(column.cell(id)); });
        std::ranges::sort(values);
        observations.emplace_back(input.size(), std::move(values));
        output.set(static_cast<i64>(input.size()));
    });
    const auto graph = [&](wp<TSF<SCHEMA>> input) { return observe(input); };
    const auto result = hg::run_graph(
        graph,
        hg::input(runtime.type(),
                       {literal::TimeSeriesLiteral{},
                        {{{"id", i64{1}}, {"sequence", i64{2}}, {"value", 10.0}}},
                        {{{"id", i64{1}}, {"sequence", i64{2}}, {"value", 11.0}}},
                        {{{"id", i64{1}}, {"sequence", i64{3}}, {"value", 12.0}}},
                        {literal::REMOVE({{"id", i64{1}}, {"sequence", i64{2}}})},
                        {{{"id", NULL_VALUE}, {"sequence", i64{4}}, {"value", 20.0}}},
                        {{{"id", NULL_VALUE}, {"sequence", i64{4}}, {"value", 21.0}}},
                        {literal::REMOVE({{"id", NULL_VALUE}, {"sequence", i64{4}}})}}));
    require(result.size() == 8 &&
                observations == std::vector<std::pair<std::size_t, std::vector<std::optional<double>>>>{
                                    {0, {}}, {1, {10.0}}, {1, {11.0}}, {2, {11.0, 12.0}}, {1, {12.0}},
                                    {2, {12.0, 20.0}}, {2, {12.0, 21.0}}, {1, {12.0}}},
            "anonymous-schema TSF literal did not apply composite key updates and removals");
}

void test_tsf_literal_rejections() {
    using namespace hg;
    using namespace hg::frame;

    const auto observe = node([](In<TSF<KeyedQuotes>, optional> input, Out<TS<i64>> output) {
        output.set(static_cast<i64>(input.size()));
    });
    const auto graph = [&](wp<TSF<KeyedQuotes>> input) { return observe(input); };
    const auto rejects = [&](const TimeSeriesRuntimeType &runtime,
                             std::initializer_list<literal::TimeSeriesLiteral> ticks) {
        try {
            static_cast<void>(hg::run_graph(graph, hg::input(runtime.type(), ticks)));
        } catch (const std::invalid_argument &) {
            return true;
        }
        return false;
    };
    const auto &native_runtime = frame_time_series_runtime_type<KeyedQuotes>(TSF<KeyedQuotes>::type());
    require(rejects(native_runtime, {{{{"price", 10.0}}}}),
            "keyed TSF literal accepted a row with an omitted key");
    require(rejects(native_runtime, {{{{"id", i64{1}}, {"id", i64{2}}}}}),
            "keyed TSF literal accepted a duplicate field");
    require(rejects(native_runtime, {{literal::REMOVE({{"id", i64{1}}, {"price", 10.0}})}}),
            "keyed TSF literal accepted a non-key removal field");

    const auto unkeyed_observe = node([](In<TSF<Quotes>, optional> input, Out<TS<i64>> output) {
        output.set(static_cast<i64>(input.size()));
    });
    const auto unkeyed_graph = [&](wp<TSF<Quotes>> input) { return unkeyed_observe(input); };
    const auto &unkeyed_runtime = frame_time_series_runtime_type<Quotes>(TSF<Quotes>::type());
    auto unkeyed_remove_rejected = false;
    try {
        static_cast<void>(hg::run_graph(
            unkeyed_graph,
            hg::input(unkeyed_runtime.type(), {{literal::REMOVE({{"id", i64{1}}})}})));
    } catch (const std::invalid_argument &) {
        unkeyed_remove_rejected = true;
    }
    require(unkeyed_remove_rejected, "unkeyed TSF literal accepted a removal selector");
}

void test_keyed_tsf_delta_capture() {
    using namespace hg;
    using namespace hg::frame;

    const auto identity = [](wp<TSF<CompositeKeyRows>> input) { return input; };
    const auto &runtime = frame_time_series_runtime_type<CompositeKeyRows>(TSF<CompositeKeyRows>::type());
    const auto result = hg::run_graph(
        identity,
        hg::input(runtime.type(),
                       {literal::TimeSeriesLiteral{},
                        {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 10.0}, {"value", i64{4}}},
                         {{"id", i64{2}}, {"sequence", i64{1}}, {"price", 20.0}, {"value", i64{5}}}},
                        {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 11.0}}},
                        {{{"id", i64{3}}, {"sequence", i64{1}}},
                         literal::REMOVE({{"id", i64{3}}, {"sequence", i64{1}}})},
                        {literal::REMOVE({{"id", i64{1}}, {"sequence", i64{1}}}),
                         {{"id", i64{1}}, {"sequence", i64{1}}, {"price", 12.0}}},
                        {literal::REMOVE({{"id", i64{2}}, {"sequence", i64{1}}})}}));

    require(result.equals({{},
                           {{{"id", i64{2}}, {"sequence", i64{1}}, {"price", 20.0}, {"value", i64{5}}},
                            {{"id", i64{1}}, {"sequence", i64{1}}, {"price", 10.0}, {"value", i64{4}}}},
                           {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 11.0}}},
                           literal::TimeSeriesLiteral{},
                           {literal::REMOVE({{"id", i64{1}}, {"sequence", i64{1}}}),
                            {{"id", i64{1}}, {"sequence", i64{1}}, {"price", 12.0}}},
                           {literal::REMOVE({{"id", i64{2}}, {"sequence", i64{1}}})}}),
            "keyed TSF capture did not match additions, sparse patches, and key-based removals");
    require(!result.equals({{},
                            {{{"id", i64{2}}, {"sequence", i64{1}}, {"price", 20.0}, {"value", i64{5}}},
                             {{"id", i64{1}}, {"sequence", i64{1}}, {"price", 10.0}, {"value", i64{4}}}},
                            {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 11.0}, {"value", i64{4}}}},
                            literal::TimeSeriesLiteral{},
                            {literal::REMOVE({{"id", i64{1}}, {"sequence", i64{1}}}),
                             {{"id", i64{1}}, {"sequence", i64{1}}, {"price", 12.0}}},
                            {literal::REMOVE({{"id", i64{2}}, {"sequence", i64{1}}})}}),
            "keyed TSF capture treated an unchanged column as part of a sparse patch");
    require(result.equals({{},
                           {{{"id", i64{2}}, {"sequence", i64{1}}, {"price", 20.0}, {"value", i64{5}}},
                            {{"id", i64{1}}, {"sequence", i64{1}}, {"price", 10.0}, {"value", i64{4}}}},
                           {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 11.0}}},
                           literal::TimeSeriesLiteral{},
                           {literal::REMOVE({{"id", i64{1}}, {"sequence", i64{1}}}),
                            {{"id", i64{1}}, {"sequence", i64{1}}, {"price", 12.0}}},
                           {literal::REMOVE({{"id", i64{2}}, {"sequence", i64{1}}})}}),
            "a failed keyed TSF capture comparison affected a later comparison");

    require(!result.equals({{},
                            {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 10.0}},
                             {{"id", i64{1}}, {"sequence", i64{1}}, {"price", 11.0}}},
                            {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 11.0}}},
                            literal::TimeSeriesLiteral{},
                            {literal::REMOVE({{"id", i64{1}}, {"sequence", i64{1}}}),
                             {{"id", i64{1}}, {"sequence", i64{1}}, {"price", 12.0}}},
                            {literal::REMOVE({{"id", i64{2}}, {"sequence", i64{1}}})}}),
            "keyed TSF capture accepted duplicate expected row keys");
}

void test_text_keyed_tsf_delta_capture() {
    using namespace hg;
    using namespace hg::frame;

    constexpr auto embedded_nul = std::string_view{"key\0tail", 8};
    constexpr auto embedded_value = std::string_view{"text\0value", 10};
    const auto identity = [](wp<TSF<TextKeyedRows>> input) { return input; };
    const auto &runtime = frame_time_series_runtime_type<TextKeyedRows>(TSF<TextKeyedRows>::type());
    const auto result = hg::run_graph(
        identity,
        hg::input(runtime.type(),
                       {literal::TimeSeriesLiteral{},
                        {{{"name", embedded_nul}, {"venue", symbol{"XNAS"}}, {"description", embedded_value}}},
                        {{{"name", embedded_nul}, {"venue", symbol{"XNAS"}},
                          {"description", std::string_view{"updated"}}}},
                        {literal::REMOVE({{"name", embedded_nul}, {"venue", symbol{"XNAS"}}})}}));

    const auto expected = [&] {
        return result.equals({literal::TimeSeriesLiteral{},
                              {{{"name", embedded_nul}, {"venue", symbol{"XNAS"}},
                                {"description", embedded_value}}},
                              {{{"name", embedded_nul}, {"venue", symbol{"XNAS"}},
                                {"description", std::string_view{"updated"}}}},
                              {literal::REMOVE({{"name", embedded_nul}, {"venue", symbol{"XNAS"}}})}});
    };
    require(expected() && expected(),
            "keyed TSF capture changed text keys, symbol keys, embedded NUL values, or removals");
}

void test_frame_view_tick_capture() {
    using namespace hg;
    using namespace hg::frame;

    const auto write = node<tsf_writer>();
    const auto projected_graph = [&](wp<TS<i64>> command) {
        return project<BidOnly, "bid">(write(command));
    };
    const auto projected = hg::run_graph(projected_graph, {0, 1, 2, 3, 5, 6, 7});
    require(projected.equals({
                {},
                {{"first", {{"price", 10.5}}}},
                {{"first", {{"price", 11.5}}}},
                literal::SKIP,
                {{"first", literal::REMOVED}},
                literal::INVALID,
                {},
            }),
            "TSF projection view capture did not preserve selected row changes and validity");

    const auto nullable_projection = [&](wp<TS<i64>> command) {
        return project<BidOnly, "ask">(write(command));
    };
    const auto nullable = hg::run_graph(nullable_projection, {1, 3, 5});
    require(nullable.equals({{{"first", {{"price", NULL_VALUE}}}},
                             {{"first", {{"price", 12.5}}}},
                             {{"first", literal::REMOVED}}}),
            "TSF projection view capture did not preserve null and valid selected cells");

    const auto column_graph = [&](wp<TS<i64>> command) { return select_column<"bid">(write(command)); };
    const auto column = hg::run_graph(column_graph, {0, 1, 3, 5, 6, 7});
    require(column.equals({
                {},
                {{"first", 10.5}},
                literal::SKIP,
                {{"first", literal::REMOVED}},
                literal::INVALID,
                {},
            }),
            "TSC binding-view capture did not preserve its source column changes and validity");

    const auto &keyed_runtime = frame_time_series_runtime_type<KeyedQuotes>(TSF<KeyedQuotes>::type());
    const auto keyed_graph = [](wp<TSF<KeyedQuotes>> input) {
        return project<KeyedQuotes, "id", "price">(input);
    };
    const auto keyed = hg::run_graph(
        keyed_graph,
        hg::input(keyed_runtime.type(),
                       {literal::TimeSeriesLiteral{},
                        {{{"id", i64{7}}, {"price", 10.0}}},
                        {{{"id", i64{7}}, {"price", 11.0}}},
                        {literal::REMOVE({{"id", i64{7}}})}}));
    require(keyed.equals({literal::TimeSeriesLiteral{},
                          {{{"id", i64{7}}, {"price", 10.0}}},
                          {{{"id", i64{7}}, {"price", 11.0}}},
                          {literal::REMOVE({{"id", i64{7}}})}}),
            "key-preserving TSF projection view capture lost keyed changes or removals");
}

void test_computed_tsc_tick_capture() {
    using namespace hg;
    using namespace hg::frame;

    const auto write = node<filter_writer>();
    const auto graph = [&](wp<TS<i64>> command) {
        const auto frame = write(command);
        return operators::add(select_column<"bid">(frame), select_column<"ask">(frame));
    };
    const auto result = hg::run_graph(graph, {0, 1, 3, 6, 7, 8, 9});
    require(result.equals({
                {},
                {{"first", 20.5}},
                {{"first", 21.5}},
                {{"first", literal::REMOVED}},
                {{"second", 24.5}},
                literal::INVALID,
                {},
            }),
            "computed TSC capture did not preserve row changes, reuse, and validity");

    const auto nullable_write = node<tsf_writer>();
    const auto nullable_graph = [&](wp<TS<i64>> command) {
        const auto frame = nullable_write(command);
        return operators::add(select_column<"bid">(frame), select_column<"ask">(frame));
    };
    const auto nullable = hg::run_graph(nullable_graph, {1, 3, 5});
    require(nullable.equals({{{"first", NULL_VALUE}}, {{"first", 23.0}}, {{"first", literal::REMOVED}}}),
            "computed TSC capture did not preserve null and valid results");
}

void test_computed_tsf_tick_capture() {
    using namespace hg;
    using namespace hg::frame;

    const auto write = node<computed_frame_writer>();
    const auto compute = node<computed_quote_node>();
    const auto graph = [&](wp<TS<i64>> command) { return compute(write(command), command); };
    const auto result = hg::run_graph(graph, {0, 1, 2, 6, 7, 8, 9, 10});
    require(result.equals({
                {},
                {{"first", {{"mid", 11.0}, {"ask", 12.0}, {"bid", 10.0}}}},
                {{"first", {{"mid", 12.0}, {"bid", 12.0}}}},
                {{"first", literal::REMOVED}},
                {{"second", {{"mid", 31.0}, {"ask", 32.0}, {"bid", 30.0}}}},
                literal::INVALID,
                {},
                {{"third", {{"mid", 41.0}, {"ask", 42.0}, {"bid", 40.0}}}},
            }),
            "mixed computed TSF capture did not preserve pass-through and computed field changes");

    const auto nullable_write = node<computed_frame_writer>();
    const auto nullable_compute = node<computed_quote_node>();
    const auto nullable_graph = [&](wp<TS<i64>> command) {
        return nullable_compute(nullable_write(command), command);
    };
    const auto nullable = hg::run_graph(nullable_graph, {12, 13});
    require(nullable.equals({{{"first", {{"mid", NULL_VALUE}, {"ask", NULL_VALUE}, {"bid", 50.0}}}},
                             {{"first", {{"mid", 52.0}, {"ask", 54.0}}}}}),
            "computed TSF capture did not preserve nullable pass-through and computed cells");
}

void test_boolean_tsf_row_mutations() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        std::vector<std::optional<bool>> values;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
    };
    auto observations = std::vector<observation>{};
    auto row = no_row;
    const auto write = node([&](In<TS<i64>> command, Out<TSF<BooleanFrameCell>> output) {
        switch (*command) {
        case 0:
            row = output.add(Row<BooleanFrameCell>{.value = Cell<bool>{true}});
            return;
        case 1:
            output.set(row, RowPatch<BooleanFrameCell>{.value = false});
            return;
        case 2:
            output.set(row, RowPatch<BooleanFrameCell>{.value = std::nullopt});
            return;
        case 3:
            require(output.erase(row), "boolean TSF row could not be removed");
            return;
        default:
            throw std::runtime_error{"unknown boolean TSF command"};
        }
    });
    const auto observe = node([&](In<TSF<BooleanFrameCell>, optional> input, In<TS<i64>> command) {
        auto result = observation{};
        input.for_each_row([&](row_id_t id, std::size_t) { result.values.push_back(input.cell<0>(id)); });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        static_cast<void>(command);
    });
    const auto graph = [&](wp<TS<i64>> command) {
        const auto output = write(command);
        observe(output, command);
        return output;
    };
    const auto commands = std::array<i64, 4>{0, 1, 2, 3};
    const auto result = hg::run_graph(graph, commands);

    require(result.equals({{{"first", {{"value", true}}}},
                           {{"first", {{"value", false}}}},
                           {{"first", {{"value", NULL_VALUE}}}},
                           {{"first", literal::REMOVED}}}) &&
                observations.size() == commands.size(),
            "boolean TSF row mutation literals or cycle capture were incorrect");
    require(observations[0].values == std::vector<std::optional<bool>>{true} &&
                observations[0].changed == std::vector<row_id_t>{row},
            "boolean TSF addition lost its value or row delta");
    require(observations[1].values == std::vector<std::optional<bool>>{false} &&
                observations[1].changed == std::vector<row_id_t>{row},
            "boolean TSF update lost its value or row delta");
    require(observations[2].values == std::vector<std::optional<bool>>{std::nullopt} &&
                observations[2].changed == std::vector<row_id_t>{row},
            "boolean TSF null update lost its validity or row delta");
    require(observations[3].values.empty() && observations[3].removed == std::vector<row_id_t>{row},
            "boolean TSF removal lost its row delta");
}

void test_boolean_expression_operators_and_filter() {
    using namespace hg;
    using namespace hg::frame;
    using namespace hg::literals;

    struct expected_row {
        row_id_t id{};
        std::optional<bool> lhs;
        std::optional<bool> rhs;
        bool live{true};
    };
    struct observed_cell {
        row_id_t id{};
        std::optional<bool> value;
        bool operator==(const observed_cell &) const = default;
    };
    struct observation {
        bool and_valid{};
        bool or_valid{};
        bool not_valid{};
        std::vector<observed_cell> and_values;
        std::vector<observed_cell> or_values;
        std::vector<observed_cell> not_values;
        std::vector<row_id_t> and_changed;
        std::vector<row_id_t> and_removed;
        std::vector<row_id_t> or_changed;
        std::vector<row_id_t> or_removed;
        std::vector<row_id_t> not_changed;
        std::vector<row_id_t> not_removed;
        std::vector<row_id_t> filtered_rows;
        std::vector<row_id_t> filtered_changed;
        std::vector<row_id_t> filtered_removed;
        std::vector<observed_cell> scalar_broadcast_values;
    };

    using NullableBoolPair = std::pair<std::optional<bool>, std::optional<bool>>;
    const auto rows = std::array<NullableBoolPair, 9>{
        NullableBoolPair{false, false}, NullableBoolPair{false, true}, NullableBoolPair{false, std::nullopt},
        NullableBoolPair{true, false}, NullableBoolPair{true, true}, NullableBoolPair{true, std::nullopt},
        NullableBoolPair{std::nullopt, false}, NullableBoolPair{std::nullopt, true},
        NullableBoolPair{std::nullopt, std::nullopt}};
    const auto and_table = std::array<std::optional<bool>, 9>{
        false, false, false, false, true, std::nullopt, false, std::nullopt, std::nullopt};
    const auto or_table = std::array<std::optional<bool>, 9>{
        false, true, std::nullopt, true, true, true, std::nullopt, true, std::nullopt};
    auto expected = std::vector<expected_row>{};
    expected.reserve(261);
    auto expected_history = std::vector<std::vector<expected_row>>{};
    auto observations = std::vector<observation>{};
    auto row_ids = std::array<row_id_t, 261>{};

    const auto write = node([&](In<TS<i64>> tick, Out<TSF<BooleanOperandsFrame>> output) {
        if (*tick == 0) {
            for (auto index = std::size_t{}; index != 260; ++index) {
                const auto [lhs, rhs] = rows[index % rows.size()];
                const auto id = output.add(Row<BooleanOperandsFrame>{.lhs = lhs, .rhs = rhs});
                row_ids[index] = id;
                expected.push_back({id, lhs, rhs});
            }
            expected_history.push_back(expected);
            return;
        }

        auto &first = *std::ranges::find(expected, row_ids[0], &expected_row::id);
        output.set(first.id, RowPatch<BooleanOperandsFrame>{.lhs = true});
        first.lhs = true;

        auto &second = *std::ranges::find(expected, row_ids[1], &expected_row::id);
        output.set(second.id, RowPatch<BooleanOperandsFrame>{.rhs = std::nullopt});
        second.rhs = std::nullopt;

        require(output.erase(row_ids[8]), "Boolean expression source could not remove its ninth row");
        std::ranges::find(expected, row_ids[8], &expected_row::id)->live = false;

        const auto id = output.add(Row<BooleanOperandsFrame>{.lhs = true, .rhs = std::nullopt});
        row_ids[260] = id;
        expected.push_back({id, true, std::nullopt});
        expected_history.push_back(expected);
    });

    const auto observe = node([&](In<TSC<bool>> and_result, In<TSC<bool>> or_result,
                                  In<TSC<bool>> not_result, In<TSC<bool>> scalar_broadcast,
                                  In<TSF<BooleanOperandsFrame>, optional> filtered, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        const auto record_column = [](const auto &input, auto &values, auto &changed, auto &removed) {
            input.for_each_row([&](row_id_t id, std::size_t) { values.push_back({id, input.cell(id)}); });
            input.for_each_changed([&](row_id_t id) { changed.push_back(id); });
            input.for_each_removed([&](row_id_t id) { removed.push_back(id); });
            std::ranges::sort(values, {}, &observed_cell::id);
            std::ranges::sort(changed);
            std::ranges::sort(removed);
        };

        auto result = observation{.and_valid = and_result.valid(),
                                  .or_valid = or_result.valid(),
                                  .not_valid = not_result.valid()};
        record_column(and_result, result.and_values, result.and_changed, result.and_removed);
        record_column(or_result, result.or_values, result.or_changed, result.or_removed);
        record_column(not_result, result.not_values, result.not_changed, result.not_removed);
        scalar_broadcast.for_each_row([&](row_id_t id, std::size_t) {
            result.scalar_broadcast_values.push_back({id, scalar_broadcast.cell(id)});
        });
        std::ranges::sort(result.scalar_broadcast_values, {}, &observed_cell::id);
        filtered.for_each_row([&](row_id_t id, std::size_t) { result.filtered_rows.push_back(id); });
        filtered.for_each_changed([&](row_id_t id) { result.filtered_changed.push_back(id); });
        filtered.for_each_removed([&](row_id_t id) { result.filtered_removed.push_back(id); });
        std::ranges::sort(result.filtered_rows);
        std::ranges::sort(result.filtered_changed);
        std::ranges::sort(result.filtered_removed);
        observations.push_back(std::move(result));
        output.set(*tick);
    });

    const auto graph = [&](wp<TS<i64>> tick) {
        const auto source = write(tick);
        const auto and_result = bind_expression(source, col("lhs") && col("rhs"));
        const auto or_result = bind_expression(source, col("lhs") || col("rhs"));
        const auto not_result = bind_expression(source, !col("lhs"));
        const auto scalar_broadcast = bind_expression(source, col("lhs") || true);
        const auto filtered = filter(source, col("lhs") || col("rhs"));
        return observe(and_result, or_result, not_result, scalar_broadcast, filtered, tick);
    };

    const auto result = hg::run_graph(graph, std::array<i64, 2>{0, 1});
    require(result.equals<i64>({0, 1}) && observations.size() == 2,
            "Boolean expression graph did not evaluate both source cycles");

    const auto table_index = [](std::optional<bool> value) {
        return value ? (*value ? std::size_t{1} : std::size_t{0}) : std::size_t{2};
    };
    const auto expected_cells = [&](std::size_t tick, const auto &table) {
        auto values = std::vector<observed_cell>{};
        for (const auto &row : expected_history[tick]) {
            if (!row.live)
                continue;
            const auto index = table_index(row.lhs) * 3 + table_index(row.rhs);
            values.push_back({row.id, table[index]});
        }
        std::ranges::sort(values, {}, &observed_cell::id);
        return values;
    };
    const auto expected_not = [&](std::size_t tick) {
        auto values = std::vector<observed_cell>{};
        for (const auto &row : expected_history[tick])
            if (row.live)
                values.push_back({row.id, row.lhs ? std::optional<bool>{!*row.lhs} : std::nullopt});
        std::ranges::sort(values, {}, &observed_cell::id);
        return values;
    };
    const auto expected_scalar_broadcast = [&](std::size_t tick) {
        auto values = std::vector<observed_cell>{};
        for (const auto &row : expected_history[tick])
            if (row.live)
                values.push_back({row.id, true});
        std::ranges::sort(values, {}, &observed_cell::id);
        return values;
    };
    const auto expected_filter_rows = [&](std::size_t tick) {
        auto ids = std::vector<row_id_t>{};
        for (const auto &row : expected_history[tick]) {
            if (!row.live)
                continue;
            const auto index = table_index(row.lhs) * 3 + table_index(row.rhs);
            if (or_table[index] == true)
                ids.push_back(row.id);
        }
        std::ranges::sort(ids);
        return ids;
    };

    require(observations[0].and_valid && observations[0].or_valid && observations[0].not_valid &&
                observations[0].and_values == expected_cells(0, and_table) &&
                observations[0].or_values == expected_cells(0, or_table) &&
                observations[0].not_values == expected_not(0) &&
                observations[0].scalar_broadcast_values == expected_scalar_broadcast(0),
            "Boolean expression operators produced incorrect nullable truth-table values");
    require(observations[0].filtered_rows == expected_filter_rows(0),
            "unbound Boolean filter selected an incorrect number of rows");
    require(observations[1].and_valid && observations[1].or_valid && observations[1].not_valid &&
                observations[1].and_values == expected_cells(1, and_table) &&
                observations[1].or_values == expected_cells(1, or_table) &&
                observations[1].not_values == expected_not(1) &&
                observations[1].scalar_broadcast_values == expected_scalar_broadcast(1),
            "Boolean expressions did not preserve nulls across updates and row removal");
    require(observations[1].and_changed == std::vector<row_id_t>{row_ids[0], row_ids[1], row_ids[260]} &&
                observations[1].and_removed == std::vector<row_id_t>{row_ids[8]} &&
                observations[1].or_changed == std::vector<row_id_t>{row_ids[0], row_ids[1], row_ids[260]} &&
                observations[1].or_removed == std::vector<row_id_t>{row_ids[8]} &&
                observations[1].not_changed == std::vector<row_id_t>{row_ids[0], row_ids[260]} &&
                observations[1].not_removed == std::vector<row_id_t>{row_ids[8]},
            "Boolean expressions did not propagate row additions, modifications, and removals");
    require(observations[1].filtered_rows == expected_filter_rows(1) &&
                std::ranges::binary_search(observations[1].filtered_rows, row_ids[0]) &&
                !std::ranges::binary_search(observations[1].filtered_rows, row_ids[1]) &&
                observations[1].filtered_changed == std::vector<row_id_t>{row_ids[0], row_ids[260]} &&
                observations[1].filtered_removed == std::vector<row_id_t>{row_ids[1]},
            "unbound Boolean filter did not apply predicate membership deltas");

    const auto gate_source = node([](In<TS<i64>> tick, Out<TS<bool>> gate) {
        switch (*tick) {
        case 0:
            gate.set(true);
            break;
        case 1:
            gate.invalidate();
            break;
        case 2:
            gate.set(false);
            break;
        default:
            break;
        }
    });
    struct gate_observation {
        bool valid{};
        std::vector<std::optional<bool>> cells;
    };
    const auto gate_frame = node([](In<TS<i64>> tick, Out<TSF<BooleanFrameCell>> output) {
        if (*tick == 0)
            output.add(Row<BooleanFrameCell>{.value = false});
    });
    auto gate_observations = std::vector<gate_observation>{};
    const auto observe_gate = node([&](In<TSC<bool>, optional> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = gate_observation{.valid = input.valid()};
        input.for_each_row([&](row_id_t id, std::size_t) { result.cells.push_back(input.cell(id)); });
        gate_observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto gate_graph = [&](wp<TS<i64>> tick) {
        const auto source = gate_frame(tick);
        const auto gate = gate_source(tick);
        return observe_gate(bind_expression(source, col("value") && param("gate"), "gate"_n = gate), tick);
    };
    const auto gate_result = hg::run_graph(gate_graph, std::array<i64, 4>{0, 1, 2, 3});
    require(gate_result.equals<i64>({0, 1, 2, 3}) && gate_observations.size() == 4 &&
                gate_observations[0].valid && !gate_observations[1].valid && gate_observations[2].valid &&
                gate_observations[0].cells == std::vector<std::optional<bool>>(1, false) &&
                gate_observations[2].cells == std::vector<std::optional<bool>>(1, false) &&
                gate_observations[3].valid &&
                gate_observations[3].cells == std::vector<std::optional<bool>>(1, false),
            "captured Boolean time-series validity did not follow HG dependency invalidation");
}

void test_filter_tsf_tick_capture() {
    using namespace hg;
    using namespace hg::frame;

    const auto write = node<filter_writer>();
    const auto graph = [&](wp<TS<i64>> command) { return filter(write(command), col("size") > i64{4}); };
    const auto result = hg::run_graph(graph, {0, 1, 4});
    require(result.equals({{},
                          {{"first", {{"size", i64{5}}, {"bid", 10.5}, {"ask", 10.0}}}},
                          {{"first", literal::REMOVED}}}),
            "filtered TSF capture did not preserve row inclusion and removal");
}

void test_tsc_view_and_computed_capture_rebinds_overlapping_row_ids() {
    using namespace hg;
    using namespace hg::frame;

    const auto first_source = node([](In<TS<i64>> command, Out<TSF<Quotes>> output) {
        if (*command == 0)
            output.clear();
        else if (*command == 1)
            static_cast<void>(output.add(
                Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{std::nullopt}, .ask = Cell<double>{10.0}}));
    });
    const auto second_source = node([](In<TS<i64>> command, Out<TSF<Quotes>> output) {
        if (*command == 0)
            output.clear();
        else if (*command == 1)
            static_cast<void>(output.add(
                Quotes<Cell>{.size = Cell<i64>{8}, .bid = Cell<double>{20.5}, .ask = Cell<double>{20.0}}));
    });

    const auto bind_view = node([](In<TSC<double>> first, In<TSC<double>> second, In<TS<i64>> selection,
                                   Out<TSC<double>, view> output) {
        output.bind(*selection == 0 ? first : second);
    });
    const auto view_graph = [&](wp<TS<i64>> command, wp<TS<i64>> selection) {
        const auto first = first_source(command);
        const auto second = second_source(command);
        return bind_view(select_column<"bid">(first), select_column<"bid">(second), selection);
    };
    const auto view = hg::run_graph(view_graph, {0, 1, literal::SKIP}, {0, 0, 1});
    require(view.equals({{},
                         {{"first", NULL_VALUE}},
                         {{"first", literal::REMOVED}, {"second", 20.5}}}),
            "TSC view capture did not remove the old domain before adding an overlapping row ID");

    const auto bind_computed = node([](In<TSC<double>> first, In<TSC<double>> second, In<TS<i64>> selection,
                                       Out<TSC<double>, computed<>> output) {
        const auto input = *selection == 0 ? first : second;
        output.bind(input);
        input.for_each_row([&](row_id_t id, std::size_t) {
            const auto value = input.cell(id);
            if (value)
                output.set(id, *value * 2.0);
            else
                output.set(id, std::nullopt);
        });
    });
    const auto computed_graph = [&](wp<TS<i64>> command, wp<TS<i64>> selection) {
        const auto first = first_source(command);
        const auto second = second_source(command);
        return bind_computed(select_column<"bid">(first), select_column<"bid">(second), selection);
    };
    const auto computed = hg::run_graph(computed_graph, {0, 1, literal::SKIP}, {0, 0, 1});
    require(computed.equals({{},
                             {{"first", NULL_VALUE}},
                             {{"first", literal::REMOVED}, {"second", 41.0}}}),
            "computed TSC capture did not remove the old domain before adding an overlapping row ID");
}

void test_tsf_view_capture_rebinds_overlapping_row_ids() {
    using namespace hg;
    using namespace hg::frame;

    const auto first_source = node([](In<TS<i64>> command, Out<TSF<Quotes>> output) {
        if (*command == 0)
            output.clear();
        else if (*command == 1)
            static_cast<void>(output.add(
                Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5}, .ask = Cell<double>{10.0}}));
    });
    const auto second_source = node([](In<TS<i64>> command, Out<TSF<Quotes>> output) {
        if (*command == 0)
            output.clear();
        else if (*command == 1)
            static_cast<void>(output.add(
                Quotes<Cell>{.size = Cell<i64>{8}, .bid = Cell<double>{20.5}, .ask = Cell<double>{20.0}}));
    });
    const auto select = node([](In<TSF<Quotes>, optional> first, In<TSF<Quotes>, optional> second,
                                In<TS<i64>> selection, Out<TSF<Quotes>, view> output) {
        if (*selection == 0)
            output.bind_projection(first, columns<"size", "bid", "ask">());
        else
            output.bind_projection(second, columns<"size", "bid", "ask">());
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> selection) {
        return select(first_source(command), second_source(command), selection);
    };
    const auto result = hg::run_graph(graph, {0, 1, literal::SKIP}, {0, 0, 1});
    require(result.equals({
                {},
                {{"first", {{"size", i64{5}}, {"bid", 10.5}, {"ask", 10.0}}}},
                {{"first", literal::REMOVED}, {"second", {{"size", i64{8}}, {"bid", 20.5}, {"ask", 20.0}}}},
            }),
            "TSF view capture did not process removal before an addition reusing the same row ID");
}

struct capture_writer_state {
    row_id_t row{no_row};
};

struct unkeyed_frame_capture_writer {
    In<TS<i64>> command;
    State<capture_writer_state> state;
    Out<TSF<Quotes>> output;

    void evaluate() const {
        switch (*command) {
        case 1:
            state->row = output.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                                 .ask = Cell<double>{std::nullopt}});
            return;
        case 2:
            output.set(state->row, RowPatch<Quotes>{.bid = 11.5});
            return;
        case 3:
            require(output.erase(state->row), "unkeyed capture writer could not remove its row");
            return;
        case 4:
            state->row = output.add(Quotes<Cell>{.size = Cell<i64>{6}, .bid = Cell<double>{12.5},
                                                 .ask = Cell<double>{13.5}});
            return;
        case 5:
            output.invalidate();
            return;
        case 6:
            output.clear();
            return;
        case 7:
            return;
        case 8:
            state->row = output.add(Quotes<Cell>{.size = Cell<i64>{7}, .bid = Cell<double>{14.5},
                                                 .ask = Cell<double>{15.5}});
            return;
        default:
            throw std::runtime_error{"unknown unkeyed frame capture command"};
        }
    }
};

struct column_capture_writer {
    In<TS<i64>> command;
    State<capture_writer_state> state;
    Out<TSC<i64>> output;

    void evaluate() const {
        switch (*command) {
        case 1:
            state->row = output.add(10);
            return;
        case 2:
            output.set(state->row, std::nullopt);
            return;
        case 3:
            output.set(state->row, 11);
            return;
        case 4:
            require(output.erase(state->row), "TSC capture writer could not remove its row");
            return;
        case 5:
            state->row = output.add(30);
            return;
        case 6:
            output.invalidate();
            return;
        case 7:
            output.clear();
            return;
        case 8:
            return;
        case 9:
            state->row = output.add(40);
            return;
        default:
            throw std::runtime_error{"unknown TSC capture command"};
        }
    }
};

struct ambiguous_column_capture_state {
    row_id_t first{no_row};
    row_id_t second{no_row};
};

struct ambiguous_column_capture_writer {
    In<TS<i64>> command;
    State<ambiguous_column_capture_state> state;
    Out<TSC<i64>> output;

    void evaluate() const {
        switch (*command) {
        case 1:
            state->first = output.add(10);
            state->second = output.add(10);
            return;
        case 2:
            output.set(state->first, 11);
            output.set(state->second, 12);
            return;
        default:
            throw std::runtime_error{"unknown ambiguous column capture command"};
        }
    }
};

struct distinct_column_capture_state {
    row_id_t first{no_row};
    row_id_t second{no_row};
};

struct distinct_column_capture_writer {
    In<TS<i64>> command;
    State<distinct_column_capture_state> state;
    Out<TSC<i64>> output;

    void evaluate() const {
        switch (*command) {
        case 1:
            state->first = output.add(10);
            state->second = output.add(20);
            return;
        case 2:
            output.set(state->first, 11);
            output.set(state->second, 21);
            return;
        case 3:
            output.set(state->first, 12);
            output.set(state->second, 22);
            return;
        default:
            throw std::runtime_error{"unknown distinct column capture command"};
        }
    }
};

void test_unkeyed_tsf_capture_matches_named_row_histories() {
    using namespace hg;
    using namespace hg::frame;

    const auto write = node<unkeyed_frame_capture_writer>();
    const auto graph = [&](wp<TS<i64>> command) { return write(command); };
    const auto result = hg::run_graph(graph, {1, 2, 3, 4, 5, 6, 7, 8});
    const auto matches = [&](const literal::TimeSeriesLiteral &patch, const literal::TimeSeriesLiteral &final_add) {
        return result.equals({
            {{"first", {{"size", i64{5}}, {"bid", 10.5}}}},
            patch,
            {{"first", literal::REMOVED}},
            {{"second", {{"size", i64{6}}, {"bid", 12.5}, {"ask", 13.5}}}},
            literal::INVALID,
            literal::TimeSeriesLiteral{},
            literal::SKIP,
            final_add,
        });
    };
    require(result.size() == 8 && matches({{"first", {{"bid", 11.5}}}},
                                          {{"third", {{"size", i64{7}}, {"bid", 14.5}, {"ask", 15.5}}}}),
            "unkeyed TSF capture did not match named row histories across reuse and invalidation");

    const auto removal_name_reuse_rejected = !result.equals({
            {{"first", {{"size", i64{5}}, {"bid", 10.5}}}},
            {{"first", {{"bid", 11.5}}}},
            {{"first", literal::REMOVED}},
            {{"first", {{"size", i64{6}}, {"bid", 12.5}, {"ask", 13.5}}}},
            literal::INVALID, literal::TimeSeriesLiteral{}, literal::SKIP,
            {{"third", {{"size", i64{7}}, {"bid", 14.5}, {"ask", 15.5}}}},
        });

    const auto invalidation_name_reuse_rejected = !result.equals({
            {{"first", {{"size", i64{5}}, {"bid", 10.5}}}},
            {{"first", {{"bid", 11.5}}}},
            {{"first", literal::REMOVED}},
            {{"second", {{"size", i64{6}}, {"bid", 12.5}, {"ask", 13.5}}}},
            literal::INVALID, literal::TimeSeriesLiteral{}, literal::SKIP,
            {{"second", {{"size", i64{7}}, {"bid", 14.5}, {"ask", 15.5}}}},
        });
    require(removal_name_reuse_rejected && invalidation_name_reuse_rejected,
            "unkeyed TSF comparison allowed a name to identify another row lifetime");

    const auto accepted_extra_patch_field = matches({{"first", {{"size", i64{5}}, {"bid", 11.5}}}},
        {{"third", {{"size", i64{7}}, {"bid", 14.5}, {"ask", 15.5}}}});
    const auto accepted_missing_patch_field = matches({{"first", {}}},
        {{"third", {{"size", i64{7}}, {"bid", 14.5}, {"ask", 15.5}}}});
    require(!accepted_extra_patch_field && !accepted_missing_patch_field,
            "unkeyed TSF comparison did not require the exact sparse patch fields");
}

void test_tsc_capture_matches_named_row_histories() {
    using namespace hg;
    using namespace hg::frame;

    const auto write = node<column_capture_writer>();
    const auto graph = [&](wp<TS<i64>> command) { return write(command); };
    const auto result = hg::run_graph(graph, {1, 2, 3, 4, 5, 6, 7, 8, 9});
    require(result.size() == 9 && result.equals({
                {{"first", i64{10}}},
                {{"first", NULL_VALUE}},
                {{"first", i64{11}}},
                {{"first", literal::REMOVED}},
                {{"second", i64{30}}},
                literal::INVALID,
                literal::TimeSeriesLiteral{},
                literal::SKIP,
                {{"third", i64{40}}},
            }),
            "TSC capture did not match named row histories across nulls, reuse, and invalidation");
}

void test_tsc_capture_disambiguates_complete_row_histories() {
    using namespace hg;
    using namespace hg::frame;

    const auto write = node<ambiguous_column_capture_writer>();
    const auto graph = [&](wp<TS<i64>> command) { return write(command); };
    const auto result = hg::run_graph(graph, {1, 2});
    const auto first_assignment = result.equals({
        {{"left", i64{10}}, {"right", i64{10}}},
        {{"left", i64{11}}, {"right", i64{12}}},
    });
    const auto second_assignment = result.equals({
        {{"left", i64{10}}, {"right", i64{10}}},
        {{"left", i64{12}}, {"right", i64{11}}},
    });
    require(first_assignment && second_assignment && result.equals({
                {{"left", i64{10}}, {"right", i64{10}}},
                {{"left", i64{11}}, {"right", i64{12}}},
            }),
            "TSC comparison did not treat identical additions as interchangeable or reset between comparisons");

    const auto identical = hg::run_graph(graph, {1});
    require(identical.equals({{{"left", i64{10}}, {"right", i64{10}}}}),
            "TSC comparison did not treat identical complete histories as interchangeable");

    const auto distinct_write = node<distinct_column_capture_writer>();
    const auto distinct_graph = [&](wp<TS<i64>> command) { return distinct_write(command); };
    const auto distinct = hg::run_graph(distinct_graph, {1, 2, 3});
    const auto matches_distinct_histories = [&] {
        return distinct.equals({
            {{"a", i64{10}}, {"b", i64{20}}},
            {{"a", i64{11}}, {"b", i64{21}}},
            {{"a", i64{12}}, {"b", i64{22}}},
        });
    };
    const auto matches_crossed_histories = [&] {
        return distinct.equals({
                {{"a", i64{10}}, {"b", i64{20}}},
                {{"a", i64{11}}, {"b", i64{21}}},
                {{"a", i64{22}}, {"b", i64{12}}},
            });
    };
    require(matches_distinct_histories() && !matches_crossed_histories() && matches_distinct_histories(),
            "TSC capture matched equal per-tick value sets with different complete row histories");
}

void test_tsc_double_capture_matches_named_row_histories() {
    using namespace hg;
    using namespace hg::frame;

    const auto identity = [](wp<TSC<double>> input) { return input; };
    const auto result = hg::run_graph(identity, hg::input<TSC<double>>({{1.0, NULL_VALUE}}));
    require(result.equals({{{"a", 1.0}, {"b", NULL_VALUE}}}),
            "TSC<double> capture did not compare named rows and null cells");
}

void test_keyed_tsf_capture_treats_omitted_added_cells_as_null() {
    using namespace hg;
    using namespace hg::frame;

    const auto identity = [](wp<TSF<KeyedQuotes>> input) { return input; };
    const auto result = hg::run_graph(identity, {{}, {{{"id", i64{7}}}}});
    require(result.equals({{}, {{{"id", i64{7}}}}}),
            "keyed TSF capture did not treat omitted addition cells as null");
}

void test_tsf_capture_reference_base_output_with_derived_runtime() {
    using namespace hg;
    using namespace hg::frame;

    const auto forward = node([](In<REF<TSF<KeyedQuotesBase>>> input,
                                 Out<REF<TSF<KeyedQuotesBase>>> output) { output.copy(input); });
    const auto graph = [&](wp<TSF<KeyedQuotesBase>> input) { return forward(input); };
    const auto &runtime = frame_time_series_runtime_type<KeyedQuotesDerived>(TSF<KeyedQuotesDerived>::type());
    const auto result = hg::run_graph(
        graph, hg::input(runtime.type(), {literal::TimeSeriesLiteral{},
                                        {{{"id", i64{7}}, {"price", 10.0}, {"bid", 20.0}}}}));
    require(result.equals({{}, {{{"id", i64{7}}, {"price", 10.0}, {"bid", 20.0}}}}),
            "reference-to-value capture lost Derived TSF fields under a Base reference declaration");
}

void test_keyed_tsf_capture_uses_actual_derived_schema() {
    using namespace hg;
    using namespace hg::frame;

    const auto identity = [](wp<TSF<KeyedQuotesBase>> input) { return input; };
    const auto &runtime = frame_time_series_runtime_type<KeyedQuotesDerived>(TSF<KeyedQuotesDerived>::type());
    const auto result = hg::run_graph(
        identity,
        hg::input(runtime.type(),
                       {literal::TimeSeriesLiteral{},
                        {{{"id", i64{5}}, {"price", 10.0}, {"bid", 20.0}}}}));
    require(result.equals({{}, {{{"id", i64{5}}, {"price", 10.0}, {"bid", 20.0}}}}),
            "keyed TSF capture did not compare the actual Derived schema through a Base output");
}

void test_keyed_tsf_capture_uses_keyed_runtime_schema_for_unkeyed_base_output() {
    using namespace hg;
    using namespace hg::frame;

    const auto identity = [](wp<TSF<UnkeyedQuotesBase>> input) { return input; };
    const auto &runtime = frame_time_series_runtime_type<KeyedQuotesDerivedFromUnkeyed>(
        TSF<KeyedQuotesDerivedFromUnkeyed>::type());
    const auto result = hg::run_graph(
        identity,
        hg::input(runtime.type(),
                       {literal::TimeSeriesLiteral{},
                        {{{"id", i64{5}}, {"price", 10.0}, {"bid", 9.0}}}}));
    require(result.equals({{}, {{{"id", i64{5}}, {"price", 10.0}, {"bid", 9.0}}}}),
            "keyed TSF capture did not use the actual keyed runtime schema for a Base output");
}

void test_keyed_tsf_capture_uses_runtime_schema() {
    using namespace hg;
    using namespace hg::frame;

    const auto fields = std::array{
        SchemaField{util::symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{util::symbol{"price"}, &cpp_scalar_type<double>()},
    };
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &series_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto &runtime = frame_time_series_runtime_type<SCHEMA>(series_type);
    const auto identity = [](wp<TSF<SCHEMA>> input) { return input; };
    const auto result = hg::run_graph(
        identity, hg::input(runtime.type(), {literal::TimeSeriesLiteral{}, {{{"id", i64{5}}, {"price", 10.0}}}}));
    require(result.equals({{}, {{{"id", i64{5}}, {"price", 10.0}}}}),
            "keyed TSF capture did not parse its runtime-defined schema");
}

void test_keyed_tsf_capture_supports_null_composite_keys() {
    using namespace hg;
    using namespace hg::frame;

    const auto identity = [](wp<TSF<CompositeKeyRows>> input) { return input; };
    const auto &runtime = frame_time_series_runtime_type<CompositeKeyRows>(TSF<CompositeKeyRows>::type());
    const auto result = hg::run_graph(
        identity,
        hg::input(runtime.type(),
                       {literal::TimeSeriesLiteral{},
                        {{{"id", NULL_VALUE}, {"sequence", i64{4}}, {"price", 20.0}, {"value", i64{8}}}},
                        {literal::REMOVE({{"id", NULL_VALUE}, {"sequence", i64{4}}})}}));
    require(result.equals({{},
                           {{{"id", NULL_VALUE}, {"sequence", i64{4}}, {"price", 20.0}, {"value", i64{8}}}},
                           {literal::REMOVE({{"id", NULL_VALUE}, {"sequence", i64{4}}})}}),
            "keyed TSF capture did not match a null component in a composite key");
}

void test_keyed_tsf_capture_invalidates_and_revalidates_without_old_deltas() {
    using namespace hg;
    using namespace hg::frame;

    const auto identity = [](wp<TSF<KeyedQuotes>> input) { return input; };
    const auto &runtime = frame_time_series_runtime_type<KeyedQuotes>(TSF<KeyedQuotes>::type());
    const auto result = hg::run_graph(
        identity,
        hg::input(runtime.type(),
                       {{{{"id", i64{1}}, {"price", 10.0}}}, literal::INVALID, literal::TimeSeriesLiteral{}}));
    require(result.equals({{{{"id", i64{1}}, {"price", 10.0}}}, literal::INVALID, literal::TimeSeriesLiteral{}}),
            "keyed TSF capture leaked old row changes into an empty revalidated frame");
}

void test_keyed_tsf_capture_rejects_missing_actual_patch_fields() {
    using namespace hg;
    using namespace hg::frame;

    const auto identity = [](wp<TSF<CompositeKeyRows>> input) { return input; };
    const auto &runtime = frame_time_series_runtime_type<CompositeKeyRows>(TSF<CompositeKeyRows>::type());
    const auto result = hg::run_graph(
        identity,
        hg::input(runtime.type(),
                       {literal::TimeSeriesLiteral{},
                        {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 10.0}, {"value", i64{4}}}},
                        {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 11.0}, {"value", i64{5}}}}}));
    require(!result.equals({{},
                            {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 10.0}, {"value", i64{4}}}},
                            {{{"id", i64{1}}, {"sequence", i64{1}}, {"price", 11.0}}}}),
            "keyed TSF capture accepted an expected patch that omitted an actual modified field");
}

void test_borrowed_tsf_input_with_native_and_view_runtimes() {
    using namespace hg;
    using namespace hg::frame;

    const auto child_graph = make_borrowed_frame_graph();
    borrowed_frame_runner::compiled_graph = std::addressof(child_graph);
    const auto write = node<tsf_writer>();
    const auto run_borrowed = node<borrowed_frame_runner>();
    const auto commands = std::array<i64, 2>{1, 2};

    const auto run = [&](auto graph, const TimeSeriesRuntimeType &expected_runtime) {
        borrowed_frame_sink::observations.clear();
        borrowed_frame_sink::expected_bid_values = nullptr;
        borrowed_frame_sink::expected_data = nullptr;
        borrowed_frame_runner::child = nullptr;
        borrowed_frame_runner::evaluator = nullptr;

        const auto result = hg::run_graph(graph, commands);
        require(result.size() == commands.size() && borrowed_frame_sink::observations.size() == commands.size(),
                "borrowed TSF sink did not run for every graph cycle");
        const auto &first = borrowed_frame_sink::observations[0];
        const auto &second = borrowed_frame_sink::observations[1];
        require(first.runtime_type == std::addressof(expected_runtime) &&
                    second.runtime_type == std::addressof(expected_runtime),
                "borrowed TSF input changed its runtime descriptor");
        require(first.zero_copy_source && second.zero_copy_source,
                "borrowed TSF input changed its source storage pointer");
        require(first.zero_copy_column && second.zero_copy_column,
                "borrowed TSF input changed its column storage pointer");
        require(first.rows == std::vector<row_id_t>{0} && second.rows == std::vector<row_id_t>{0} &&
                    first.sizes == std::vector<std::optional<i64>>{5} &&
                    second.sizes == std::vector<std::optional<i64>>{5} &&
                    first.bids == std::vector<std::optional<double>>{10.5} &&
                    second.bids == std::vector<std::optional<double>>{11.5} &&
                    first.asks == std::vector<std::optional<double>>{std::nullopt} &&
                    second.asks == std::vector<std::optional<double>>{std::nullopt},
                "borrowed TSF input changed row or cell values");
        require(first.modified && second.modified && second.last_updated > first.last_updated,
                "borrowed TSF input lost its modification state or time");
        require(second.changed == std::vector<row_id_t>{0} &&
                    second.size_modified.empty() && second.bid_modified == std::vector<row_id_t>{0} &&
                    second.ask_modified.empty(),
                "borrowed TSF input reported incorrect row or column deltas");
    };

    const auto native_graph = [&](wp<TS<i64>> command) {
        const auto frame = write(command);
        run_borrowed(frame, frame);
        return command;
    };
    run(native_graph, frame_time_series_runtime_type<Quotes>(TSF<Quotes>::type()));

    const auto view_graph = [&](wp<TS<i64>> command) {
        const auto frame = write(command);
        const auto view = project<Quotes, "size", "bid", "ask">(frame);
        run_borrowed(view, frame);
        return command;
    };
    run(view_graph, frame_view_time_series_runtime_type<Quotes>(TSF<Quotes>::type()));
}

void test_generic_tsf_input_schema_and_columns() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        std::size_t field_count{};
        std::array<util::symbol, 3> field_names{};
        std::optional<i64> size;
        std::optional<double> bid;
    };

    auto observations = std::vector<observation>{};
    auto selected_bids = std::vector<double>{};
    const auto write = node<tsf_writer>();
    const auto observe_selected = node([&](In<TSC<SCALAR>> input) {
        const auto column = input.input<double>();
        column.for_each_row(
            [&](row_id_t id, std::size_t) { selected_bids.push_back(column.cell(id).value()); });
    });
    const auto observe = node([&](In<TSF<SCHEMA>, optional> input, Out<TS<i64>> output) {
        require(&input.input_data().runtime_type() == &input.runtime_type(),
                "TSF input did not expose its input data");
        auto result = observation{};
        const auto &schema = input.schema();
        result.field_count = schema.field_count();
        for (auto index = std::size_t{}; index < result.field_count; ++index)
            result.field_names[index] = schema.field(index).name;

        if (input.valid()) {
            require(input.input_data().valid() == input.valid(), "TSF input data did not preserve validity");
            const auto rejects_column_index = [&](std::size_t index) {
                try {
                    static_cast<void>(input.column(index));
                } catch (const std::out_of_range &) {
                    return true;
                }
                return false;
            };
            require(rejects_column_index(schema.field_count()),
                    "generic TSF input accepted an ordinal at the field count");
            const auto wrapped_index = static_cast<std::size_t>(std::numeric_limits<item_id_t>::max()) + 1;
            require(rejects_column_index(wrapped_index),
                    "generic TSF input narrowed an invalid ordinal to a valid child index");
            auto row = row_id_t{};
            input.for_each_row([&](row_id_t id, std::size_t) { row = id; });
            result.size = input.column(0).view<i64>().cell(row);
            result.bid = input.column("bid").view<double>().cell(row);
        }

        observations.push_back(std::move(result));
        output.set(1);
    });
    const auto graph = [&](wp<TS<i64>> command) {
        const auto source = wp<TSF<SCHEMA>>{write(command)};
        static_cast<void>(observe_selected(select_column<"bid">(source)));
        return observe(source);
    };
    const auto commands = std::array<i64, 1>{1};
    static_cast<void>(hg::run_graph(graph, commands));

    require(observations.size() == 1 && observations[0].field_count == 3 &&
                observations[0].field_names ==
                    std::array{util::symbol{"size"}, util::symbol{"bid"}, util::symbol{"ask"}} &&
                observations[0].size == 5 && observations[0].bid == 10.5 && selected_bids == std::vector<double>{10.5},
            "generic TSF input did not expose its resolved schema and scalar-variable columns");
}

void test_typed_patch_rows_insert_nullable_rows() {
    using namespace hg;
    using namespace hg::frame;

    using row_values = std::tuple<std::optional<i64>, std::optional<double>, std::optional<double>>;
    struct observation {
        std::vector<row_id_t> rows;
        std::vector<row_values> values;
    };
    auto observations = std::vector<observation>{};

    const auto write = node([](In<TS<i64>> command, Out<TSF<Quotes>> output) {
        if (*command == 0)
            static_cast<void>(output.add(RowPatch<Quotes>{.bid = 10.5}));
        else
            static_cast<void>(output.add(RowPatch<Quotes>{}));
    });
    const auto observe = node([&](In<TSF<Quotes>> input, In<TS<i64>> command, Out<TS<i64>> output) {
        auto result = observation{};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.values.emplace_back(input.cell<0>(id), input.cell<1>(id), input.cell<2>(id));
        });
        observations.push_back(std::move(result));
        output.set(*command);
    });
    const auto graph = [&](wp<TS<i64>> command) { return observe(write(command), command); };
    const auto commands = std::array<i64, 2>{0, 1};
    const auto result = hg::run_graph(graph, commands);

    require(result.size() == 2 && observations.size() == 2 && observations[0].rows == std::vector<row_id_t>{0} &&
                observations[0].values == std::vector<row_values>{{std::nullopt, 10.5, std::nullopt}} &&
                observations[1].rows == std::vector<row_id_t>{0, 1} &&
                observations[1].values ==
                    std::vector<row_values>{{std::nullopt, 10.5, std::nullopt},
                                            {std::nullopt, std::nullopt, std::nullopt}},
            "typed RowPatch insertion did not initialize omitted fields to null");
}

void test_tsf_add_batch_mixed_nullable_values_and_rollback() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        std::vector<row_id_t> rows;
        std::vector<std::optional<i64>> keys;
        std::vector<std::optional<i64>> sequences;
        std::vector<std::optional<bool>> enabled;
        std::vector<std::optional<double>> values;
        std::vector<std::optional<std::string>> texts;
        std::vector<std::optional<symbol>> codes;
    };
    auto observed = std::vector<observation>{};

    const auto write = node([](In<TS<i64>> command, Out<TSF<BatchPayload>> output) {
        if (*command != 1)
            return;
        static_cast<void>(output.add(BatchPayload<Cell>{.key = std::nullopt,
                                                         .sequence = 1,
                                                         .enabled = true,
                                                         .value = 10.5,
                                                         .text = std::string_view{"alpha"},
                                                         .code = symbol{"A"}}));
        static_cast<void>(output.add(BatchPayload<Cell>{.key = std::nullopt,
                                                         .sequence = 2,
                                                         .enabled = std::nullopt,
                                                         .value = std::nullopt,
                                                         .text = std::nullopt,
                                                         .code = symbol{"B"}}));
        static_cast<void>(output.add(BatchPayload<Cell>{.key = 2,
                                                         .sequence = 1,
                                                         .enabled = false,
                                                         .value = 30.5,
                                                         .text = std::string_view{"gamma"},
                                                         .code = std::nullopt}));
    });

    const auto add_batch = node([&](In<TSF<BatchPayload>> input, In<TS<i64>> command,
                                    Out<TSF<BatchPayload>> output) {
        if (*command != 1)
            return;
        const auto erase_batch = []<cell_type Cell>(const ColumnBatch<Cell> &batch) {
            return ColumnBatch<>{batch.first_slot, batch.size, batch.values, batch.value_bit_offset,
                                 packed_column_value<Cell> ? std::size_t{1} : sizeof(cell_stored_t<Cell>) * 8,
                                 batch.valid};
        };
        auto source = input.value_view().value();
        auto batches = std::array<ColumnBatch<>, 6>{};
        const auto collect = [&](const auto &column, std::size_t index) {
            auto count = std::size_t{};
            column.batches([&](const auto &batch) {
                require(count == 0, "add_batch test source unexpectedly split a column into multiple batches");
                batches[index] = erase_batch(batch);
                ++count;
            });
            require(count == 1, "add_batch test source column has no batch");
        };
        collect(source.columns().key, 0);
        collect(source.columns().sequence, 1);
        collect(source.columns().enabled, 2);
        collect(source.columns().value, 3);
        collect(source.columns().text, 4);
        collect(source.columns().code, 5);

        auto empty_batches = batches;
        for (auto &batch : empty_batches)
            batch = batch.subspan(0, 0);
        auto empty_ids = std::array<row_id_t, 0>{};
        output.add_batch(empty_batches, empty_ids);
        require(!output.valid(), "empty add_batch published an output frame");

        const auto packed_enabled = std::array<std::uint8_t, 1>{0b00000100};
        const auto enabled_validity = std::array<std::uint8_t, 1>{0b00101000};
        batches[2] = ColumnBatch<>{0, 3, packed_enabled.data(), 2, 1,
                                   ColumnBatchValidity::from_bitmap(enabled_validity.data(), 3)};
        auto ids = std::array<row_id_t, 3>{no_row, no_row, no_row};
        output.add_batch(batches, ids);

        const auto candidate_keys = std::array<i64, 2>{99, 0};
        const auto candidate_sequences = std::array<i64, 2>{1, 1};
        const auto candidate_key_validity = std::array<std::uint8_t, 1>{0b00000001};
        auto duplicate_batches = std::array{
            ColumnBatch<>{0, 2, candidate_keys.data(), 0, sizeof(i64) * 8,
                          ColumnBatchValidity::from_bitmap(candidate_key_validity.data(), 0)},
            ColumnBatch<>{0, 2, candidate_sequences.data(), 0, sizeof(i64) * 8,
                          ColumnBatchValidity::all_valid()},
            ColumnBatch<>{0, 2, static_cast<const void *>(nullptr), 0, 1,
                          ColumnBatchValidity::all_invalid()},
            ColumnBatch<>{0, 2, static_cast<const void *>(nullptr), 0, sizeof(double) * 8,
                          ColumnBatchValidity::all_invalid()},
            ColumnBatch<>{0, 2, static_cast<const void *>(nullptr), 0, sizeof(cell_stored_t<string>) * 8,
                          ColumnBatchValidity::all_invalid()},
            ColumnBatch<>{0, 2, static_cast<const void *>(nullptr), 0, sizeof(cell_stored_t<symbol>) * 8,
                          ColumnBatchValidity::all_invalid()},
        };
        auto duplicate_ids = std::array<row_id_t, 2>{no_row, no_row};
        auto duplicate_rejected = false;
        try {
            output.add_batch(duplicate_batches, duplicate_ids);
        } catch (const std::invalid_argument &) {
            duplicate_rejected = true;
        }
        require(duplicate_rejected, "add_batch accepted a duplicate composite key with null key cells");

        const auto next_key = std::array<i64, 1>{99};
        const auto next_sequence = std::array<i64, 1>{1};
        auto next_batches = std::array{
            ColumnBatch<>{0, 1, next_key.data(), 0, sizeof(i64) * 8, ColumnBatchValidity::all_valid()},
            ColumnBatch<>{0, 1, next_sequence.data(), 0, sizeof(i64) * 8,
                          ColumnBatchValidity::all_valid()},
            ColumnBatch<>{0, 1, static_cast<const void *>(nullptr), 0, 1,
                          ColumnBatchValidity::all_invalid()},
            ColumnBatch<>{0, 1, static_cast<const void *>(nullptr), 0, sizeof(double) * 8,
                          ColumnBatchValidity::all_invalid()},
            ColumnBatch<>{0, 1, static_cast<const void *>(nullptr), 0, sizeof(cell_stored_t<string>) * 8,
                          ColumnBatchValidity::all_invalid()},
            ColumnBatch<>{0, 1, static_cast<const void *>(nullptr), 0, sizeof(cell_stored_t<symbol>) * 8,
                          ColumnBatchValidity::all_invalid()},
        };
        auto next_id = std::array<row_id_t, 1>{no_row};
        output.add_batch(next_batches, next_id);
        require(next_id[0] == 3, "add_batch rollback did not preserve row ID reuse");
    });

    const auto observe = node([&](In<TSF<BatchPayload>> input, In<TS<i64>> command, Out<TS<i64>> output) {
        auto result = observation{};
        if (input.valid()) {
            input.for_each_row([&](row_id_t id, std::size_t) {
                result.rows.push_back(id);
                result.keys.push_back(input.cell<0>(id));
                result.sequences.push_back(input.cell<1>(id));
                result.enabled.push_back(input.cell<2>(id));
                result.values.push_back(input.cell<3>(id));
                const auto text = input.cell<4>(id);
                result.texts.push_back(text ? std::optional<std::string>{std::string{*text}} : std::nullopt);
                result.codes.push_back(input.cell<5>(id));
            });
        }
        observed.push_back(std::move(result));
        output.set(*command);
    });

    const auto graph = [&](wp<TS<i64>> command) {
        return observe(add_batch(write(command), command), command);
    };
    const auto commands = std::array<i64, 1>{1};
    static_cast<void>(run_graph(graph, commands));

    require(observed.size() == 1 && observed[0].rows == std::vector<row_id_t>{0, 1, 2, 3} &&
                observed[0].keys == std::vector<std::optional<i64>>{std::nullopt, std::nullopt, 2, 99} &&
                observed[0].sequences == std::vector<std::optional<i64>>{1, 2, 1, 1} &&
                observed[0].enabled == std::vector<std::optional<bool>>{true, std::nullopt, false, std::nullopt} &&
                observed[0].values == std::vector<std::optional<double>>{10.5, std::nullopt, 30.5, std::nullopt} &&
                observed[0].texts ==
                    std::vector<std::optional<std::string>>{"alpha", std::nullopt, "gamma", std::nullopt} &&
                observed[0].codes ==
                    std::vector<std::optional<symbol>>{symbol{"A"}, symbol{"B"}, std::nullopt, std::nullopt},
            "TSF add_batch changed mixed, nullable, offset, or rolled-back cell values");
}

void test_runtime_schema_tsf_writes_and_named_projection() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        bool valid{};
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> prices;
    };
    auto observations = std::vector<observation>{};
    struct row_observation {
        std::vector<row_id_t> rows;
        std::vector<std::optional<i64>> sizes;
        std::vector<std::optional<double>> bids;
        std::vector<std::optional<double>> asks;
    };
    auto source_observations = std::vector<row_observation>{};

    const auto schema_fields = std::array{
        SchemaField{util::symbol{"size"}, &cpp_scalar_type<i64>()},
        SchemaField{util::symbol{"bid"}, &cpp_scalar_type<double>()},
        SchemaField{util::symbol{"ask"}, &cpp_scalar_type<double>()},
    };
    const auto &schema = anonymous_schema(schema_fields);
    auto empty_size = Column<i64>{std::vector<std::optional<i64>>{}};
    auto empty_bid = Column<double>{std::vector<std::optional<double>>{}};
    auto empty_ask = Column<double>{std::vector<std::optional<double>>{}};
    const auto seed_columns = std::array{ColumnView<>{empty_size.view()}, ColumnView<>{empty_bid.view()},
                                         ColumnView<>{empty_ask.view()}};
    auto memory = allocator{};
    auto seed = make_frame_value(memory, schema, 0, seed_columns);
    auto erased_seed = ScalarValue<>{seed, memory};

    auto seed_ticks = std::vector<std::optional<ScalarValue<>>>{};
    auto command_ticks = std::vector<std::optional<ScalarValue<>>>{};
    const auto commands = std::array<i64, 25>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
                                               12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24};
    for (const auto command : commands) {
        seed_ticks.emplace_back(erased_seed.view());
        command_ticks.emplace_back(ScalarValue<i64>{command});
    }
    const auto inputs = std::array{
        hg::GraphRunInput{erased_seed.runtime_type(), seed_ticks},
        hg::GraphRunInput{cpp_scalar_runtime_type<i64>(), command_ticks},
    };

    const auto write = node<runtime_schema_tsf_writer>();
    const auto pass_through = node([&](In<TSF<SCHEMA>, optional> input, In<TS<i64>> command,
                                       Out<TSF<SCHEMA>, view> output) {
        static_cast<void>(command);
        auto result = row_observation{};
        if (input.valid()) {
            const auto sizes = input.column("size").view<i64>();
            const auto bids = input.column("bid").view<double>();
            const auto asks = input.column("ask").view<double>();
            input.for_each_row([&](row_id_t id, std::size_t) {
                result.rows.push_back(id);
                result.sizes.push_back(sizes.cell(id));
                result.bids.push_back(bids.cell(id));
                result.asks.push_back(asks.cell(id));
            });
        }
        source_observations.push_back(std::move(result));
        const auto source_names = std::array{util::symbol{"size"}, util::symbol{"bid"}, util::symbol{"ask"}};
        static_cast<void>(output.bind_projection(input, std::span<const util::symbol>{source_names}));
    });
    const auto project = node([](In<TSF<SCHEMA>, optional> input, Out<TSF<BidOnly>, view> output) {
        const auto source_names = std::array{util::symbol{"bid"}};
        static_cast<void>(output.bind_projection(input, std::span<const util::symbol>{source_names}));
    });
    const auto observe = node([&](In<TSF<BidOnly>, optional> input, In<TS<i64>> command,
                                  Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid()};
        if (input.valid()) {
            input.for_each_row([&](row_id_t id, std::size_t) {
                result.rows.push_back(id);
                result.prices.push_back(input.cell<0>(id));
            });
        }
        observations.push_back(std::move(result));
        output.set(*command);
    });
    using namespace hg::literals;
    const auto graph = hg::graph("name"_n = "runtime_schema_tsf_writer", [&](wp<TS<Frame<SCHEMA>>> seed_input,
                                                                                wp<TS<i64>> command) {
        const auto frame = write(seed_input, command);
        return observe(project(pass_through(frame, command)), command);
    });
    const auto result = hg::run_graph(graph, std::span<const hg::GraphRunInput>{inputs});

    require(result.size() == commands.size() && observations.size() == commands.size(),
            "runtime-schema TSF writer graph missed a command cycle");
    require(!observations[0].valid && observations[1].rows == std::vector<row_id_t>{0} &&
                observations[1].prices == std::vector<std::optional<double>>{10.5} &&
                observations[2].rows == std::vector<row_id_t>{0} &&
                observations[2].prices == std::vector<std::optional<double>>{11.5},
            "runtime-schema TSF writer did not add or patch scalar row arguments");
    require(observations[3].rows == std::vector<row_id_t>{0, 1} &&
                observations[3].prices == std::vector<std::optional<double>>{11.5, 20.5} &&
                observations[4].prices == std::vector<std::optional<double>>{11.5, std::nullopt},
            "runtime-schema TSF writer did not adapt concrete rows or preserve unselected columns");
    require(observations[5].rows == std::vector<row_id_t>{0, 1} &&
                observations[5].prices == std::vector<std::optional<double>>{11.5, std::nullopt} &&
                observations[6].prices == std::vector<std::optional<double>>{11.5, std::nullopt} &&
                observations[7].prices == std::vector<std::optional<double>>{std::nullopt, std::nullopt} &&
                observations[8].rows == std::vector<row_id_t>{0, 1} &&
                observations[8].prices == std::vector<std::optional<double>>{std::nullopt, std::nullopt} &&
                observations[9].rows == std::vector<row_id_t>{0, 1, 2} &&
                observations[9].prices == std::vector<std::optional<double>>{std::nullopt, std::nullopt, 30.5} &&
                observations[10].rows == std::vector<row_id_t>{0, 1, 2, 3} &&
                observations[10].prices ==
                    std::vector<std::optional<double>>{std::nullopt, std::nullopt, 30.5, std::nullopt},
            "runtime-schema TSF validation or empty patch changed projected rows");
    require(source_observations.size() == commands.size() &&
                source_observations[11].rows == std::vector<row_id_t>{0, 1, 2, 3, 4} &&
                source_observations[11].sizes[4] == 9 && source_observations[11].bids[4] == 40.5 &&
                source_observations[11].asks[4] == 41.5 && source_observations[12].bids[4] == 42.5 &&
                !source_observations[13].bids[4] && source_observations[14].bids[5] == 50.5 &&
                !source_observations[14].sizes[5] && !source_observations[14].asks[5] &&
                source_observations[15].rows.size() == 7 && !source_observations[15].bids[6] &&
                source_observations[16].rows.size() == 7 && source_observations[17].sizes[4] == 9 &&
                source_observations[17].bids[4] == std::nullopt && source_observations[18].rows.size() == 7 &&
                source_observations[19].rows.size() == 7 && source_observations[20].rows.size() == 7 &&
                source_observations[21].sizes[4] == 9 && source_observations[21].bids[4] == std::nullopt &&
                source_observations[22].rows.size() == 8 && source_observations[22].sizes[7] == 70 &&
                source_observations[22].bids[7] == 71.5 && source_observations[22].asks[7] == 72.5 &&
                source_observations[23].bids[7] == 73.5 && source_observations[24].rows.size() == 9 &&
                source_observations[24].sizes[8] == 80 && source_observations[24].bids[8] == 81.5 &&
                !source_observations[24].asks[8],
            "generic typed row/patch adaptation changed cells, accepted invalid mappings, or exposed a shadowed field");
}

void test_generic_declared_tsf_rows_follow_resolved_cell_type() {
    using namespace hg;
    using namespace hg::frame;
    using observed_cell = std::variant<std::optional<i64>, std::optional<double>>;

    auto observations = std::vector<std::vector<observed_cell>>{};
    const auto write = node([](In<TS<Frame<GenericQuote>>> seed, In<TS<i64>> command,
                               Out<TSF<GenericQuote>> output) {
        static_cast<void>(seed);
        const auto &cell_type = *output.schema().field(0).type;
        const auto with_bid = [&](auto value, auto &&operation) {
            using Value = std::remove_cvref_t<decltype(value)>;
            const auto typed = Scalar<Value>::from(value);
            const auto borrowed = Scalar<>::from(typed);
            std::invoke(std::forward<decltype(operation)>(operation), borrowed);
            value = Value{};
        };

        switch (*command) {
        case 0:
            if (std::addressof(cell_type) == std::addressof(cpp_scalar_type<i64>())) {
                with_bid(i64{12}, [&](Scalar<> value) {
                    static_cast<void>(output.add(Row<GenericQuote>{.bid = Cell<SCALAR>{value}}));
                });
            } else {
                with_bid(12.5, [&](Scalar<> value) {
                    static_cast<void>(output.add(Row<GenericQuote>{.bid = Cell<SCALAR>{value}}));
                });
            }
            return;
        case 1:
            if (std::addressof(cell_type) == std::addressof(cpp_scalar_type<i64>())) {
                with_bid(i64{14}, [&](Scalar<> value) {
                    output.set(0, RowPatch<GenericQuote>{.bid = PatchCell<SCALAR>{value}});
                });
            } else {
                with_bid(14.5, [&](Scalar<> value) {
                    output.set(0, RowPatch<GenericQuote>{.bid = PatchCell<SCALAR>{value}});
                });
            }
            return;
        case 2:
            output.set(0, RowPatch<GenericQuote>{.bid = std::nullopt});
            return;
        case 3:
            static_cast<void>(output.add(RowPatch<GenericQuote>{}));
            return;
        default:
            output.set(0, RowPatch<GenericQuote>{});
            return;
        }
    });
    const auto observe = node([&](In<TSF<GenericQuote>, optional> input, In<TS<i64>> command,
                                  Out<TS<i64>> output) {
        static_cast<void>(command);
        auto result = std::vector<observed_cell>{};
        if (input.valid()) {
            const auto column = input.column("bid");
            input.for_each_row([&](row_id_t id, std::size_t) {
                if (std::addressof(column.column_view().cell_type()) == std::addressof(cpp_scalar_type<i64>()))
                    result.emplace_back(column.view<i64>().cell(id));
                else
                    result.emplace_back(column.view<double>().cell(id));
            });
        }
        observations.push_back(std::move(result));
        output.set(1);
    });

    using namespace hg::literals;
    const auto graph = hg::graph("name"_n = "generic_declared_tsf_rows", [&](wp<TS<Frame<SCHEMA>>> seed,
                                                                                   wp<TS<i64>> command) {
        return observe(write(seed, command), command);
    });
    const auto commands = std::array<i64, 5>{0, 1, 2, 3, 4};

    for (const auto *cell_type : {&cpp_scalar_type<i64>(), &cpp_scalar_type<double>()}) {
        auto type_map = TypeMap{};
        type_map.set(hg::details::scalar_variable_instance<SCALAR>(), cell_type);
        const auto &resolved_schema = dynamic_cast<const hg::Schema &>(frame_schema_type<GenericQuote>().resolve(type_map));
        auto memory = allocator{};
        auto seed_value = std::optional<ScalarValue<Frame<SCHEMA>>>{};
        if (cell_type == std::addressof(cpp_scalar_type<i64>())) {
            auto empty = Column<i64>{std::vector<std::optional<i64>>{}};
            const auto columns = std::array{ColumnView<>{empty.view()}};
            seed_value.emplace(make_frame_value(memory, resolved_schema, 0, columns));
        } else {
            auto empty = Column<double>{std::vector<std::optional<double>>{}};
            const auto columns = std::array{ColumnView<>{empty.view()}};
            seed_value.emplace(make_frame_value(memory, resolved_schema, 0, columns));
        }
        auto erased_seed = ScalarValue<>{*seed_value, memory};
        auto seed_ticks = std::vector<std::optional<ScalarValue<>>>{};
        auto command_ticks = std::vector<std::optional<ScalarValue<>>>{};
        for (const auto command : commands) {
            seed_ticks.emplace_back(erased_seed.view());
            command_ticks.emplace_back(ScalarValue<i64>{command});
        }
        const auto inputs = std::array{
            hg::GraphRunInput{erased_seed.runtime_type(), seed_ticks},
            hg::GraphRunInput{cpp_scalar_runtime_type<i64>(), command_ticks},
        };
        const auto result = hg::run_graph(graph, std::span<const hg::GraphRunInput>{inputs});
        require(result.size() == commands.size(), "generic declared TSF graph missed a command cycle");
    }

    require(observations.size() == 2 * commands.size(), "generic declared TSF did not run for both cell types");
    for (auto offset = std::size_t{}; offset != observations.size(); offset += commands.size()) {
        require(observations[offset].size() == 1 && observations[offset + 1].size() == 1 &&
                    observations[offset + 2].size() == 1 && observations[offset + 3].size() == 2 &&
                    observations[offset + 4].size() == 2,
                "generic declared TSF changed its first row shape across updates");
        const auto integer = std::holds_alternative<std::optional<i64>>(observations[offset][0]);
        if (integer) {
            require(std::get<std::optional<i64>>(observations[offset][0]) == 12 &&
                        std::get<std::optional<i64>>(observations[offset + 1][0]) == 14 &&
                        !std::get<std::optional<i64>>(observations[offset + 2][0]) &&
                        observations[offset + 3].size() == 2 && !std::get<std::optional<i64>>(observations[offset + 3][1]) &&
                        observations[offset + 4] == observations[offset + 3],
                    "generic declared TSF did not store borrowed i64 cells independently");
        } else {
            require(std::get<std::optional<double>>(observations[offset][0]) == 12.5 &&
                        std::get<std::optional<double>>(observations[offset + 1][0]) == 14.5 &&
                        !std::get<std::optional<double>>(observations[offset + 2][0]) &&
                        observations[offset + 3].size() == 2 &&
                        !std::get<std::optional<double>>(observations[offset + 3][1]) &&
                        observations[offset + 4] == observations[offset + 3],
                    "generic declared TSF did not store borrowed double cells independently");
        }
    }
}

void test_repeated_and_constrained_generic_tsf_fields_match_runtime_schema() {
    using namespace hg;
    using namespace hg::frame;

    const auto schema_fields = std::array{
        SchemaField{util::symbol{"size"}, &cpp_scalar_type<i64>()},
        SchemaField{util::symbol{"bid"}, &cpp_scalar_type<i64>()},
        SchemaField{util::symbol{"ask"}, &cpp_scalar_type<i64>()},
    };
    const auto &schema = anonymous_schema(schema_fields);
    auto empty_size = Column<i64>{std::vector<std::optional<i64>>{}};
    auto empty_bid = Column<i64>{std::vector<std::optional<i64>>{}};
    auto empty_ask = Column<i64>{std::vector<std::optional<i64>>{}};
    const auto seed_columns = std::array{ColumnView<>{empty_size.view()}, ColumnView<>{empty_bid.view()},
                                         ColumnView<>{empty_ask.view()}};
    auto memory = allocator{};
    auto seed = make_frame_value(memory, schema, 0, seed_columns);
    auto erased_seed = ScalarValue<>{seed, memory};

    const auto write = node([](In<TS<Frame<SCHEMA>>> seed_input, Out<TSF<SCHEMA>> output) {
        static_cast<void>(seed_input);
        const auto size = i64{3};
        const auto bid = i64{5};
        const auto ask = i64{7};
        const auto typed_size = Scalar<i64>::from(size);
        const auto typed_bid = Scalar<i64>::from(bid);
        const auto typed_ask = Scalar<i64>::from(ask);
        const auto generic_size = Scalar<>::from(typed_size);
        const auto generic_bid = Scalar<>::from(typed_bid);
        const auto generic_ask = Scalar<>::from(typed_ask);
        static_cast<void>(output.add(Row<RepeatedConstrainedGenericQuote>{
            .size = Cell<SCALAR>{generic_size}, .bid = Cell<SCALAR>{generic_bid},
            .ask = Cell<I64Cell>{generic_ask}}));
    });
    const auto observe = node([](In<TSF<SCHEMA>> input, Out<TS<i64>> output) {
        const auto size = input.column("size").view<i64>().cell(0);
        const auto bid = input.column("bid").view<i64>().cell(0);
        const auto ask = input.column("ask").view<i64>().cell(0);
        require(size == 3 && bid == 5 && ask == 7,
                "repeated and constrained generic fields did not match compatible runtime columns");
        output.set(1);
    });

    using namespace hg::literals;
    const auto graph = hg::graph("name"_n = "repeated_constrained_generic_tsf_fields", [&](wp<TS<Frame<SCHEMA>>> seed_input) {
        return observe(write(seed_input));
    });
    const auto seed_ticks = std::array{std::optional<ScalarValue<>>{erased_seed.view()}};
    const auto inputs = std::array{hg::GraphRunInput{erased_seed.runtime_type(), seed_ticks}};
    const auto result = hg::run_graph(graph, std::span<const hg::GraphRunInput>{inputs});
    require(result.size() == 1, "repeated and constrained generic TSF writer missed its cycle");
}

void test_inherited_tsf_graph_behavior() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        bool valid{};
        bool modified{};
        std::vector<row_id_t> rows;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
        std::vector<std::optional<i64>> sizes;
        std::vector<std::optional<double>> bids;
        std::vector<std::optional<double>> asks;
        std::vector<std::optional<double>> base_bids;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<inherited_tsf_writer>();
    const auto observe = node([&](In<TSF<InheritedFrame>, optional> input,
                                  In<TSF<InheritedFrameBase>, optional> base,
                                  In<TS<i64>> tick, Out<TS<Frame<InheritedFrame>>> snapshot) {
        static_cast<void>(tick);
        auto result = observation{.valid = input.valid(), .modified = input.modified()};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.sizes.push_back(input.cell<0>(id));
            result.bids.push_back(input.cell<1>(id));
            result.asks.push_back(input.cell<2>(id));
            result.base_bids.push_back(base.cell<1>(id));
        });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        if (input.valid())
            snapshot.set_value(input.value_view());
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        return observe(frame, frame, tick);
    };
    const auto commands = std::array<i64, 4>{0, 1, 2, 3};
    const auto ticks = std::array<i64, 4>{0, 1, 2, 3};
    const auto snapshots = hg::run_graph(graph, commands, ticks);

    require(observations.size() == commands.size() && observations[0].valid && observations[0].rows.empty() &&
                observations[1].rows == std::vector<row_id_t>{0} && observations[1].sizes[0] == 5 &&
                observations[1].bids[0] == 12.5 && !observations[1].asks[0] &&
                observations[1].base_bids[0] == observations[1].bids[0],
            "inherited TSF input did not read base and direct logical fields");
    require(observations[2].changed == std::vector<row_id_t>{0} && !observations[2].bids[0] &&
                observations[2].asks[0] == 15.5 && observations[2].base_bids[0] == observations[2].bids[0],
            "inherited TSF patch did not publish logical null and direct field updates");
    require(observations[3].rows.empty() && observations[3].removed == std::vector<row_id_t>{0},
            "inherited TSF removal did not reach typed derived and base inputs");
    require(snapshots.size() == commands.size() && snapshots[1] && snapshots[2] &&
                snapshots[1]->view().value().columns().bid.cell(0) == 12.5 &&
                !snapshots[2]->view().value().columns().bid.cell(0) &&
                snapshots[2]->view().value().columns().ask.cell(0) == 15.5,
            "inherited TSF scalar copies did not preserve logical field values");
}

void test_base_frame_output_retains_derived_schema() {
    using namespace hg;
    using namespace hg::frame;

    const auto write = node<inherited_tsf_writer>();
    const auto borrow_derived = [](In<TSF<InheritedFrame>, optional> input) { return input.value_view(); };
    const auto capture = node([&](In<TSF<InheritedFrame>, optional> input, In<TS<i64>> tick,
                                  Out<TS<Frame<InheritedFrameBase>>> output) {
        static_cast<void>(tick);
        if (input.valid()) {
            const auto borrowed = borrow_derived(input);
            output.set_value(Scalar<Frame<InheritedFrameBase>>::from(borrowed));
        }
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) { return capture(write(command), tick); };
    const auto commands = std::array<i64, 4>{0, 1, 2, 3};
    const auto ticks = std::array<i64, 4>{0, 1, 2, 3};
    const auto snapshots = hg::run_graph(graph, commands, ticks);

    require(snapshots.size() == commands.size() && snapshots[1] && snapshots[2],
            "base frame output did not publish owning snapshots");
    const auto first = snapshots[1]->view().value();
    const auto patched = snapshots[2]->view().value();
    require(first.schema().field_count() == 3 && first.columns().size.cell(0) == 5 &&
                first.columns().bid.cell(0) == 12.5 && !first.column("ask").view<double>().cell(0),
            "base frame output lost the actual derived schema or initial values");
    require(patched.schema().field_count() == 3 && patched.columns().size.cell(0) == 5 &&
                !patched.columns().bid.cell(0) && patched.column("ask").view<double>().cell(0) == 15.5,
            "base frame output lost derived fields during a patch");
    require(!first.column("ask").view<double>().cell(0),
            "base frame snapshot changed after later source mutation and graph teardown");
}

void test_tsf_projection_view() {
    using namespace hg;
    using namespace hg::frame;

    struct projection_observation {
        bool valid{};
        bool became_valid{};
        bool became_invalid{};
        bool modified{};
        bool zero_copy{};
        std::size_t size{};
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
        std::optional<double> price;
    };

    auto observations = std::vector<projection_observation>{};
    const auto write = node<tsf_writer>();
    const auto observe = node([&](In<TSF<Quotes>, optional> source, In<TSF<BidOnly>, optional> input, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto result = projection_observation{.valid = input.valid(),
                                             .became_valid = input.became_valid(),
                                             .became_invalid = input.became_invalid(),
                                             .modified = input.modified(),
                                             .size = input.size()};
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        if (input.valid() && input.size() != 0) {
            input.for_each_row([&](row_id_t id, std::size_t) { result.price = input.cell<0>(id); });
            auto source_values = std::vector<const double *>{};
            source.value_view().value().columns().bid.batches(
                [&](const auto &batch) { source_values.push_back(batch.values); });
            auto projected_values = std::vector<const double *>{};
            input.value_view().value().columns().price.batches(
                [&](const auto &batch) { projected_values.push_back(batch.values); });
            result.zero_copy = !source_values.empty() && source_values == projected_values;
        }
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command) {
        const auto source = write(command);
        const auto projected = project<BidOnly, "bid">(source);
        return observe(source, projected, command);
    };
    const auto commands = std::array<i64, 8>{0, 1, 2, 3, 4, 5, 6, 7};
    static_cast<void>(hg::run_graph(graph, commands));

    require(observations.size() == commands.size(),
            ("TSF projection observer missed a cycle: " + std::to_string(observations.size()) + " of " +
             std::to_string(commands.size())).c_str());
    require(observations[0].valid && observations[0].became_valid && observations[0].modified &&
                observations[0].size == 0,
            "TSF projection did not publish its first empty binding");
    require(observations[1].valid && observations[1].size == 1 && observations[1].changed.size() == 1 &&
                observations[1].zero_copy && observations[1].price == 10.5,
            "TSF projection did not expose the added source row zero-copy");
    require(observations[2].modified && observations[2].changed == observations[1].changed &&
                observations[2].zero_copy && observations[2].price == 11.5,
            "TSF projection did not propagate a mapped column modification");
    require(!observations[3].modified && observations[3].changed.empty() && observations[3].price == 11.5,
            "TSF projection published a source column that was not selected");
    require(!observations[4].modified && observations[4].changed.empty(),
            "TSF projection published an empty source patch");
    require(observations[5].modified && observations[5].size == 0 &&
                observations[5].removed == observations[1].changed,
            "TSF projection did not normalize row removal");
    require(!observations[6].valid && observations[6].became_invalid,
            "TSF projection did not propagate invalidation");
    require(observations[7].valid && observations[7].became_valid && observations[7].modified &&
                observations[7].size == 0,
            "TSF projection did not rebuild after revalidation");
}

void test_tsf_projection_empty_columns_match_target_schema() {
    using namespace hg;
    using namespace hg::frame;

    const auto reject_projection = node([](In<TSF<Quotes>> input, Out<TSF<BidOnly>, view> output) {
        output.bind_projection(input, columns<>());
    });
    const auto observe_bid_only = node([](In<TSF<BidOnly>, optional> input, Out<TS<i64>> output) {
        output.set(static_cast<i64>(input.size()));
    });
    const auto write_quotes = node<tsf_writer>();
    const auto rejected_graph = [&](wp<TS<i64>> command) {
        return observe_bid_only(reject_projection(write_quotes(command)));
    };

    auto rejected = false;
    try {
        static_cast<void>(hg::run_graph(rejected_graph, std::array<i64, 1>{1}));
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    require(rejected, "empty TSF projection accepted a target schema with fields");

    const auto write_empty = node([](In<TS<i64>> command, Out<TSF<EmptySchema>> output) {
        if (*command == 1)
            static_cast<void>(output.add(EmptySchema<Cell>{}));
    });
    const auto project_empty = node([](In<TSF<EmptySchema>> input, Out<TSF<EmptySchema>, view> output) {
        output.bind_projection(input, columns<>());
    });
    const auto observe_empty = node([](In<TSF<EmptySchema>, optional> input, Out<TS<i64>> output) {
        output.set(static_cast<i64>(input.size()));
    });
    const auto empty_graph = [&](wp<TS<i64>> command) {
        return observe_empty(project_empty(write_empty(command)));
    };
    const auto result = hg::run_graph(empty_graph, std::array<i64, 1>{1});
    require(result.equals<i64>({1}),
            "empty TSF projection did not preserve rows for a zero-field target schema");
}

void test_tsf_projection_selection_change() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        bool valid{};
        bool modified{};
        std::optional<double> price;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<tsf_writer>();
    const auto project = node<tsf_switchable_projection>();
    const auto observe = node([&](In<TSF<BidOnly>, optional> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(), .modified = input.modified()};
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        if (input.valid() && input.size() != 0)
            input.for_each_row([&](row_id_t id, std::size_t) { result.price = input.cell<0>(id); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> selection, wp<TS<i64>> tick) {
        const auto source = write(command);
        return observe(project(source, selection), tick);
    };
    const auto commands = std::array<i64, 8>{7, 1, 4, 3, 4, 2, 4, 6};
    const auto selections = std::array<i64, 8>{0, 0, 0, 0, 1, 1, 0, 0};
    const auto ticks = std::array<i64, 8>{0, 1, 2, 3, 4, 5, 6, 7};
    static_cast<void>(hg::run_graph(graph, commands, selections, ticks));

    require(observations.size() == commands.size(), "switchable TSF projection missed a cycle");
    require(observations[0].valid && observations[0].modified && observations[0].changed.empty(),
            "switchable TSF projection did not bind an empty source");
    require(observations[1].valid && observations[1].changed.size() == 1 && observations[1].price == 10.5,
            "switchable TSF projection did not bind its first row");
    require(!observations[2].modified,
            "switchable TSF projection published an unchanged source");
    require(!observations[3].modified,
            "switchable TSF projection published a change to the unselected column");
    require(observations[4].modified && observations[4].changed == observations[1].changed &&
                observations[4].removed.empty() && observations[4].price == 12.5,
            "switchable TSF projection did not publish a same-row selection change as a modification");
    require(!observations[5].modified,
            "switchable TSF projection published a change to the previously selected column");
    require(observations[6].modified && observations[6].changed == observations[1].changed &&
                observations[6].price == 11.5,
            "switchable TSF projection did not publish a later selection change");
    require(!observations[7].valid, "switchable TSF projection did not propagate invalidation");
}

void test_tsf_projection_rejects_invalid_mappings_before_invalidation() {
    using namespace hg;
    using namespace hg::frame;

    auto projection_errors = std::array<bool, 2>{};
    auto observations = std::vector<bool>{};
    const auto write = node<tsf_writer>();
    const auto project = node([&](In<TSF<Quotes>, optional> input, In<TS<i64>> selection,
                                  Out<TSF<BidOnly>, view> output) {
        if (*selection == 0) {
            output.bind_projection(input, std::array<std::size_t, 1>{1});
            return;
        }

        const auto source_index = *selection == 1 ? std::size_t{99} : std::size_t{0};
        auto rejected = false;
        try {
            output.bind_projection(input, std::array{source_index});
        } catch (const std::out_of_range &) {
            rejected = *selection == 1;
        } catch (const std::invalid_argument &) {
            rejected = *selection == 2;
        }
        require(rejected, "invalid TSF projection mapping was not rejected");
        projection_errors[static_cast<std::size_t>(*selection - 1)] = rejected;
    });
    const auto observe = node([&](In<TSF<BidOnly>, optional> input, In<TS<i64>> selection, Out<TS<i64>> output) {
        observations.push_back(input.valid());
        output.set(static_cast<i64>(input.valid()));
        static_cast<void>(selection);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> selection) {
        return observe(project(write(command), selection), selection);
    };
    const auto commands = std::array<i64, 3>{1, 6, 6};
    const auto selections = std::array<i64, 3>{0, 1, 2};
    const auto result = hg::run_graph(graph, commands, selections);

    require(projection_errors[0] && projection_errors[1] && observations == std::vector<bool>{true, true, true} &&
                result.equals<i64>({1, 1, 1}),
            "invalid ordinal or cell type mapping invalidated a previously valid TSF projection");
}

void test_keyed_tsf_projection_rejects_invalid_source_before_invalidation() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        bool valid{};
        bool modified{};
        const void *row_domain{};
        std::vector<row_id_t> rows;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
        std::optional<double> amount;
    };
    auto observations = std::vector<observation>{};
    auto invalid_source_rejected = false;

    const auto project = node([&](In<TSF<UnkeyedQuotesBase>, optional> matching,
                                  In<TSF<UnkeyedQuotesBase>, optional> mismatched, In<TS<i64>> selection,
                                  Out<TSF<RenamedKeyedQuotes>, view> output) {
        const auto mapping = std::array<std::size_t, 2>{0, 1};
        if (*selection == 0) {
            output.bind_projection(matching, mapping);
            return;
        }

        try {
            output.bind_projection(mismatched, mapping);
        } catch (const std::invalid_argument &) {
            invalid_source_rejected = true;
            return;
        }
        throw std::runtime_error{"keyed TSF projection accepted an invalid source with a different key"};
    });
    const auto observe = node([&](In<TSF<RenamedKeyedQuotes>, optional> input, In<TS<i64>> selection,
                                  Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(), .modified = input.modified(),
                                  .row_domain = input.row_domain()};
        if (input.valid()) {
            input.for_each_row([&](row_id_t id, std::size_t) {
                result.rows.push_back(id);
                result.amount = input.cell<1>(id);
            });
        }
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(static_cast<i64>(input.valid() ? input.size() : 0));
        static_cast<void>(selection);
    });
    const auto graph = [&](wp<TSF<UnkeyedQuotesBase>> matching, wp<TSF<UnkeyedQuotesBase>> mismatched,
                           wp<TS<i64>> selection) {
        return observe(project(matching, mismatched, selection), selection);
    };

    const auto &matching_runtime = frame_time_series_runtime_type<KeyedQuotesDerivedFromUnkeyed>(
        TSF<KeyedQuotesDerivedFromUnkeyed>::type());
    const auto &mismatched_runtime = frame_time_series_runtime_type<OtherKeyedQuotesDerivedFromUnkeyed>(
        TSF<OtherKeyedQuotesDerivedFromUnkeyed>::type());
    const auto result = hg::run_graph(
        graph,
        hg::input(matching_runtime.type(),
                       {{{{"id", i64{7}}, {"price", 10.0}, {"bid", 20.0}}}, literal::SKIP}),
        hg::input(mismatched_runtime.type(), {literal::INVALID, literal::INVALID}),
        hg::input<TS<i64>>({0, 1}));

    require(invalid_source_rejected && observations.size() == 2 && observations[0].valid &&
                observations[0].modified && observations[0].rows.size() == 1 && observations[0].amount == 10.0 &&
                observations[0].changed == observations[0].rows && observations[0].removed.empty() &&
                observations[1].valid && !observations[1].modified &&
                observations[1].row_domain == observations[0].row_domain &&
                observations[1].rows == observations[0].rows && observations[1].amount == observations[0].amount &&
                observations[1].changed.empty() && observations[1].removed.empty() && result.equals<i64>({1, 1}),
            "failed invalid-source key validation invalidated or changed the previous TSF view output");
}

void test_tsf_projection_rejects_empty_row_domain_mismatch() {
    using namespace hg;
    using namespace hg::frame;

    auto memory = allocator{};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    auto first = NativeFrame<Quotes>{};
    auto second = NativeFrame<Quotes>{};
    first.clear(time, memory);
    second.clear(time, memory);

    auto mismatched = native_frame_input(second);
    FrameReadBindings bindings{};
    bindings.apply(mismatched);
    bindings.source = native_frame_input(first);
    const auto bid_field = std::array{mismatched.field_index(util::symbol{"bid"})};
    auto rejected = false;
    with_runtime_view_storage<BidOnly>(memory, [&](auto &output, const auto &) {
        try {
            static_cast<void>(output.bind_projection(mismatched, bid_field, time, memory));
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
    });
    first.release(memory);
    second.release(memory);
    require(rejected, "empty TSF projection accepted a mismatched physical row domain");
}

void test_tsf_projection_rejects_native_columns_from_another_logical_domain() {
    using namespace hg;
    using namespace hg::frame;

    auto memory = allocator{};
    auto value_frame = NativeFrame<Quotes>{};
    auto visible_frame = NativeFrame<Quotes>{};
    auto release = util::scope_exit{[&]() noexcept {
        value_frame.release(memory);
        visible_frame.release(memory);
    }};

    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto value_id = value_frame.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                                       .ask = Cell<double>{11.0}},
                                         time, memory);
    const auto visible_id = visible_frame.add(Quotes<Cell>{.size = Cell<i64>{8}, .bid = Cell<double>{20.5},
                                                          .ask = Cell<double>{21.0}},
                                             time, memory);
    require(value_id == visible_id && value_frame.rows().identity() != visible_frame.rows().identity(),
            "test setup did not create overlapping frame row IDs in distinct logical domains");

    auto input = native_frame_input(value_frame);
    const auto foreign_rows = RowSet::native(visible_frame.rows());
    input.rows = foreign_rows;
    const auto bid_index = input.field_index(util::symbol{"bid"});
    auto bindings = FrameReadBindings{};
    bindings.source = input;
    bindings.overridden_index = bid_index;
    bindings.overridden_binding = input.column(bid_index);
    bindings.overridden_binding.visible_rows = foreign_rows;
    bindings.overridden_binding.coverage = foreign_rows;
    bindings.apply(input);

    auto rejected = false;
    const auto bid_field = std::array{bid_index};
    with_runtime_view_storage<BidOnly>(memory, [&](auto &projection, const auto &) {
        try {
            static_cast<void>(projection.bind_projection(input, bid_field, time, memory));
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
    });
    require(rejected, "TSF projection accepted a native column delta for an overlapping foreign row ID");
}

void test_view_updates_do_not_traverse_source_rows() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto source_release = util::scope_exit{[&]() noexcept { source.release(memory); }};

    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto id = source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                            .ask = Cell<double>{11.0}},
                               first_time, memory);
    const auto row_counter = RowTraversalCounter{std::addressof(source.rows())};
    auto bindings = FrameReadBindings{};
    const auto make_input = [&] {
        auto input = native_frame_input(source);
        const auto rows = row_counter.row_set();
        input.rows = rows;
        bindings.visible_rows = rows;
        bindings.override_visible_rows = true;
        bindings.apply(input);
        return input;
    };

    auto input = make_input();
    const auto bid_field = std::array{input.field_index(util::symbol{"bid"})};
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    const auto predicate_index = input.field_index(util::symbol{"size"});
    auto predicate = [&](row_id_t row) { return source.cell<0>(row).value_or(0) > 4; };

    with_runtime_view_storage<BidOnly>(memory, [&](auto &projection, const auto &) {
        with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &) {
            static_cast<void>(projection.bind_projection(input, bid_field, first_time, memory));
            static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, first_time, memory));

            auto size_patch = Quotes<PatchCell>{};
            size_patch.size = 6;
            const auto second_time = first_time + EvaluationTime::duration{1};
            source.set(id, size_patch, second_time, memory);
            input = make_input();
            row_counter.traversals = 0;
            static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, second_time, memory));
            require(row_counter.traversals == 0,
                    "steady-state predicate-column update traversed all source rows");

            auto bid_patch = Quotes<PatchCell>{};
            bid_patch.bid = 12.5;
            const auto third_time = second_time + EvaluationTime::duration{1};
            source.set(id, bid_patch, third_time, memory);
            input = make_input();
            row_counter.traversals = 0;
            static_cast<void>(projection.bind_projection(input, bid_field, third_time, memory));
            static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, third_time, memory));
            require(row_counter.traversals == 0,
                    "steady-state projection and payload updates traversed all source rows");
        });
    });
}

void test_projection_skips_stale_changed_columns_for_an_unmodified_source() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto release = util::scope_exit{[&]() noexcept { source.release(memory); }};
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    static_cast<void>(source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                              .ask = Cell<double>{11.0}},
                                 first_time, memory));
    auto input = native_frame_input(source);
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    auto bindings = FrameReadBindings{};
    bindings.apply(input);
    require(input.has_changed_column(0) && input.has_changed_column(1) && input.has_changed_column(2),
            "test setup did not retain the source's prior changed-column bitmap");

    with_runtime_view_storage<Quotes>(memory, [&](auto &projection, const auto &) {
        static_cast<void>(projection.bind_projection(input, all_fields, first_time, memory));
        input.modified = false;
        bindings.column_reads = 0;
        const auto second_time = first_time + EvaluationTime::duration{1};
        require(!projection.bind_projection(input, all_fields, second_time, memory),
                "unchanged source columns published a projection delta");
        require(input.has_changed_column(0) && input.has_changed_column(1) && input.has_changed_column(2) &&
                    bindings.column_reads == 0,
                "an unmodified source's stale changed-column bitmap forced borrowed column reads");
    });
}

void test_projection_uses_changed_column_metadata_and_fallback() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto source_release = util::scope_exit{[&]() noexcept { source.release(memory); }};

    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto id = source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                            .ask = Cell<double>{11.0}},
                               first_time, memory);
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};

    with_runtime_view_storage<Quotes>(memory, [&](auto &projection, const auto &runtime) {
        auto input = native_frame_input(source);
        require(projection.bind_projection(input, all_fields, first_time, memory),
                "TSF projection did not bind its initial source rows");

        const auto second_time = first_time + EvaluationTime::duration{1};
        auto bid_patch = Quotes<PatchCell>{};
        bid_patch.bid = 12.5;
        require(source.set(id, bid_patch, second_time, memory), "native frame rejected a bid update");
        input = native_frame_input(source);
        require(input.has_changed_column(1) && !input.has_changed_column(0) && !input.has_changed_column(2),
                "native frame did not report the changed source column");
        require(projection.bind_projection(input, all_fields, second_time, memory),
                "TSF projection did not publish the changed source column");

        auto output = runtime.input_storage(std::addressof(projection));
        require(output.has_changed_column(1) && !output.has_changed_column(0) && !output.has_changed_column(2) &&
                    output.modified_at(1)->contains(id) && output.modified_at(0)->empty() &&
                    output.modified_at(2)->empty(),
                "TSF projection published updates for source columns that did not change");

        auto ask_patch = Quotes<PatchCell>{};
        ask_patch.ask = 13.5;
        require(source.set(id, ask_patch, second_time, memory), "native frame rejected a same-cycle ask update");
        input = native_frame_input(source);
        require(projection.bind_projection(input, all_fields, second_time, memory),
                "TSF projection did not accumulate a repeated bind in the same cycle");
        output = runtime.input_storage(std::addressof(projection));
        require(output.has_changed_column(1) && output.has_changed_column(2) &&
                    output.modified_at(1)->contains(id) && output.modified_at(2)->contains(id),
                "TSF projection lost an earlier update during a repeated bind in the same cycle");

        const auto third_time = second_time + EvaluationTime::duration{1};
        ask_patch.ask = 14.5;
        require(source.set(id, ask_patch, third_time, memory), "native frame rejected the next-cycle ask update");
        input = native_frame_input(source);
        require(projection.bind_projection(input, all_fields, third_time, memory),
                "TSF projection did not publish the next-cycle ask update");
        output = runtime.input_storage(std::addressof(projection));
        require(!output.has_changed_column(1) && output.has_changed_column(2) &&
                    output.modified_at(1)->empty() && output.modified_at(2)->contains(id),
                "TSF projection retained a prior-cycle bid modification after an ask-only update");

        const auto fourth_time = third_time + EvaluationTime::duration{1};
        bid_patch.bid = 15.5;
        require(source.set(id, bid_patch, fourth_time, memory), "native frame rejected the later bid update");
        input = native_frame_input(source);
        require(projection.bind_projection(input, all_fields, fourth_time, memory),
                "TSF projection did not publish the later bid update");
        output = runtime.input_storage(std::addressof(projection));
        require(output.has_changed_column(1) && !output.has_changed_column(2) &&
                    output.modified_at(1)->contains(id) && output.modified_at(2)->empty(),
                "TSF projection did not clear the prior ask modification before the later bid update");

        const auto fifth_time = fourth_time + EvaluationTime::duration{1};
        auto size_patch = Quotes<PatchCell>{};
        size_patch.size = 6;
        require(source.set(id, size_patch, fifth_time, memory), "native frame rejected the fallback size update");
        input = native_frame_input(source);
        input.changed_columns_context = nullptr;
        input.column_changed = nullptr;
        input.for_each_changed_column = nullptr;
        require(!input.has_changed_column(0) &&
                    projection.bind_projection(input, all_fields, fifth_time, memory),
                "TSF projection did not fall back to source modified-row bitmaps");
        output = runtime.input_storage(std::addressof(projection));
        require(output.modified_at(0)->contains(id),
                "TSF projection did not propagate a source update without changed-column metadata");

        const auto sixth_time = fifth_time + EvaluationTime::duration{1};
        ask_patch.ask = 16.5;
        require(source.set(id, ask_patch, sixth_time, memory), "native frame rejected the partial-metadata update");
        input = native_frame_input(source);
        input.for_each_changed_column = nullptr;
        require(input.has_changed_column(2) && !input.has_changed_column(1) &&
                    projection.bind_projection(input, all_fields, sixth_time, memory),
                "TSF projection did not use changed-column predicates without the visitor");
        output = runtime.input_storage(std::addressof(projection));
        require(output.has_changed_column(2) && !output.has_changed_column(0) &&
                    !output.has_changed_column(1) && output.modified_at(2)->contains(id) &&
                    output.modified_at(0)->empty() && output.modified_at(1)->empty(),
                "TSF projection broadened cell deltas when changed-column enumeration was unavailable");
    });
}

void test_filtered_view_refreshes_columns_for_membership_only_changes() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto release = util::scope_exit{[&]() noexcept { source.release(memory); }};

    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto id = source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                            .ask = Cell<double>{11.0}},
                               first_time, memory);
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    const auto predicate_index = std::size_t{0};
    auto predicate = [&](row_id_t row) { return source.cell<0>(row).value_or(0) > 0; };

    with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &runtime) {
        auto input = native_frame_input(source);
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, first_time, memory));

        const auto second_time = first_time + EvaluationTime::duration{1};
        require(source.set(id, Quotes<PatchCell>{.size = i64{0}}, second_time, memory),
                "membership-only filter test could not remove its selected row");
        input = native_frame_input(source);
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, second_time, memory));
        auto output = runtime.input_storage(std::addressof(filter));
        require(output.removed != nullptr && output.removed->contains(id) &&
                    output.has_changed_column(1) && output.has_changed_column(2) &&
                    output.modified_at(1)->empty() && output.modified_at(2)->empty(),
                "filtered borrowed columns did not publish removal metadata without payload modifications");

        const auto third_time = second_time + EvaluationTime::duration{1};
        require(source.set(id, Quotes<PatchCell>{.size = i64{5}}, third_time, memory),
                "membership-only filter test could not restore its selected row");
        input = native_frame_input(source);
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, third_time, memory));
        output = runtime.input_storage(std::addressof(filter));
        require(output.added != nullptr && output.added->contains(id) &&
                    output.has_changed_column(1) && output.has_changed_column(2) &&
                    output.modified_at(1)->empty() && output.modified_at(2)->empty(),
                "filtered borrowed columns did not publish addition metadata without payload modifications");
    });
}

void test_projection_normalizes_row_domain_deltas() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto first = NativeFrame<Quotes>{};
    auto second = NativeFrame<Quotes>{};
    auto third = NativeFrame<Quotes>{};
    auto release = util::scope_exit{[&]() noexcept {
        first.release(memory);
        second.release(memory);
        third.release(memory);
    }};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto add_row = [&](auto &frame, i64 size) {
        return frame.add(Quotes<Cell>{.size = Cell<i64>{size}, .bid = Cell<double>{10.0},
                                      .ask = Cell<double>{11.0}},
                         time, memory);
    };
    const auto first_zero = add_row(first, 5);
    const auto first_one = add_row(first, 6);
    const auto second_zero = add_row(second, 7);
    const auto third_zero = add_row(third, 8);
    const auto third_one = add_row(third, 9);
    require(first_zero == second_zero && second_zero == third_zero && first_one == third_one,
            "test setup did not create colliding IDs across distinct row domains");

    auto input = native_frame_input(first);
    const auto bid_field = std::array{input.field_index(util::symbol{"bid"})};
    with_runtime_view_storage<BidOnly>(memory, [&](auto &projection, const auto &) {
        with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &) {
            const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
            const auto predicate_index = input.field_index(util::symbol{"size"});
            const auto select_all = [](row_id_t) { return true; };
            const auto bind_views = [&](const FrameReadStorage &source, EvaluationTime evaluation_time) {
                static_cast<void>(projection.bind_projection(source, bid_field, evaluation_time, memory));
                static_cast<void>(bind_filter(filter, source, all_fields, predicate_index, select_all,
                                              evaluation_time, memory));
            };
            const auto has_origin_removals_and_target_additions = [&](const auto &view, row_id_t target_zero,
                                                                     bool has_target_one) {
                return view.removed_rows.contains(first_zero) && view.removed_rows.contains(first_one) &&
                       view.added_rows.contains(target_zero) &&
                       (!has_target_one || view.added_rows.contains(third_one));
            };

            bind_views(input, time);
            const auto cycle_time = time + EvaluationTime::duration{1};
            bind_views(input, cycle_time);
            const auto second_input = native_frame_input(second);
            bind_views(second_input, cycle_time);
            require(has_origin_removals_and_target_additions(projection, second_zero, false) &&
                        has_origin_removals_and_target_additions(filter, second_zero, false),
                    "TSF projection or filter lost origin removals alongside colliding target additions");

            const auto third_input = native_frame_input(third);
            bind_views(third_input, cycle_time);
            require(has_origin_removals_and_target_additions(projection, third_zero, true) &&
                        has_origin_removals_and_target_additions(filter, third_zero, true),
                    "TSF projection or filter did not replace additions after a second domain switch");

            bind_views(input, cycle_time);
            require(projection.added_rows.empty() && projection.removed_rows.empty() &&
                        filter.added_rows.empty() && filter.removed_rows.empty(),
                    "TSF projection or filter did not cancel deltas after returning to the origin domain");

            const auto next_time = cycle_time + EvaluationTime::duration{1};
            projection.invalidate(next_time, memory);
            filter.invalidate(next_time, memory);
            require(projection.added_rows.empty() && projection.removed_rows.contains(first_zero) &&
                        projection.removed_rows.contains(first_one) && filter.added_rows.empty() &&
                        filter.removed_rows.contains(first_zero) && filter.removed_rows.contains(first_one),
                    "TSF projection or filter invalidation did not normalize current origin membership");
            bind_views(input, next_time);
            require(projection.added_rows.empty() && projection.removed_rows.empty() &&
                        filter.added_rows.empty() && filter.removed_rows.empty(),
                    "TSF projection or filter revalidation did not cancel invalidation deltas");
        });
    });
}

void test_filter_row_set_reads_cached_source_order() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto release_source = util::scope_exit{[&]() noexcept { source.release(memory); }};
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto first = source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.0},
                                               .ask = Cell<double>{11.0}},
                                  first_time, memory);
    const auto second = source.add(Quotes<Cell>{.size = Cell<i64>{6}, .bid = Cell<double>{20.0},
                                                .ask = Cell<double>{21.0}},
                                   first_time, memory);
    const auto row_counter = RowTraversalCounter{std::addressof(source.rows())};
    auto bindings = FrameReadBindings{};
    const auto make_input = [&] {
        auto input = native_frame_input(source);
        const auto rows = row_counter.row_set();
        input.rows = rows;
        bindings.visible_rows = rows;
        bindings.override_visible_rows = true;
        bindings.apply(input);
        return input;
    };
    auto input = make_input();
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    const auto predicate_index = input.field_index(util::symbol{"size"});
    auto predicate = [&](row_id_t id) { return source.cell<0>(id).value_or(0) > 4; };

    with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &runtime) {
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, first_time, memory));
        const auto second_time = first_time + EvaluationTime::duration{1};
        require(source.erase(first, second_time, memory), "filter ordering test could not remove its first row");
        const auto reused_slot = source.add(Quotes<Cell>{.size = Cell<i64>{7}, .bid = Cell<double>{30.0},
                                                         .ask = Cell<double>{31.0}},
                                            second_time, memory);
        require(reused_slot != first && reused_slot == 2 && source.rows().slot_of(reused_slot) == 0 &&
                    source.rows().slot_of(second) == 1,
                "filter ordering test did not add a later row ID into the earlier physical slot");
        input = make_input();
        row_counter.traversals = 0;
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, second_time, memory));
        const auto traversals_after_bind = row_counter.traversals;
        const auto filtered = static_cast<const FrameSeriesRuntimeType &>(runtime).input_storage(&filter);
        auto observed = std::vector<row_id_t>{};
        filtered.rows.each([&](row_id_t id) { observed.push_back(id); });
        require(observed == std::vector<row_id_t>{reused_slot, second} && filtered.rows.at(0) == reused_slot &&
                    filtered.rows.at(1) == second,
                "filter output did not preserve source order after membership changes");
        auto observed_spans = std::size_t{};
        auto observed_span_rows = std::vector<row_id_t>{};
        auto unproven_span = false;
        filtered.rows.each_span([&](const RowSetSpan &span) {
            ++observed_spans;
            unproven_span = span.physical_rows == nullptr;
            observed_span_rows.assign(span.ids.begin(), span.ids.end());
        });
        require(observed_spans == 1 && unproven_span && observed_span_rows == observed,
                "filtered row set claimed a physical mapping for a generic source row set");
        for (auto iteration = std::size_t{}; iteration != 3; ++iteration) {
            filtered.rows.each([](row_id_t) {});
            static_cast<void>(filtered.rows.at(0));
            static_cast<void>(filtered.rows.at(1));
        }
        require(row_counter.traversals == traversals_after_bind,
                "filter row reads enumerated the source after bind rebuilt its ordered selection");
    });
}

void test_filtered_row_set_reuses_order_prefix() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto release_source = util::scope_exit{[&]() noexcept { source.release(memory); }};
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    auto ids = std::array<row_id_t, 32>{};
    for (auto index = std::size_t{}; index != ids.size(); ++index)
        ids[index] = source.add(Quotes<Cell>{.size = Cell<i64>{index < 24 ? static_cast<i64>(index + 1) : 0},
                                             .bid = Cell<double>{static_cast<double>(index + 10)},
                                             .ask = Cell<double>{static_cast<double>(index + 11)}},
                                first_time, memory);

    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    const auto predicate_index = std::size_t{};
    auto predicate = [&](row_id_t id) { return source.cell<0>(id).value_or(0) > 0; };
    with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &runtime) {
        auto input = native_frame_input(source);
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, first_time, memory));
        auto filtered = runtime.input_storage(std::addressof(filter));
        const auto initial_first_slots = std::array<row_id_t, 2>{0, 8};
        auto initial_ids = std::array<const row_id_t *, 2>{};
        auto initial_span_count = std::size_t{};
        filtered.rows.each_span([&](const RowSetSpan &span) {
            require(initial_span_count < initial_ids.size() &&
                        span.physical_rows == std::addressof(source.rows().slots()) &&
                        span.first_slot == initial_first_slots[initial_span_count],
                    "native filtered row set did not retain its slot proof");
            initial_ids[initial_span_count++] = span.ids.data();
        });
        require(initial_span_count == 2, "native filtered row set did not split at its storage blocks");

        auto column_batches = std::size_t{};
        auto column_rows = std::size_t{};
        filtered.generic_column(0).template batches<i64>([&](const ColumnBatch<i64> &batch) {
            ++column_batches;
            for (auto offset = std::size_t{}; offset != batch.size; ++offset) {
                require(batch.is_valid(offset) &&
                            batch.value_at(offset) == static_cast<i64>(column_rows + offset + 1),
                        "native column batches did not read the proven filtered row span");
            }
            column_rows += batch.size;
        });
        require(column_batches == 2 && column_rows == 24,
                "native column batches did not consume the filtered span storage blocks");

        auto size_series = std::optional<ColumnSeriesView<i64>>{};
        auto bid_series = std::optional<ColumnSeriesView<double>>{};
        filtered.bind_column_series_view(util::symbol{"size"}, size_series);
        filtered.bind_column_series_view(util::symbol{"bid"}, bid_series);
        auto aligned_batches = std::size_t{};
        auto aligned_rows = std::size_t{};
        size_series->for_each_aligned_batch(*bid_series, filtered.rows, [&](const auto &batch) {
            ++aligned_batches;
            for (auto offset = std::size_t{}; offset != batch.ids.size(); ++offset) {
                const auto row = static_cast<std::size_t>(batch.ids[offset]);
                require(batch.left.is_valid(offset) && batch.left.value_at(offset) == static_cast<i64>(row + 1) &&
                            batch.right.value_at(offset) == static_cast<double>(row + 10),
                        "shared-map aligned batches did not consume the proven filtered row spans");
            }
            aligned_rows += batch.ids.size();
        });
        require(aligned_batches == 2 && aligned_rows == 24,
                "shared-map aligned batches did not traverse the selected rows in block order");

        const auto second_time = first_time + EvaluationTime::duration{1};
        for (auto index = std::size_t{3}; index != 24; ++index)
            require(source.set(ids[index], Quotes<PatchCell>{.size = i64{0}}, second_time, memory),
                    "filtered row reuse test could not shrink its selection");
        input = native_frame_input(source);
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, second_time, memory));
        filtered = runtime.input_storage(std::addressof(filter));
        auto shrunk_ids = std::vector<row_id_t>{};
        auto shrunk_span_count = std::size_t{};
        filtered.rows.each_span([&](const RowSetSpan &span) {
            ++shrunk_span_count;
            require(span.ids.data() == initial_ids[0] && span.ids.size() == 3 &&
                        span.physical_rows == std::addressof(source.rows().slots()) && span.first_slot == 0,
                    "filtered row set did not reuse and rewrite its selected-order prefix after shrinking");
            shrunk_ids.assign(span.ids.begin(), span.ids.end());
        });
        require(shrunk_span_count == 1 && shrunk_ids == std::vector<row_id_t>{ids[0], ids[1], ids[2]},
                "filtered row set exposed stale IDs after shrinking its active prefix");

        const auto third_time = second_time + EvaluationTime::duration{1};
        for (auto index = std::size_t{3}; index != 24; ++index)
            require(source.set(ids[index], Quotes<PatchCell>{.size = i64{5}}, third_time, memory),
                    "filtered row reuse test could not grow its selection");
        input = native_frame_input(source);
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, third_time, memory));
        filtered = runtime.input_storage(std::addressof(filter));
        auto regrown_ids = std::vector<row_id_t>{};
        auto regrown_span_count = std::size_t{};
        filtered.rows.each_span([&](const RowSetSpan &span) {
            require(regrown_span_count < 2 && span.ids.data() == initial_ids[regrown_span_count] &&
                        span.physical_rows == std::addressof(source.rows().slots()),
                    "filtered row set did not reuse its selected-order blocks after growing");
            ++regrown_span_count;
            regrown_ids.insert(regrown_ids.end(), span.ids.begin(), span.ids.end());
        });
        require(regrown_span_count == 2 && regrown_ids == std::vector<row_id_t>(ids.begin(), ids.begin() + 24),
                "filtered row set did not restore order or retained metadata after growing to its prior high-water");

        const auto fourth_time = third_time + EvaluationTime::duration{1};
        for (auto index = std::size_t{24}; index != ids.size(); ++index)
            require(source.set(ids[index], Quotes<PatchCell>{.size = static_cast<i64>(index + 1)}, fourth_time, memory),
                    "filtered row reuse test could not grow beyond its prior high-water");
        input = native_frame_input(source);
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, fourth_time, memory));
        filtered = runtime.input_storage(std::addressof(filter));
        auto grown_ids = std::vector<row_id_t>{};
        auto grown_span_count = std::size_t{};
        const auto grown_first_slots = std::array<row_id_t, 3>{0, 8, 24};
        filtered.rows.each_span([&](const RowSetSpan &span) {
            require(grown_span_count < 3 && span.physical_rows == std::addressof(source.rows().slots()),
                    "filtered row set lost its slot proof after allocating another ID block");
            require(span.first_slot == grown_first_slots[grown_span_count],
                    "filtered row set produced an incorrect slot offset after extending its ID blocks");
            if (grown_span_count < 2)
                require(span.ids.data() == initial_ids[grown_span_count],
                        "filtered row set did not retain an initialized ID block after extending");
            ++grown_span_count;
            grown_ids.insert(grown_ids.end(), span.ids.begin(), span.ids.end());
        });
        require(grown_span_count == 3 && grown_ids == std::vector<row_id_t>(ids.begin(), ids.end()),
                "filtered row set did not extend initialized order storage beyond its prior high-water");
    });
}

void test_nested_and_fragmented_row_set_span_proofs() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto release_source = util::scope_exit{[&]() noexcept { source.release(memory); }};
    auto alternate_map = NativeRowSlots{};
    auto release_alternate_map = util::scope_exit{[&]() noexcept { alternate_map.release(memory); }};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    auto ids = std::array<row_id_t, 4>{};
    for (auto index = std::size_t{}; index != ids.size(); ++index)
        ids[index] = source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.0},
                                             .ask = Cell<double>{11.0}},
                                time, memory);
    alternate_map.insert(ids[2], memory);
    alternate_map.insert(ids[3], memory);
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    auto all_rows = [](row_id_t) { return true; };

    with_runtime_view_storage<Quotes>(memory, [&](auto &outer_filter, const auto &outer_runtime) {
        with_runtime_view_storage<Quotes>(memory, [&](auto &inner_filter, const auto &inner_runtime) {
            auto input = native_frame_input(source);
            static_cast<void>(bind_filter(outer_filter, input, all_fields, 0, all_rows, time, memory));
            auto nested_input = outer_runtime.input_storage(std::addressof(outer_filter));
            auto first_two = [&](row_id_t id) { return id < ids[2]; };
            static_cast<void>(bind_filter(inner_filter, nested_input, all_fields, 0, first_two, time, memory));
            const auto nested_output = inner_runtime.input_storage(std::addressof(inner_filter));
            auto nested_span_count = std::size_t{};
            nested_output.rows.each_span([&](const RowSetSpan &span) {
                ++nested_span_count;
                require(span.physical_rows == std::addressof(source.rows().slots()) && span.first_slot == 0 &&
                            std::ranges::equal(span.ids, std::span<const row_id_t>{ids}.first(2)),
                        "nested filtering lost a valid incoming slot proof");
            });
            require(nested_span_count == 1, "nested filter did not produce one contiguous row span");
        });
    });

    TwoMapRowSet split_rows{std::addressof(source.rows()), ids, std::addressof(source.rows().slots()),
                            std::addressof(alternate_map)};
    auto split_input = native_frame_input(source);
    split_input.rows = split_rows.row_set();
    with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &runtime) {
        static_cast<void>(bind_filter(filter, split_input, all_fields, 0, all_rows, time, memory));
        const auto output = runtime.input_storage(std::addressof(filter));
        auto output_ids = std::vector<row_id_t>{};
        auto output_spans = std::size_t{};
        output.rows.each_span([&](const RowSetSpan &span) {
            ++output_spans;
            require(span.physical_rows == nullptr,
                    "filtered row set claimed a single physical map across different source maps");
            output_ids.assign(span.ids.begin(), span.ids.end());
        });
        require(output_spans == 1 && output_ids == std::vector<row_id_t>(ids.begin(), ids.end()),
                "filtered row set changed order across source spans with different physical maps");
    });
}

void test_filtered_span_proofs_refresh_after_source_compaction() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto release_source = util::scope_exit{[&]() noexcept { source.core().release(memory); }};
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    auto ids = std::array<row_id_t, 9>{};
    for (auto index = std::size_t{}; index != ids.size(); ++index) {
        const auto value = static_cast<double>(index + 10);
        ids[index] = source.add(Quotes<Cell>{.size = Cell<i64>{static_cast<i64>(index)},
                                             .bid = Cell<double>{value}, .ask = Cell<double>{value + 1}},
                                first_time, memory);
    }
    const auto second_time = first_time + EvaluationTime::duration{1};
    require(source.erase(ids[2], second_time, memory) && source.erase(ids[7], second_time, memory),
            "filtered span compaction setup could not create separated live runs");

    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    auto select_first_two = [&](row_id_t id) { return id < ids[2]; };
    with_runtime_view_storage<Quotes>(memory, [&](auto &outer_filter, const auto &outer_runtime) {
        with_runtime_view_storage<Quotes>(memory, [&](auto &inner_filter, const auto &inner_runtime) {
            auto source_input = native_frame_input(source);
            static_cast<void>(bind_filter(outer_filter, source_input, all_fields, std::size_t{0},
                                          select_first_two, second_time, memory));
            auto outer_output = outer_runtime.input_storage(std::addressof(outer_filter));
            static_cast<void>(bind_filter(inner_filter, outer_output, all_fields, std::size_t{0},
                                          select_first_two, second_time, memory));

            auto inner_output = inner_runtime.input_storage(std::addressof(inner_filter));
            const auto verify_span = [&](const FrameReadStorage &output, row_id_t first_slot) {
                auto spans = std::size_t{};
                output.rows.each_span([&](const RowSetSpan &span) {
                    ++spans;
                    require(span.physical_rows == std::addressof(source.rows().slots()) &&
                                span.first_slot == first_slot && span.ids.size() == 2 &&
                                span.ids[0] == ids[0] && span.ids[1] == ids[1],
                            "filtered frame did not refresh its contiguous source slot proof");
                });
                require(spans == 1, "filtered frame split a contiguous selected row span");
            };
            verify_span(outer_output, 0);
            verify_span(inner_output, 0);

            auto bids = std::optional<ColumnSeriesView<double>>{};
            inner_output.bind_column_series_view(util::symbol{"bid"}, bids);
            require(bids->cell(ids[0]) == 10.0 && bids->cell(ids[1]) == 11.0,
                    "nested filtered TSC did not read its selected source cells before compaction");

            const auto revision = source.rows().slots().layout_revision();
            source.core().compact(memory);
            require(source.rows().slots().layout_revision() == revision + 1 &&
                        source.rows().slot_of(ids[0]) == 1 && source.rows().slot_of(ids[1]) == 2,
                    "frame compaction setup did not move the selected span to a new physical start");

            // Neither filter is rebound after compaction. Their cached span proofs must refresh
            // from the source layout revision before a downstream reader uses them.
            verify_span(outer_output, 1);
            verify_span(inner_output, 1);
            require(bids->cell(ids[0]) == 10.0 && bids->cell(ids[1]) == 11.0,
                    "nested filtered TSC read stale source cells after compaction");
        });
    });
}

void test_computed_tsf_compaction_moves_only_its_own_mapping() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    auto memory = allocator{resource};
    const auto schema_fields = std::array{
        SchemaField{util::symbol{"bid"}, &cpp_scalar_type<double>()},
        SchemaField{util::symbol{"ask"}, &cpp_scalar_type<double>()},
        SchemaField{util::symbol{"mid"}, &cpp_scalar_type<double>()},
    };
    const auto &schema = anonymous_schema(schema_fields);
    const auto &series_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto &filter_runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_view_time_series_runtime_type<SCHEMA>(series_type));
    const auto computed_names = std::array{util::symbol{"mid"}};
    const auto &computed_runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_computed_time_series_runtime_type(series_type, computed_names));
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    auto ids = std::array<row_id_t, 8>{};
    with_native_storage(schema, memory, [&](NativeFrameStorage &source) {
        for (auto index = std::size_t{}; index != ids.size(); ++index) {
            const auto bid = std::optional<double>{static_cast<double>(index + 10)};
            const auto ask = std::optional<double>{static_cast<double>(index + 11)};
            const auto mid = std::optional<double>{};
            const auto values = std::array<const void *, 3>{std::addressof(bid), std::addressof(ask),
                                                            std::addressof(mid)};
            ids[index] = source.add(values, first_time, memory);
        }

        const auto allocate = [&](const FrameSeriesRuntimeType &runtime) {
            auto *value = ::operator new(runtime.value_size(), std::align_val_t{runtime.value_alignment()});
            runtime.construct_initial_value(value);
            return value;
        };
        auto *filter_allocation = allocate(filter_runtime);
        auto release_filter = util::scope_exit{[&]() noexcept {
            filter_runtime.destroy_value(filter_allocation, memory);
            ::operator delete(filter_allocation, std::align_val_t{filter_runtime.value_alignment()});
        }};
        auto *computed_allocation = allocate(computed_runtime);
        auto release_computed = util::scope_exit{[&]() noexcept {
            computed_runtime.destroy_value(computed_allocation, memory);
            ::operator delete(computed_allocation, std::align_val_t{computed_runtime.value_alignment()});
        }};
        auto &filter = *static_cast<RuntimeFrameViewOutputStorage *>(filter_allocation);
        auto &output = *static_cast<RuntimeFrameViewOutputStorage *>(computed_allocation);

        const auto source_input = hg::frame::details::frame_read_storage(source, std::addressof(source), nullptr);
        auto select_even_rows = [&](row_id_t id) { return id % 2 == 0; };
        static_cast<void>(filter.bind_filter(source_input, {}, true, {},
                                             runtime_filter_evaluator(select_even_rows), first_time, memory));
        auto filtered_input = filter_runtime.input_storage(filter_allocation);
        require(output.bind_projection(filtered_input, {}, first_time, memory),
                "runtime-schema computed TSF did not bind its filtered source rows");
        for (auto index = std::size_t{}; index != ids.size(); index += 2) {
            const auto mid = std::optional<double>{static_cast<double>(100 + ids[index])};
            require(output.set_computed(2, ids[index], std::addressof(mid), first_time, memory),
                    "runtime-schema computed TSF did not initialize a computed cell");
        }

        const auto initial_output = computed_runtime.input_storage(computed_allocation);
        const auto initial_mid = initial_output.column(initial_output.field_index(util::symbol{"mid"}));
        const auto initial_ask = initial_output.column(initial_output.field_index(util::symbol{"ask"}));
        require(initial_mid.physical_rows != initial_ask.physical_rows &&
                    initial_mid.physical_rows->slot_of(ids[2]) == 1 &&
                    initial_ask.physical_rows->slot_of(ids[2]) == 2 &&
                    initial_output.generic_column(initial_output.field_index(util::symbol{"mid"}))
                            .view<double>()
                            .cell(1) == 102.0,
                "runtime-schema computed TSF did not use an independent computed-column mapping");

        auto select_without_second_row = [&](row_id_t id) { return id % 2 == 0 && id != ids[2]; };
        const auto second_time = first_time + EvaluationTime::duration{1};
        static_cast<void>(filter.bind_filter(source_input, {}, true, {},
                                             runtime_filter_evaluator(select_without_second_row), second_time,
                                             memory));
        filtered_input = filter_runtime.input_storage(filter_allocation);
        require(output.bind_projection(filtered_input, {}, second_time, memory) &&
                    output.removed_rows.contains(ids[2]),
                "runtime-schema computed TSF did not remove a row from its computed mapping");

        const auto before_compaction = computed_runtime.input_storage(computed_allocation);
        const auto mid_index = before_compaction.field_index(util::symbol{"mid"});
        const auto ask_index = before_compaction.field_index(util::symbol{"ask"});
        const auto *computed_rows = before_compaction.column(mid_index).physical_rows;
        const auto *source_rows = before_compaction.column(ask_index).physical_rows;
        const auto revision = computed_rows->layout_revision();
        require(computed_rows != source_rows && computed_rows->slot_of(ids[0]) == 0 &&
                    computed_rows->slot_of(ids[4]) == 2 && source_rows->slot_of(ids[0]) == 0 &&
                    source_rows->slot_of(ids[4]) == 4,
                "runtime-schema computed TSF did not separate source and computed row layouts");

        output.compact(memory);
        require(computed_rows->layout_revision() == revision + 1 && computed_rows->slot_of(ids[0]) == 1 &&
                    source_rows->slot_of(ids[0]) == 0 && source_rows->slot_of(ids[4]) == 4,
                "runtime-schema computed TSF compaction changed borrowed rows or did not move computed rows");

        const auto compacted_output = computed_runtime.input_storage(computed_allocation);
        auto mids = std::optional<ColumnSeriesView<double>>{};
        auto asks = std::optional<ColumnSeriesView<double>>{};
        compacted_output.bind_column_series_view(util::symbol{"mid"}, mids);
        compacted_output.bind_column_series_view(util::symbol{"ask"}, asks);
        require(mids->cell(ids[0]) == 100.0 && mids->cell(ids[4]) == 104.0 &&
                    mids->cell(ids[6]) == 106.0 && asks->cell(ids[0]) == 11.0 &&
                    asks->cell(ids[4]) == 15.0 && asks->cell(ids[6]) == 17.0,
                "runtime-schema computed TSF compaction damaged computed or borrowed cells");
    });
}

void test_filter_validates_input_before_evaluation() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto release_source = util::scope_exit{[&]() noexcept { source.release(memory); }};
    auto foreign = NativeFrame<Quotes>{};
    auto release_foreign = util::scope_exit{[&]() noexcept { foreign.release(memory); }};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    static_cast<void>(source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.0},
                                              .ask = Cell<double>{11.0}},
                                time, memory));
    static_cast<void>(foreign.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.0},
                                               .ask = Cell<double>{11.0}},
                                 time, memory));
    auto input = native_frame_input(source);
    input.rows = RowSet::native(foreign.rows());
    auto evaluated = false;
    const auto evaluator = [&](const RowSet &, auto &&) { evaluated = true; };
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};

    with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &) {
        auto rejected = false;
        try {
            static_cast<void>(filter.bind_filter(input, all_fields, true, {}, evaluator, time, memory));
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        require(rejected && !evaluated,
                "filter evaluated its predicate before rejecting an incompatible row domain");
    });
}

void test_full_filter_request_skips_selected_order_rebuild() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto release_source = util::scope_exit{[&]() noexcept { source.release(memory); }};
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto first = source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.0},
                                               .ask = Cell<double>{11.0}},
                                  first_time, memory);
    const auto second = source.add(Quotes<Cell>{.size = Cell<i64>{6}, .bid = Cell<double>{20.0},
                                                .ask = Cell<double>{21.0}},
                                   first_time, memory);
    const auto row_counter = RowTraversalCounter{std::addressof(source.rows())};
    auto bindings = FrameReadBindings{};
    const auto make_input = [&] {
        auto input = native_frame_input(source);
        const auto rows = row_counter.row_set();
        input.rows = rows;
        bindings.visible_rows = rows;
        bindings.override_visible_rows = true;
        bindings.apply(input);
        return input;
    };
    auto input = make_input();
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    const auto predicate_index = input.field_index(util::symbol{"size"});
    auto predicate = [&](row_id_t id) { return source.cell<0>(id).value_or(0) > 4; };

    with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &) {
        static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, first_time, memory));

        const auto second_time = first_time + EvaluationTime::duration{1};
        input = make_input();
        row_counter.traversals = 0;
        auto requested_input_rows = false;
        const auto ids = std::array{first, second};
        const auto values = std::array<std::uint8_t, 1>{0b11};
        const auto evaluator = [&](const RowSet &requested_rows, auto &&consume) {
            requested_input_rows = requested_rows == input.rows;
            const auto batch = ColumnBatch<bool>{0, ids.size(), values.data(), 0,
                                                 ColumnBatchValidity::all_valid()};
            std::invoke(std::forward<decltype(consume)>(consume), std::span<const row_id_t>{ids}, batch);
        };
        static_cast<void>(filter.bind_filter(input, all_fields, true, {}, evaluator, second_time, memory));

        require(requested_input_rows, "a full filter request did not receive the input row set");
        require(row_counter.traversals == 0,
                "a full predicate request rebuilt selected order despite unchanged membership");
    });
}

void test_empty_full_filter_request_skips_evaluator() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto release_source = util::scope_exit{[&]() noexcept { source.release(memory); }};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto id = source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.0},
                                            .ask = Cell<double>{11.0}},
                               time, memory);
    const auto removal_time = time + EvaluationTime::duration{1};
    require(source.erase(id, removal_time, memory),
            "empty filter test could not remove its initialized source row");
    const auto input = native_frame_input(source);
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    auto evaluated = false;
    const auto evaluator = [&](const RowSet &, auto &&) { evaluated = true; };

    with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &) {
        static_cast<void>(filter.bind_filter(input, all_fields, true, {}, evaluator, removal_time, memory));
        require(!evaluated, "a full filter request evaluated an empty source row set");
    });
}

void test_tsf_view_uses_local_physical_rows_incrementally() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto source_release = util::scope_exit{[&]() noexcept { source.release(memory); }};
    auto physical_rows = NativeRowSlots{};
    auto local_bid = NativeColumnData<double>{};
    auto local_release = util::scope_exit{[&]() noexcept {
        local_bid.release(memory);
        physical_rows.release(memory);
    }};

    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto first_id = source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                                   .ask = Cell<double>{11.0}},
                                    first_time, memory);
    const auto second_id = source.add(Quotes<Cell>{.size = Cell<i64>{8}, .bid = Cell<double>{20.5},
                                                    .ask = Cell<double>{21.0}},
                                     first_time, memory);
    physical_rows.insert(second_id, memory);
    local_bid.add(physical_rows, second_id, double{20.5}, memory);
    physical_rows.insert(first_id, memory);
    local_bid.add(physical_rows, first_id, double{10.5}, memory);

    const auto row_counter = RowTraversalCounter{std::addressof(source.rows())};
    auto bindings = FrameReadBindings{};
    const auto bid_index = std::size_t{1};
    auto local_column = ColumnStorage<double>{};
    auto make_input = [&](EvaluationTime time) {
        auto input = native_frame_input(source);
        const auto rows = row_counter.row_set();
        input.rows = rows;
        local_column = ColumnStorage<double>{local_bid, physical_rows, rows, source.rows().added(),
                                             local_bid.modified(), source.rows().removed(), time};
        bindings.source = input;
        bindings.overridden_index = bid_index;
        bindings.overridden_binding = frame::details::frame_column_read_binding<double>(std::addressof(local_column));
        bindings.apply(input);
        return input;
    };

    auto input = make_input(first_time);
    const auto bid_field = std::array{bid_index};
    with_runtime_view_storage<BidOnly>(memory, [&](auto &projection, const auto &runtime) {
        require(projection.bind_projection(input, bid_field, first_time, memory),
                "TSF view did not bind a local physical row mapping");
        auto projected = runtime.input_storage(std::addressof(projection));
        auto column = projected.generic_column(0).template view<double>();
        require(column.cell(0) == 10.5 && column.cell(1) == 20.5,
                "TSF view exposed local physical slot order instead of source row order");

        const auto second_time = first_time + EvaluationTime::duration{1};
        const auto third_id = source.add(Quotes<Cell>{.size = Cell<i64>{9}, .bid = Cell<double>{30.5},
                                                       .ask = Cell<double>{31.0}},
                                        second_time, memory);
        physical_rows.insert(third_id, memory);
        local_bid.add(physical_rows, third_id, double{30.5}, memory);
        input = make_input(second_time);
        row_counter.traversals = 0;
        require(projection.bind_projection(input, bid_field, second_time, memory) && row_counter.traversals == 0,
                "TSF view traversed existing local rows instead of validating the added row delta");
        projected = runtime.input_storage(std::addressof(projection));
        column = projected.generic_column(0).template view<double>();
        require(column.cell(2) == 30.5, "TSF view did not read a newly added local physical slot");
    });
}

void test_tsf_view_preserves_ordered_key_mappings() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    auto memory = allocator{resource};
    auto source = NativeFrame<CompositeKeyRows>{};
    auto source_release = util::scope_exit{[&]() noexcept { source.release(memory); }};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto row = source.add(CompositeKeyRows<Cell>{.id = Cell<i64>{1}, .sequence = Cell<i64>{2},
                                                       .price = Cell<double>{10.0}, .value = Cell<i64>{3}},
                                time, memory);
    const auto row_counter = RowTraversalCounter{std::addressof(source.rows())};
    auto bindings = FrameReadBindings{};
    const auto make_input = [&] {
        auto input = native_frame_input(source);
        const auto rows = row_counter.row_set();
        input.rows = rows;
        bindings.visible_rows = rows;
        bindings.override_visible_rows = true;
        bindings.apply(input);
        return input;
    };
    auto input = make_input();
    const auto renamed_columns = std::array<std::size_t, 3>{1, 0, 2};
    const auto reordered_columns = std::array<std::size_t, 3>{0, 1, 2};

    with_runtime_view_storage<RenamedCompositeKeyRows>(memory, [&](auto &projection, const auto &runtime) {
        require(projection.bind_projection(input, renamed_columns, time, memory),
                "TSF view rejected a renamed projection that preserved its composite key tuple");
        const auto next_time = time + EvaluationTime::duration{1};
        row_counter.traversals = 0;
        input = make_input();
        input.modified = false;
        require(!projection.bind_projection(input, renamed_columns, next_time, memory) && row_counter.traversals == 0,
                "keyed TSF view scanned source rows on an unchanged binding");
        const auto source_rows = projection.source_rows;
        const auto changed_columns = projection.changed_columns.size();
        const auto changed_rows = projection.changed_rows.size();
        const auto output = runtime.input_storage(std::addressof(projection));
        const auto amount = output.generic_column(2).template view<double>().cell(row);
        auto reordered_key_rejected = false;
        try {
            static_cast<void>(projection.bind_projection(input, reordered_columns, next_time, memory));
        } catch (const std::invalid_argument &) {
            reordered_key_rejected = true;
        }
        require(reordered_key_rejected && projection.valid && projection.source_rows.identity == source_rows.identity &&
                    projection.source_rows.has(row) && projection.changed_columns.size() == changed_columns &&
                    projection.changed_rows.size() == changed_rows &&
                    runtime.input_storage(std::addressof(projection))
                            .generic_column(2)
                            .template view<double>()
                            .cell(row) == amount,
                "TSF view accepted a reordered key tuple or changed output before rejecting it");
    });

    with_runtime_view_storage<BidOnly>(memory, [&](auto &projection, const auto &) {
        const auto price_column = std::array<std::size_t, 1>{2};
        require(projection.bind_projection(input, price_column, time, memory),
                "unkeyed TSF view could not project a non-key column from a keyed source");
    });

    const auto partial_columns = std::array<std::size_t, 2>{0, 2};
    with_runtime_view_storage<KeyedQuotes>(memory, [&](auto &projection, const auto &) {
        auto partial_key_rejected = false;
        try {
            static_cast<void>(projection.bind_projection(input, partial_columns, time, memory));
        } catch (const std::invalid_argument &) {
            partial_key_rejected = true;
        }
        require(partial_key_rejected && !projection.valid,
                "TSF view accepted a projection that dropped one component of its source key");
    });

    auto unkeyed_source = NativeFrame<Quotes>{};
    auto unkeyed_source_release = util::scope_exit{[&]() noexcept { unkeyed_source.release(memory); }};
    static_cast<void>(unkeyed_source.add(Quotes<Cell>{.size = Cell<i64>{7}, .bid = Cell<double>{20.0},
                                                     .ask = Cell<double>{21.0}},
                                        time, memory));
    const auto unkeyed_columns = std::array<std::size_t, 2>{0, 1};
    with_runtime_view_storage<RenamedKeyedQuotes>(memory, [&](auto &projection, const auto &) {
        auto unkeyed_source_rejected = false;
        try {
            static_cast<void>(projection.bind_projection(native_frame_input(unkeyed_source), unkeyed_columns,
                                                         time, memory));
        } catch (const std::invalid_argument &) {
            unkeyed_source_rejected = true;
        }
        require(unkeyed_source_rejected && !projection.valid,
                "keyed TSF view accepted a projection from an unkeyed source");
    });

    auto keyed_source = NativeFrame<KeyedQuotes>{};
    auto keyed_source_release = util::scope_exit{[&]() noexcept { keyed_source.release(memory); }};
    static_cast<void>(keyed_source.add(KeyedQuotes<Cell>{.id = Cell<i64>{7}, .price = Cell<double>{20.0}}, time,
                                       memory));
    auto differently_keyed_source = NativeFrame<OtherKeyedQuotes>{};
    auto differently_keyed_source_release = util::scope_exit{[&]() noexcept {
        differently_keyed_source.release(memory);
    }};
    static_cast<void>(differently_keyed_source.add(OtherKeyedQuotes<Cell>{.id = Cell<i64>{7},
                                                                          .other_id = Cell<i64>{8},
                                                                          .price = Cell<double>{30.0}},
                                                   time, memory));
    const auto renamed_columns_single_key = std::array<std::size_t, 2>{0, 1};
    with_runtime_view_storage<RenamedKeyedQuotes>(memory, [&](auto &projection, const auto &) {
        const auto keyed_input = native_frame_input(keyed_source);
        require(projection.bind_projection(keyed_input, renamed_columns_single_key, time, memory),
                "TSF view rejected a renamed single key field");

        const auto prior_rows = projection.source_rows;
        auto wrong_key_rejected = false;
        try {
            const auto wrong_input = native_frame_input(differently_keyed_source);
            static_cast<void>(projection.bind_projection(wrong_input, renamed_columns_single_key, time, memory));
        } catch (const std::invalid_argument &) {
            wrong_key_rejected = true;
        }
        auto invalid_key_rejected = false;
        try {
            auto invalid_input = native_frame_input(differently_keyed_source);
            invalid_input.valid = false;
            projection.validate_key_mapping(invalid_input, renamed_columns_single_key);
        } catch (const std::invalid_argument &) {
            invalid_key_rejected = true;
        }
        require(wrong_key_rejected && invalid_key_rejected && projection.valid &&
                    projection.source_rows.identity == prior_rows.identity,
                "TSF view changed a valid output before rejecting an incorrect source key mapping");
    });

    const auto keyed_input = native_frame_input(keyed_source);
    with_runtime_view_storage<KeyedQuotes>(memory, [&](auto &filter, const auto &) {
        auto predicate = [](row_id_t) { return true; };
        require(bind_filter(filter, keyed_input, std::span<const std::size_t>{}, 0, predicate, time, memory) &&
                    filter.valid,
                "key-preserving TSF filter rejected its complete source key tuple");
    });

    const auto source_fields = std::array{SchemaField{util::symbol{"id"}, &cpp_scalar_type<i64>()},
                                          SchemaField{util::symbol{"sequence"}, &cpp_scalar_type<i64>()},
                                          SchemaField{util::symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto target_fields = std::array{SchemaField{util::symbol{"sequence"}, &cpp_scalar_type<i64>()},
                                          SchemaField{util::symbol{"account"}, &cpp_scalar_type<i64>()},
                                          SchemaField{util::symbol{"amount"}, &cpp_scalar_type<double>()}};
    const auto &runtime_source_schema = anonymous_schema(source_fields, key_metadata<"id", "sequence">());
    const auto &single_key_source_schema = anonymous_schema(source_fields, key_metadata<"id">());
    const auto &runtime_target_schema = anonymous_schema(target_fields, key_metadata<"account", "sequence">());
    const auto &runtime_type = frame_series_type(runtime_target_schema, TimeSeriesGuarantee::ordinary);
    const auto &view_runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_view_time_series_runtime_type<RenamedCompositeKeyRows>(runtime_type));
    auto *allocation = ::operator new(view_runtime.value_size(), std::align_val_t{view_runtime.value_alignment()});
    view_runtime.construct_initial_value(allocation);
    auto release_output = util::scope_exit{[&]() noexcept {
        view_runtime.destroy_value(allocation, memory);
        ::operator delete(allocation, std::align_val_t{view_runtime.value_alignment()});
    }};
    auto &runtime_projection = *static_cast<RuntimeFrameViewOutputStorage *>(allocation);
    auto runtime_input = FrameReadStorage{};
    runtime_input.schema = std::addressof(runtime_source_schema);
    runtime_projection.validate_key_mapping(runtime_input, renamed_columns);

    auto runtime_schema_change_rejected = false;
    try {
        runtime_input.schema = std::addressof(single_key_source_schema);
        runtime_projection.validate_key_mapping(runtime_input, renamed_columns);
    } catch (const std::invalid_argument &) {
        runtime_schema_change_rejected = true;
    }
    runtime_input.schema = std::addressof(runtime_source_schema);
    runtime_projection.validate_key_mapping(runtime_input, renamed_columns);
    require(runtime_schema_change_rejected,
            "runtime-schema TSF view reused a stale source key layout after a schema change");

    auto computed_key_rejected = false;
    try {
        const auto computed_names = std::array{util::symbol{"account"}};
        static_cast<void>(frame_computed_time_series_runtime_type(
            runtime_type, std::span<const util::symbol>{computed_names}));
    } catch (const WiringError &) {
        computed_key_rejected = true;
    }
    require(computed_key_rejected, "computed TSF view accepted a computed key field");
}

void test_filtered_column_coverage_rejects_a_different_row_set() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeFrame<Quotes>{};
    auto source_release = util::scope_exit{[&]() noexcept { source.release(memory); }};

    const auto time = MIN_DT + EvaluationTime::duration{1};
    static_cast<void>(source.add(Quotes<Cell>{.size = Cell<i64>{5}, .bid = Cell<double>{10.5},
                                              .ask = Cell<double>{11.0}},
                                time, memory));
    static_cast<void>(source.add(Quotes<Cell>{.size = Cell<i64>{8}, .bid = Cell<double>{20.5},
                                              .ask = Cell<double>{21.0}},
                                time, memory));
    const auto input = native_frame_input(source);
    const auto all_fields = std::array<std::size_t, 3>{0, 1, 2};
    const auto bid_index = input.field_index(util::symbol{"bid"});
    const auto bid_field = std::array{bid_index};
    const auto predicate_index = input.field_index(util::symbol{"size"});
    auto predicate = [&](row_id_t id) { return source.cell<0>(id).value_or(0) > 6; };
    with_runtime_view_storage<Quotes>(memory, [&](auto &filter, const auto &filter_runtime) {
        with_runtime_view_storage<BidOnly>(memory, [&](auto &projection, const auto &projection_runtime) {
            static_cast<void>(bind_filter(filter, input, all_fields, predicate_index, predicate, time, memory));

            auto mismatched = input;
            auto bindings = FrameReadBindings{};
            bindings.source = input;
            bindings.overridden_index = bid_index;
            bindings.overridden_binding = filter_runtime.input_storage(std::addressof(filter)).column(bid_index);
            bindings.apply(mismatched);
            auto rejected = false;
            try {
                static_cast<void>(projection.bind_projection(mismatched, bid_field, time, memory));
            } catch (const std::invalid_argument &) {
                rejected = true;
            }
            require(rejected, "a filtered column accepted a frame row set outside its visible coverage");

            auto operation_switch_rejected = false;
            try {
                static_cast<void>(filter.bind_projection(input, all_fields, time + EvaluationTime::duration{1},
                                                        memory));
            } catch (const std::logic_error &) {
                operation_switch_rejected = true;
            }
            require(operation_switch_rejected, "a TSF view output silently switched from filtering to projection");

            static_cast<void>(projection.bind_projection(input, bid_field, time, memory));
            auto projected = projection_runtime.input_storage(std::addressof(projection));
            auto always_true = [](row_id_t) { return true; };
            operation_switch_rejected = false;
            try {
                static_cast<void>(bind_filter(projection, projected, std::array<std::size_t, 1>{0}, 0,
                                              always_true, time + EvaluationTime::duration{1}, memory));
            } catch (const std::logic_error &) {
                operation_switch_rejected = true;
            }
            require(operation_switch_rejected, "a TSF view output silently switched from projection to filtering");
        });
    });
}

void test_incremental_numeric_filter() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        bool valid{};
        bool became_valid{};
        bool became_invalid{};
        bool modified{};
        std::vector<row_id_t> rows;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
        std::vector<double> bids;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSF<Quotes>, optional> input, In<TS<i64>> tick,
                                  Out<TS<Frame<Quotes>>> snapshot) {
        auto result = observation{.valid = input.valid(),
                                  .became_valid = input.became_valid(),
                                  .became_invalid = input.became_invalid(),
                                  .modified = input.modified()};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.bids.push_back(input.cell<1>(id).value_or(-1.0));
        });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        if (input.valid())
            snapshot.set_value(input.value_view());
        static_cast<void>(tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        return observe(filter(write(command), col("size") > i64{4}), tick);
    };
    const auto commands = std::array<i64, 10>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    const auto ticks = std::array<i64, 10>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    const auto snapshots = hg::run_graph(graph, commands, ticks);

    require(observations.size() == commands.size(), "numeric filter observer missed a cycle");
    require(observations[0].valid && observations[0].became_valid && observations[0].modified &&
                observations[0].rows.empty(),
            "numeric filter did not bind its first empty source");
    require(observations[1].rows == std::vector<row_id_t>{0} &&
                observations[1].changed == std::vector<row_id_t>{0} && observations[1].bids ==
                    std::vector<double>{10.5},
            "numeric filter did not include a qualifying added row");
    require(observations[2].rows == std::vector<row_id_t>{0, 1} &&
                observations[2].changed == std::vector<row_id_t>{1},
            "numeric filter did not include a second qualifying row");
    require(observations[3].modified && observations[3].changed == std::vector<row_id_t>{0} &&
                observations[3].bids == std::vector<double>{11.5, 20.5},
            "numeric filter did not forward selected payload changes");
    require(observations[4].modified && observations[4].rows == std::vector<row_id_t>{1} &&
                observations[4].removed == std::vector<row_id_t>{0},
            "numeric filter did not remove a row when its predicate became false");
    require(observations[5].modified && observations[5].rows == std::vector<row_id_t>{0, 1} &&
                observations[5].changed == std::vector<row_id_t>{0},
            "numeric filter did not reinclude a row when its predicate became true");
    require(observations[6].modified && observations[6].rows == std::vector<row_id_t>{1} &&
                observations[6].removed == std::vector<row_id_t>{0},
            "numeric filter did not remove a deleted selected row");
    const auto bid_for = [](const observation &entry, row_id_t id) {
        const auto row = std::ranges::find(entry.rows, id);
        require(row != entry.rows.end(), "numeric filter observation lost a row ID");
        return entry.bids[static_cast<std::size_t>(row - entry.rows.begin())];
    };
    require(observations[7].rows.size() == 2 && observations[7].changed == std::vector<row_id_t>{0} &&
                bid_for(observations[7], 0) == 12.5 && bid_for(observations[7], 1) == 20.5,
            "numeric filter lost row/value alignment or reused row identity incorrectly");
    require(!observations[8].valid && observations[8].became_invalid &&
                observations[8].changed.empty() && observations[8].removed == std::vector<row_id_t>{0, 1},
            "numeric filter did not preserve selected row removals across source invalidation");
    require(observations[9].valid && observations[9].became_valid && observations[9].rows.empty(),
            "numeric filter did not rebuild after an empty source revalidation");
    require(snapshots.size() == commands.size() && snapshots[2] && snapshots[2]->view().value().size() == 2 &&
                snapshots[2]->view().value().columns().bid.cell(0) == 10.5 &&
                snapshots[3]->view().value().columns().bid.cell(0) == 11.5,
            "numeric filter snapshots did not retain stable row data");
}

void test_expression_filter_evaluates_only_required_rows() {
    using namespace hg;

    register_column_block_function<bool, i64, i64>();
    struct observation {
        bool valid{};
        std::vector<row_id_t> rows;
        std::vector<row_id_t> callback_rows;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSF<Quotes>, optional> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid()};
        if (input.valid())
            input.for_each_row([&](row_id_t id, std::size_t) { result.rows.push_back(id); });
        result.callback_rows = counted_filter_rows;
        std::ranges::sort(result.rows);
        std::ranges::sort(result.callback_rows);
        counted_filter_rows.clear();
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> threshold, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto predicate = make_column_expression(
            ColumnBlockFunction<bool, i64, i64>{&count_filter_predicate}, select_column<"size">(frame), threshold);
        return observe(filter(frame, predicate), tick);
    };

    counted_filter_rows.clear();
    const auto result = hg::run_graph(
        graph,
        hg::input<TS<i64>>(
            {0, 1, 2, 3, 4, 5, 6, 7, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP}),
        hg::input<TS<i64>>({4, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP,
                                 literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP, literal::INVALID, 6,
                                 9}),
        hg::input<TS<i64>>({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}));

    require(result.equals<i64>({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}) &&
                observations.size() == 13,
            "counted expression filter observer missed a cycle");
    require(observations[1].callback_rows == std::vector<row_id_t>{0} &&
                observations[2].callback_rows == std::vector<row_id_t>{1},
            "expression filter did not evaluate only the added rows");
    require(observations[3].callback_rows.empty() && observations[6].callback_rows.empty() &&
                observations[8].callback_rows.empty() && observations[9].callback_rows.empty(),
            "expression filter evaluated the predicate for a payload change, removal, or unchanged parameter");
    require(observations[4].callback_rows == std::vector<row_id_t>{0} &&
                observations[5].callback_rows == std::vector<row_id_t>{0},
            "expression filter did not reevaluate a modified predicate column");
    require(!observations[10].valid && observations[10].callback_rows.empty() &&
                observations[11].valid && observations[11].callback_rows == std::vector<row_id_t>{0, 1} &&
                observations[11].rows == std::vector<row_id_t>{0, 1} &&
                observations[12].callback_rows == std::vector<row_id_t>{0, 1} && observations[12].rows.empty(),
            "expression filter did not propagate parameter invalidation and reevaluate on revalidation");
}

void test_runtime_schema_filter_uses_nullable_boolean_field() {
    using namespace hg;

    const auto fields = std::array{SchemaField{util::symbol{"keep"}, &cpp_scalar_type<bool>()}};
    const auto &schema = anonymous_schema(fields);
    auto selected_rows = std::vector<row_id_t>{};
    const auto observe = node([&](In<TSF<SCHEMA>> input, Out<TS<i64>> output) {
        auto rows = std::vector<row_id_t>{};
        input.for_each_row([&](row_id_t id, std::size_t) { rows.push_back(id); });
        selected_rows = rows;
        output.set(static_cast<i64>(rows.size()));
    });
    const auto graph = [&](wp<TSF<SCHEMA>> source) {
        return observe(filter(source, col("keep")));
    };
    const auto &series_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto &runtime = frame_time_series_runtime_type<SCHEMA>(series_type);
    const auto result = hg::run_graph(
        graph, hg::input(runtime.type(), {{{{"keep", true}}, {{"keep", NULL_VALUE}}, {{"keep", false}},
                                         {{"keep", true}}}}));

    require(result.equals<i64>({2}) && selected_rows == std::vector<row_id_t>{0, 3},
            "runtime-schema filter did not exclude null and false Boolean predicate cells");
}

void test_filter_reuses_forced_materialized_predicate() {
    using namespace hg;

    register_column_block_function<bool, i64, i64>();
    struct observation {
        std::vector<row_id_t> predicate_rows;
        std::vector<std::optional<bool>> predicate_values;
        std::vector<row_id_t> selected_rows;
        std::vector<row_id_t> callback_rows;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSC<bool>> predicate, In<TSF<Quotes>> selected, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto result = observation{};
        predicate.for_each_row([&](row_id_t id, std::size_t) {
            result.predicate_rows.push_back(id);
            result.predicate_values.push_back(predicate.cell(id));
        });
        selected.for_each_row([&](row_id_t id, std::size_t) { result.selected_rows.push_back(id); });
        result.callback_rows = counted_filter_rows;
        std::ranges::sort(result.predicate_rows);
        std::ranges::sort(result.selected_rows);
        std::ranges::sort(result.callback_rows);
        counted_filter_rows.clear();
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto frame = write(command);
        const auto predicate = make_column_expression(
            ColumnBlockFunction<bool, i64, i64>{&count_filter_predicate}, select_column<"size">(frame),
            operators::const_(i64{4}).as<TS<i64>>());
        return observe(predicate, filter(frame, predicate), tick);
    };

    counted_filter_rows.clear();
    const auto commands = std::array<i64, 5>{0, 1, 3, 4, 6};
    const auto ticks = std::array<i64, 5>{0, 1, 2, 3, 4};
    static_cast<void>(hg::run_graph(graph, commands, ticks));

    require(observations.size() == commands.size() && observations[1].predicate_values ==
                std::vector<std::optional<bool>>{true} && observations[1].selected_rows ==
                std::vector<row_id_t>{0} && observations[1].callback_rows == std::vector<row_id_t>{0},
            "filter did not reuse the forced Boolean column for its first selected row");
    require(observations[2].callback_rows.empty() && observations[2].selected_rows == std::vector<row_id_t>{0},
            "filter recomputed a forced predicate after an unrelated payload change");
    require(observations[3].predicate_values == std::vector<std::optional<bool>>{false} &&
                observations[3].selected_rows.empty() && observations[3].callback_rows ==
                    std::vector<row_id_t>{0},
            "filter did not reuse the forced Boolean column after a predicate-column change");
    require(observations[4].selected_rows.empty() && observations[4].callback_rows.empty(),
            "filter recomputed a forced predicate for a removed row");
}

void test_expression_filter_composes_with_column_projection() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        bool valid{};
        std::vector<row_id_t> rows;
        std::vector<double> bids;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<filter_writer>();
    const auto observe = node([&](In<TSC<double>, optional> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid()};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.bids.push_back(input.cell(id).value_or(-1.0));
        });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto filtered = filter(write(command), col("size") > i64{6});
        const auto projected = project<BidOnly, "bid">(filtered);
        const auto price_filtered = filter(projected, col("price") > 15.0);
        return observe(select_column<"price">(price_filtered), tick);
    };
    const auto commands = std::array<i64, 10>{0, 1, 2, 3, 4, 5, 6, 7, 10, 11};
    const auto ticks = std::array<i64, 10>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    static_cast<void>(hg::run_graph(graph, commands, ticks));

    require(observations.size() == commands.size() && observations[1].rows.empty() &&
                observations[2].rows == std::vector<row_id_t>{1} &&
                observations[2].bids == std::vector<double>{20.5} &&
                observations[5].rows == std::vector<row_id_t>{1} &&
                observations[8].rows.empty() && observations[8].removed == std::vector<row_id_t>{1} &&
                observations[9].rows == std::vector<row_id_t>{1} &&
                observations[9].changed == std::vector<row_id_t>{1},
            "nested filter and projection views did not propagate selection membership changes");
}

void test_computed_tsf_outputs_and_downstream_views() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        bool source_valid{};
        bool aggregate_valid{};
        bool mid_valid{};
        bool aggregate_modified{};
        bool mid_modified{};
        EvaluationTime mid_last_updated{MIN_DT};
        EvaluationTime mid_storage_change_time{MIN_DT};
        const void *source_row_domain{};
        const void *aggregate_row_domain{};
        const void *source_bid{};
        const void *aggregate_bid{};
        const void *aggregate_mid{};
        const void *copied_bid{};
        const void *copied_mid{};
        std::vector<row_id_t> rows;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
        std::vector<row_id_t> mid_modified_rows;
        std::vector<row_id_t> computed_slots;
        std::vector<std::optional<double>> mids;
        std::vector<row_id_t> filtered_rows;
        std::vector<std::optional<double>> filtered_mids;
    };
    auto observations = std::vector<observation>{};
    const auto write = node<computed_frame_writer>();
    const auto compute = node<computed_quote_node>();
    const auto copy = node([](In<TSF<ComputedQuote>> input,
                              Out<TSF<ComputedQuote>, frame::computed<"mid">> output) {
        output.bind(input);
        if (!input.valid())
            return;
        input.for_each_row([&](row_id_t id, std::size_t) { output.template set<"mid">(id, input.cell<0>(id)); });
    });
    const auto observe = node([&](In<TSF<Quotes>, optional> source, In<TSF<ComputedQuote>, optional> aggregate,
                                  In<TSF<ComputedQuote>, optional> copied, In<TSC<double>, optional> filtered,
                                  In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{.source_valid = source.valid(),
                                  .aggregate_valid = aggregate.valid(),
                                  .aggregate_modified = aggregate.modified()};
        const auto source_storage = source.valid() ? source.extension_descriptor() : FrameReadStorage{};
        const auto aggregate_storage = aggregate.valid() ? aggregate.extension_descriptor() : FrameReadStorage{};
        result.source_row_domain = source_storage.rows.identity;
        result.aggregate_row_domain = aggregate_storage.rows.identity;
        if (source.valid() && aggregate.valid()) {
            result.source_bid = source_storage.column(source_storage.field_index(util::symbol{"bid"})).native;
            const auto bid_index = aggregate_storage.field_index(util::symbol{"bid"});
            const auto mid_index = aggregate_storage.field_index(util::symbol{"mid"});
            const auto bid_binding = aggregate_storage.column(bid_index);
            const auto mid_binding = aggregate_storage.column(mid_index);
            result.aggregate_bid = bid_binding.native;
            result.aggregate_mid = mid_binding.native;
            result.mid_storage_change_time = static_cast<const ColumnStorage<double> *>(mid_binding.payload)->change_time;
            const auto mid_column = aggregate.column("mid");
            result.mid_valid = mid_column.valid();
            result.mid_modified = mid_column.modified();
            result.mid_last_updated = mid_column.last_updated();
            aggregate.for_each_row([&](row_id_t id, std::size_t) {
                result.rows.push_back(id);
                result.mids.push_back(aggregate.cell<0>(id));
                if (mid_binding.physical_rows != nullptr && mid_binding.physical_rows->contains(id))
                    result.computed_slots.push_back(mid_binding.physical_rows->slot_of(id));
            });
            aggregate.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
            aggregate.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
            aggregate.for_each_modified<0>([&](row_id_t id) { result.mid_modified_rows.push_back(id); });
        }
        if (copied.valid()) {
            const auto copied_storage = copied.extension_descriptor();
            result.copied_bid = copied_storage.column(copied_storage.field_index(util::symbol{"bid"})).native;
            result.copied_mid = copied_storage.column(copied_storage.field_index(util::symbol{"mid"})).native;
        }
        if (filtered.valid()) {
            filtered.for_each_row([&](row_id_t id, std::size_t) {
                result.filtered_rows.push_back(id);
                result.filtered_mids.push_back(filtered.cell(id));
            });
        }
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto source = write(command);
        const auto aggregate = compute(source, command);
        const auto copied = copy(aggregate);
        const auto filtered = filter(copied, col("mid") > 20.0);
        return observe(source, aggregate, copied, select_column<"mid">(filtered), tick);
    };
    const auto commands = std::array<i64, 12>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const auto ticks = commands;
    const auto result = hg::run_graph(graph, commands, ticks);

    require(result.size() == commands.size() && observations.size() == commands.size(),
            "computed TSF graph missed a command cycle");
    require(observations[0].source_valid && observations[0].aggregate_valid && observations[0].mid_valid &&
                observations[0].rows.empty() && observations[1].source_valid &&
                observations[1].aggregate_valid && observations[1].rows == std::vector<row_id_t>{0} &&
                observations[1].mids == std::vector<std::optional<double>>{11.0},
            "computed TSF aggregate output did not initialize its rows and computed cells");
    require(observations[1].source_row_domain == observations[1].aggregate_row_domain &&
                observations[1].source_bid == observations[1].aggregate_bid &&
                observations[1].aggregate_mid != observations[1].source_bid &&
                observations[1].copied_bid == observations[1].aggregate_bid &&
                observations[1].copied_mid != observations[1].aggregate_mid &&
                observations[1].computed_slots == std::vector<row_id_t>{0},
            "computed TSF did not borrow source columns and own computed columns");
    require(observations[2].mids == std::vector<std::optional<double>>{12.0} &&
                observations[2].mid_modified_rows == std::vector<row_id_t>{0},
            "computed TSF did not publish a computed cell modification");
    require(observations[3].rows == std::vector<row_id_t>{0, 1} &&
                observations[3].mids == std::vector<std::optional<double>>{std::nullopt, std::nullopt} &&
                observations[3].changed == std::vector<row_id_t>{0, 1} &&
                observations[3].mid_modified_rows == std::vector<row_id_t>{0},
            "computed TSF all-null batch did not preserve nullable row semantics");
    require(observations[4].mids == std::vector<std::optional<double>>{12.0, std::nullopt},
            "computed TSF did not restore its computed cells after an all-null batch");
    require(observations[4].mid_modified_rows == std::vector<row_id_t>{0, 1},
            "computed TSF did not publish the restored computed row delta");
    require(observations[4].filtered_rows.empty(),
            "downstream computed-column filter selected a row below its threshold");
    require(observations[5].aggregate_modified && observations[5].mid_modified &&
                observations[5].mid_last_updated > observations[4].mid_last_updated &&
                observations[5].mid_storage_change_time > observations[4].mid_storage_change_time,
            "set-only computed output did not publish its row delta and advance column timestamps");
    require(observations[6].rows == std::vector<row_id_t>{1} &&
                observations[6].removed == std::vector<row_id_t>{0},
            "computed TSF did not remove computed storage with its source row");
    require(observations[7].rows == std::vector<row_id_t>{0, 1} &&
                observations[7].mids == std::vector<std::optional<double>>{31.0, std::nullopt} &&
                observations[7].computed_slots == std::vector<row_id_t>{0, 1} &&
                observations[7].computed_slots.front() == observations[1].computed_slots.front() &&
                observations[7].filtered_rows == std::vector<row_id_t>{0} &&
                observations[7].filtered_mids == std::vector<std::optional<double>>{31.0},
            "computed TSF did not reuse a removed row ID or support downstream filter and projection");
    require(!observations[8].source_valid && !observations[8].aggregate_valid &&
                observations[8].aggregate_row_domain == nullptr && observations[9].source_valid &&
                observations[9].aggregate_valid && observations[9].mid_valid && observations[9].rows.empty() &&
                observations[9].aggregate_mid != nullptr && observations[10].aggregate_mid ==
                    observations[9].aggregate_mid &&
                observations[10].mids == std::vector<std::optional<double>>{41.0} &&
                observations[11].mids == std::vector<std::optional<double>>{41.0} &&
                observations[11].mid_modified_rows.empty() && !observations[11].mid_modified &&
                observations[11].mid_last_updated == observations[10].mid_last_updated,
            "computed TSF did not invalidate and revalidate with its source");
}

void test_all_computed_tsf_publishes_empty_domain_rebinding() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        const void *selected_row_domain{};
        const void *row_domain{};
        const void *bid_row_domain{};
        bool selected_modified{};
        bool valid{};
        bool modified{};
        bool bid_valid{};
        bool bid_modified{};
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
        std::vector<row_id_t> bid_changed;
        std::vector<row_id_t> bid_removed;
    };
    auto observations = std::vector<observation>{};
    const auto first_empty_source = node([](In<TS<i64>> tick, Out<TSF<Quotes>> output) {
        output.clear();
        static_cast<void>(tick);
    });
    const auto second_empty_source = node([](In<TS<i64>> tick, Out<TSF<Quotes>> output) {
        output.clear();
        static_cast<void>(tick);
    });
    const auto select = node([](In<TSF<Quotes>, optional> first, In<TSF<Quotes>, optional> second,
                                In<TS<i64>> selection, Out<TSF<Quotes>, view> output) {
        if (*selection == 0)
            output.bind_projection(first, columns<"size", "bid", "ask">());
        else
            output.bind_projection(second, columns<"size", "bid", "ask">());
    });
    const auto compute = node([](In<TSF<Quotes>, optional> input, In<TS<i64>> tick,
                                 Out<TSF<Quotes>, computed<"size", "bid", "ask">> output) {
        static_cast<void>(output.bind(input));
        static_cast<void>(tick);
    });
    const auto observe = node([&](In<TSF<Quotes>, optional> selected, In<TSF<Quotes>, optional> input,
                                  In<TSC<double>, optional> bid,
                                  In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = observation{.selected_row_domain = selected.row_domain(),
                                  .row_domain = input.row_domain(),
                                  .bid_row_domain = bid.row_domain(),
                                  .selected_modified = selected.modified(),
                                  .valid = input.valid(),
                                  .modified = input.modified(),
                                  .bid_valid = bid.valid(),
                                  .bid_modified = bid.modified()};
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        bid.for_each_changed([&](row_id_t id) { result.bid_changed.push_back(id); });
        bid.for_each_removed([&](row_id_t id) { result.bid_removed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick, wp<TS<i64>> selection) {
        const auto first = first_empty_source(tick);
        const auto second = second_empty_source(tick);
        const auto selected = select(first, second, selection);
        const auto computed = compute(selected, tick);
        return observe(selected, computed, select_column<"bid">(computed), tick);
    };
    const auto ticks = std::array<i64, 4>{0, 1, 2, 3};
    const auto selections = std::array<i64, 4>{0, 0, 1, 1};
    static_cast<void>(hg::run_graph(graph, ticks, selections));

    require(observations.size() == ticks.size() && observations[0].valid && observations[0].bid_valid &&
                observations[0].row_domain != nullptr && observations[0].bid_row_domain == observations[0].row_domain &&
                observations[0].selected_row_domain == observations[0].row_domain &&
                observations[1].selected_row_domain == observations[0].selected_row_domain &&
                observations[1].row_domain == observations[0].row_domain && !observations[1].selected_modified &&
                !observations[1].modified && !observations[1].bid_modified &&
                observations[2].selected_row_domain != observations[0].selected_row_domain &&
                observations[2].selected_modified && observations[2].row_domain != observations[0].row_domain &&
                observations[2].bid_row_domain == observations[2].row_domain && observations[2].modified &&
                observations[2].bid_modified && observations[2].changed.empty() &&
                observations[2].removed.empty() && observations[2].bid_changed.empty() &&
                observations[2].bid_removed.empty() &&
                observations[3].selected_row_domain == observations[2].selected_row_domain &&
                observations[3].row_domain == observations[2].row_domain && !observations[3].selected_modified &&
                !observations[3].modified && !observations[3].bid_modified,
            "all-computed TSF or its selected child missed an empty row-domain change");
}

void test_computed_tsf_callable_and_aggregate_runtime_hooks() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        const TimeSeriesRuntimeType *mid_runtime{};
        const TimeSeriesRuntimeType *bid_runtime{};
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> mids;
        std::vector<std::optional<double>> bids;
    };
    auto observations = std::vector<observation>{};
    auto callable_runtime_selections = std::size_t{};
    computed_bid_aggregate::runtime_selections = 0;

    const auto source = node([](In<TS<i64>> command, Out<TSF<ComputedQuote>> output) {
        if (*command == 0) {
            output.clear();
            return;
        }
        static_cast<void>(output.add(
            ComputedQuote<Cell>{.mid = Cell<double>{0.0}, .ask = Cell<double>{12.0}, .bid = Cell<double>{10.0}}));
    });
    const auto compute_mid = node(
        eval = [](In<TSF<ComputedQuote>> input, Out<TSF<ComputedQuote>, frame::computed<>> output) {
            output.bind(input);
            if (!input.valid())
                return;
            input.for_each_row([&](row_id_t id, std::size_t) {
                const auto bid = input.cell<2>(id);
                const auto ask = input.cell<1>(id);
                if (bid && ask)
                    output.set(std::size_t{0}, id, (*bid + *ask) / 2.0);
            });
        },
        output_runtime_type = [&, computed_names = std::array{util::symbol{"mid"}}](
                                  const WiringArguments &arguments) -> const TimeSeriesRuntimeType & {
            ++callable_runtime_selections;
            return frame_computed_time_series_runtime_type(*arguments.resolved_output_type(), computed_names);
        });
    const auto compute_bid = node<computed_bid_aggregate>();
    const auto observe = node([&](In<TSF<ComputedQuote>, optional> input,
                                  In<TSF<ComputedQuote>, optional> mid,
                                  In<TSF<ComputedQuote>, optional> bid,
                                  In<TS<i64>> command, Out<TS<i64>> output) {
        auto result = observation{};
        if (input.valid() && mid.valid() && bid.valid()) {
            result.mid_runtime = std::addressof(mid.runtime_type());
            result.bid_runtime = std::addressof(bid.runtime_type());
            input.for_each_row([&](row_id_t id, std::size_t) {
                result.rows.push_back(id);
                result.mids.push_back(mid.cell<0>(id));
                result.bids.push_back(bid.cell<2>(id));
            });
        }
        observations.push_back(std::move(result));
        output.set(*command);
    });
    const auto graph = [&](wp<TS<i64>> command) {
        const auto frame = source(command);
        return observe(frame, compute_mid(frame), compute_bid(frame, "bid"), command);
    };
    const auto commands = std::array<i64, 2>{0, 1};
    static_cast<void>(hg::run_graph(graph, commands));

    const auto &series_type = TSF<ComputedQuote>::type();
    const auto &mid_runtime = frame_computed_time_series_runtime_type<ComputedQuote>(
        series_type, computed_option<"mid">{});
    const auto &bid_runtime = frame_computed_time_series_runtime_type<ComputedQuote>(
        series_type, computed_option<"bid">{});
    require(observations.size() == commands.size() && callable_runtime_selections == 1 &&
                computed_bid_aggregate::runtime_selections == 1 &&
                observations[1].mid_runtime == std::addressof(mid_runtime) &&
                observations[1].bid_runtime == std::addressof(bid_runtime) &&
                observations[1].rows == std::vector<row_id_t>{0} &&
                observations[1].mids == std::vector<std::optional<double>>{11.0} &&
                observations[1].bids == std::vector<std::optional<double>>{20.0},
            "callable and aggregate output hooks selected incorrect computed TSF layouts");
}

void test_computed_tsf_runtime_cache_and_source_rebinding() {
    using namespace hg;
    using namespace hg::frame;

    const auto &series_type = frame_time_series_type<ComputedQuote>(TimeSeriesGuarantee::ordinary);
    const auto selected_names = std::array{util::symbol{"mid"}, util::symbol{"bid"}};
    const auto reordered_names = std::array{util::symbol{"bid"}, util::symbol{"mid"}};
    const auto &runtime = frame_computed_time_series_runtime_type(series_type, selected_names);
    const auto &same_runtime = frame_computed_time_series_runtime_type(series_type, reordered_names);
    const auto only_bid = std::array{util::symbol{"bid"}};
    const auto &bid_runtime = frame_computed_time_series_runtime_type(series_type, only_bid);
    require(std::addressof(runtime) == std::addressof(same_runtime) &&
                std::addressof(runtime) != std::addressof(bid_runtime),
            "computed TSF runtime cache depended on computed field name order");

    auto missing_rejected = false;
    try {
        const auto missing = std::array{util::symbol{"missing"}};
        static_cast<void>(frame_computed_time_series_runtime_type(series_type, missing));
    } catch (const std::invalid_argument &) {
        missing_rejected = true;
    }
    auto duplicate_rejected = false;
    try {
        const auto duplicate = std::array{util::symbol{"mid"}, util::symbol{"mid"}};
        static_cast<void>(frame_computed_time_series_runtime_type(series_type, duplicate));
    } catch (const std::invalid_argument &) {
        duplicate_rejected = true;
    }
    require(missing_rejected && duplicate_rejected,
            "computed TSF runtime accepted a missing or duplicate computed field name");

    const auto missing_hook = node([](In<TSF<ComputedQuote>> input,
                                      Out<TSF<ComputedQuote>, frame::computed<>> output) {
        output.bind(input);
    });
    auto hook_rejected = false;
    try {
        auto wiring = GraphWiring{};
        auto context = WiringContext{wiring};
        const auto input = wiring.borrowed_input(TSF<ComputedQuote>::type());
        static_cast<void>(missing_hook(input));
    } catch (const WiringError &) {
        hook_rejected = true;
    }
    require(hook_rejected, "computed<> TSF output without a runtime selector passed wiring");

    auto memory = allocator{};
    auto first = NativeFrame<Quotes>{};
    auto second = NativeFrame<Quotes>{};
    auto release_frames = util::scope_exit{[&]() noexcept {
        first.release(memory);
        second.release(memory);
    }};
    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto second_time = first_time + EvaluationTime::duration{1};
    const auto first_id = first.add(
        Quotes<Cell>{.size = Cell<i64>{1}, .bid = Cell<double>{10.0}, .ask = Cell<double>{12.0}}, first_time,
        memory);
    const auto second_id = second.add(
        Quotes<Cell>{.size = Cell<i64>{2}, .bid = Cell<double>{20.0}, .ask = Cell<double>{22.0}}, second_time,
        memory);
    require(first_id == second_id && first.rows().identity() != second.rows().identity(),
            "computed TSF rebind test did not create equal row IDs in distinct source domains");

    auto *allocation = ::operator new(runtime.value_size(), std::align_val_t{runtime.value_alignment()});
    runtime.construct_initial_value(allocation);
    auto release_output = util::scope_exit{[&]() noexcept {
        runtime.destroy_value(allocation, memory);
        ::operator delete(allocation, std::align_val_t{runtime.value_alignment()});
    }};
    auto &output = *static_cast<RuntimeFrameViewOutputStorage *>(allocation);
    auto first_input = native_frame_input(first);
    require(output.bind_projection(first_input, {}, first_time, memory),
            "computed TSF output did not bind its first source domain");
    auto first_mid = std::optional<double>{11.0};
    require(output.set_computed(0, first_id, std::addressof(first_mid), first_time, memory),
            "computed TSF output did not write its first computed cell");
    auto first_bid = std::optional<double>{10.5};
    require(output.set_computed(2, first_id, std::addressof(first_bid), first_time, memory),
            "computed TSF output did not write its second computed column");
    const auto first_output_storage = static_cast<const FrameSeriesRuntimeType &>(runtime).input_storage(allocation);
    const auto first_mid_binding = first_output_storage.column(0);
    const auto first_bid_binding = first_output_storage.column(2);
    require(first_mid_binding.physical_rows == first_bid_binding.physical_rows &&
                first_mid_binding.physical_rows->slot_of(first_id) == 0 &&
                first_output_storage.generic_column(0).view<double>().cell(0) == 11.0 &&
                first_output_storage.generic_column(2).view<double>().cell(0) == 10.5,
            "computed TSF columns did not share their row-to-slot mapping");

    auto second_input = native_frame_input(second);
    require(output.bind_projection(second_input, {}, second_time, memory) &&
                output.added_rows.contains(second_id) && output.removed_rows.contains(first_id),
            "computed TSF output did not report a source row-domain rebind");
    auto output_storage = static_cast<const FrameSeriesRuntimeType &>(runtime).input_storage(allocation);
    require(output_storage.rows.count() == 1 && output_storage.rows.has(second_id) &&
                !output_storage.generic_column(0).view<double>().cell(0),
            "computed TSF source-domain rebind retained a prior source cell");
    const auto second_ids = std::array{second_id};
    const auto second_mid_values = std::array{21.0};
    const auto first_mid_batch = ColumnBatch<double>{0, second_mid_values.size(), second_mid_values.data(),
                                                       ColumnBatch<double>::Validity::all_valid()};
    require(output.set_computed_batch(0, second_ids, first_mid_batch, second_time, memory),
            "computed TSF output did not write a computed batch after source-domain rebind");
    const auto replacement_mid = std::array{22.0};
    const auto replacement_mid_batch = ColumnBatch<double>{0, replacement_mid.size(), replacement_mid.data(),
                                                             ColumnBatch<double>::Validity::all_valid()};
    require(output.set_computed_batch(0, second_ids, replacement_mid_batch, second_time, memory),
            "computed TSF output did not overwrite a newly-added computed cell");
    output_storage = static_cast<const FrameSeriesRuntimeType &>(runtime).input_storage(allocation);
    require(output_storage.generic_column(0).view<double>().cell(0) == 22.0 &&
                output_storage.column(0).physical_rows == output_storage.column(2).physical_rows,
            "computed TSF output did not assign a repeated computed batch to an existing cell");

    const auto third_time = second_time + EvaluationTime::duration{1};
    static_cast<void>(output.bind_projection(second_input, {}, third_time, memory));
    const auto third_mid = std::array{23.0};
    const auto third_mid_batch = ColumnBatch<double>{0, third_mid.size(), third_mid.data(),
                                                      ColumnBatch<double>::Validity::all_valid()};
    require(output.set_computed_batch(0, second_ids, third_mid_batch, third_time, memory),
            "computed TSF output did not write an existing computed cell");
    require(output.bind_projection(second_input, {}, third_time, memory),
            "computed TSF same-cycle rebind did not publish a computed cell update");
    output_storage = static_cast<const FrameSeriesRuntimeType &>(runtime).input_storage(allocation);
    require(output_storage.has_changed_column(0) && output_storage.modified_at(0)->contains(second_id) &&
                output_storage.generic_column(0).view<double>().cell(0) == 23.0,
            "computed TSF same-cycle rebind lost its computed row update");
}

void test_runtime_schema_computed_tsf_output() {
    using namespace hg;
    using namespace hg::frame;

    struct observation {
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> bids;
        std::vector<std::optional<double>> asks;
        std::vector<std::optional<double>> mids;
        std::vector<std::optional<std::string>> labels;
        bool computed_columns_share_slots{};
    };
    auto observations = std::vector<observation>{};
    const auto schema_fields = std::array{
        SchemaField{util::symbol{"bid"}, &cpp_scalar_type<double>()},
        SchemaField{util::symbol{"ask"}, &cpp_scalar_type<double>()},
        SchemaField{util::symbol{"mid"}, &cpp_scalar_type<double>()},
        SchemaField{util::symbol{"label"}, &cpp_scalar_type<string>()},
    };
    const auto &schema = anonymous_schema(schema_fields);
    auto empty_bid = Column<double>{std::vector<std::optional<double>>{}};
    auto empty_ask = Column<double>{std::vector<std::optional<double>>{}};
    auto empty_mid = Column<double>{std::vector<std::optional<double>>{}};
    auto empty_label = Column<string>{std::vector<std::optional<std::string_view>>{}};
    const auto seed_columns = std::array{ColumnView<>{empty_bid.view()}, ColumnView<>{empty_ask.view()},
                                         ColumnView<>{empty_mid.view()}, ColumnView<>{empty_label.view()}};
    auto memory = allocator{};
    auto seed = make_frame_value(memory, schema, 0, seed_columns);
    auto erased_seed = ScalarValue<>{seed, memory};
    const auto commands = std::array<i64, 2>{0, 1};
    auto seed_ticks = std::vector<std::optional<ScalarValue<>>>{};
    auto command_ticks = std::vector<std::optional<ScalarValue<>>>{};
    for (const auto command : commands) {
        seed_ticks.emplace_back(erased_seed.view());
        command_ticks.emplace_back(ScalarValue<i64>{command});
    }
    const auto inputs = std::array{
        hg::GraphRunInput{erased_seed.runtime_type(), seed_ticks},
        hg::GraphRunInput{cpp_scalar_runtime_type<i64>(), command_ticks},
    };

    const auto source = node([](In<TS<Frame<SCHEMA>>> schema_seed, In<TS<i64>> command, Out<TSF<SCHEMA>> output) {
        static_cast<void>(schema_seed);
        if (*command == 0) {
            output.clear();
            return;
        }
        for (auto position = i64{}; position != 300; ++position) {
            const auto bid_value = static_cast<double>(10 + position);
            const auto ask_value = static_cast<double>(12 + position);
            const auto bid = Scalar<double>::from(bid_value);
            const auto ask = Scalar<double>::from(ask_value);
            const auto null_mid = std::optional<Scalar<>>{};
            const auto null_label = std::optional<Scalar<>>{};
            const auto row = std::array<std::optional<Scalar<>>, 4>{Scalar<>::from(bid), Scalar<>::from(ask),
                                                                   null_mid, null_label};
            static_cast<void>(output.add(row));
        }
    });
    const auto compute = node(
        eval = [](In<TSF<SCHEMA>> input, Out<TSF<SCHEMA>, frame::computed<>> output) {
            output.bind(input);
            if (!input.valid())
                return;

            const auto bids = input.column("bid").view<double>();
            const auto asks = input.column("ask").view<double>();
            auto ids = std::vector<row_id_t>{};
            auto bids_out = std::vector<double>{};
            auto mids_out = std::vector<double>{};
            input.for_each_row([&](row_id_t id, std::size_t) {
                ids.push_back(id);
                const auto bid = bids.cell(id);
                const auto ask = asks.cell(id);
                bids_out.push_back(bid.value_or(0.0) + 1.0);
                mids_out.push_back((bid.value_or(0.0) + ask.value_or(0.0)) / 2.0);
            });
            if (ids.empty())
                return;
            constexpr auto index_mid = std::size_t{2};
            output.set(util::symbol{"bid"}, ids.front(), std::optional<double>{bids_out.front()});
            output.set(util::symbol{"bid"}, ids.front(), std::nullopt);
            output.set(index_mid, ids.front(), mids_out.front());
            output.set_batch(index_mid, ids,
                             ColumnBatch<double>{0, ids.size(), mids_out.data(),
                                                 ColumnBatch<double>::Validity::all_valid()});

            const auto label_index = std::size_t{3};
            output.set<string>(util::symbol{"label"}, ids.front(), std::string_view{"scalar label"});
            auto label_values = std::vector<std::string>{};
            label_values.reserve(ids.size());
            for (auto position = std::size_t{}; position != ids.size(); ++position)
                label_values.push_back("batch label " + std::to_string(position));
            auto label_validity = std::vector<std::uint8_t>((ids.size() + 7) / 8, 0xff);
            for (const auto position : {std::size_t{1}, std::size_t{128}, ids.size() - 1})
                label_validity[position / 8] &= static_cast<std::uint8_t>(~(std::uint8_t{1} << (position % 8)));
            const auto label_source = ColumnBatchSource<string>{
                label_values.data(),
                [](const void *context, std::size_t position) noexcept {
                    return std::string_view{static_cast<const std::string *>(context)[position]};
                },
                0};
            output.set_batch<string>(label_index, ids,
                                     ColumnBatch<string>{0, ids.size(), label_source,
                                                         ColumnBatch<string>::Validity::from_bitmap(
                                                             label_validity.data(), 0)});

            const auto invalid_ids = std::array{ids.front(), no_row};
            const auto invalid_values = std::array{99.0, 100.0};
            auto invalid_batch_rejected = false;
            try {
                output.set_batch(index_mid, invalid_ids,
                                 ColumnBatch<double>{0, invalid_ids.size(), invalid_values.data(),
                                                     ColumnBatch<double>::Validity::all_valid()});
            } catch (const std::out_of_range &) {
                invalid_batch_rejected = true;
            }
            require(invalid_batch_rejected, "runtime-schema computed TSF accepted a batch row outside its domain");
            output.set_batch(util::symbol{"bid"}, ids,
                             ColumnBatch<double>{0, ids.size(), bids_out.data(),
                                                 ColumnBatch<double>::Validity::all_invalid()});
        },
        output_runtime_type = [computed_names = std::array{util::symbol{"bid"}, util::symbol{"mid"},
                                                            util::symbol{"label"}}](
                                  const WiringArguments &arguments) -> const TimeSeriesRuntimeType & {
            return frame_computed_time_series_runtime_type(*arguments.resolved_output_type(), computed_names);
        });
    const auto observe = node([&](In<TSF<SCHEMA>> input, In<TS<i64>> command, Out<TS<i64>> output) {
        auto result = observation{};
        if (input.valid()) {
            const auto bids = input.column("bid").view<double>();
            const auto asks = input.column("ask").view<double>();
            const auto mids = input.column("mid").view<double>();
            const auto labels = input.column("label").view<string>();
            const auto frame = input.extension_descriptor();
            const auto bid_binding = frame.column(frame.field_index(util::symbol{"bid"}));
            const auto mid_binding = frame.column(frame.field_index(util::symbol{"mid"}));
            const auto label_binding = frame.column(frame.field_index(util::symbol{"label"}));
            result.computed_columns_share_slots = bid_binding.physical_rows == mid_binding.physical_rows &&
                                                  bid_binding.physical_rows == label_binding.physical_rows;
            input.for_each_row([&](row_id_t id, std::size_t) {
                result.rows.push_back(id);
                result.bids.push_back(bids.cell(id));
                result.asks.push_back(asks.cell(id));
                result.mids.push_back(mids.cell(id));
                const auto label = labels.cell(id);
                result.labels.push_back(label ? std::optional<std::string>{std::string{*label}} : std::nullopt);
            });
        }
        observations.push_back(std::move(result));
        output.set(*command);
    });
    using namespace hg::literals;
    const auto graph = hg::graph("name"_n = "runtime_schema_computed_tsf_output", [&](wp<TS<Frame<SCHEMA>>> seed_input,
                                                                                           wp<TS<i64>> command) {
        return observe(compute(source(seed_input, command)), command);
    });
    const auto result = hg::run_graph(graph, std::span<const hg::GraphRunInput>{inputs});
    require(result.size() == commands.size() && observations.size() == commands.size() &&
                observations[1].rows.size() == 300 && observations[1].bids.size() == 300 &&
                observations[1].asks.size() == 300 && observations[1].mids.size() == 300 &&
                observations[1].labels.size() == 300 &&
                observations[1].rows.front() == 0 && observations[1].rows.back() == 299 &&
                observations[1].bids.front() == std::nullopt && observations[1].asks.front() == 12.0 &&
                observations[1].asks[128] == 140.0 && observations[1].mids.front() == 11.0 &&
                observations[1].mids[128] == 139.0 &&
                observations[1].labels[0] == "batch label 0" && !observations[1].labels[1] &&
                observations[1].labels[127] == "batch label 127" && !observations[1].labels[128] &&
                observations[1].labels[129] == "batch label 129" && !observations[1].labels.back() &&
                observations[1].computed_columns_share_slots,
            "runtime-schema computed TSF did not materialize large source-backed batches on shared row slots");
}

void test_computed_tsf_multi_column_batch() {
    using namespace hg;
    using namespace hg::frame;

    auto resource = std::pmr::monotonic_buffer_resource{};
    auto memory = allocator{resource};
    const auto schema_fields = std::array{
        SchemaField{util::symbol{"flag"}, &cpp_scalar_type<bool>()},
        SchemaField{util::symbol{"text"}, &cpp_scalar_type<string>()},
        SchemaField{util::symbol{"code"}, &cpp_scalar_type<symbol>()},
    };
    const auto &schema = anonymous_schema(schema_fields);
    const auto &series_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto computed_names = std::array{util::symbol{"flag"}, util::symbol{"text"}, util::symbol{"code"}};
    const auto &runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_computed_time_series_runtime_type(series_type, computed_names));
    const auto time = MIN_DT + EvaluationTime::duration{1};

    with_native_storage(schema, memory, [&](NativeFrameStorage &source) {
        const auto null_flag = std::optional<bool>{};
        const auto null_text = std::optional<std::string_view>{};
        const auto null_code = std::optional<symbol>{};
        const auto null_values = std::array<const void *, 3>{std::addressof(null_flag), std::addressof(null_text),
                                                             std::addressof(null_code)};
        const auto ids = std::array{source.add(null_values, time, memory), source.add(null_values, time, memory),
                                    source.add(null_values, time, memory)};

        auto *allocation = ::operator new(runtime.value_size(), std::align_val_t{runtime.value_alignment()});
        runtime.construct_initial_value(allocation);
        auto release = util::scope_exit{[&]() noexcept {
            runtime.destroy_value(allocation, memory);
            ::operator delete(allocation, std::align_val_t{runtime.value_alignment()});
        }};
        auto &output = *static_cast<RuntimeFrameViewOutputStorage *>(allocation);
        const auto input = frame::details::frame_read_storage(source, std::addressof(source), nullptr);
        require(output.bind_projection(input, {}, time, memory),
                "multi-column computed TSF did not bind its source rows");

        const auto bool_values = std::array<std::uint8_t, 1>{0b00000001};
        const auto bool_validity = std::array<std::uint8_t, 1>{0b00000101};
        const auto bool_batch = ColumnBatch<bool>{0, ids.size(), bool_values.data(), 0,
                                                  ColumnBatch<bool>::Validity::from_bitmap(bool_validity.data(), 0)};

        const auto text_values = std::array{std::string{"first"}, std::string{"second"}, std::string{"unused"}};
        const auto text_source = ColumnBatchSource<string>{
            text_values.data(),
            [](const void *context, std::size_t position) noexcept {
                return std::string_view{static_cast<const std::string *>(context)[position]};
            },
            0};
        const auto text_validity = std::array<std::uint8_t, 1>{0b00000011};
        const auto text_batch = ColumnBatch<string>{0, ids.size(), text_source,
                                                    ColumnBatch<string>::Validity::from_bitmap(
                                                        text_validity.data(), 0)};

        const auto code_values = std::array{symbol{"A"}, symbol{"B"}, symbol{"C"}};
        const auto code_source = ColumnBatchSource<symbol>{
            code_values.data(),
            [](const void *context, std::size_t position) noexcept {
                return static_cast<const symbol *>(context)[position];
            },
            0};
        const auto code_validity = std::array<std::uint8_t, 1>{0b00000101};
        const auto code_batch = ColumnBatch<symbol>{0, ids.size(), code_source,
                                                    ColumnBatch<symbol>::Validity::from_bitmap(
                                                        code_validity.data(), 0)};
        const auto batches = std::array{FrameColumnBatch{0, bool_batch}, FrameColumnBatch{1, text_batch},
                                        FrameColumnBatch{2, code_batch}};
        require(output.set_computed_batches(batches, ids, time, memory),
                "multi-column computed TSF rejected mixed typed batches");

        auto result = runtime.input_storage(allocation);
        const auto flags = result.generic_column(0).view<bool>();
        const auto texts = result.generic_column(1).view<string>();
        const auto codes = result.generic_column(2).view<symbol>();
        require(flags.cell(0) == true && !flags.cell(1) && flags.cell(2) == false &&
                    texts.cell(0) == std::string_view{"first"} && texts.cell(1) == std::string_view{"second"} &&
                    !texts.cell(2) && codes.cell(0) == symbol{"A"} && !codes.cell(1) &&
                    codes.cell(2) == symbol{"C"},
                "multi-column computed TSF lost nullable Boolean, text, or symbol values");
        require(output.changed_rows.count() == ids.size() && output.changed_columns.contains(0) &&
                    output.changed_columns.contains(1) && output.changed_columns.contains(2) &&
                    result.modified_at(0)->empty() && result.modified_at(1)->empty() &&
                    result.modified_at(2)->empty(),
                "multi-column computed TSF did not record the shared added-row change set");
        require(result.column(0).physical_rows == result.column(1).physical_rows &&
                    result.column(1).physical_rows == result.column(2).physical_rows,
                "multi-column computed TSF did not use its shared row-slot mapping");

        const auto first_values = std::array<std::uint8_t, 1>{0b00000111};
        const auto last_values = std::array<std::uint8_t, 1>{0b00000001};
        const auto last_validity = std::array<std::uint8_t, 1>{0b00000011};
        const auto first_batch = ColumnBatch<bool>{0, ids.size(), first_values.data(),
                                                   ColumnBatch<bool>::Validity::all_valid()};
        const auto last_batch = ColumnBatch<bool>{0, ids.size(), last_values.data(), 0,
                                                  ColumnBatch<bool>::Validity::from_bitmap(last_validity.data(), 0)};
        const auto repeated_batches = std::array{FrameColumnBatch{0, first_batch},
                                                 FrameColumnBatch{0, last_batch}};
        require(output.set_computed_batches(repeated_batches, ids, time, memory),
                "multi-column computed TSF rejected repeated field descriptors");
        result = runtime.input_storage(allocation);
        const auto repeated_flags = result.generic_column(0).view<bool>();
        require(repeated_flags.cell(0) == true && repeated_flags.cell(1) == false && !repeated_flags.cell(2),
                "later repeated computed field batch did not replace earlier values and validity");

        const auto wrong_type_values = std::array{1.0, 2.0, 3.0};
        const auto wrong_type_batch = ColumnBatch<double>{0, ids.size(), wrong_type_values.data(),
                                                           ColumnBatch<double>::Validity::all_valid()};
        const auto wrong_type = std::array{FrameColumnBatch{2, code_batch}, FrameColumnBatch{0, wrong_type_batch}};
        auto wrong_type_rejected = false;
        try {
            static_cast<void>(output.set_computed_batches(wrong_type, ids, time + EvaluationTime::duration{1},
                                                          memory));
        } catch (const std::invalid_argument &) {
            wrong_type_rejected = true;
        }
        require(wrong_type_rejected && output.delta_time == time,
                "multi-column computed TSF did not reject a mismatched descriptor before mutation");

        const auto invalid_ids = std::array{ids.front(), no_row};
        const auto invalid_values = std::array<std::uint8_t, 1>{0b00000001};
        const auto invalid_batch = ColumnBatch<bool>{0, invalid_ids.size(), invalid_values.data(),
                                                     ColumnBatch<bool>::Validity::all_valid()};
        const auto invalid_rows = std::array{FrameColumnBatch{0, invalid_batch}};
        auto invalid_row_rejected = false;
        try {
            static_cast<void>(output.set_computed_batches(invalid_rows, invalid_ids,
                                                          time + EvaluationTime::duration{1}, memory));
        } catch (const std::out_of_range &) {
            invalid_row_rejected = true;
        }
        require(invalid_row_rejected && output.delta_time == time && repeated_flags.cell(0) == true &&
                    repeated_flags.cell(1) == false && !repeated_flags.cell(2),
                "multi-column computed TSF did not reject invalid row IDs before mutation");
    });
}

void test_computed_tsf_batch_failure_keeps_completed_prefix() {
    using namespace hg;
    using namespace hg::frame;

    auto source_memory = allocator{};
    auto resource = FailingResource{};
    auto output_memory = allocator{resource};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto &series_type = frame_time_series_type<TextColumns>(TimeSeriesGuarantee::ordinary);
    const auto &runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_computed_time_series_runtime_type<TextColumns>(series_type, computed_option<"text">{}));
    with_native_storage(frame_schema_type<TextColumns>(), source_memory, [&](NativeFrameStorage &source) {
        const auto null_text = std::optional<std::string_view>{};
        const auto null_code = std::optional<symbol>{};
        const auto values = std::array<const void *, 2>{std::addressof(null_text), std::addressof(null_code)};
        const auto first_id = source.add(values, time, source_memory);
        const auto second_id = source.add(values, time, source_memory);
        const auto ids = std::array{first_id, second_id};

        auto *allocation = ::operator new(runtime.value_size(), std::align_val_t{runtime.value_alignment()});
        runtime.construct_initial_value(allocation);
        auto release = util::scope_exit{[&]() noexcept {
            resource.fail_at = 0;
            runtime.destroy_value(allocation, output_memory);
            ::operator delete(allocation, std::align_val_t{runtime.value_alignment()});
        }};
        auto &output = *static_cast<RuntimeFrameViewOutputStorage *>(allocation);
        const auto input = frame::details::frame_read_storage(source, std::addressof(source), nullptr);
        require(output.bind_projection(input, {}, time, output_memory),
                "computed TSF batch failure test did not bind its source rows");
        const auto child_published_at_bind = output.child_state(std::addressof(output), 0).time();

        const auto label_values = std::array{std::string(4096, 'a'), std::string(4096, 'b')};
        const auto label_source = ColumnBatchSource<string>{
            label_values.data(),
            [](const void *context, std::size_t position) noexcept {
                return std::string_view{static_cast<const std::string *>(context)[position]};
            },
            0};
        const auto batch = ColumnBatch<string>{0, ids.size(), label_source,
                                               ColumnBatch<string>::Validity::all_valid()};
        const auto positions = std::array<std::size_t, 2>{1, 0};
        const auto batches = std::array{
            FrameColumnBatch{0, batch, std::span<const std::size_t>{positions}}};
        resource.fail_at = resource.attempts + 3;
        auto allocation_failed = false;
        try {
            static_cast<void>(output.set_computed_batches(batches, ids, time + EvaluationTime::duration{1},
                                                          output_memory));
        } catch (const std::bad_alloc &) {
            allocation_failed = true;
        }
        const auto output_storage = runtime.input_storage(allocation);
        const auto labels = output_storage.generic_column(0).view<string>();
        require(allocation_failed && !output.changed_rows.contains(first_id) &&
                    output.changed_rows.contains(second_id) && output.changed_columns.contains(0) &&
                    !labels.cell(first_id) && labels.cell(second_id) == std::string_view{label_values[1]} &&
                    output.child_state(std::addressof(output), 0).time() == child_published_at_bind,
                "computed TSF selected batch failure did not preserve its completed position prefix");
    });
    require(resource.allocations == resource.deallocations,
            "computed TSF batch failure leaked its completed string prefix");
}

void test_computed_tsf_multi_column_batch_failure_keeps_row_union() {
    using namespace hg;
    using namespace hg::frame;

    auto source_resource = std::pmr::monotonic_buffer_resource{};
    const auto source_memory = allocator{source_resource};
    const auto schema_fields = std::array{
        SchemaField{util::symbol{"number"}, &cpp_scalar_type<double>()},
        SchemaField{util::symbol{"text"}, &cpp_scalar_type<string>()},
    };
    const auto &schema = anonymous_schema(schema_fields);
    const auto &series_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto computed_names = std::array{util::symbol{"number"}, util::symbol{"text"}};
    const auto &runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_computed_time_series_runtime_type(series_type, computed_names));
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto next_time = time + EvaluationTime::duration{1};
    auto completed_whole_field_and_partial_field = false;

    with_native_storage(schema, source_memory, [&](NativeFrameStorage &source) {
        const auto null_number = std::optional<double>{};
        const auto null_text = std::optional<std::string_view>{};
        const auto source_values = std::array<const void *, 2>{std::addressof(null_number),
                                                               std::addressof(null_text)};
        const auto ids = std::array{source.add(source_values, time, source_memory),
                                    source.add(source_values, time, source_memory),
                                    source.add(source_values, time, source_memory)};
        const auto numbers = std::array{1.0, 2.0, 3.0};
        const auto number_batch = ColumnBatch<double>{0, ids.size(), numbers.data(),
                                                      ColumnBatch<double>::Validity::all_valid()};
        const auto text_values = std::array{std::string(4096, 'a'), std::string(4096, 'b'),
                                            std::string(4096, 'c')};
        const auto text_source = ColumnBatchSource<string>{
            text_values.data(),
            [](const void *context, std::size_t position) noexcept {
                return std::string_view{static_cast<const std::string *>(context)[position]};
            },
            0};
        const auto text_batch = ColumnBatch<string>{0, ids.size(), text_source,
                                                    ColumnBatch<string>::Validity::all_valid()};
        const auto batches = std::array{FrameColumnBatch{0, number_batch}, FrameColumnBatch{1, text_batch}};
        const auto input = frame::details::frame_read_storage(source, std::addressof(source), nullptr);

        const auto attempt = [&](std::size_t failure_offset) {
            auto resource = FailingResource{};
            auto output_memory = allocator{resource};
            auto preserves_prefixes = false;
            {
                auto *allocation = ::operator new(runtime.value_size(), std::align_val_t{runtime.value_alignment()});
                runtime.construct_initial_value(allocation);
                auto release = util::scope_exit{[&]() noexcept {
                    resource.fail_at = 0;
                    runtime.destroy_value(allocation, output_memory);
                    ::operator delete(allocation, std::align_val_t{runtime.value_alignment()});
                }};
                auto &output = *static_cast<RuntimeFrameViewOutputStorage *>(allocation);
                require(output.bind_projection(input, {}, time, output_memory),
                        "multi-column batch failure test did not bind its source rows");

                resource.fail_at = resource.attempts + failure_offset;
                auto allocation_failed = false;
                try {
                    static_cast<void>(output.set_computed_batches(batches, ids, next_time, output_memory));
                } catch (const std::bad_alloc &) {
                    allocation_failed = true;
                }
                resource.fail_at = 0;
                if (allocation_failed) {
                    const auto output_storage = runtime.input_storage(allocation);
                    const auto number_column = output_storage.generic_column(0).view<double>();
                    const auto text_column = output_storage.generic_column(1).view<string>();
                    const auto *number_modified = output_storage.modified_at(0);
                    const auto *text_modified = output_storage.modified_at(1);
                    const auto number_field_completed = number_column.cell(0) == numbers[0] &&
                                                        number_column.cell(1) == numbers[1] &&
                                                        number_column.cell(2) == numbers[2];
                    const auto text_prefix_completed = text_column.cell(0) == std::string_view{text_values[0]} &&
                                                       !text_column.cell(1) && !text_column.cell(2);
                    const auto changed_prefixes_match = output.changed_rows.count() == ids.size() &&
                                                        output.changed_columns.contains(0) &&
                                                        output.changed_columns.contains(1) &&
                                                        number_modified != nullptr &&
                                                        number_modified->count() == ids.size() &&
                                                        text_modified != nullptr && text_modified->count() == 1;
                    preserves_prefixes =
                        number_field_completed && text_prefix_completed && changed_prefixes_match;
                }
            }
            require(resource.allocations == resource.deallocations,
                    "multi-column computed TSF failure leaked its completed cells");
            return preserves_prefixes;
        };

        for (auto failure_offset = std::size_t{1}; failure_offset != 128 &&
                                                     !completed_whole_field_and_partial_field;
             ++failure_offset)
            completed_whole_field_and_partial_field = attempt(failure_offset);
    });
    require(completed_whole_field_and_partial_field,
            "multi-column computed TSF did not preserve a full earlier field and a partial later field");
}

template <bool Computed> bool test_prepared_copy_batch_failure_keeps_row_union() {
    using namespace hg;
    using namespace hg::frame;

    constexpr auto row_count = std::size_t{258};
    constexpr auto selected_positions = std::array{std::size_t{0}, std::size_t{1}, std::size_t{256},
                                                   std::size_t{257}};
    auto source_ids = std::vector<row_id_t>{};
    auto output_ids = std::vector<row_id_t>{};
    auto updated_text = std::vector<std::string>(row_count);
    for (auto index = std::size_t{}; index != row_count; ++index)
        updated_text[index] = std::string(1024, static_cast<char>('a' + index % 26));

    struct Observation {
        bool modified{};
        bool number_modified{};
        bool text_modified{};
        std::vector<row_id_t> changed_rows;
        std::array<std::optional<double>, 4> numbers;
        std::array<std::optional<std::string>, 4> texts;
    };
    auto observations = std::vector<Observation>{};
    auto write_failed = false;

    const auto command_source = queue<TS<i64>>(start = [](Queue) {}, mode = QueueMode::standard);
    const auto source = node([&](In<TS<i64>> command, Out<TSF<PreparedCopyFailureRows>> output) {
        if (!output.valid()) {
            source_ids.reserve(row_count);
            for (auto index = std::size_t{}; index != row_count; ++index)
                source_ids.push_back(output.add(RowPatch<PreparedCopyFailureRows>{
                    .id = static_cast<i64>(index), .number = static_cast<double>(index), .text = std::nullopt}));
            return;
        }
        if (*command != 1)
            return;
        for (auto index = std::size_t{}; index != row_count; ++index)
            output.set(source_ids[index], RowPatch<PreparedCopyFailureRows>{
                                              .number = static_cast<double>(10000 + index),
                                              .text = std::string_view{updated_text[index]}});
    });

    const auto set_selected_rows = [&](const auto &input, const auto &output,
                                       std::span<const row_id_t> destination_ids,
                                       std::span<const row_id_t> input_ids) {
        const auto input_storage = std::array{input.extension_descriptor()};
        const auto number_source = std::array{FrameColumnSource{0, 1}};
        const auto text_source = std::array{FrameColumnSource{0, 2}};
        const auto columns = std::array{FrameColumnCopy{1, number_source}, FrameColumnCopy{2, text_source}};
        const auto block_rows = std::array{input_ids};
        const auto number_word = std::array<std::uint64_t, 1>{(std::uint64_t{1} << 0) | (std::uint64_t{1} << 3)};
        const auto text_word = std::array<std::uint64_t, 1>{(std::uint64_t{1} << 1) | (std::uint64_t{1} << 2)};
        const auto selections = std::array{BatchSelection{number_word.data(), 0},
                                            BatchSelection{text_word.data(), 0}};
        try {
            auto prepared = output.prepare_copy(input_storage, columns);
            output.set_batch(prepared, FrameCopyBlock{block_rows, selections}, destination_ids);
        } catch (const std::bad_alloc &) {
            write_failed = true;
        }
    };

    const auto observe = node([&](In<TSF<PreparedCopyFailureRows>> input, In<TS<i64>> command) {
        if (*command != 2)
            return;
        auto observation = Observation{.modified = input.modified(),
                                       .number_modified = input.column(1).modified(),
                                       .text_modified = input.column(2).modified()};
        input.for_each_changed([&](row_id_t id) { observation.changed_rows.push_back(id); });
        const auto number = input.column(1).view<double>();
        const auto text = input.column(2).view<string>();
        for (auto sample = std::size_t{}; sample != selected_positions.size(); ++sample) {
            const auto id = output_ids[selected_positions[sample]];
            observation.numbers[sample] = number.cell(id);
            if (const auto cell = text.cell(id))
                observation.texts[sample] = std::string{*cell};
        }
        observations.push_back(std::move(observation));
    });

    auto wiring = GraphWiring{};
    auto command_point = WiringPoint{};
    const auto copy = [&] {
        if constexpr (Computed) {
            return node([&](In<TSF<PreparedCopyFailureRows>> input, In<TS<i64>> command,
                            Out<TSF<PreparedCopyFailureRows>, computed<"number", "text">> output) {
                if (!input.valid())
                    return;
                output.bind(input);
                output_ids.clear();
                input.for_each_row([&](row_id_t id, std::size_t) { output_ids.push_back(id); });
                if (*command != 2)
                    return;
                const auto source_rows = std::array{output_ids[0], output_ids[1], output_ids[256], output_ids[257]};
                set_selected_rows(input, output, source_rows, source_rows);
            });
        } else {
            return node([&](In<TSF<PreparedCopyFailureRows>> input, In<TS<i64>> command,
                            Out<TSF<PreparedCopyFailureRows>> output) {
                if (!input.valid())
                    return;
                auto input_rows = std::vector<row_id_t>{};
                input.for_each_row([&](row_id_t id, std::size_t) { input_rows.push_back(id); });
                if (!output.valid()) {
                    output_ids.resize(input_rows.size());
                    const auto input_storage = std::array{input.extension_descriptor()};
                    const auto id_source = std::array{FrameColumnSource{0, 0}};
                    const auto number_source = std::array{FrameColumnSource{0, 1}};
                    const auto text_source = std::array{FrameColumnSource{0, 2}};
                    const auto columns = std::array{FrameColumnCopy{0, id_source},
                                                    FrameColumnCopy{1, number_source},
                                                    FrameColumnCopy{2, text_source}};
                    const auto block_rows = std::array{std::span<const row_id_t>{input_rows}};
                    auto prepared = output.prepare_copy(input_storage, columns);
                    output.add_batch(prepared, FrameCopyBlock{block_rows, {}}, output_ids);
                    return;
                }
                if (*command != 2)
                    return;
                const auto source_rows = std::array{input_rows[0], input_rows[1], input_rows[256], input_rows[257]};
                const auto destinations = std::array{output_ids[0], output_ids[1], output_ids[256], output_ids[257]};
                set_selected_rows(input, output, destinations, source_rows);
            });
        }
    }();
    {
        const auto context = WiringContext{wiring};
        command_point = command_source();
        const auto source_point = source(command_point);
        const auto copied = copy(source_point, command_point);
        observe(copied, command_point);
    }
    wiring.finalize();
    const auto command_target = wiring.output_node_index(command_point);
    const auto compiled = CompiledGraph{wiring};

    const auto time = [](i64 milliseconds) { return MIN_DT + std::chrono::milliseconds{milliseconds}; };
    auto completed_row_union = false;
    for (auto failure_offset = std::size_t{1}; failure_offset != 96 && !completed_row_union; ++failure_offset) {
        source_ids.clear();
        output_ids.clear();
        observations.clear();
        write_failed = false;
        auto resource = FailingResource{};
        {
            auto global_state = GlobalState{};
            auto runtime = RuntimeGraph{compiled, allocator{resource}, global_state};
            runtime.start(time(1));
            auto stop_runtime = util::scope_exit{[&]() noexcept {
                resource.fail_at = 0;
                runtime.stop();
            }};
            auto command_queue = runtime.make_queue(command_target);
            require(command_queue.write(literal::TimeSeriesLiteral(i64{0})),
                    "prepared copy failure test could not write its initial command");
            runtime.evaluate(time(2));
            require(command_queue.write(literal::TimeSeriesLiteral(i64{1})),
                    "prepared copy failure test could not write its source update command");
            runtime.evaluate(time(3));
            require(command_queue.write(literal::TimeSeriesLiteral(i64{2})),
                    "prepared copy failure test could not write its copy command");
            resource.fail_at = resource.attempts + failure_offset;
            try {
                runtime.evaluate(time(4));
            } catch (const std::bad_alloc &) {
            }
            resource.fail_at = 0;
            runtime.stop();
            stop_runtime.release();
        }
        require(resource.allocations == resource.deallocations,
                "prepared copy batch failure leaked its completed cells");
        if (!write_failed || observations.empty())
            continue;

        auto expected_rows = std::array{output_ids[0], output_ids[1], output_ids[257]};
        auto actual_rows = observations.back().changed_rows;
        std::ranges::sort(expected_rows);
        std::ranges::sort(actual_rows);
        auto cells_match = true;
        for (auto sample = std::size_t{}; sample != selected_positions.size(); ++sample) {
            const auto source_index = selected_positions[sample];
            const auto number_selected = sample == 0 || sample == 3;
            const auto number_expected = Computed && !number_selected
                                             ? std::optional<double>{}
                                             : std::optional<double>{number_selected
                                                                         ? static_cast<double>(10000 + source_index)
                                                                         : static_cast<double>(source_index)};
            cells_match = cells_match && observations.back().numbers[sample] == number_expected;
            const auto text_expected = sample == 1
                                           ? std::optional<std::string>{updated_text[1]}
                                           : std::optional<std::string>{};
            cells_match = cells_match && observations.back().texts[sample] == text_expected;
        }
        const auto &observation = observations.back();
        completed_row_union = observation.modified && observation.number_modified && observation.text_modified &&
                              actual_rows == std::vector<row_id_t>{expected_rows.begin(), expected_rows.end()} &&
                              cells_match;
    }
    return completed_row_union;
}

void test_computed_tsf_numeric_batch_failure_keeps_completed_block_prefix() {
    using namespace hg;
    using namespace hg::frame;

    auto source_memory = allocator{};
    auto resource = FailingResource{};
    auto output_memory = allocator{resource};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto &series_type = frame_time_series_type<ComputedQuote>(TimeSeriesGuarantee::ordinary);
    const auto &runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_computed_time_series_runtime_type<ComputedQuote>(series_type, computed_option<"mid">{}));

    with_native_storage(frame_schema_type<Quotes>(), source_memory, [&](NativeFrameStorage &source) {
        const auto null_size = std::optional<i64>{};
        const auto null_bid = std::optional<double>{};
        const auto null_ask = std::optional<double>{};
        const auto values = std::array<const void *, 3>{std::addressof(null_size), std::addressof(null_bid),
                                                        std::addressof(null_ask)};
        auto ids = std::array<row_id_t, 16>{};
        for (auto &id : ids)
            id = source.add(values, time, source_memory);

        auto *allocation = ::operator new(runtime.value_size(), std::align_val_t{runtime.value_alignment()});
        runtime.construct_initial_value(allocation);
        auto release = util::scope_exit{[&]() noexcept {
            resource.fail_at = 0;
            runtime.destroy_value(allocation, output_memory);
            ::operator delete(allocation, std::align_val_t{runtime.value_alignment()});
        }};
        auto &output = *static_cast<RuntimeFrameViewOutputStorage *>(allocation);
        const auto input = frame::details::frame_read_storage(source, std::addressof(source), nullptr);
        require(output.bind_projection(input, {}, time, output_memory),
                "numeric computed TSF failure test did not bind its source rows");
        const auto child_published_at_bind = output.child_state(std::addressof(output), 0).time();

        auto computed_values = std::array<double, 16>{};
        for (auto position = std::size_t{}; position != computed_values.size(); ++position)
            computed_values[position] = static_cast<double>(position + 1);
        const auto batch = ColumnBatch<double>{0, ids.size(), computed_values.data(),
                                               ColumnBatch<double>::Validity::all_valid()};
        resource.fail_at = resource.attempts + 3;
        auto allocation_failed = false;
        try {
            static_cast<void>(output.set_computed_batch(0, ids, batch, time, output_memory));
        } catch (const std::bad_alloc &) {
            allocation_failed = true;
        }

        const auto output_storage = runtime.input_storage(allocation);
        const auto computed = output_storage.generic_column(0).view<double>();
        auto completed_prefix_is_valid = true;
        auto failed_run_is_empty = true;
        for (auto position = std::size_t{}; position != 8; ++position)
            completed_prefix_is_valid = completed_prefix_is_valid &&
                                        computed.cell(position) == computed_values[position];
        for (auto position = std::size_t{8}; position != ids.size(); ++position)
            failed_run_is_empty = failed_run_is_empty && !computed.cell(position);
        const auto *modified = output_storage.modified_at(0);
        require(allocation_failed && completed_prefix_is_valid && failed_run_is_empty &&
                    output.added_rows.size() == ids.size() && output.changed_columns.contains(0) &&
                    modified != nullptr && modified->empty() &&
                    output.child_state(std::addressof(output), 0).time() == child_published_at_bind,
                "numeric computed TSF batch failure did not preserve its completed storage-block prefix");
    });
    require(resource.allocations == resource.deallocations,
            "numeric computed TSF batch failure leaked its completed prefix");
}

void test_computed_tsf_all_added_batch_does_not_reserve_modified_rows() {
    using namespace hg;
    using namespace hg::frame;

    auto source_memory = allocator{};
    auto resource = FailingResource{};
    auto output_memory = allocator{resource};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto &series_type = frame_time_series_type<TextColumns>(TimeSeriesGuarantee::ordinary);
    const auto &runtime = static_cast<const FrameSeriesRuntimeType &>(
        frame_computed_time_series_runtime_type<TextColumns>(series_type, computed_option<"text">{}));
    with_native_storage(frame_schema_type<TextColumns>(), source_memory, [&](NativeFrameStorage &source) {
        const auto null_text = std::optional<std::string_view>{};
        const auto null_code = std::optional<symbol>{};
        const auto values = std::array<const void *, 2>{std::addressof(null_text), std::addressof(null_code)};
        auto ids = std::vector<row_id_t>{};
        ids.reserve(100);
        for (auto position = std::size_t{}; position != 100; ++position)
            ids.push_back(source.add(values, time, source_memory));

        auto *allocation = ::operator new(runtime.value_size(), std::align_val_t{runtime.value_alignment()});
        runtime.construct_initial_value(allocation);
        auto release = util::scope_exit{[&]() noexcept {
            resource.fail_at = 0;
            runtime.destroy_value(allocation, output_memory);
            ::operator delete(allocation, std::align_val_t{runtime.value_alignment()});
        }};
        auto &output = *static_cast<RuntimeFrameViewOutputStorage *>(allocation);
        const auto input = frame::details::frame_read_storage(source, std::addressof(source), nullptr);
        require(output.bind_projection(input, {}, time, output_memory),
                "all-added computed TSF batch test did not bind its source rows");
        require(ids.size() == output.added_rows.size(),
                "all-added computed TSF batch test did not bind every row as added");

        const auto batch = ColumnBatch<string>{0, ids.size(), nullptr, 0,
                                               ColumnBatch<string>::Validity::all_invalid()};
        const auto attempts = resource.attempts;
        resource.fail_at = attempts + 1;
        static_cast<void>(output.set_computed_batch(0, ids, batch, time, output_memory));
        require(resource.attempts == attempts,
                "all-added computed TSF batch allocated a modified-row bitmap");

        resource.fail_at = 0;
        const auto next_time = time + EvaluationTime::duration{1};
        static_cast<void>(output.set_computed_batch(0, ids, batch, next_time, output_memory));
        require(output.changed_rows.count() == ids.size(),
                "computed TSF batch did not mark rows modified after the addition cycle ended");
    });
    require(resource.allocations == resource.deallocations,
            "all-added computed TSF batch leaked output storage");
}

} // namespace

int main() {
    try {
        test_frame_schema_role_children();
        test_scalar_literals_and_content_equality();
        test_runtime_schema_and_malformed_frame_literals();
        test_frame_literals_as_ordinary_time_series_inputs();
        test_base_and_derived_frame_equality();
        test_frame_key_schema_validation();
        test_frame_scalar_key_validation();
        test_native_frame_composite_keys();
        test_native_frame_compaction_prepares_later_fields_before_moving_each_range();
        test_zero_column_frame_compaction_uses_only_row_mappings();
        test_native_frame_selected_batch_updates_and_erase();
        test_native_frame_key_insert_rolls_back();
        test_native_frame_add_batch_string_ownership_rolls_back();
        test_native_frame_add_batch_duplicate_string_keys_rolls_back();
        test_native_frame_add_batch_reuses_noncontiguous_slots();
        test_native_frame_key_removal_retention_rolls_back();
        test_runtime_native_storage_mixed_and_zero_column_schemas();
        test_native_storage_validates_row_and_patch_shape_before_mutation();
        test_native_storage_changed_columns_beyond_inline_capacity();
        test_shared_rows_and_column_changes();
        test_failed_multicolumn_insert_cleanup();
        test_recycled_rows_reuse_physical_slots();
        test_failed_value_insert_rolls_back_reused_slot();
        test_frame_scalar_views_and_snapshots();
        test_runtime_frame_value_factory();
        test_inherited_frame_fields_and_views();
        test_scalar_frame_time_series_graph();
        test_compiled_graph_runtime_storage_is_independent();
        test_boolean_tsf_row_mutations();
        test_boolean_expression_operators_and_filter();
        test_tsf_graph_behavior();
        test_tsf_owned_batch_output();
        test_tsf_literal_updates();
        test_tsf_literal_uses_actual_derived_schema();
        test_tsf_literal_unkeyed_append_and_typed_output();
        test_tsf_literal_anonymous_composite_key();
        test_tsf_literal_rejections();
        test_keyed_tsf_delta_capture();
        test_text_keyed_tsf_delta_capture();
        test_unkeyed_tsf_capture_matches_named_row_histories();
        test_tsc_capture_matches_named_row_histories();
        test_tsc_capture_disambiguates_complete_row_histories();
        test_tsc_double_capture_matches_named_row_histories();
        test_keyed_tsf_capture_treats_omitted_added_cells_as_null();
        test_tsf_capture_reference_base_output_with_derived_runtime();
        test_keyed_tsf_capture_uses_actual_derived_schema();
        test_keyed_tsf_capture_uses_keyed_runtime_schema_for_unkeyed_base_output();
        test_keyed_tsf_capture_uses_runtime_schema();
        test_keyed_tsf_capture_supports_null_composite_keys();
        test_keyed_tsf_capture_invalidates_and_revalidates_without_old_deltas();
        test_keyed_tsf_capture_rejects_missing_actual_patch_fields();
        test_frame_view_tick_capture();
        test_tsf_add_batch_mixed_nullable_values_and_rollback();
        test_computed_tsc_tick_capture();
        test_computed_tsf_tick_capture();
        test_filter_tsf_tick_capture();
        test_tsc_view_and_computed_capture_rebinds_overlapping_row_ids();
        test_tsf_view_capture_rebinds_overlapping_row_ids();
        test_borrowed_tsf_input_with_native_and_view_runtimes();
        test_generic_tsf_input_schema_and_columns();
        test_generic_declared_tsf_rows_follow_resolved_cell_type();
        test_repeated_and_constrained_generic_tsf_fields_match_runtime_schema();
        test_typed_patch_rows_insert_nullable_rows();
        test_runtime_schema_tsf_writes_and_named_projection();
        test_inherited_tsf_graph_behavior();
        test_base_frame_output_retains_derived_schema();
        test_tsf_projection_view();
        test_tsf_projection_empty_columns_match_target_schema();
        test_tsf_projection_selection_change();
        test_tsf_projection_rejects_invalid_mappings_before_invalidation();
        test_keyed_tsf_projection_rejects_invalid_source_before_invalidation();
        test_tsf_projection_rejects_empty_row_domain_mismatch();
        test_tsf_projection_rejects_native_columns_from_another_logical_domain();
        test_view_updates_do_not_traverse_source_rows();
        test_projection_skips_stale_changed_columns_for_an_unmodified_source();
        test_projection_uses_changed_column_metadata_and_fallback();
        test_filtered_view_refreshes_columns_for_membership_only_changes();
        test_projection_normalizes_row_domain_deltas();
        test_filter_row_set_reads_cached_source_order();
        test_filtered_row_set_reuses_order_prefix();
        test_nested_and_fragmented_row_set_span_proofs();
        test_filtered_span_proofs_refresh_after_source_compaction();
        test_filter_validates_input_before_evaluation();
        test_full_filter_request_skips_selected_order_rebuild();
        test_empty_full_filter_request_skips_evaluator();
        test_tsf_view_uses_local_physical_rows_incrementally();
        test_tsf_view_preserves_ordered_key_mappings();
        test_filtered_column_coverage_rejects_a_different_row_set();
        test_incremental_numeric_filter();
        test_expression_filter_evaluates_only_required_rows();
        test_runtime_schema_filter_uses_nullable_boolean_field();
        test_filter_reuses_forced_materialized_predicate();
        test_double_column_addition_updates_and_nulls();
        test_double_column_addition_crosses_scratch_batch_boundaries();
        test_double_column_addition_accepts_projected_columns_with_shared_selection();
        test_double_column_addition_rejects_different_domains_and_membership();
        test_double_column_addition_rejects_mixed_integer_columns();
        test_double_column_addition_leaves_scalar_addition_to_hg();
        test_double_column_addition_broadcasts_owned_scalar_values();
        test_double_column_addition_parameter_updates_recompute_rows();
        test_double_column_addition_parameter_invalidation_and_revalidation();
        test_double_column_addition_deduplicates_repeated_parameter_inputs();
        test_mixed_column_expression_fuses_and_collects_parameters();
        test_bound_column_expression_owns_captures_and_binds_parameters();
        test_double_column_addition_reuses_expression_and_sparse_rows();
        test_double_column_addition_reuses_forced_materialisation_form();
        test_double_column_arithmetic_fusion_and_forced_materialization();
        test_double_column_addition_preserves_null_cells();
        test_expression_filter_composes_with_column_projection();
        test_computed_tsf_outputs_and_downstream_views();
        test_all_computed_tsf_publishes_empty_domain_rebinding();
        test_computed_tsf_callable_and_aggregate_runtime_hooks();
        test_computed_tsf_runtime_cache_and_source_rebinding();
        test_runtime_schema_computed_tsf_output();
        test_computed_tsf_multi_column_batch();
        test_computed_tsf_batch_failure_keeps_completed_prefix();
        test_computed_tsf_multi_column_batch_failure_keeps_row_union();
        if (!test_prepared_copy_batch_failure_keeps_row_union<false>())
            throw std::runtime_error{"native prepared copy batch failure did not preserve the completed row union"};
        if (!test_prepared_copy_batch_failure_keeps_row_union<true>())
            throw std::runtime_error{"computed prepared copy batch failure did not preserve the completed row union"};
        test_computed_tsf_numeric_batch_failure_keeps_completed_block_prefix();
        test_computed_tsf_all_added_batch_does_not_reserve_modified_rows();
        test_computed_tsf_compaction_moves_only_its_own_mapping();
        test_scalar_variable_frame_input();
    } catch (const std::exception &error) {
        std::cerr << "hg_frame_frame_test: " << error.what() << '\n';
        return 1;
    }
}
