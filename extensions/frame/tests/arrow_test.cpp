#include <hg/frame/arrow.hpp>
#include <hg/scalar/format.hpp>
#include <hg/scalar/value.hpp>
#include <hg/run_graph.hpp>
#include <hg/util/scope_exit.hpp>

#include <arrow/api.h>
#include <arrow/builder.h>
#include <fmt/format.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <stdexcept>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;

template <template <typename, auto...> typename Field> struct Quotes {
    Field<i64> size;
    Field<double> bid;
    Field<double> ask;
};

template <template <typename, auto...> typename Field> struct BooleanArrowRows { Field<bool> enabled; };

template <template <typename, auto...> typename Field> struct TextArrowRows {
    Field<string> name;
    Field<symbol> venue;
};

template <template <typename, auto...> typename Field> struct TemporalArrowRows {
    Field<date_t> day;
    Field<date_time_t> timestamp;
};

template <template <typename, auto...> typename Field> struct KeyedTextSymbolArrowRows {
    Field<string> label;
    Field<symbol> venue;
    Field<symbol> code;

    static hg::SchemaMetadata metadata() { return key_metadata<"label", "venue">(); }
};

template <template <typename, auto...> typename Field> struct InheritedArrowBase {
    Field<i64> size;
    Field<double> bid;
};

template <template <typename, auto...> typename Field>
struct InheritedArrowFrame : hg::schema_extends<InheritedArrowBase, Field> {
    Field<double> bid;
    Field<double> ask;
};

template <template <typename, auto...> typename Field> struct EmptySchema {};

template <template <typename, auto...> typename Field> struct KeyedArrowRows {
    Field<i64> id;
    Field<i64> sequence;
    Field<double> price;

    static hg::SchemaMetadata metadata() { return key_metadata<"id", "sequence">(); }
};

struct RowTraversalOrder {
    const NativeRows *rows{};
    std::array<row_id_t, 2> ids{};

    RowSet row_set() const noexcept {
        return {this,
                nullptr,
                rows->identity(),
                [](const void *context) noexcept {
                    return static_cast<const RowTraversalOrder *>(context)->ids.size();
                },
                [](const void *context, row_id_t id) noexcept {
                    const auto &order = *static_cast<const RowTraversalOrder *>(context);
                    return order.rows->contains(id);
                },
                [](const void *context, std::size_t position) {
                    return static_cast<const RowTraversalOrder *>(context)->ids.at(position);
                },
                [](const void *context, void *target, RowSet::visit_function visit) {
                    for (const auto id : static_cast<const RowTraversalOrder *>(context)->ids)
                        visit(target, id);
                }};
    }
};

void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error{message};
}

std::shared_ptr<arrow::Array> int_array(std::initializer_list<std::optional<std::int64_t>> values);
std::shared_ptr<arrow::Array> double_array(std::initializer_list<std::optional<double>> values);
std::shared_ptr<arrow::Array> string_array(std::initializer_list<std::optional<std::string_view>> values);
std::shared_ptr<arrow::Array> large_string_array(std::initializer_list<std::optional<std::string_view>> values);
std::shared_ptr<arrow::Array> string_view_array(std::initializer_list<std::optional<std::string_view>> values);
std::shared_ptr<arrow::Array> symbol_array(std::initializer_list<std::optional<std::int32_t>> indices,
                                           std::initializer_list<std::optional<std::string_view>> categories);

void test_arrow_default_frame_runtime() {
    const auto &snapshot_runtime = frame_snapshot_runtime_type(frame_type(frame_schema_type<Quotes>()));
    const auto &resolved_runtime = resolve_scalar_runtime_type(cpp_scalar_type<Frame<Quotes>>(), {});
    require(&resolved_runtime == &snapshot_runtime && &cpp_scalar_runtime_type<Frame<Quotes>>() == &snapshot_runtime,
            "Arrow import replaced the default native Frame scalar runtime");

    const auto publish = node([](In<TS<i64>> command, Out<TS<Frame<Quotes>>> output) {
        static_cast<void>(command);
        auto frame = Frame<Quotes>{Quotes<Column>{.size = Column<i64>{{5}}, .bid = Column<double>{{12.5}},
                                                   .ask = Column<double>{{2.0}}}};
        auto view = FrameView<Quotes>{frame};
        output.set_value(Scalar<Frame<Quotes>>::from(hg::frame::details::frame_view_scalar_runtime_type<Quotes>(),
                                                     std::addressof(view)));
    });
    const auto graph = [&](wp<TS<i64>> command) { return publish(command); };
    const auto commands = std::array<i64, 1>{0};
    const auto snapshots = hg::run_graph(graph, commands);
    require(snapshots.size() == 1 && snapshots[0] &&
                snapshots[0]->view().value().columns().bid.cell(0) == 12.5,
            "generic Frame scalar output failed after Arrow runtime initialization");
}

void test_arrow_frame_scalar_formatting() {
    auto table = arrow::Table::Make(
        arrow::schema({arrow::field("size", arrow::int64(), true), arrow::field("bid", arrow::float64(), true),
                       arrow::field("ask", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::ChunkedArray>>{
            arrow::ChunkedArray::Make({int_array({1, 2})}, arrow::int64()).ValueOrDie(),
            arrow::ChunkedArray::Make({double_array({10.5, std::nullopt})}, arrow::float64()).ValueOrDie(),
            arrow::ChunkedArray::Make({double_array({11.5, 12.5})}, arrow::float64()).ValueOrDie()});
    auto imported = from_arrow<Quotes>(table);
    require(imported.ok(), "Arrow frame import failed before scalar formatting");

    require(fmt::format("{}", imported.ValueUnsafe().view()) ==
                "Frame(rows=2, columns={\"size\": [1, 2], \"bid\": [10.5, NULL_VALUE], "
                "\"ask\": [11.5, 12.5]})",
            "Arrow-backed Frame scalar formatting changed columns or nulls");
}

void test_arrow_string_column_import_export() {
    constexpr auto embedded_nul = std::string_view{"left\0right", 10};
    auto sliced = string_array({"skip", "short", embedded_nul, std::nullopt})->Slice(1, 3);
    auto chunks_result = arrow::ChunkedArray::Make(
        {string_array({}), sliced, string_array({"a sufficiently long string", ""})}, arrow::utf8());
    require(chunks_result.ok(), "could not construct chunked Arrow string input");
    auto chunks = std::move(chunks_result).ValueUnsafe();
    auto imported_result = from_arrow<string>(chunks);
    require(imported_result.ok(), "Arrow string column import failed");
    auto imported = std::move(imported_result).ValueUnsafe();
    auto column = Scalar<Column<string>>::from(imported).value();
    require(column.size() == 5 && column.cell(0) == "short" && column.cell(1) == embedded_nul &&
                !column.cell(2) && column.cell(3) == "a sufficiently long string" && column.cell(4) == "",
            "Arrow string import changed sliced values, embedded NUL bytes, or validity");

    auto native = ScalarValue<Column<string>>::from_literal(
        {std::string_view{"short"}, embedded_nul, NULL_VALUE, std::string_view{"a sufficiently long string"},
         std::string_view{}});
    require(imported.equals(native.view()), "Arrow and native string columns compare differently");

    auto imported_owner = std::optional<ScalarValue<>>{std::move(imported)};
    chunks.reset();
    const auto imported_scalar = Scalar<Column<string>>::from(*imported_owner);
    auto retained = std::optional<ScalarValue<>>{std::in_place, imported_scalar};
    imported_owner.reset();
    const auto retained_scalar = retained->view();
    const auto retained_column = Scalar<Column<string>>::from(retained_scalar).value();
    auto retained_batches = std::size_t{};
    auto found_long_string = false;
    retained_column.batches([&](const auto &batch) {
        ++retained_batches;
        for (auto offset = std::size_t{}; offset != batch.size; ++offset)
            if (batch.is_valid(offset) && batch.value_at(offset) == "a sufficiently long string")
                found_long_string = true;
    });
    require(retained_column.cell(1) == embedded_nul && retained_column.cell(3) == "a sufficiently long string",
            "copied Arrow string runtime did not retain its reader context");
    require(retained_batches == 2 && found_long_string,
            "copied Arrow string runtime did not retain batch reader contexts");
    auto memory = allocator{};
    auto native_snapshot = std::optional<ScalarValue<Column<string>>>{std::in_place, retained_column, memory};
    retained.reset();
    const auto snapshot_column = native_snapshot->view().value();
    require(snapshot_column.cell(1) == embedded_nul && snapshot_column.cell(3) == "a sufficiently long string",
            "native string snapshot did not retain imported values after Arrow release");

    auto native_text = Column<string>{std::vector<std::optional<std::string_view>>{
        std::string_view{"long borrowed text value"}, embedded_nul, std::nullopt, std::string_view{}}};
    auto source_value = std::string_view{};
    native_text.view().batches([&](const auto &batch) { source_value = batch.value_at(0); });
    auto borrowed_result = borrow_arrow(native_text.view());
    auto copied_result = copy_to_arrow(native_text.view());
    require(borrowed_result.ok() && copied_result.ok(), "Arrow string export failed");
    const auto borrowed = std::move(borrowed_result).ValueUnsafe();
    const auto copied = std::move(copied_result).ValueUnsafe();
    const auto borrowed_strings = std::static_pointer_cast<arrow::StringViewArray>(borrowed->chunk(0));
    const auto copied_strings = std::static_pointer_cast<arrow::LargeStringArray>(copied->chunk(0));
    require(borrowed->type()->id() == arrow::Type::STRING_VIEW && borrowed_strings->GetView(0).data() ==
                source_value.data() && copied->type()->id() == arrow::Type::LARGE_STRING &&
                copied_strings->GetView(0) == source_value && copied_strings->IsNull(2) &&
                copied_strings->GetView(1) == embedded_nul && borrowed->ValidateFull().ok() &&
                copied->ValidateFull().ok(),
            "Arrow string export copied borrowed payloads or changed owned values");

    auto durable_copy = [] {
        auto source = Column<string>{std::vector<std::optional<std::string_view>>{
            std::string_view{"owned after source release"}}};
        auto result = copy_to_arrow(source.view());
        if (!result.ok())
            throw std::runtime_error{result.status().ToString()};
        return std::move(result).ValueUnsafe();
    }();
    const auto durable_values = std::static_pointer_cast<arrow::LargeStringArray>(durable_copy->chunk(0));
    require(durable_values->GetView(0) == "owned after source release",
            "large_string copy export did not survive source destruction");

    auto large_input = arrow::ChunkedArray::Make({large_string_array({"large input value"})}, arrow::large_utf8());
    auto view_input = arrow::ChunkedArray::Make({string_view_array({"string-view input value"})}, arrow::utf8_view());
    require(large_input.ok() && view_input.ok(), "could not construct Arrow large_string or string_view input");
    auto large_import = from_arrow<string>(std::move(large_input).ValueUnsafe());
    auto view_import = from_arrow<string>(std::move(view_input).ValueUnsafe());
    require(large_import.ok() && view_import.ok(), "Arrow string import rejected large_string or string_view arrays");
    auto large_value = std::move(large_import).ValueUnsafe();
    auto view_value = std::move(view_import).ValueUnsafe();
    require(Scalar<Column<string>>::from(large_value).value().cell(0) == "large input value" &&
                Scalar<Column<string>>::from(view_value).value().cell(0) == "string-view input value",
            "Arrow string import rejected large_string or string_view arrays");

    require(!from_arrow<string>(arrow::ChunkedArray::Make({int_array({1})}, arrow::int64()).ValueOrDie()).ok(),
            "Arrow string import accepted a non-string physical type");
}

void test_arrow_symbol_column_import_export() {
    auto first = symbol_array({2, std::nullopt, 0, 1, 2}, {std::nullopt, "", "XNAS"})->Slice(1, 3);
    auto second = symbol_array({2, 2}, {std::nullopt, "", "XNAS"});
    auto chunks = arrow::ChunkedArray::Make({first, second}, first->type());
    require(chunks.ok(), "could not construct chunked Arrow dictionary input");
    auto input = std::move(chunks).ValueUnsafe();
    auto imported_result = from_arrow<symbol>(input);
    require(imported_result.ok(), "Arrow symbol column import failed");
    auto imported = std::move(imported_result).ValueUnsafe();
    const auto column = Scalar<Column<symbol>>::from(imported).value();
    require(column.size() == 5 && !column.cell(0) && column.cell(1) == symbol{} &&
                column.cell(2) == symbol{""} && column.cell(3) == symbol{"XNAS"} &&
                column.cell(4) == symbol{"XNAS"},
            "Arrow symbol import conflated null indices, null categories, empty text, or interned values");

    auto imported_owner = std::optional<ScalarValue<>>{std::move(imported)};
    input.reset();
    const auto imported_scalar = Scalar<Column<symbol>>::from(*imported_owner);
    auto retained = std::optional<ScalarValue<>>{std::in_place, imported_scalar};
    imported_owner.reset();
    const auto retained_scalar = retained->view();
    const auto retained_column = Scalar<Column<symbol>>::from(retained_scalar).value();
    auto retained_batches = std::size_t{};
    auto found_interned_symbol = false;
    retained_column.batches([&](const auto &batch) {
        ++retained_batches;
        for (auto offset = std::size_t{}; offset != batch.size; ++offset)
            if (batch.is_valid(offset) && batch.value_at(offset) == symbol{"XNAS"})
                found_interned_symbol = true;
    });
    require(retained_column.cell(1) == symbol{} && retained_column.cell(2) == symbol{""} &&
                retained_column.cell(4) == symbol{"XNAS"},
            "copied Arrow symbol runtime did not retain its arrays or cached categories");
    require(retained_batches == 2 && found_interned_symbol,
            "copied Arrow symbol runtime did not retain batch reader contexts");

    auto native = Column<symbol>{std::vector<std::optional<symbol>>{
        std::nullopt, symbol{}, symbol{""}, symbol{"long interned symbol"}, symbol{"long interned symbol"}}};
    auto borrowed_result = borrow_arrow(native.view());
    auto copied_result = copy_to_arrow(native.view());
    require(borrowed_result.ok() && copied_result.ok(), "Arrow symbol export failed");
    const auto borrowed = std::move(borrowed_result).ValueUnsafe();
    const auto copied = std::move(copied_result).ValueUnsafe();
    const auto borrowed_dictionary = std::static_pointer_cast<arrow::DictionaryArray>(borrowed->chunk(0));
    const auto borrowed_categories = std::static_pointer_cast<arrow::StringViewArray>(borrowed_dictionary->dictionary());
    const auto copied_dictionary = std::static_pointer_cast<arrow::DictionaryArray>(copied->chunk(0));
    const auto copied_categories = std::static_pointer_cast<arrow::LargeStringArray>(copied_dictionary->dictionary());
    require(borrowed->type()->id() == arrow::Type::DICTIONARY && borrowed_dictionary->IsNull(0) &&
                borrowed_categories->IsNull(borrowed_dictionary->GetValueIndex(1)) &&
                !borrowed_categories->IsNull(borrowed_dictionary->GetValueIndex(2)) &&
                borrowed_categories->GetView(borrowed_dictionary->GetValueIndex(2)).empty() &&
                borrowed_categories->GetView(borrowed_dictionary->GetValueIndex(3)) == "long interned symbol" &&
                copied->type()->id() == arrow::Type::DICTIONARY && copied_categories->IsNull(0) &&
                copied_categories->GetView(copied_dictionary->GetValueIndex(2)).empty() &&
                borrowed->ValidateFull().ok() && copied->ValidateFull().ok(),
            "Arrow symbol export changed dictionary validity, default, empty, or interned values");

    require(!from_arrow<symbol>(arrow::ChunkedArray::Make({string_array({"not a dictionary"})}, arrow::utf8())
                                    .ValueOrDie())
                 .ok(),
            "Arrow symbol import accepted a non-dictionary physical type");
}

void test_arrow_column_runtime_literals() {
    const auto &boolean_runtime = arrow_details::column_scalar_runtime<bool>();
    const auto &double_runtime = arrow_details::column_scalar_runtime<double>();
    auto boolean_literal = ScalarValue<>::from_literal(boolean_runtime, {true, NULL_VALUE, false});
    auto double_literal = ScalarValue<>::from_literal(double_runtime, {1.25, NULL_VALUE, 3.5});
    auto native_boolean = ScalarValue<Column<bool>>::from_literal({true, NULL_VALUE, false});
    auto native_double = ScalarValue<Column<double>>::from_literal({1.25, NULL_VALUE, 3.5});
    require(&boolean_literal.runtime_type() == &boolean_runtime &&
                &double_literal.runtime_type() == &double_runtime &&
                boolean_literal.equals(native_boolean.view()) && double_literal.equals(native_double.view()),
            "Arrow Boolean or floating-point runtime literal changed values, nulls, or runtime type");

    auto text_input = arrow::ChunkedArray::Make({string_array({"first", "second", std::nullopt})}, arrow::utf8());
    auto symbol_input = arrow::ChunkedArray::Make(
        {symbol_array({1, 2, std::nullopt}, {std::nullopt, "XNAS", ""})},
        arrow::dictionary(arrow::int32(), arrow::utf8()));
    require(text_input.ok() && symbol_input.ok(), "could not construct Arrow text literal inputs");
    auto imported_text_result = from_arrow<string>(std::move(text_input).ValueUnsafe());
    auto imported_symbol_result = from_arrow<symbol>(std::move(symbol_input).ValueUnsafe());
    require(imported_text_result.ok() && imported_symbol_result.ok(), "could not import Arrow text literal inputs");
    auto imported_text = std::move(imported_text_result).ValueUnsafe();
    auto imported_symbol = std::move(imported_symbol_result).ValueUnsafe();

    auto text_literal = ScalarValue<>::from_literal(imported_text.runtime_type(), {"first", "second", NULL_VALUE});
    auto symbol_literal = ScalarValue<>::from_literal(
        imported_symbol.runtime_type(), {symbol{"XNAS"}, symbol{""}, NULL_VALUE});
    auto native_text = ScalarValue<Column<string>>::from_literal({"first", "second", NULL_VALUE});
    auto native_symbol = ScalarValue<Column<symbol>>::from_literal({symbol{"XNAS"}, symbol{""}, NULL_VALUE});
    require(&text_literal.runtime_type() == &imported_text.runtime_type() &&
                &symbol_literal.runtime_type() == &imported_symbol.runtime_type() &&
                imported_text.equals(text_literal.view()) && text_literal.equals(native_text.view()) &&
                imported_symbol.equals(symbol_literal.view()) && symbol_literal.equals(native_symbol.view()),
            "exact Arrow text or symbol runtime literal changed values or runtime type");
}

void test_arrow_keyed_text_symbol_frame_import() {
    const auto make_table = [](bool duplicate) {
        auto labels = arrow::ChunkedArray::Make(
            {string_array({"alpha", "beta"}), string_array({duplicate ? "alpha" : "gamma"})}, arrow::utf8())
                          .ValueOrDie();
        auto venues = arrow::ChunkedArray::Make(
            {symbol_array({2, 1}, {std::nullopt, "", "XNAS"}), symbol_array({2}, {std::nullopt, "", "XNAS"})},
            symbol_array({}, {std::nullopt, "", "XNAS"})->type())
                          .ValueOrDie();
        auto codes = arrow::ChunkedArray::Make(
            {symbol_array({std::nullopt, 0}, {std::nullopt, "", "XNAS"}),
             symbol_array({1}, {std::nullopt, "", "XNAS"})},
            symbol_array({}, {std::nullopt, "", "XNAS"})->type())
                         .ValueOrDie();
        return arrow::Table::Make(
            arrow::schema({arrow::field("label", arrow::utf8(), true),
                           arrow::field("venue", arrow::dictionary(arrow::int32(), arrow::utf8()), true),
                           arrow::field("code", arrow::dictionary(arrow::int32(), arrow::utf8()), true)}),
            {std::move(labels), std::move(venues), std::move(codes)});
    };

    auto imported = from_arrow<KeyedTextSymbolArrowRows>(make_table(false));
    require(imported.ok(), "key validation rejected unique text and symbol keys spanning Arrow chunks");
    auto imported_value = std::optional<ScalarValue<>>{std::move(imported).ValueUnsafe()};
    const auto frame_scalar = Scalar<Frame<KeyedTextSymbolArrowRows>>::from(*imported_value);
    const auto frame = frame_scalar.value();
    require(frame.size() == 3 && frame.columns().label.cell(2) == "gamma" &&
                !frame.columns().code.cell(0) && frame.columns().code.cell(1) == symbol{} &&
                frame.columns().code.cell(2) == symbol{""},
            "keyed Arrow frame import changed text, symbol, or validity distinctions");

    auto memory = allocator{};
    auto native_snapshot = ScalarValue<Frame<KeyedTextSymbolArrowRows>>{frame_scalar, memory};
    imported_value.reset();
    const auto snapshot_frame = native_snapshot.view().value();
    require(snapshot_frame.size() == 3 && snapshot_frame.columns().label.cell(2) == "gamma" &&
                snapshot_frame.columns().venue.cell(1) == symbol{""} &&
                snapshot_frame.columns().code.cell(2) == symbol{""},
            "typed frame snapshot did not retain imported text and symbol values after Arrow release");

    auto duplicate = from_arrow<KeyedTextSymbolArrowRows>(make_table(true));
    require(!duplicate.ok(), "Arrow frame key validation missed a duplicate tuple across chunks");

    auto inferred = from_arrow(make_table(false));
    require(inferred.ok(), "schema-inferred Arrow import rejected text and symbol columns");
    auto inferred_value = std::move(inferred).ValueUnsafe();
    const auto dynamic_frame = Scalar<Frame<hg::SCHEMA>>::from(inferred_value).value();
    const auto label_column = dynamic_frame.column("label");
    const auto code_column = dynamic_frame.column("code");
    require(label_column.view<string>().cell(0) == "alpha" && code_column.view<symbol>().cell(1) == symbol{},
            "schema-inferred Arrow import lost text and symbol fields");
}

void test_arrow_text_all_null_and_sparse_export() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto null_strings = NativeColumn<string>{};
    auto null_symbols = NativeColumn<symbol>{};
    auto release_nulls = util::scope_exit{[&]() noexcept {
        null_strings.release(memory);
        null_symbols.release(memory);
    }};
    const auto null_time = MIN_DT + EvaluationTime::duration{1};
    null_strings.add(std::nullopt, null_time, memory);
    null_strings.add(std::nullopt, null_time, memory);
    null_symbols.add(std::nullopt, null_time, memory);
    null_symbols.add(std::nullopt, null_time, memory);
    const auto string_column = scalar_storage_traits<Column<string>>::read(null_strings.scalar_storage());
    const auto symbol_column = scalar_storage_traits<Column<symbol>>::read(null_symbols.scalar_storage());
    auto no_string_values = false;
    string_column.batches([&](const auto &batch) {
        no_string_values = batch.values == nullptr && batch.size == 2 && !batch.is_valid(0) && !batch.is_valid(1);
    });
    auto no_symbol_values = false;
    symbol_column.batches([&](const auto &batch) {
        no_symbol_values = batch.values == nullptr && batch.size == 2 && !batch.is_valid(0) && !batch.is_valid(1);
    });
    require(no_string_values && no_symbol_values,
            "all-null native text columns unexpectedly allocated value buffers");

    auto borrowed_strings_result = borrow_arrow(string_column);
    auto copied_strings_result = copy_to_arrow(string_column);
    auto borrowed_symbols_result = borrow_arrow(symbol_column);
    auto copied_symbols_result = copy_to_arrow(symbol_column);
    require(borrowed_strings_result.ok() && copied_strings_result.ok() && borrowed_symbols_result.ok() &&
                copied_symbols_result.ok(),
            "all-null string or symbol Arrow export failed");

    const auto borrowed_strings = std::move(borrowed_strings_result).ValueUnsafe();
    const auto copied_strings = std::move(copied_strings_result).ValueUnsafe();
    const auto borrowed_symbols = std::move(borrowed_symbols_result).ValueUnsafe();
    const auto copied_symbols = std::move(copied_symbols_result).ValueUnsafe();
    const auto borrowed_string_array = borrowed_strings->chunk(0);
    const auto borrowed_symbol_array = std::static_pointer_cast<arrow::DictionaryArray>(borrowed_symbols->chunk(0));
    const auto borrowed_symbol_categories =
        std::static_pointer_cast<arrow::StringViewArray>(borrowed_symbol_array->dictionary());
    require(borrowed_string_array->null_count() == 2 && borrowed_string_array->data()->buffers.size() == 2 &&
                borrowed_symbol_array->null_count() == 2 && borrowed_symbol_categories->length() == 1 &&
                borrowed_symbol_categories->data()->buffers.size() == 2 &&
                std::static_pointer_cast<arrow::LargeStringArray>(copied_strings->chunk(0))->null_count() == 2 &&
                std::static_pointer_cast<arrow::DictionaryArray>(copied_symbols->chunk(0))->null_count() == 2,
            "all-null text export allocated payload buffers or changed validity");

    auto native = NativeColumn<string>{};
    auto release_sparse = util::scope_exit{[&]() noexcept { native.release(memory); }};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto first = native.add(std::string_view{"first row"}, time, memory);
    const auto removed = native.add(std::string_view{"removed row"}, time, memory);
    const auto last = native.add(std::string_view{"last row"}, time, memory);
    require(native.erase(removed, time, memory), "sparse text Arrow source did not remove its middle row");

    const auto column = scalar_storage_traits<Column<string>>::read(native.scalar_storage());
    auto borrowed_result = borrow_arrow(column);
    auto copied_result = copy_to_arrow(column);
    require(borrowed_result.ok() && copied_result.ok(), "sparse string Arrow export failed");
    const auto borrowed = std::move(borrowed_result).ValueUnsafe();
    const auto copied = std::move(copied_result).ValueUnsafe();
    require(borrowed->num_chunks() == 2 && copied->num_chunks() == 1,
            "sparse string Arrow export did not preserve batches and gather visible rows");
    const auto copied_values = std::static_pointer_cast<arrow::LargeStringArray>(copied->chunk(0));
    require(copied_values->length() == 2 && copied_values->GetView(0) == "first row" &&
                copied_values->GetView(1) == "last row",
            "sparse string gather-copy did not omit the removed row");
    static_cast<void>(first);
    static_cast<void>(last);
}

std::shared_ptr<arrow::Array> int_array(std::initializer_list<std::optional<std::int64_t>> values) {
    auto builder = arrow::Int64Builder{};
    for (const auto &value : values) {
        const auto status = value ? builder.Append(*value) : builder.AppendNull();
        if (!status.ok())
            throw std::runtime_error{status.ToString()};
    }
    auto result = std::shared_ptr<arrow::Array>{};
    const auto status = builder.Finish(&result);
    if (!status.ok())
        throw std::runtime_error{status.ToString()};
    return result;
}

std::shared_ptr<arrow::Array> double_array(std::initializer_list<std::optional<double>> values) {
    auto builder = arrow::DoubleBuilder{};
    for (const auto &value : values) {
        const auto status = value ? builder.Append(*value) : builder.AppendNull();
        if (!status.ok())
            throw std::runtime_error{status.ToString()};
    }
    auto result = std::shared_ptr<arrow::Array>{};
    const auto status = builder.Finish(&result);
    if (!status.ok())
        throw std::runtime_error{status.ToString()};
    return result;
}

std::shared_ptr<arrow::Array> boolean_array(std::initializer_list<std::optional<bool>> values) {
    auto builder = arrow::BooleanBuilder{};
    for (const auto &value : values) {
        const auto status = value ? builder.Append(*value) : builder.AppendNull();
        if (!status.ok())
            throw std::runtime_error{status.ToString()};
    }
    auto result = std::shared_ptr<arrow::Array>{};
    const auto status = builder.Finish(&result);
    if (!status.ok())
        throw std::runtime_error{status.ToString()};
    return result;
}

std::shared_ptr<arrow::Array> string_array(std::initializer_list<std::optional<std::string_view>> values) {
    auto builder = arrow::StringBuilder{};
    for (const auto &value : values) {
        const auto status = value ? builder.Append(*value) : builder.AppendNull();
        if (!status.ok())
            throw std::runtime_error{status.ToString()};
    }
    auto result = std::shared_ptr<arrow::Array>{};
    const auto status = builder.Finish(&result);
    if (!status.ok())
        throw std::runtime_error{status.ToString()};
    return result;
}

std::shared_ptr<arrow::Array> large_string_array(std::initializer_list<std::optional<std::string_view>> values) {
    auto builder = arrow::LargeStringBuilder{};
    for (const auto &value : values) {
        const auto status = value ? builder.Append(*value) : builder.AppendNull();
        if (!status.ok())
            throw std::runtime_error{status.ToString()};
    }
    auto result = std::shared_ptr<arrow::Array>{};
    const auto status = builder.Finish(&result);
    if (!status.ok())
        throw std::runtime_error{status.ToString()};
    return result;
}

std::shared_ptr<arrow::Array> string_view_array(std::initializer_list<std::optional<std::string_view>> values) {
    auto builder = arrow::StringViewBuilder{};
    for (const auto &value : values) {
        const auto status = value ? builder.Append(*value) : builder.AppendNull();
        if (!status.ok())
            throw std::runtime_error{status.ToString()};
    }
    auto result = std::shared_ptr<arrow::Array>{};
    const auto status = builder.Finish(&result);
    if (!status.ok())
        throw std::runtime_error{status.ToString()};
    return result;
}

std::shared_ptr<arrow::Array> symbol_array(std::initializer_list<std::optional<std::int32_t>> indices,
                                           std::initializer_list<std::optional<std::string_view>> categories) {
    auto index_builder = arrow::Int32Builder{};
    for (const auto &index : indices) {
        const auto status = index ? index_builder.Append(*index) : index_builder.AppendNull();
        if (!status.ok())
            throw std::runtime_error{status.ToString()};
    }
    auto index_array = std::shared_ptr<arrow::Array>{};
    auto status = index_builder.Finish(&index_array);
    if (!status.ok())
        throw std::runtime_error{status.ToString()};
    auto category_array = string_array(categories);
    auto dictionary = arrow::DictionaryArray::FromArrays(index_array, category_array);
    if (!dictionary.ok())
        throw std::runtime_error{dictionary.status().ToString()};
    return std::move(dictionary).ValueUnsafe();
}

void test_arrow_batch_validity_fast_paths() {
    const auto values = std::array<i64, 4>{10, 20, 30, 40};
    const auto all_valid = ColumnBatch<i64>{0, values.size(), values.data(), ColumnBatchValidity::all_valid()};
    auto all_valid_result = arrow_details::make_array(all_valid);
    require(all_valid_result.ok(), "all-valid Arrow batch export failed");
    const auto all_valid_array = std::move(all_valid_result).ValueUnsafe();
    require(all_valid_array->null_count() == 0 && all_valid_array->data()->buffers[0] == nullptr,
            "all-valid Arrow batch allocated a validity bitmap");

    const auto mixed_bitmap = std::array<std::uint8_t, 1>{0b00001101};
    const auto mixed = ColumnBatch<i64>{0, values.size(), values.data(),
                                        ColumnBatchValidity::from_bitmap(mixed_bitmap.data(), 0)};
    auto mixed_result = arrow_details::make_array(mixed);
    require(mixed_result.ok(), "mixed-validity Arrow batch export failed");
    const auto mixed_array = std::move(mixed_result).ValueUnsafe();
    require(mixed_array->null_count() == 1 && mixed_array->IsValid(0) && mixed_array->IsNull(1) &&
                mixed_array->IsValid(2) && mixed_array->IsValid(3),
            "mixed-validity Arrow batch produced an incorrect validity bitmap");

    const auto all_null = ColumnBatch<i64>{0, 3, nullptr, ColumnBatchValidity::all_invalid()};
    auto all_null_result = arrow_details::make_array(all_null);
    require(all_null_result.ok(), "all-null Arrow batch export failed");
    const auto all_null_array = std::move(all_null_result).ValueUnsafe();
    require(all_null_array->null_count() == 3 && all_null_array->IsNull(0) && all_null_array->IsNull(1) &&
                all_null_array->IsNull(2),
            "all-null Arrow batch produced an incorrect null count or bitmap");

    const auto boolean_values = std::array<std::uint8_t, 1>{0b00101000};
    const auto boolean_validity = std::array<std::uint8_t, 1>{0b01101000};
    const auto offset_boolean = ColumnBatch<bool>{0, 4, boolean_values.data(), 3,
                                                  ColumnBatchValidity::from_bitmap(boolean_validity.data(), 3)};
    auto boolean_result = arrow_details::make_array(offset_boolean);
    require(boolean_result.ok(), "offset Boolean Arrow batch export failed");
    const auto boolean = std::static_pointer_cast<arrow::BooleanArray>(std::move(boolean_result).ValueUnsafe());
    require(boolean->offset() == 3 && boolean->null_count() == 1 && boolean->Value(0) && boolean->IsNull(1) &&
                boolean->Value(2) && !boolean->Value(3),
            "offset Boolean Arrow batch misaligned values or validity bits");
}

void test_boolean_arrow_import_and_export() {
    auto source = boolean_array({false, true, std::nullopt, false, true, std::nullopt, true, false,
                                 true, false, false, true, std::nullopt, false, true, false});
    auto sliced = source->Slice(9, 6);
    auto chunks_result = arrow::ChunkedArray::Make({sliced, boolean_array({false, true, std::nullopt})},
                                                   arrow::boolean());
    require(chunks_result.ok(), "could not construct sliced Arrow boolean chunks");
    auto chunks = std::move(chunks_result).ValueUnsafe();

    auto imported_result = from_arrow<bool>(chunks);
    require(imported_result.ok(), "Arrow boolean column import failed");
    auto imported = std::move(imported_result).ValueUnsafe();
    const auto column = Scalar<Column<bool>>::from(imported).value();
    const auto expected = std::array<std::optional<bool>, 9>{false, false, true, std::nullopt, false,
                                                              true, false, true, std::nullopt};
    require(column.size() == expected.size(), "Arrow boolean column import changed its length");
    for (auto index = std::size_t{}; index != expected.size(); ++index)
        require(column.cell(index) == expected[index], "Arrow boolean column import lost a sliced bit or null");

    auto borrowed_result = borrow_arrow(column);
    auto copied_result = copy_to_arrow(column);
    require(borrowed_result.ok() && copied_result.ok(), "Arrow boolean column export failed");
    const auto borrowed = std::move(borrowed_result).ValueUnsafe();
    const auto copied = std::move(copied_result).ValueUnsafe();
    require(borrowed->length() == static_cast<std::int64_t>(expected.size()) &&
                copied->num_chunks() == 1 && copied->length() == static_cast<std::int64_t>(expected.size()),
            "Arrow boolean exports changed the column shape");
    require(borrowed->chunk(0)->data()->buffers[1]->data() ==
                source->data()->buffers[1]->data() + 1 && borrowed->chunk(0)->offset() == 1,
            "borrowed Arrow boolean export copied or misaligned a sliced value buffer");
    for (auto index = std::size_t{}; index != expected.size(); ++index) {
        const auto borrowed_chunk = std::static_pointer_cast<arrow::BooleanArray>(
            borrowed->chunk(static_cast<int>(index < 6 ? 0 : 1)));
        const auto borrowed_index = static_cast<std::int64_t>(index < 6 ? index : index - 6);
        const auto copied_chunk = std::static_pointer_cast<arrow::BooleanArray>(copied->chunk(0));
        require(borrowed_chunk->IsNull(borrowed_index) == !expected[index].has_value() &&
                    (borrowed_chunk->IsNull(borrowed_index) || borrowed_chunk->Value(borrowed_index) == *expected[index]) &&
                    copied_chunk->IsNull(static_cast<std::int64_t>(index)) == !expected[index].has_value() &&
                    (copied_chunk->IsNull(static_cast<std::int64_t>(index)) ||
                     copied_chunk->Value(static_cast<std::int64_t>(index)) == *expected[index]),
            "Arrow boolean export changed a bit or validity");
    }

    auto all_null = Column<bool>{{std::nullopt, std::nullopt, std::nullopt}};
    auto all_null_copy = copy_to_arrow(all_null.view());
    require(all_null_copy.ok() && all_null_copy.ValueUnsafe()->chunk(0)->null_count() == 3 &&
                all_null_copy.ValueUnsafe()->chunk(0)->data()->buffers[1]->data()[0] == 0,
            "Arrow boolean gather-copy did not preserve all-null values as zero bits");

    auto table = arrow::Table::Make(
        arrow::schema({arrow::field("enabled", arrow::boolean(), true)}),
        std::vector<std::shared_ptr<arrow::ChunkedArray>>{chunks});
    auto frame_result = from_arrow<BooleanArrowRows>(table);
    require(frame_result.ok(), "Arrow boolean frame import failed");
    auto frame_owner = std::move(frame_result).ValueUnsafe();
    const auto frame = Scalar<Frame<BooleanArrowRows>>::from(frame_owner).value();
    const auto flags = frame.columns().enabled;
    require(flags.size() == expected.size(), "Arrow boolean frame import changed its row count");
    for (auto index = std::size_t{}; index != expected.size(); ++index)
        require(flags.cell(index) == expected[index], "Arrow boolean frame import changed a column bit");
    auto frame_borrowed = borrow_arrow(frame);
    auto frame_copied = copy_to_arrow(frame);
    require(frame_borrowed.ok() && frame_copied.ok(), "Arrow boolean frame export failed");
    const auto copied_flags = std::static_pointer_cast<arrow::BooleanArray>(frame_copied.ValueUnsafe()->column(0)->chunk(0));
    require(frame_borrowed.ValueUnsafe()->num_rows() == static_cast<std::int64_t>(expected.size()) &&
                copied_flags->length() == static_cast<std::int64_t>(expected.size()) &&
                !copied_flags->Value(0) && !copied_flags->Value(1) && copied_flags->Value(2) &&
                copied_flags->IsNull(3),
            "Arrow boolean frame export changed its row values");
}

void test_arrow_first_column_runtime_registration() {
    auto column = arrow::ChunkedArray::Make({int_array({4, std::nullopt, 6})}, arrow::int64());
    require(column.ok(), "could not construct an Arrow column for cold runtime registration");
    auto imported_result = from_arrow<i64>(std::move(column).ValueUnsafe());
    require(imported_result.ok(), "cold Arrow column import failed");

    auto imported = std::move(imported_result).ValueUnsafe();
    const auto &default_runtime = cpp_scalar_runtime_type<Column<i64>>();
    const auto &resolved_runtime = resolve_scalar_runtime_type(cpp_scalar_type<Column<i64>>(), {});
    require(&default_runtime == &resolved_runtime && &imported.runtime_type() != &default_runtime,
            "cold Arrow import replaced the default Column scalar runtime");
}

void test_inferred_arrow_frame_import() {
    auto table = arrow::Table::Make(
        arrow::schema({arrow::field("count", arrow::int64(), true), arrow::field("price", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::Array>>{int_array({7, std::nullopt}),
                                                   double_array({12.5, 13.0})});
    auto imported_result = from_arrow(table);
    require(imported_result.ok(), "schema-inferred Arrow frame import failed");
    auto imported = std::move(imported_result).ValueUnsafe();
    const auto &frame_type = static_cast<const FrameType &>(imported.type());
    const auto &resolved_runtime = resolve_scalar_runtime_type(frame_type, {});
    require(&resolved_runtime == &frame_snapshot_runtime_type(frame_type) &&
                &imported.runtime_type() != &resolved_runtime,
            "schema-inferred Arrow import changed the native default frame runtime");

    auto erased_copy = ScalarValue<>{imported.view()};
    table.reset();
    const auto erased_view = erased_copy.view();
    const auto scalar = Scalar<Frame<hg::SCHEMA>>::from(erased_view);
    const auto frame = scalar.value();
    const auto generic_count = frame.column("count");
    const auto generic_price = frame.column("price");
    const auto count = generic_count.view<i64>();
    const auto price = generic_price.view<double>();
    require(frame.schema().field_count() == 2 && frame.schema().field(0).name.text() == "count" &&
                frame.schema().field(1).name.text() == "price" && frame.size() == 2 &&
                !count.cell(1) && price.cell(0) == 12.5,
            "schema-inferred Arrow frame lost its runtime schema, nulls, or columns");
    auto borrowed_count_result = borrow_arrow(generic_count);
    auto copied_price_result = copy_to_arrow(generic_price);
    require(borrowed_count_result.ok() && copied_price_result.ok(),
            "generic Arrow column export failed");
    const auto borrowed_count = std::move(borrowed_count_result).ValueUnsafe();
    const auto copied_price = std::move(copied_price_result).ValueUnsafe();
    require(borrowed_count->length() == 2 && borrowed_count->chunk(0)->IsNull(1) &&
                std::static_pointer_cast<arrow::DoubleArray>(copied_price->chunk(0))->Value(1) == 13.0,
            "generic Arrow column export changed values or nulls");
    auto borrowed_result = borrow_arrow(frame);
    auto copied_result = copy_to_arrow(frame);
    require(borrowed_result.ok() && copied_result.ok(), "schema-inferred Arrow frame export failed");
    const auto borrowed = std::move(borrowed_result).ValueUnsafe();
    const auto copied = std::move(copied_result).ValueUnsafe();
    require(borrowed->num_rows() == 2 && borrowed->schema()->field(1)->name() == "price" &&
                copied->num_rows() == 2 &&
                std::static_pointer_cast<arrow::Int64Array>(copied->column(0)->chunk(0))->IsNull(1),
            "schema-inferred Arrow export changed its shape, names, or validity");
}

void test_exports() {
    auto source = Column<i64>{{10, std::nullopt, 30}};
    auto source_batch = ColumnBatch<i64>{};
    source.view().batches([&](const auto &batch) { source_batch = batch; });

    auto borrowed_result = borrow_arrow(source.view());
    require(borrowed_result.ok(), "borrowed Arrow export failed");
    auto borrowed = std::move(borrowed_result).ValueUnsafe();
    require(borrowed->num_chunks() == 1, "borrowed Arrow export changed chunk count");
    require(borrowed->chunk(0)->data()->buffers[1]->data() ==
                reinterpret_cast<const std::uint8_t *>(source_batch.values),
            "borrowed Arrow export copied the value buffer");
    require(borrowed->chunk(0)->IsNull(1), "borrowed Arrow export lost null validity");

    auto copied_result = copy_to_arrow(source.view());
    require(copied_result.ok(), "owning Arrow export failed");
    auto copied = std::move(copied_result).ValueUnsafe();
    require(copied->chunk(0)->data()->buffers[1]->data() !=
                reinterpret_cast<const std::uint8_t *>(source_batch.values),
            "owning Arrow export borrowed the value buffer");
    require(copied->chunk(0)->data()->buffers[1]->data_as<i64>()[1] == 0,
            "owning Arrow export did not initialize a null value");

    auto durable = [] {
        auto temporary = Column<i64>{{41, std::nullopt, 43}};
        auto result = copy_to_arrow(temporary.view());
        if (!result.ok())
            throw std::runtime_error{result.status().ToString()};
        return std::move(result).ValueUnsafe();
    }();
    const auto durable_values = std::static_pointer_cast<arrow::Int64Array>(durable->chunk(0));
    require(durable_values->Value(0) == 41 && durable_values->IsNull(1) && durable_values->Value(2) == 43,
            "owning Arrow export did not survive source destruction");
}

void test_fragmented_dense_copy_and_source_mutation() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto native = NativeColumn<i64>{};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto first = native.add(10, time, memory);
    const auto removed = native.add(20, time, memory);
    const auto last = native.add(30, time, memory);
    require(native.erase(removed, time, memory), "native Arrow source did not remove the middle row");

    const auto view = scalar_storage_traits<Column<i64>>::read(native.scalar_storage());
    auto borrowed_result = borrow_arrow(view);
    auto copied_result = copy_to_arrow(view);
    require(borrowed_result.ok() && copied_result.ok(), "fragmented Arrow export failed");
    auto borrowed = std::move(borrowed_result).ValueUnsafe();
    auto copied = std::move(copied_result).ValueUnsafe();
    require(borrowed->num_chunks() == 2, "borrowed export did not preserve fragmented native batches");
    require(copied->num_chunks() == 1, "gather-copy export did not produce one dense chunk");

    const auto dense = std::static_pointer_cast<arrow::Int64Array>(copied->chunk(0));
    require(dense->Value(0) == 10 && dense->Value(1) == 30,
            "gather-copy export changed visible-row order");
    native.set(first, 11, time + EvaluationTime::duration{1}, memory);
    native.set(last, 31, time + EvaluationTime::duration{1}, memory);
    require(dense->Value(0) == 10, "gather-copy export changed after source mutation");
    native.release(memory);
    require(dense->Value(1) == 30, "gather-copy export did not survive source release");
}

void test_computed_tsc_arrow_export_preserves_traversal_and_copy_ownership() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto source = NativeColumn<double>{};
    auto output = ColumnComputedOutputStorage<i64>{};
    auto output_released = false;
    auto release = util::scope_exit{[&]() noexcept {
        if (!output_released)
            output.release(memory);
        source.release(memory);
    }};

    const auto first_time = MIN_DT + EvaluationTime::duration{1};
    const auto first_id = source.add(10.0, first_time, memory);
    const auto second_id = source.add(20.0, first_time, memory);
    auto input = source.scalar_storage();
    auto first_order = RowTraversalOrder{input.rows, {first_id, second_id}};
    input.visible_rows = first_order.row_set();
    input.coverage = input.visible_rows;
    require(output.bind(input, true, first_time, first_time, memory),
            "computed Arrow column did not bind source rows");
    output.set(first_id, i64{100}, first_time, memory);
    output.set(second_id, std::nullopt, first_time, memory);

    const auto second_time = first_time + EvaluationTime::duration{1};
    auto reverse_order = RowTraversalOrder{input.rows, {second_id, first_id}};
    input.visible_rows = reverse_order.row_set();
    input.coverage = input.visible_rows;
    static_cast<void>(output.bind(input, false, second_time, second_time, memory));

    const auto column = scalar_storage_traits<Column<i64>>::read(output.series_view().scalar_storage());
    auto source_value_buffers = std::vector<const std::uint8_t *>{};
    column.batches([&](const auto &batch) {
        source_value_buffers.push_back(reinterpret_cast<const std::uint8_t *>(batch.values));
    });
    auto borrowed_result = borrow_arrow(column);
    auto copied_result = copy_to_arrow(column);
    require(borrowed_result.ok() && copied_result.ok(), "computed TSC Arrow export failed");
    const auto borrowed = std::move(borrowed_result).ValueUnsafe();
    const auto copied = std::move(copied_result).ValueUnsafe();
    require(borrowed->num_chunks() == 2 && borrowed->chunk(0)->IsNull(0) &&
                borrowed->chunk(1)->data()->buffers[1]->data() == source_value_buffers[1],
            "computed TSC borrowed Arrow view copied values or lost traversal order and nulls");
    require(copied->num_chunks() == 1 && copied->chunk(0)->IsNull(0) &&
                std::static_pointer_cast<arrow::Int64Array>(copied->chunk(0))->Value(1) == 100 &&
                copied->chunk(0)->data()->buffers[1]->data() != source_value_buffers[1],
            "computed TSC Arrow copy did not gather independent values in traversal order");

    const auto copied_values = std::static_pointer_cast<arrow::Int64Array>(copied->chunk(0));
    output.release(memory);
    output_released = true;
    require(copied_values->IsNull(0) && copied_values->Value(1) == 100,
            "computed TSC Arrow copy did not survive output storage release");
}

void test_null_only_and_empty_exports() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto nulls = NativeColumn<i64>{};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    nulls.add(std::nullopt, time, memory);
    nulls.add(std::nullopt, time, memory);
    const auto null_view = scalar_storage_traits<Column<i64>>::read(nulls.scalar_storage());

    auto borrowed_result = borrow_arrow(null_view);
    auto copied_result = copy_to_arrow(null_view);
    require(borrowed_result.ok() && copied_result.ok(), "null-only Arrow export failed");
    const auto borrowed = std::move(borrowed_result).ValueUnsafe();
    const auto copied = std::move(copied_result).ValueUnsafe();
    const auto borrowed_values = borrowed->chunk(0)->data()->buffers[1];
    const auto copied_values = copied->chunk(0)->data()->buffers[1];
    require(borrowed->chunk(0)->null_count() == 2 && borrowed_values && borrowed_values->data_as<i64>()[0] == 0,
            "borrowed null-only export did not supply initialized values");
    require(copied->num_chunks() == 1 && copied->chunk(0)->null_count() == 2 &&
                copied_values->data_as<i64>()[1] == 0,
            "dense null-only export did not initialize null bytes");
    nulls.release(memory);

    auto empty = Column<i64>{};
    auto empty_result = copy_to_arrow(empty.view());
    require(empty_result.ok() && empty_result.ValueUnsafe()->num_chunks() == 1 &&
                empty_result.ValueUnsafe()->length() == 0,
            "empty numeric gather-copy export is not one empty chunk");
}

void test_imports_and_runtime_lifetime() {
    auto sliced_sizes = int_array({-1, 5, std::nullopt, 7, -1})->Slice(1, 3);
    auto other_sizes = int_array({9});
    auto sizes_result = arrow::ChunkedArray::Make({int_array({}), sliced_sizes, other_sizes}, arrow::int64());
    require(sizes_result.ok(), "could not construct sliced chunked array");
    auto sizes = std::move(sizes_result).ValueUnsafe();

    auto imported_column_result = from_arrow<i64>(sizes);
    require(imported_column_result.ok(), "Arrow column import failed");
    auto imported_column = std::move(imported_column_result).ValueUnsafe();
    const auto erased_column = imported_column.view();
    const auto typed_column = Scalar<Column<i64>>::from(erased_column);
    require(typed_column.value().size() == 4 && typed_column.value().cell(0) == 5 &&
                !typed_column.value().cell(1) && typed_column.value().cell(3) == 9,
            "Arrow column runtime returned incorrect sliced values");

    auto bids = arrow::ChunkedArray::Make({double_array({1.5, 2.5}), double_array({3.5, 4.5})},
                                          arrow::float64());
    auto asks = arrow::ChunkedArray::Make({double_array({2.0, std::nullopt, 4.0, 5.0})}, arrow::float64());
    require(bids.ok() && asks.ok(), "could not construct Arrow frame columns");
    auto schema = arrow::schema({arrow::field("size", arrow::int64(), true),
                                 arrow::field("bid", arrow::float64(), true),
                                 arrow::field("ask", arrow::float64(), true)});
    auto table = arrow::Table::Make(schema,
                                    {std::move(sizes), std::move(bids).ValueUnsafe(), std::move(asks).ValueUnsafe()},
                                    4);

    auto imported_result = from_arrow<Quotes>(table);
    require(imported_result.ok(), "Arrow frame import failed");
    auto imported = std::move(imported_result).ValueUnsafe();
    table.reset();

    const auto imported_view = imported.view();
    const auto scalar = Scalar<Frame<Quotes>>::from(imported_view);
    require(std::addressof(scalar.runtime_type()) ==
                std::addressof(arrow_details::runtime_schema_frame_scalar_runtime(
                    static_cast<const FrameType &>(frame_type(frame_schema_type<Quotes>())))),
            "Arrow frame view changed its scalar runtime");
    const auto view = scalar.value();
    require(view.size() == 4, "imported Arrow frame lost its row count");
    require(view.columns().size.cell(0) == 5 && !view.columns().size.cell(1) && view.columns().size.cell(3) == 9,
            "imported sliced Arrow column has incorrect values");
    require(view.columns().bid.cell(3) == 4.5 && !view.columns().ask.cell(1),
            "imported independently chunked columns have incorrect values");

    auto size_values = std::array<const i64 *, 2>{};
    auto size_batch = std::size_t{};
    view.columns().size.batches([&](const auto &batch) { size_values[size_batch++] = batch.values; });
    auto borrowed_result = borrow_arrow(view);
    require(borrowed_result.ok(), "borrowed Arrow frame export failed");
    auto borrowed = std::move(borrowed_result).ValueUnsafe();
    require(borrowed->column(0)->num_chunks() == 2,
            (std::string{"borrowed frame export changed source chunk count to "} +
             std::to_string(borrowed->column(0)->num_chunks()))
                .c_str());
    for (auto index = std::size_t{}; index != size_values.size(); ++index)
        require(borrowed->column(0)->chunk(static_cast<int>(index))->data()->buffers[1]->data() ==
                    reinterpret_cast<const std::uint8_t *>(size_values[index]),
                "borrowed frame export copied a source chunk buffer");

    auto copied_result = copy_to_arrow(view);
    require(copied_result.ok(), "copy export of an imported Arrow frame failed");
    auto copied = std::move(copied_result).ValueUnsafe();
    require(copied->num_rows() == 4 && copied->num_columns() == 3,
            "Arrow frame export changed the imported shape");
    const auto copied_sizes = std::static_pointer_cast<arrow::Int64Array>(copied->column(0)->chunk(0));
    require(copied_sizes->Value(0) == 5 && copied_sizes->IsNull(1),
            "Arrow frame export lost imported values or validity");

    const auto consume_frame = hg::node([](In<TS<i64>> trigger, Scalar<Frame<Quotes>> input, Out<TS<i64>> output) {
        output.set(input.value().columns().size.cell(0).value_or(-1) + *trigger);
    });
    auto graph_owner = ScalarValue<>{scalar};
    const auto graph = [&](wp<TS<i64>> trigger) { return consume_frame(trigger, std::move(graph_owner)); };
    const auto consumed = hg::run_graph(graph, std::array<i64, 1>{0});
    require(consumed.size() == 1, "HG node did not publish its Arrow-backed frame result");
    const auto consumed_value = consumed[0];
    require(consumed_value.has_value(), "HG node produced an invalid Arrow-backed frame result");
    require(consumed_value->view().value() == 5, "HG node read an incorrect Arrow-backed frame value");
}

void test_column_equality_across_arrow_chunks() {
    auto first_chunks = arrow::ChunkedArray::Make(
        {int_array({1, std::nullopt}), int_array({3, 4})}, arrow::int64());
    auto second_chunks = arrow::ChunkedArray::Make(
        {int_array({1}), int_array({std::nullopt, 3, 4})}, arrow::int64());
    require(first_chunks.ok() && second_chunks.ok(), "could not create fragmented Arrow columns");

    auto first_result = from_arrow<i64>(std::move(first_chunks).ValueUnsafe());
    auto second_result = from_arrow<i64>(std::move(second_chunks).ValueUnsafe());
    require(first_result.ok() && second_result.ok(), "could not import fragmented Arrow columns");
    auto first = std::move(first_result).ValueUnsafe();
    auto second = std::move(second_result).ValueUnsafe();
    auto native = ScalarValue<Column<i64>>::from_literal({1, NULL_VALUE, 3, 4});
    auto arrow_literal = ScalarValue<>::from_literal(first.runtime_type(), {i64{1}, NULL_VALUE, i64{3}, i64{4}});
    auto native_different = ScalarValue<Column<i64>>::from_literal({i64{1}, NULL_VALUE, i64{3}, i64{5}});

    require(&arrow_literal.runtime_type() == &first.runtime_type() && first.equals(second.view()) &&
                first.equals(native.view()) && native.equals(first.view()) &&
                arrow_literal.equals(first.view()) && first.equals(arrow_literal.view()),
            "column equality depended on Arrow chunk boundaries or storage representation");
    require(!first.equals(native_different.view()) && !native_different.equals(first.view()),
            "column equality ignored a different cell value");
}

void test_exact_arrow_frame_literal_and_native_equality() {
    auto table = arrow::Table::Make(
        arrow::schema({arrow::field("size", arrow::int64(), true), arrow::field("bid", arrow::float64(), true),
                       arrow::field("ask", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::Array>>{int_array({7, std::nullopt}), double_array({12.5, 14.5}),
                                                   double_array({13.5, 15.5})});
    auto imported_result = from_arrow<Quotes>(table);
    require(imported_result.ok(), "could not import an Arrow frame for literal runtime testing");
    auto imported = std::move(imported_result).ValueUnsafe();

    auto arrow_literal = ScalarValue<>::from_literal(
        imported.runtime_type(),
        {{"ask", {13.5, 15.5}}, {symbol{"size"}, {i64{7}, NULL_VALUE}}, {"bid", {12.5, 14.5}}});
    auto native = ScalarValue<Frame<Quotes>>::from_literal(
        {{"size", {i64{7}, NULL_VALUE}}, {"bid", {12.5, 14.5}}, {"ask", {13.5, 15.5}}});
    auto different_native = ScalarValue<Frame<Quotes>>::from_literal(
        {{"size", {i64{7}, NULL_VALUE}}, {"bid", {12.5, 14.5}}, {"ask", {13.5, 99.5}}});

    const auto arrow_scalar = arrow_literal.view();
    const auto arrow_view = Scalar<Frame<Quotes>>::from(arrow_scalar).value();
    require(&arrow_literal.runtime_type() == &imported.runtime_type() && arrow_view.size() == 2 &&
                arrow_view.columns().size.cell(1) == std::nullopt && arrow_view.columns().ask.cell(1) == 15.5,
            "Arrow frame literal did not use its exact runtime or preserve values and nulls");
    require(arrow_literal.equals(native.view()) && native.equals(arrow_literal.view()),
            "native and Arrow frame equality differed for equal values");
    require(!arrow_literal.equals(different_native.view()) && !different_native.equals(arrow_literal.view()),
            "native and Arrow frame equality ignored a different cell value");
}

void test_arrow_scalar_owners() {
    auto table = arrow::Table::Make(
        arrow::schema({arrow::field("size", arrow::int64(), true), arrow::field("bid", arrow::float64(), true),
                       arrow::field("ask", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::Array>>{int_array({17}), double_array({1.0}), double_array({2.0})});
    auto source_result = from_arrow<Quotes>(table);
    require(source_result.ok(), "could not create Arrow scalar owner test input");
    auto source = std::move(source_result).ValueUnsafe();
    const auto borrowed = source.view();
    const auto scalar = Scalar<Frame<Quotes>>::from(borrowed);
    auto erased_owner = ScalarValue<>{scalar};
    auto typed_owner = ScalarValue<Frame<Quotes>>{scalar};

    require(&erased_owner.runtime_type().type() == &typed_owner.runtime_type().type() &&
                &erased_owner.runtime_type() != &typed_owner.runtime_type(),
            "typed and erased Arrow owners did not keep distinct scalar runtimes");
    auto erased_copy = ScalarValue<>{i64{0}};
    erased_copy = erased_owner;
    require(&erased_copy.runtime_type() == &erased_owner.runtime_type(),
            "erased Arrow scalar copy did not preserve its runtime");
    table.reset();
    source = ScalarValue<>{i64{0}};
    const auto typed_view = typed_owner.view();
    require(typed_view.value().columns().size.cell(0) == 17,
            "typed native snapshot did not outlive its Arrow source owner");
    const auto erased_view = erased_owner.view();
    require(Scalar<Frame<Quotes>>::from(erased_view).value().columns().ask.cell(0) == 2.0,
            "erased Arrow scalar owner did not outlive its source owner");
    const auto erased_copy_view = erased_copy.view();
    require(Scalar<Frame<Quotes>>::from(erased_copy_view).value().columns().ask.cell(0) == 2.0,
            "copied erased Arrow scalar did not outlive its source owner");
}

void test_inherited_arrow_frame_fields() {
    auto table = arrow::Table::Make(
        arrow::schema({arrow::field("size", arrow::int64(), true), arrow::field("bid", arrow::float64(), true),
                       arrow::field("ask", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::Array>>{int_array({5, 6}), double_array({12.5, 23.0}),
                                                   double_array({std::nullopt, 21.5})});
    const auto &derived_schema = static_cast<const hg::Schema &>(frame_schema_type<InheritedArrowFrame>());
    auto imported_result = from_arrow(table, derived_schema);
    require(imported_result.ok(), "inherited Arrow frame import failed");
    auto imported = std::move(imported_result).ValueUnsafe();
    table.reset();

    const auto imported_view = imported.view();
    const auto scalar = Scalar<Frame<InheritedArrowFrame>>::from(imported_view);
    const auto view = scalar.value();
    const auto fields = hg::details::hierarchical_scalar_schema_reflection<InheritedArrowFrame>::fields(
        view.columns());
    require(view.size() == 2 && std::get<0>(fields).cell(1) == 6 && std::get<1>(fields).cell(0) == 12.5 &&
                !std::get<2>(fields).cell(0) && std::get<2>(fields).cell(1) == 21.5,
            "inherited Arrow frame read used physical rather than logical fields");

    const auto base_view = Scalar<Frame<InheritedArrowBase>>::from(scalar).value();
    require(base_view.columns().size.cell(0) == 5 && base_view.columns().bid.cell(0) == 12.5 &&
                base_view.schema().field_count() == 3 && base_view.column("ask").view<double>().cell(1) == 21.5,
            "base Arrow frame view did not inspect its retained derived column");
    auto base_borrowed_result = borrow_arrow(base_view);
    auto base_copied_result = copy_to_arrow(base_view);
    require(base_borrowed_result.ok() && base_copied_result.ok(),
            "base typed Arrow export failed to retain the derived schema");
    auto base_borrowed = std::move(base_borrowed_result).ValueUnsafe();
    auto base_copied = std::move(base_copied_result).ValueUnsafe();
    require(base_borrowed->num_columns() == 3 && base_borrowed->schema()->field(2)->name() == "ask" &&
                base_copied->num_columns() == 3 && base_copied->schema()->field(2)->name() == "ask" &&
                std::static_pointer_cast<arrow::DoubleArray>(base_copied->column(2)->chunk(0))->Value(1) == 21.5,
            "base typed Arrow export narrowed or changed the actual derived columns");

    auto borrowed_result = borrow_arrow(view);
    require(borrowed_result.ok(), "inherited Arrow frame borrowed export failed");
    auto borrowed = std::move(borrowed_result).ValueUnsafe();
    auto source_bid_values = std::array<const double *, 1>{};
    auto source_bid_batches = std::size_t{};
    std::get<1>(fields).batches([&](const auto &batch) { source_bid_values[source_bid_batches++] = batch.values; });
    require(borrowed->num_columns() == 3 && borrowed->schema()->field(1)->name() == "bid" &&
                borrowed->column(1)->chunk(0)->data()->buffers[1]->data() ==
                    reinterpret_cast<const std::uint8_t *>(source_bid_values[0]),
            "inherited Arrow borrowed export copied or reordered a logical field");

    auto copied_result = copy_to_arrow(view);
    require(copied_result.ok(), "inherited Arrow frame gather failed");
    auto copied = std::move(copied_result).ValueUnsafe();
    const auto bids = std::static_pointer_cast<arrow::DoubleArray>(copied->column(1)->chunk(0));
    const auto asks = std::static_pointer_cast<arrow::DoubleArray>(copied->column(2)->chunk(0));
    require(copied->schema()->field(0)->name() == "size" && copied->schema()->field(1)->name() == "bid" &&
                copied->schema()->field(2)->name() == "ask" &&
                bids->Value(0) == 12.5 && bids->Value(1) == 23.0 && asks->IsNull(0) && asks->Value(1) == 21.5,
            "inherited Arrow gather changed logical order, values, or nulls");
}

void test_zero_column_row_count() {
    auto table = arrow::Table::Make(arrow::schema({}),
                                    std::vector<std::shared_ptr<arrow::ChunkedArray>>{}, 3);
    auto inferred = from_arrow(table);
    require(inferred.ok(), "schema-inferred zero-column Arrow frame import failed");
    auto inferred_value = std::move(inferred).ValueUnsafe();
    const auto inferred_view = inferred_value.view();
    const auto inferred_frame = Scalar<Frame<hg::SCHEMA>>::from(inferred_view).value();
    require(inferred_frame.schema().field_count() == 0 && inferred_frame.size() == 3,
            "schema-inferred zero-column Arrow frame lost its row count");
    auto imported = from_arrow<EmptySchema>(table);
    require(imported.ok(), "zero-column Arrow frame import failed");
    auto imported_value = std::move(imported).ValueUnsafe();
    const auto imported_view = imported_value.view();
    const auto frame = Scalar<Frame<EmptySchema>>::from(imported_view).value();
    require(frame.size() == 3, "zero-column Arrow frame lost its explicit row count");
    auto exported = borrow_arrow(frame);
    require(exported.ok() && exported.ValueUnsafe()->num_rows() == 3,
            "zero-column Arrow export lost its row count");
}

void test_schema_validation() {
    const auto &schema = static_cast<const hg::Schema &>(frame_schema_type<Quotes>());
    auto wrong_name = arrow::Table::Make(
        arrow::schema({arrow::field("wrong", arrow::int64(), true), arrow::field("bid", arrow::float64(), true),
                       arrow::field("ask", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::Array>>{int_array({1}), double_array({2.0}), double_array({3.0})});
    require(!from_arrow<Quotes>(wrong_name).ok(), "Arrow import accepted a mismatched column name");

    auto wrong_type = arrow::Table::Make(
        arrow::schema({arrow::field("size", arrow::int64(), true), arrow::field("bid", arrow::float64(), true),
                       arrow::field("ask", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::Array>>{int_array({1}), double_array({2.0}), int_array({3})});
    require(!from_arrow<Quotes>(wrong_type).ok(), "Arrow import accepted a mismatched column type");
    require(!from_arrow(wrong_name, schema).ok(), "explicit-schema Arrow import accepted a mismatched name");
    require(!from_arrow(wrong_type, schema).ok(), "explicit-schema Arrow import accepted a mismatched type");

    auto wrong_order = arrow::Table::Make(
        arrow::schema({arrow::field("bid", arrow::float64(), true), arrow::field("size", arrow::int64(), true),
                       arrow::field("ask", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::Array>>{double_array({2.0}), int_array({1}), double_array({3.0})});
    require(!from_arrow(wrong_order, schema).ok(), "explicit-schema Arrow import accepted a field order mismatch");

    auto duplicate_names = arrow::Table::Make(
        arrow::schema({arrow::field("dup", arrow::int64(), true), arrow::field("dup", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::Array>>{int_array({1}), double_array({2.0})});
    require(!from_arrow(duplicate_names).ok(), "schema-inferred Arrow import accepted duplicate field names");

    auto unsupported = arrow::Table::Make(
        arrow::schema({arrow::field("label", arrow::binary(), true)}),
        std::vector<std::shared_ptr<arrow::Array>>{arrow::MakeArrayOfNull(arrow::binary(), 1).ValueOrDie()});
    require(!from_arrow(unsupported).ok(), "schema-inferred Arrow import accepted an unsupported cell type");
}

void test_arrow_frame_key_validation() {
    auto sliced_ids = int_array({-1, 10, std::nullopt, 30, -1})->Slice(1, 2);
    auto unique_ids = arrow::ChunkedArray::Make({sliced_ids, int_array({30})}, arrow::int64());
    auto unique_sequences = arrow::ChunkedArray::Make({int_array({2}), int_array({3, 1})}, arrow::int64());
    auto unique_prices = arrow::ChunkedArray::Make({double_array({10.0, 11.0, 12.0})}, arrow::float64());
    require(unique_ids.ok() && unique_sequences.ok() && unique_prices.ok(),
            "could not create independently chunked composite key columns");
    auto unique_table = arrow::Table::Make(
        arrow::schema({arrow::field("id", arrow::int64(), true), arrow::field("sequence", arrow::int64(), true),
                       arrow::field("price", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::ChunkedArray>>{std::move(unique_ids).ValueUnsafe(),
                                                          std::move(unique_sequences).ValueUnsafe(),
                                                          std::move(unique_prices).ValueUnsafe()});
    auto unique_import = from_arrow<KeyedArrowRows>(unique_table);
    require(unique_import.ok(), "Arrow import rejected unique composite keys with sliced, unequal chunks");
    const auto unique_scalar = unique_import.ValueUnsafe().view();
    const auto unique_frame = Scalar<Frame<KeyedArrowRows>>::from(unique_scalar).value();
    require(unique_frame.size() == 3 && unique_frame.columns().id.cell(0) == 10 &&
                !unique_frame.columns().id.cell(1) && unique_frame.columns().sequence.cell(2) == 1,
            "Arrow import changed composite key values or nulls across unequal chunks");

    auto ids = arrow::ChunkedArray::Make({int_array({std::nullopt}), int_array({std::nullopt})}, arrow::int64());
    auto sequences = arrow::ChunkedArray::Make({int_array({std::nullopt}), int_array({std::nullopt})}, arrow::int64());
    auto prices = arrow::ChunkedArray::Make({double_array({10.0}), double_array({11.0})}, arrow::float64());
    require(ids.ok() && sequences.ok() && prices.ok(), "could not create chunked key columns");

    auto table = arrow::Table::Make(
        arrow::schema({arrow::field("id", arrow::int64(), true), arrow::field("sequence", arrow::int64(), true),
                       arrow::field("price", arrow::float64(), true)}),
        std::vector<std::shared_ptr<arrow::ChunkedArray>>{std::move(ids).ValueUnsafe(),
                                                          std::move(sequences).ValueUnsafe(),
                                                          std::move(prices).ValueUnsafe()});
    auto static_import = from_arrow<KeyedArrowRows>(table);
    require(!static_import.ok(), "Arrow import accepted duplicate all-null composite keys across chunks");

    const auto fields = std::array{SchemaField{util::symbol{"id"}, &cpp_scalar_type<i64>()},
                                  SchemaField{util::symbol{"sequence"}, &cpp_scalar_type<i64>()},
                                  SchemaField{util::symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id", "sequence">());
    auto runtime_import = from_arrow(table, schema);
    require(!runtime_import.ok(), "runtime-schema Arrow import accepted duplicate all-null composite keys");

    const auto colliding_key = static_cast<i64>(hg::frame::details::null_key_hash);
    const auto make_collision_table = [](std::initializer_list<std::optional<i64>> id_values) {
        const auto row_count = id_values.size();
        auto ids = arrow::ChunkedArray::Make({int_array(id_values)}, arrow::int64()).ValueOrDie();
        auto sequences = arrow::ChunkedArray::Make(
            {row_count == 2 ? int_array({7, 7}) : int_array({7, 7, 7})}, arrow::int64()).ValueOrDie();
        auto prices = arrow::ChunkedArray::Make(
            {row_count == 2 ? double_array({1.0, 1.0}) : double_array({1.0, 1.0, 1.0})},
            arrow::float64()).ValueOrDie();
        return arrow::Table::Make(
            arrow::schema({arrow::field("id", arrow::int64(), true),
                           arrow::field("sequence", arrow::int64(), true),
                           arrow::field("price", arrow::float64(), true)}),
            std::vector<std::shared_ptr<arrow::ChunkedArray>>{std::move(ids), std::move(sequences),
                                                              std::move(prices)});
    };
    auto distinct_collision = from_arrow<KeyedArrowRows>(
        make_collision_table({std::optional<i64>{}, std::optional<i64>{colliding_key}}));
    require(distinct_collision.ok(), "Arrow import rejected distinct keys with colliding hashes");
    require(!from_arrow<KeyedArrowRows>(make_collision_table(
                {std::optional<i64>{}, std::optional<i64>{colliding_key}, std::optional<i64>{}})).ok(),
            "Arrow import missed a duplicate behind a distinct colliding composite key");
}

void test_arrow_temporal_columns() {
    const auto before_epoch_day = date_t{} - std::chrono::days{1};
    const auto after_epoch_day = date_t{} + std::chrono::days{20'000};
    const auto before_epoch_timestamp = date_time_t{std::chrono::microseconds{-1}};
    const auto after_epoch_timestamp = date_time_t{std::chrono::microseconds{1'704'153'600'123'456}};
    auto date_builder = arrow::Date32Builder{};
    require(date_builder.Append(0).ok() &&
                date_builder.Append(static_cast<std::int32_t>((before_epoch_day - date_t{}).count())).ok() &&
                date_builder.AppendNull().ok() &&
                date_builder.Append(static_cast<std::int32_t>((after_epoch_day - date_t{}).count())).ok() &&
                date_builder.Append(0).ok(),
            "could not build sliced Arrow date values");
    auto date_array = std::shared_ptr<arrow::Array>{};
    require(date_builder.Finish(&date_array).ok(), "could not finish Arrow date array");

    const auto timestamp_type = arrow::timestamp(arrow::TimeUnit::MICRO);
    auto timestamp_builder = arrow::TimestampBuilder{timestamp_type, arrow::default_memory_pool()};
    require(timestamp_builder.Append(0).ok() &&
                timestamp_builder.Append(before_epoch_timestamp.time_since_epoch().count()).ok() &&
                timestamp_builder.AppendNull().ok() &&
                timestamp_builder.Append(after_epoch_timestamp.time_since_epoch().count()).ok() &&
                timestamp_builder.Append(0).ok(),
            "could not build sliced Arrow timestamp values");
    auto timestamp_array = std::shared_ptr<arrow::Array>{};
    require(timestamp_builder.Finish(&timestamp_array).ok(), "could not finish Arrow timestamp array");

    auto sliced_dates = date_array->Slice(1, 3);
    auto sliced_timestamps = timestamp_array->Slice(1, 3);
    auto date_chunks = arrow::ChunkedArray::Make({sliced_dates->Slice(0, 1), sliced_dates->Slice(1, 2)},
                                                  arrow::date32());
    auto timestamp_chunks = arrow::ChunkedArray::Make({sliced_timestamps->Slice(0, 1),
                                                       sliced_timestamps->Slice(1, 2)}, timestamp_type);
    require(date_chunks.ok() && timestamp_chunks.ok(), "could not construct sliced Arrow temporal chunks");
    auto table = arrow::Table::Make(
        arrow::schema({arrow::field("day", arrow::date32(), true), arrow::field("timestamp", timestamp_type, true)}),
        std::vector<std::shared_ptr<arrow::ChunkedArray>>{std::move(date_chunks).ValueUnsafe(),
                                                          std::move(timestamp_chunks).ValueUnsafe()});
    auto imported_result = from_arrow<TemporalArrowRows>(table);
    require(imported_result.ok(), "Arrow frame import rejected date32 or timestamp[us]");
    auto imported = std::move(imported_result).ValueUnsafe();
    const auto imported_view = imported.view();
    const auto frame = Scalar<Frame<TemporalArrowRows>>::from(imported_view).value();
    require(frame.size() == 3 && frame.columns().day.cell(0) == before_epoch_day &&
                !frame.columns().day.cell(1) && frame.columns().day.cell(2) == after_epoch_day &&
                frame.columns().timestamp.cell(0) == before_epoch_timestamp &&
                !frame.columns().timestamp.cell(1) && frame.columns().timestamp.cell(2) == after_epoch_timestamp,
            "Arrow frame import changed sliced temporal values, nulls, or pre-epoch values");

    auto inferred_result = from_arrow(table);
    require(inferred_result.ok(), "schema-inferred Arrow frame import rejected temporal columns");
    auto inferred = std::move(inferred_result).ValueUnsafe();
    const auto inferred_view = inferred.view();
    const auto inferred_frame = Scalar<Frame<hg::SCHEMA>>::from(inferred_view).value();
    const auto inferred_day = inferred_frame.column("day").view<date_t>();
    const auto inferred_timestamp = inferred_frame.column("timestamp").view<date_time_t>();
    require(inferred_frame.schema().field(0).type == std::addressof(cpp_scalar_type<date_t>()) &&
                inferred_frame.schema().field(1).type == std::addressof(cpp_scalar_type<date_time_t>()) &&
                inferred_day.cell(0) == before_epoch_day && inferred_timestamp.cell(2) == after_epoch_timestamp,
            "schema-inferred Arrow frame lost temporal field types or values");

    auto borrowed_result = borrow_arrow(frame);
    auto copied_result = copy_to_arrow(frame);
    require(borrowed_result.ok() && copied_result.ok(), "Arrow temporal frame export failed");
    const auto borrowed = std::move(borrowed_result).ValueUnsafe();
    const auto copied = std::move(copied_result).ValueUnsafe();
    require(borrowed->column(0)->type()->Equals(*arrow::date32()) &&
                borrowed->column(1)->type()->Equals(*timestamp_type) &&
                copied->column(0)->type()->Equals(*arrow::date32()) &&
                copied->column(1)->type()->Equals(*timestamp_type) && borrowed->column(0)->num_chunks() == 2 &&
                borrowed->column(1)->num_chunks() == 2 && copied->column(0)->num_chunks() == 1 &&
                copied->column(1)->num_chunks() == 1,
            "Arrow temporal exports changed physical types or chunk layout");
    const auto &copied_days = static_cast<const arrow::Date32Array &>(*copied->column(0)->chunk(0));
    const auto &copied_timestamps = static_cast<const arrow::TimestampArray &>(*copied->column(1)->chunk(0));
    require(copied_days.Value(0) == -1 && copied_days.IsNull(1) && copied_days.Value(2) == 20'000 &&
                copied_timestamps.Value(0) == -1 && copied_timestamps.IsNull(1) &&
                copied_timestamps.Value(2) == after_epoch_timestamp.time_since_epoch().count(),
            "Arrow temporal exports changed pre-epoch values or validity");

    auto memory = allocator{};
    const auto typed_frame = Scalar<Frame<TemporalArrowRows>>::from(imported_view);
    auto native_snapshot = ScalarValue<Frame<TemporalArrowRows>>{typed_frame, memory};
    table.reset();
    date_array.reset();
    timestamp_array.reset();
    sliced_dates.reset();
    sliced_timestamps.reset();
    imported = ScalarValue<>{i64{0}};
    inferred = ScalarValue<>{i64{0}};
    const auto native_frame = native_snapshot.view().value();
    require(&native_snapshot.runtime_type() == &cpp_scalar_runtime_type<Frame<TemporalArrowRows>>() &&
                native_frame.columns().day.cell(0) == before_epoch_day &&
                native_frame.columns().timestamp.cell(2) == after_epoch_timestamp,
            "native temporal frame copy retained its Arrow source or changed values");
    auto native_export_result = copy_to_arrow(native_frame);
    require(native_export_result.ok(), "native temporal frame export failed after releasing its Arrow source");
    const auto native_export = std::move(native_export_result).ValueUnsafe();
    const auto &native_export_days = static_cast<const arrow::Date32Array &>(*native_export->column(0)->chunk(0));
    const auto &native_export_timestamps =
        static_cast<const arrow::TimestampArray &>(*native_export->column(1)->chunk(0));
    require(native_export_days.Value(0) == -1 && native_export_days.IsNull(1) &&
                native_export_days.Value(2) == 20'000 && native_export_timestamps.Value(0) == -1 &&
                native_export_timestamps.IsNull(1) &&
                native_export_timestamps.Value(2) == after_epoch_timestamp.time_since_epoch().count(),
            "native temporal frame export changed source values or validity");

    const auto wrong_unit = arrow::timestamp(arrow::TimeUnit::MILLI);
    auto wrong_unit_builder = arrow::TimestampBuilder{wrong_unit, arrow::default_memory_pool()};
    require(wrong_unit_builder.Append(1).ok(), "could not build timestamp[ms] input");
    auto wrong_unit_array = std::shared_ptr<arrow::Array>{};
    require(wrong_unit_builder.Finish(&wrong_unit_array).ok(), "could not finish timestamp[ms] input");
    const auto wrong_unit_result =
        from_arrow<date_time_t>(arrow::ChunkedArray::Make({wrong_unit_array}, wrong_unit).ValueOrDie());
    require(wrong_unit_result.status().IsTypeError(), "date_time_t import did not report timestamp[ms] as a type error");

    const auto zoned_type = arrow::timestamp(arrow::TimeUnit::MICRO, "UTC");
    auto zoned_builder = arrow::TimestampBuilder{zoned_type, arrow::default_memory_pool()};
    require(zoned_builder.Append(1).ok(), "could not build timezone-aware timestamp input");
    auto zoned_array = std::shared_ptr<arrow::Array>{};
    require(zoned_builder.Finish(&zoned_array).ok(), "could not finish timezone-aware timestamp input");
    const auto zoned_result =
        from_arrow<date_time_t>(arrow::ChunkedArray::Make({zoned_array}, zoned_type).ValueOrDie());
    require(zoned_result.status().IsTypeError(), "date_time_t import did not report a timezone as a type error");

    using DateRep = date_t::duration::rep;
    if constexpr (std::numeric_limits<DateRep>::digits > std::numeric_limits<std::int32_t>::digits) {
        const auto outside_date32 = static_cast<DateRep>(static_cast<std::int64_t>(
                                                              std::numeric_limits<std::int32_t>::max()) + 1);
        auto out_of_range_dates = Column<date_t>{std::vector<std::optional<date_t>>{
            date_t{std::chrono::days{outside_date32}}}};
        const auto out_of_range_result = copy_to_arrow(out_of_range_dates.view());
        require(out_of_range_result.status().IsCapacityError(),
                "Arrow date export did not report a value outside date32 range as a capacity error");
    }
}

} // namespace

int main() {
    test_arrow_batch_validity_fast_paths();
    test_arrow_first_column_runtime_registration();
    test_inferred_arrow_frame_import();
    test_arrow_default_frame_runtime();
    test_arrow_frame_scalar_formatting();
    test_arrow_string_column_import_export();
    test_arrow_symbol_column_import_export();
    test_arrow_column_runtime_literals();
    test_arrow_keyed_text_symbol_frame_import();
    test_arrow_text_all_null_and_sparse_export();
    test_exports();
    test_boolean_arrow_import_and_export();
    test_fragmented_dense_copy_and_source_mutation();
    test_computed_tsc_arrow_export_preserves_traversal_and_copy_ownership();
    test_null_only_and_empty_exports();
    test_imports_and_runtime_lifetime();
    test_column_equality_across_arrow_chunks();
    test_exact_arrow_frame_literal_and_native_equality();
    test_zero_column_row_count();
    test_schema_validation();
    test_arrow_scalar_owners();
    test_inherited_arrow_frame_fields();
    test_arrow_frame_key_validation();
    test_arrow_temporal_columns();
}
