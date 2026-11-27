#include <hg/browser/adaptor_definition.hpp>
#include <hg/browser/browser_types.hpp>
#include <hg/browser/browser_values.hpp>
#include <hg/browser/details/graph_host_wakeup.hpp>
#include <hg/browser/graph_host.hpp>
#include <hg/browser/services.hpp>
#include <hg/browser/wasm.hpp>

#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph.hpp>
#include <hg/node.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/service_feedback.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/struct/scalar_type.hpp>
#include <hg/time_series/queue_operations.hpp>
#include <hg/time_series/tick_operations.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/time_series/time_series_state.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/type/schema.hpp>

#include "provider_time_series.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace hg;
using namespace browser_test;

namespace {

struct QueueGraph {
    std::shared_ptr<const CompiledGraph> graph;
    std::shared_ptr<const browser::AdaptorDescription> input;
    std::shared_ptr<const browser::AdaptorDescription> output;
};

QueueGraph make_queue_graph(bool fail_after_capture = false) {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"integer-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"integer-output"}};
    const auto failure = node(eval = [](In<TS<i64>>) { throw std::runtime_error{"cycle failed"}; });
    {
        auto context = WiringContext{wiring};
        const auto queued = input.queue(util::symbol{"integers"}, TS<i64>::type());
        output.sink(util::symbol{"observed"}, queued);
        if (fail_after_capture) {
            (void)failure(queued);
        }
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

QueueGraph make_bytes_queue_graph() {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"bytes-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"bytes-output"}};
    {
        auto context = WiringContext{wiring};
        const auto queued = input.queue(util::symbol{"bytes"}, TS<bytes>::type());
        output.sink(util::symbol{"observed"}, queued);
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

const ResolvedHierarchicalScalarType &browser_record_base_type() {
    static const auto fields = std::array{SchemaField{util::symbol{"base"}, &int64_type()}};
    static const auto &schema = hg::schema(util::symbol{"BrowserQueueRecordBase"}, new_runtime_schema_id(), nullptr,
                                           fields);
    return hierarchical_scalar_type(schema);
}

const ResolvedHierarchicalScalarType &browser_record_derived_type() {
    static const auto fields = std::array{SchemaField{util::symbol{"extra"}, &int64_type()}};
    const auto &base = browser_record_base_type().schema();
    static const auto &schema = hg::schema(util::symbol{"BrowserQueueRecordDerived"}, new_runtime_schema_id(), &base,
                                           fields);
    return hierarchical_scalar_type(schema);
}

const ResolvedHierarchicalScalarType &browser_record_optional_type() {
    static const auto fields = std::array{SchemaField{util::symbol{"optional"}, &int64_type(), true}};
    static const auto &schema = hg::schema(util::symbol{"BrowserQueueRecordOptional"}, new_runtime_schema_id(),
                                           nullptr, fields);
    return hierarchical_scalar_type(schema);
}

QueueGraph make_record_queue_graph(const TimeSeriesType &type, QueueMode mode = QueueMode::standard) {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"record-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"record-output"}};
    {
        auto context = WiringContext{wiring};
        const auto queued = input.queue(util::symbol{"records"}, type, mode);
        output.sink(util::symbol{"observed"}, queued);
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

struct ReportGraphHostFailure {
    Out<TS<bool>> output;

    void start(EvaluationContext *context) const {
        browser::internal::graph_host_wakeup(*context)->report_failure(
            std::make_exception_ptr(std::runtime_error{"remote queue admission failed"}));
        output.set(true);
    }
};

const auto report_graph_host_failure = node<ReportGraphHostFailure>();

browser::BrowserPreparedValue browser_integer_value(browser::BrowserTypes &types, i64 value) {
    auto result = browser::BrowserPreparedValue{};
    result.category = browser::BrowserPreparedValue::Category::integer64;
    result.descriptor_id = types.describe(int64_type()).id;
    result.payload = static_cast<std::int64_t>(value);
    return result;
}

browser::BrowserPreparedValue browser_derived_record(browser::BrowserTypes &types, i64 base, i64 extra) {
    auto result = browser::BrowserPreparedValue{};
    result.category = browser::BrowserPreparedValue::Category::record;
    result.descriptor_id = types.describe(browser_record_derived_type()).id;
    auto &fields = result.payload.emplace<browser::BrowserPreparedValueItems>();
    fields.push_back(browser_integer_value(types, base));
    fields.push_back(browser_integer_value(types, extra));
    return result;
}

struct BrowserQueueWord {
    i64 amount;
};

using BrowserQueueWordType = Opaque<BrowserQueueWord>;
using BrowserProviderTuple = Tuple<i64>;
using BrowserQueueWordPair = Tuple<BrowserQueueWordType, BrowserQueueWordType>;

int browser_queue_word_constructions{};

void register_browser_queue_word() {
    static const auto registered = [] {
        auto operations = browser::BrowserScalarOperations{};
        operations.codec_id = "test.browser-queue-word";
        operations.set_describe([](const ScalarType &, browser::BrowserTypeDescriptor &descriptor,
                                   browser::BrowserTypes &) {
            descriptor.category = browser::BrowserTypeCategory::integer64;
        });
        operations.set_construct([](const ScalarRuntimeType &, const browser::BrowserPreparedValue &value,
                                     browser::BrowserValues &, allocator &memory) {
            ++browser_queue_word_constructions;
            return ScalarValue<>{ScalarValue<BrowserQueueWordType>{
                                     BrowserQueueWord{std::get<std::int64_t>(value.payload)}, memory},
                                 memory};
        });
        operations.set_view([](Scalar<> value, browser::BrowserValues &values) {
            const auto word = scalar_cast<BrowserQueueWordType>(value).value();
            const auto scalar = ScalarValue<i64>{word.amount};
            return values.retain(Scalar<>::from(scalar));
        });
        return browser::browser_scalar_dispatch().add(cpp_scalar_type<BrowserQueueWordType>(),
                                                       std::move(operations));
    }();
    if (!registered) {
        throw std::logic_error{"browser queue word codec could not be registered"};
    }
}

struct BrowserProviderTupleSource {
    Out<TS<List<BrowserProviderTuple>>> output;

    void start(EvaluationContext *) const {
        const auto tuple = ScalarValue<BrowserProviderTuple>{std::tuple{i64{97}}};
        const auto items = std::array{tuple.view()};
        output.set_value(ScalarValue<List<BrowserProviderTuple>>{items});
    }
};

QueueGraph make_provider_queue_graph() {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"provider-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"provider-output"}};
    {
        auto context = WiringContext{wiring};
        const auto queued = input.queue(util::symbol{"word"}, TS<BrowserQueueWordType>::type());
        output.sink(util::symbol{"observed"}, queued);
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

QueueGraph make_provider_pair_queue_graph() {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"provider-pair-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"provider-pair-output"}};
    {
        auto context = WiringContext{wiring};
        const auto queued = input.queue(util::symbol{"words"}, TS<BrowserQueueWordPair>::type());
        output.sink(util::symbol{"observed"}, queued);
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

QueueGraph make_time_series_list_queue_graph() {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"list-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"list-output"}};
    {
        auto context = WiringContext{wiring};
        const auto queued = input.queue(util::symbol{"list"}, TSL<TS<i64>, 3>::type());
        output.sink(util::symbol{"observed"}, queued);
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

QueueGraph make_batch_queue_graph() {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"batch-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"batch-output"}};
    {
        auto context = WiringContext{wiring};
        const auto queued = input.queue(util::symbol{"values"}, TS<List<i64>>::type(), QueueMode::batch);
        output.sink(util::symbol{"observed"}, queued);
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

QueueGraph make_nested_batch_queue_graph() {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"nested-batch-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"nested-batch-output"}};
    {
        auto context = WiringContext{wiring};
        const auto &type = TSL<TS<List<i64>>, 2>::type();
        const auto queued = input.queue(util::symbol{"values"}, type, QueueMode::batch);
        output.sink(util::symbol{"observed"}, queued);
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

QueueGraph make_provider_time_series_queue_graph() {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"provider-series-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"provider-series-output"}};
    {
        auto context = WiringContext{wiring};
        const auto queued = input.queue(util::symbol{"value"}, browser_provider_time_series_type());
        output.sink(util::symbol{"observed"}, queued);
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

struct InitialSource {
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const { output.set(context->evaluation_time().time_since_epoch().count()); }
};

struct TimerSource {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(1);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        output.set(output.value() + 1);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }
};

struct FailingTimerSource {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(0);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (output.value() == 1) {
            throw std::runtime_error{"later cycle failed"};
        }
        output.set(1);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }
};

struct RetargetReference {
    static constexpr bool uses_timed_scheduling = true;

    In<REF<TS<i64>>, passive> first;
    In<REF<TS<i64>>, passive> second;
    Out<REF<TS<i64>>> output;

    void start(EvaluationContext *context) const {
        output.copy(first);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const { output.copy(second); }
};

std::shared_ptr<const CompiledGraph> make_source_graph(const NodeTemplate &source,
                                                       browser::AdaptorDefinition &adaptor,
                                                       GraphWiring &wiring) {
    auto context = WiringContext{wiring};
    adaptor.sink(util::symbol{"observed"}, *source());
    wiring.finalize();
    return std::make_shared<CompiledGraph>(wiring);
}

auto release_frame_read_handles(const browser::BrowserFrameRead &read,
                                std::shared_ptr<browser::BrowserValues> values) {
    return util::scope_exit{[&read, values = std::move(values)]() noexcept {
        for (const auto handle : read.handles) static_cast<void>(values->release(handle));
    }};
}

i64 scalar_payload(const browser::CycleOutputs::Frame &frame, const std::shared_ptr<browser::BrowserValues> &values) {
    const auto value = frame.read(values);
    if (!value || value->value.category != browser::BrowserPreparedValue::Category::integer64) {
        throw std::logic_error{"browser frame did not decode to an integer64 value"};
    }
    auto release_read_handles = release_frame_read_handles(*value, values);
    return std::get<std::int64_t>(value->value.payload);
}

bool write_queue_value(browser::GraphHost &host, std::uint32_t port, i64 value) {
    auto input = browser::BrowserPreparedValue{};
    input.category = browser::BrowserPreparedValue::Category::integer64;
    input.descriptor_id = host.types().describe(int64_type()).id;
    input.payload = static_cast<std::int64_t>(value);
    return host.write(port, input);
}

struct BrowserScalarFields {
    i64 amount;
    i64 count;
};

} // namespace

TEST_CASE("browser scalar sets, dictionaries, and structures round trip",
          "[feature:browser][browser][types][scalar:generic]") {
    auto types = browser::BrowserTypes{};
    auto lifetime = std::make_shared<int>(1);
    auto upstream = std::make_shared<std::pmr::synchronized_pool_resource>();
    auto memory_resource = std::make_shared<browser::BrowserAllocationResource>(upstream, 1024 * 1024);
    auto values = browser::BrowserValues{lifetime, memory_resource};
    auto memory = allocator{*memory_resource};
    const auto integer64_id = types.describe(int64_type()).id;
    const auto integer64 = [&](i64 number) {
        auto value = browser::BrowserPreparedValue{};
        value.category = browser::BrowserPreparedValue::Category::integer64;
        value.descriptor_id = integer64_id;
        value.payload = static_cast<std::int64_t>(number);
        return value;
    };
    const auto round_trip = [&](const ScalarType &type, browser::BrowserPreparedValue value) {
        auto &runtime_type = resolve_default_scalar_runtime_type(type);
        auto scalar = types.construct_scalar(runtime_type, value, values, memory);
        auto handles = std::vector<browser::BrowserValueHandle>{};
        return types.view_scalar(Scalar<>::from(scalar), values, handles);
    };

    const auto &set_type = scalar_type_traits<Set<i64>>::type();
    auto set_value = browser::BrowserPreparedValue{};
    set_value.category = browser::BrowserPreparedValue::Category::set;
    set_value.descriptor_id = types.describe(set_type).id;
    set_value.payload = browser::BrowserPreparedValueItems{integer64(3), integer64(7)};
    const auto set = round_trip(set_type, std::move(set_value));
    REQUIRE(set.category == browser::BrowserPreparedValue::Category::set);
    const auto &set_items = std::get<browser::BrowserPreparedValueItems>(set.payload);
    REQUIRE(set_items.size() == 2);
    const auto first_set_item = std::get<std::int64_t>(set_items[0].payload);
    const auto second_set_item = std::get<std::int64_t>(set_items[1].payload);
    const auto has_expected_set_items = (first_set_item == 3 && second_set_item == 7) ||
                                       (first_set_item == 7 && second_set_item == 3);
    CHECK(has_expected_set_items);

    const auto &dictionary_type = scalar_type_traits<Dict<i64, i64>>::type();
    auto dictionary_value = browser::BrowserPreparedValue{};
    dictionary_value.category = browser::BrowserPreparedValue::Category::dictionary;
    dictionary_value.descriptor_id = types.describe(dictionary_type).id;
    dictionary_value.payload = browser::BrowserPreparedValueItems{integer64(4), integer64(9)};
    const auto dictionary = round_trip(dictionary_type, std::move(dictionary_value));
    REQUIRE(dictionary.category == browser::BrowserPreparedValue::Category::dictionary);
    const auto &dictionary_items = std::get<browser::BrowserPreparedValueItems>(dictionary.payload);
    REQUIRE(dictionary_items.size() == 2);
    CHECK(std::get<std::int64_t>(dictionary_items[0].payload) == 4);
    CHECK(std::get<std::int64_t>(dictionary_items[1].payload) == 9);

    const auto &structure_type = scalar_type_traits<BrowserScalarFields>::type();
    auto structure_value = browser::BrowserPreparedValue{};
    structure_value.category = browser::BrowserPreparedValue::Category::structure;
    structure_value.descriptor_id = types.describe(structure_type).id;
    structure_value.payload = browser::BrowserPreparedValueItems{integer64(11), integer64(2)};
    const auto structure = round_trip(structure_type, std::move(structure_value));
    REQUIRE(structure.category == browser::BrowserPreparedValue::Category::structure);
    const auto &fields = std::get<browser::BrowserPreparedValueItems>(structure.payload);
    REQUIRE(fields.size() == 2);
    CHECK(std::get<std::int64_t>(fields[0].payload) == 11);
    CHECK(std::get<std::int64_t>(fields[1].payload) == 2);
}

TEST_CASE("browser queue preserves derived hierarchical scalars through base typed inputs",
          "[feature:browser][browser][queue][record]") {
    const auto &base_type = browser_record_base_type();
    const auto &derived_type = browser_record_derived_type();
    const auto &input_type = time_series_value_type(base_type, TimeSeriesGuarantee::ordinary);
    const auto fixture = make_record_queue_graph(input_type);
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{700}};
    host.start(start_time);

    auto input = browser_derived_record(host.types(), 17, 23);
    REQUIRE(host.write(0, input));
    const auto result = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(result.outputs.size() == 1);
    REQUIRE(result.outputs.front()->frames().size() == 1);
    const auto observed = result.outputs.front()->frames().front().read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    CHECK(observed->value.category == browser::BrowserPreparedValue::Category::record);
    CHECK(observed->value.descriptor_id == host.types().describe(derived_type).id);
    const auto &fields = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(fields.size() == 2);
    CHECK(fields[1].category == browser::BrowserPreparedValue::Category::integer64);
    CHECK(std::get<std::int64_t>(fields[1].payload) == 23);
}

TEST_CASE("browser queue preserves derived hierarchical scalars inside scalar lists",
          "[feature:browser][browser][queue][record][nested]") {
    const auto &base_type = browser_record_base_type();
    const auto &derived_type = browser_record_derived_type();
    const auto &list_type = list_scalar_type(base_type);
    const auto &input_type = time_series_value_type(list_type, TimeSeriesGuarantee::ordinary);
    const auto fixture = make_record_queue_graph(input_type);
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{710}};
    host.start(start_time);

    auto input = browser::BrowserPreparedValue{};
    input.category = browser::BrowserPreparedValue::Category::list;
    input.descriptor_id = host.types().describe(list_type).id;
    input.payload.emplace<browser::BrowserPreparedValueItems>().push_back(
        browser_derived_record(host.types(), 31, 37));
    REQUIRE(host.write(0, input));

    const auto result = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(result.outputs.size() == 1);
    REQUIRE(result.outputs.front()->frames().size() == 1);
    const auto observed = result.outputs.front()->frames().front().read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    CHECK(observed->value.category == browser::BrowserPreparedValue::Category::list);
    const auto &items = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(items.size() == 1);
    CHECK(items.front().category == browser::BrowserPreparedValue::Category::record);
    CHECK(items.front().descriptor_id == host.types().describe(derived_type).id);
    const auto &fields = std::get<browser::BrowserPreparedValueItems>(items.front().payload);
    REQUIRE(fields.size() == 2);
    CHECK(std::get<std::int64_t>(fields[1].payload) == 37);
}

TEST_CASE("browser queue preserves missing and present optional hierarchical fields",
          "[feature:browser][scalar:hierarchical][series:value]") {
    const auto &type = browser_record_optional_type();
    const auto fixture = make_record_queue_graph(time_series_value_type(type, TimeSeriesGuarantee::ordinary));
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{715}};
    host.start(start_time);

    auto missing = browser::BrowserPreparedValue{};
    missing.category = browser::BrowserPreparedValue::Category::record;
    missing.descriptor_id = host.types().describe(type).id;
    auto absent = browser::BrowserPreparedValue{};
    absent.category = browser::BrowserPreparedValue::Category::missing;
    missing.payload.emplace<browser::BrowserPreparedValueItems>().push_back(std::move(absent));
    REQUIRE(host.write(0, missing));

    const auto observe = [&](EvaluationTime time, browser::BrowserPreparedValue::Category expected_category,
                             std::int64_t expected_value = 0) {
        const auto result = host.evaluate(time, 1);
        REQUIRE(result.outputs.size() == 1);
        const auto observed = result.outputs.front()->frames().front().read(host.values());
        REQUIRE(observed.has_value());
        auto release_read_handles = release_frame_read_handles(*observed, host.values());
        CHECK(observed->value.category == browser::BrowserPreparedValue::Category::record);
        const auto &fields = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
        REQUIRE(fields.size() == 1);
        CHECK(fields.front().category == expected_category);
        if (expected_category == browser::BrowserPreparedValue::Category::integer64) {
            CHECK(std::get<std::int64_t>(fields.front().payload) == expected_value);
        }
    };

    observe(start_time + std::chrono::microseconds{1}, browser::BrowserPreparedValue::Category::missing);

    auto present = browser::BrowserPreparedValue{};
    present.category = browser::BrowserPreparedValue::Category::record;
    present.descriptor_id = host.types().describe(type).id;
    present.payload.emplace<browser::BrowserPreparedValueItems>().push_back(browser_integer_value(host.types(), 47));
    REQUIRE(host.write(0, present));
    observe(start_time + std::chrono::microseconds{2}, browser::BrowserPreparedValue::Category::integer64, 47);
}

TEST_CASE("browser prepared records reject mismatched categories and missing required fields",
          "[feature:browser][browser][queue][record][validation]") {
    const auto &base_type = browser_record_base_type();
    const auto &derived_type = browser_record_derived_type();
    const auto fixture = make_record_queue_graph(time_series_value_type(base_type, TimeSeriesGuarantee::ordinary));
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{720}};
    host.start(start_time);

    auto wrong_category = browser_derived_record(host.types(), 1, 2);
    wrong_category.category = browser::BrowserPreparedValue::Category::list;
    CHECK_THROWS_WITH(host.write(0, wrong_category), "browser structure value does not match its type");

    auto missing_required = browser::BrowserPreparedValue{};
    missing_required.category = browser::BrowserPreparedValue::Category::record;
    missing_required.descriptor_id = host.types().describe(derived_type).id;
    auto &fields = missing_required.payload.emplace<browser::BrowserPreparedValueItems>();
    auto missing = browser::BrowserPreparedValue{};
    missing.category = browser::BrowserPreparedValue::Category::missing;
    fields.push_back(std::move(missing));
    fields.push_back(browser_integer_value(host.types(), 2));
    CHECK_THROWS_WITH(host.write(0, missing_required), "browser structure is missing a required field");

    const auto valid = browser_derived_record(host.types(), 3, 4);
    REQUIRE(host.write(0, valid));
    const auto result = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(result.outputs.size() == 1);
    REQUIRE(result.outputs.front()->frames().size() == 1);
    const auto observed = result.outputs.front()->frames().front().read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    CHECK(observed->value.descriptor_id == host.types().describe(derived_type).id);
    const auto &observed_fields = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(observed_fields.size() == 2);
    CHECK(std::get<std::int64_t>(observed_fields[0].payload) == 3);
    CHECK(std::get<std::int64_t>(observed_fields[1].payload) == 4);
}

TEST_CASE("browser graph host binds two adaptors and captures queue updates",
          "[feature:browser][browser][queue][sink]") {
    const auto fixture = make_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{100}};
    host.start(start_time);

    auto initial = host.evaluate(start_time, 0);
    CHECK(initial.cycles == 0);
    CHECK(initial.outputs.empty());
    REQUIRE(write_queue_value(host, 0, i64{41}));

    auto update = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(update.cycles == 1);
    REQUIRE(update.outputs.size() == 1);
    REQUIRE(update.outputs[0]->frames().size() == 1);
    CHECK(update.outputs[0]->frames()[0].target() == 1);
    CHECK(scalar_payload(update.outputs[0]->frames()[0], host.values()) == 41);
    CHECK(update.outputs[0]->frame_bytes() == update.outputs[0]->frames()[0].size());
}

TEST_CASE("browser provider scalar input applies through the native queue and reads a retained tick",
          "[feature:browser][browser][queue][provider][sink]") {
    register_browser_queue_word();

    const auto fixture = make_provider_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{575}};
    host.start(start_time);

    auto input = browser::BrowserPreparedValue{};
    input.category = browser::BrowserPreparedValue::Category::integer64;
    input.descriptor_id = host.types().describe(cpp_scalar_type<BrowserQueueWordType>()).id;
    input.payload = std::int64_t{83};
    REQUIRE(host.write(0, input));

    auto update = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(update.cycles == 1);
    REQUIRE(update.outputs.size() == 1);
    REQUIRE(update.outputs[0]->frames().size() == 1);
    const auto observed = update.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.category == browser::BrowserPreparedValue::Category::handle);
    CHECK(scalar_cast<i64>(host.values()->get(std::get<browser::BrowserValueHandle>(observed->value.payload))).value() ==
          83);
}

TEST_CASE("browser provider queue literals apply through the native provider grammar and retained tick reader",
          "[feature:browser][browser][queue][provider][sink]") {
    register_browser_provider_time_series_operations();
    const auto fixture = make_provider_time_series_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{585}};
    host.start(start_time);

    auto input = browser::BrowserPreparedValue{};
    input.category = browser::BrowserPreparedValue::Category::integer64;
    input.descriptor_id = host.types().describe(browser_provider_time_series_type()).id;
    input.payload = std::int64_t{89};
    REQUIRE(host.write(0, input));

    const auto update = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(update.cycles == 1);
    REQUIRE(update.outputs.size() == 1);
    REQUIRE(update.outputs[0]->frames().size() == 1);
    const auto observed = update.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.category == browser::BrowserPreparedValue::Category::handle);
    CHECK(scalar_cast<i64>(host.values()->get(std::get<browser::BrowserValueHandle>(observed->value.payload))).value() ==
          89);
}

TEST_CASE("browser constructs provider scalars once inside an ordinary composite literal",
          "[feature:browser][browser][queue][provider][scalar:tuple]") {
    register_browser_queue_word();
    const auto fixture = make_provider_pair_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{590}};
    host.start(start_time);

    browser_queue_word_constructions = 0;
    auto first = browser::BrowserPreparedValue{};
    first.category = browser::BrowserPreparedValue::Category::integer64;
    first.descriptor_id = host.types().describe(cpp_scalar_type<BrowserQueueWordType>()).id;
    first.payload = std::int64_t{13};
    auto second = first;
    second.payload = std::int64_t{21};
    auto input = browser::BrowserPreparedValue{};
    input.category = browser::BrowserPreparedValue::Category::tuple;
    input.descriptor_id = host.types().describe(cpp_scalar_type<BrowserQueueWordPair>()).id;
    input.payload = browser::BrowserPreparedValueItems{first, second};
    REQUIRE(host.write(0, input));
    CHECK(browser_queue_word_constructions == 2);

    const auto update = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(update.outputs.size() == 1);
    const auto observed = update.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.category == browser::BrowserPreparedValue::Category::tuple);
    const auto &items = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(items.size() == 2);
    CHECK(scalar_cast<i64>(host.values()->get(std::get<browser::BrowserValueHandle>(items[0].payload))).value() == 13);
    CHECK(scalar_cast<i64>(host.values()->get(std::get<browser::BrowserValueHandle>(items[1].payload))).value() == 21);
}

TEST_CASE("browser batch queue constructs its scalar item type",
          "[feature:browser][browser][queue][mode:batch]") {
    const auto fixture = make_batch_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{600}};
    host.start(start_time);

    auto input = browser::BrowserPreparedValue{};
    input.category = browser::BrowserPreparedValue::Category::integer64;
    input.descriptor_id = host.types().describe(int64_type()).id;
    input.payload = std::int64_t{34};
    REQUIRE(host.write(0, input));

    const auto result = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(result.outputs.size() == 1);
    const auto observed = result.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.category == browser::BrowserPreparedValue::Category::list);
    const auto &items = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(items.size() == 1);
    CHECK(items[0].category == browser::BrowserPreparedValue::Category::integer64);
    CHECK(std::get<std::int64_t>(items[0].payload) == 34);
}

TEST_CASE("browser nested batch queue describes and constructs original runtime types",
          "[feature:browser][browser][queue][mode:batch][nested]") {
    const auto fixture = make_nested_batch_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{625}};
    host.start(start_time);

    const auto &type = TSL<TS<List<i64>>, 2>::type();
    const auto ports = host.ports();
    const auto queue = std::ranges::find_if(ports, [](const auto &port) {
        return port.direction == browser::PortDirection::queue;
    });
    REQUIRE(queue != ports.end());
    const auto &batch = host.types().descriptor(queue->type_id);
    REQUIRE(batch.category == browser::BrowserTypeCategory::time_series_list);
    REQUIRE(batch.children.size() == 1);
    const auto &batch_leaf = host.types().descriptor(batch.children.front());
    REQUIRE(batch_leaf.category == browser::BrowserTypeCategory::time_series);
    REQUIRE(batch_leaf.children.size() == 1);
    CHECK(host.types().descriptor(batch_leaf.children.front()).category ==
          browser::BrowserTypeCategory::integer64);
    CHECK(&host.types().type(queue->type_id) == &type);

    const auto &ordinary = host.types().describe(type);
    REQUIRE(ordinary.id != queue->type_id);
    const auto &ordinary_leaf = host.types().descriptor(ordinary.children.front());
    REQUIRE(ordinary_leaf.category == browser::BrowserTypeCategory::time_series);
    CHECK(host.types().descriptor(ordinary_leaf.children.front()).category == browser::BrowserTypeCategory::list);

    auto input = browser::BrowserPreparedValue{};
    input.category = browser::BrowserPreparedValue::Category::time_series_list;
    input.descriptor_id = queue->type_id;
    input.payload.emplace<browser::BrowserPreparedValueEntries>().push_back(
        {browser::BrowserPreparedValueEntry::Operation::tick, 1, {}, browser_integer_value(host.types(), 34)});
    REQUIRE(host.write(queue->id, input));

    auto second_input = browser::BrowserPreparedValue{};
    second_input.category = browser::BrowserPreparedValue::Category::time_series_list;
    second_input.descriptor_id = queue->type_id;
    second_input.payload.emplace<browser::BrowserPreparedValueEntries>().push_back(
        {browser::BrowserPreparedValueEntry::Operation::tick, 1, {}, browser_integer_value(host.types(), 35)});
    REQUIRE(host.write(queue->id, second_input));

    const auto result = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(result.outputs.size() == 1);
    REQUIRE(result.outputs[0]->frames().size() == 1);
    const auto observed = result.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.category == browser::BrowserPreparedValue::Category::time_series_list);
    const auto &entries = std::get<browser::BrowserPreparedValueEntries>(observed->value.payload);
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].index == 1);
    REQUIRE(entries[0].value.category == browser::BrowserPreparedValue::Category::list);
    const auto &items = std::get<browser::BrowserPreparedValueItems>(entries[0].value.payload);
    REQUIRE(items.size() == 2);
    CHECK(std::get<std::int64_t>(items[0].payload) == 34);
    CHECK(std::get<std::int64_t>(items[1].payload) == 35);
}

TEST_CASE("browser batch queue preserves a typed hierarchical source scalar",
          "[feature:browser][browser][queue][mode:batch][record]") {
    const auto &base_type = browser_record_base_type();
    const auto &derived_type = browser_record_derived_type();
    const auto &list_type = list_scalar_type(base_type);
    const auto &input_type = time_series_value_type(list_type, TimeSeriesGuarantee::ordinary);
    const auto fixture = make_record_queue_graph(input_type, QueueMode::batch);
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{630}};
    host.start(start_time);

    const auto input = browser_derived_record(host.types(), 31, 37);
    REQUIRE(host.write(0, input));

    const auto result = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(result.outputs.size() == 1);
    const auto observed = result.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.category == browser::BrowserPreparedValue::Category::list);
    const auto &items = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(items.size() == 1);
    CHECK(items[0].category == browser::BrowserPreparedValue::Category::record);
    CHECK(items[0].descriptor_id == host.types().describe(derived_type).id);
    const auto &fields = std::get<browser::BrowserPreparedValueItems>(items[0].payload);
    REQUIRE(fields.size() == 2);
    CHECK(std::get<std::int64_t>(fields[1].payload) == 37);
}

TEST_CASE("browser composite scalar provider controls nested tick materialization",
          "[feature:browser][browser][types][provider][sink][nested]") {
    auto operations = browser::BrowserScalarOperations{};
    operations.codec_id = "test.browser-provider-tuple";
    REQUIRE(operations.set_describe([](const ScalarType &, browser::BrowserTypeDescriptor &descriptor,
                                       browser::BrowserTypes &) {
        descriptor.category = browser::BrowserTypeCategory::tuple;
    }));
    REQUIRE(operations.set_view([](Scalar<> value, browser::BrowserValues &values) {
        const auto tuple = scalar_cast<BrowserProviderTuple>(value);
        const auto scalar = tuple.get<0>();
        return values.retain(Scalar<>::from(scalar));
    }));
    REQUIRE(browser::browser_scalar_dispatch().add(cpp_scalar_type<BrowserProviderTuple>(), std::move(operations)));

    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"ui"}, util::symbol{"tuple-provider"}};
    auto source = node<BrowserProviderTupleSource>();
    std::shared_ptr<const browser::AdaptorDescription> description;
    std::shared_ptr<const CompiledGraph> graph;
    {
        auto context = WiringContext{wiring};
        adaptor.sink(util::symbol{"tuple"}, source());
    }
    wiring.finalize();
    graph = std::make_shared<CompiledGraph>(wiring);
    description = adaptor.freeze(wiring);

    auto host = browser::GraphHost{graph, {description}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{600}};
    host.start(start_time);
    auto startup = host.evaluate(start_time, 0);
    REQUIRE(startup.outputs.size() == 1);
    const auto observed = startup.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.category == browser::BrowserPreparedValue::Category::list);
    const auto &items = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(items.size() == 1);
    REQUIRE(items[0].category == browser::BrowserPreparedValue::Category::handle);
    CHECK(scalar_cast<i64>(host.values()->get(std::get<browser::BrowserValueHandle>(items[0].payload))).value() == 97);
}

TEST_CASE("browser queue converts root invalidation to a native tick",
          "[feature:browser][browser][queue][transition:invalidation]") {
    const auto fixture = make_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{625}};
    host.start(start_time);
    REQUIRE(write_queue_value(host, 0, i64{11}));
    REQUIRE(host.evaluate(start_time + std::chrono::microseconds{1}, 1).outputs.size() == 1);

    auto invalid = browser::BrowserPreparedValue{};
    invalid.category = browser::BrowserPreparedValue::Category::null_value;
    REQUIRE(host.write(0, invalid));
    const auto update = host.evaluate(start_time + std::chrono::microseconds{2}, 1);
    REQUIRE(update.outputs.size() == 1);
    REQUIRE(update.outputs[0]->frames().size() == 1);
    CHECK_FALSE(update.outputs[0]->frames()[0].read(host.values()).has_value());
}

TEST_CASE("browser queue converts nested collection invalidation to a native tick",
          "[feature:browser][browser][queue][series:fixed-tsl][transition:invalidation]") {
    const auto fixture = make_time_series_list_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{650}};
    host.start(start_time);

    auto valid = browser::BrowserPreparedValue{};
    valid.category = browser::BrowserPreparedValue::Category::integer64;
    valid.descriptor_id = host.types().describe(int64_type()).id;
    valid.payload = std::int64_t{5};
    auto other_valid = browser::BrowserPreparedValue{};
    other_valid.category = browser::BrowserPreparedValue::Category::integer64;
    other_valid.descriptor_id = host.types().describe(int64_type()).id;
    other_valid.payload = std::int64_t{7};
    auto initial = browser::BrowserPreparedValue{};
    initial.category = browser::BrowserPreparedValue::Category::time_series_list;
    initial.descriptor_id = host.types().describe(TSL<TS<i64>, 3>::type()).id;
    auto &initial_entries = initial.payload.emplace<browser::BrowserPreparedValueEntries>();
    initial_entries.push_back(
        {browser::BrowserPreparedValueEntry::Operation::tick, 0, {}, std::move(other_valid)});
    initial_entries.push_back({browser::BrowserPreparedValueEntry::Operation::tick, 1, {}, std::move(valid)});
    REQUIRE(host.write(0, initial));
    REQUIRE(host.evaluate(start_time + std::chrono::microseconds{1}, 1).outputs.size() == 1);

    auto invalid = browser::BrowserPreparedValue{};
    invalid.category = browser::BrowserPreparedValue::Category::null_value;
    auto update = browser::BrowserPreparedValue{};
    update.category = browser::BrowserPreparedValue::Category::time_series_list;
    update.descriptor_id = host.types().describe(TSL<TS<i64>, 3>::type()).id;
    update.payload.emplace<browser::BrowserPreparedValueEntries>().push_back(
        {browser::BrowserPreparedValueEntry::Operation::tick, 1, {}, std::move(invalid)});
    REQUIRE(host.write(0, update));

    const auto result = host.evaluate(start_time + std::chrono::microseconds{2}, 1);
    REQUIRE(result.outputs.size() == 1);
    REQUIRE(result.outputs[0]->frames().size() == 1);
    const auto observed = result.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.category == browser::BrowserPreparedValue::Category::time_series_list);
    const auto &entries = std::get<browser::BrowserPreparedValueEntries>(observed->value.payload);
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].index == 1);
    CHECK(entries[0].value.category == browser::BrowserPreparedValue::Category::null_value);
}

TEST_CASE("browser sink samples a value published during graph startup",
          "[feature:browser][browser][sink][startup]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"ui"}, util::symbol{"counter"}};
    auto description = std::shared_ptr<const browser::AdaptorDescription>{};
    auto source = node<InitialSource>();
    std::shared_ptr<const CompiledGraph> graph;
    {
        auto context = WiringContext{wiring};
        adaptor.sink(util::symbol{"initial"}, source());
    }
    wiring.finalize();
    graph = std::make_shared<CompiledGraph>(wiring);
    description = adaptor.freeze(wiring);

    auto host = browser::GraphHost{graph, {description}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{123}};
    host.start(start_time);
    const auto startup = host.evaluate(start_time, 0);

    REQUIRE(startup.outputs.size() == 1);
    REQUIRE(startup.outputs[0]->frames().size() == 1);
    CHECK(scalar_payload(startup.outputs[0]->frames()[0], host.values()) == 123);
}

TEST_CASE("browser sink samples dereferenced values after a reference retarget",
          "[feature:browser][browser][sink][reference]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"ui"}, util::symbol{"reference"}};
    const auto first = node([](Out<TS<i64>> output) { output.set(14); });
    const auto second = node([](Out<TS<i64>> output) { output.set(29); });
    const auto retarget = node<RetargetReference>();
    std::shared_ptr<const browser::AdaptorDescription> description;
    std::shared_ptr<const CompiledGraph> graph;
    {
        auto context = WiringContext{wiring};
        const auto output = retarget(first().as<REF<TS<i64>>>(), second().as<REF<TS<i64>>>());
        adaptor.sink(util::symbol{"current"}, output);
    }
    wiring.finalize();
    graph = std::make_shared<CompiledGraph>(wiring);
    description = adaptor.freeze(wiring);

    auto host = browser::GraphHost{graph, {description}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{150}};
    host.start(start_time);
    const auto initial = host.evaluate(start_time, 0);
    REQUIRE(initial.outputs.size() == 1);
    CHECK(scalar_payload(initial.outputs[0]->frames()[0], host.values()) == 14);

    const auto retargeted = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(retargeted.outputs.size() == 1);
    CHECK(scalar_payload(retargeted.outputs[0]->frames()[0], host.values()) == 29);
}

TEST_CASE("browser graph host detaches queue handles and retains cycle outputs through disposal",
          "[feature:browser][browser][queue][lifecycle]") {
    const auto fixture = make_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{200}};
    host.start(start_time);
    REQUIRE(write_queue_value(host, 0, i64{29}));
    auto result = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(result.outputs.size() == 1);
    auto retained = result.outputs.front();
    auto values = host.values();
    REQUIRE(values != nullptr);
    const auto retained_capacity = values->retained_capacity();

    host.stop();
    CHECK_FALSE(write_queue_value(host, 0, i64{31}));
    host.dispose();

    REQUIRE(retained->frames().size() == 1);
    CHECK(scalar_payload(retained->frames()[0], values) == 29);
    CHECK(values->retained_capacity() > 0);
    retained.reset();
    result.outputs.clear();
    CHECK(values->retained_capacity() < retained_capacity);
}

TEST_CASE("browser graph host discards staged cycle outputs when a cycle fails",
          "[feature:browser][browser][cycle_outputs][failure]") {
    const auto fixture = make_queue_graph(true);
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{300}};
    host.start(start_time);
    REQUIRE(write_queue_value(host, 0, i64{7}));

    CHECK_THROWS_WITH(host.evaluate(start_time + std::chrono::microseconds{1}, 1), "cycle failed");
    CHECK_FALSE(host.running());
    CHECK_FALSE(write_queue_value(host, 0, i64{8}));
}

TEST_CASE("browser graph host respects timer deadlines and cycle budgets",
          "[feature:browser][browser][timer][evaluate]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"ui"}, util::symbol{"clock"}};
    auto source = node<TimerSource>();
    std::shared_ptr<const browser::AdaptorDescription> description;
    std::shared_ptr<const CompiledGraph> graph;
    {
        auto context = WiringContext{wiring};
        adaptor.sink(util::symbol{"ticks"}, source());
    }
    wiring.finalize();
    graph = std::make_shared<CompiledGraph>(wiring);
    description = adaptor.freeze(wiring);

    auto host = browser::GraphHost{graph, {description}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{400}};
    host.start(start_time);
    auto startup = host.evaluate(start_time, 0);
    REQUIRE(startup.outputs.size() == 1);

    const auto now = start_time + std::chrono::microseconds{5};
    auto first = host.evaluate(now, 1);
    CHECK(first.cycles == 1);
    REQUIRE(first.outputs.size() == 1);
    REQUIRE(first.next_deadline.has_value());
    CHECK(*first.next_deadline <= now);

    auto second = host.evaluate(now, 1);
    CHECK(second.cycles == 1);
    REQUIRE(second.outputs.size() == 1);
}

TEST_CASE("browser evaluate pauses at the configured retained cycle outputs limit",
          "[feature:browser][browser][cycle_outputs][pressure]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"ui"}, util::symbol{"clock"}};
    auto source = node<TimerSource>();
    std::shared_ptr<const browser::AdaptorDescription> description;
    std::shared_ptr<const CompiledGraph> graph;
    {
        auto context = WiringContext{wiring};
        adaptor.sink(util::symbol{"ticks"}, source());
    }
    wiring.finalize();
    graph = std::make_shared<CompiledGraph>(wiring);
    description = adaptor.freeze(wiring);

    auto limits = browser::BrowserLimits{};
    limits.max_unreleased_cycles = 1;
    auto host = browser::GraphHost{graph, {description}, limits};
    const auto start_time = EvaluationTime{std::chrono::microseconds{425}};
    host.start(start_time);

    auto paused = host.evaluate(start_time, 0);
    REQUIRE(paused.outputs.size() == 1);
    CHECK(paused.cycles == 0);
    CHECK(paused.output_pressure);
    CHECK_FALSE(paused.next_deadline.has_value());

    paused.outputs.clear();
    auto resumed = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    CHECK(resumed.cycles == 1);
    REQUIRE(resumed.outputs.size() == 1);
    CHECK(resumed.output_pressure);
}

TEST_CASE("browser evaluate preserves cycle outputs order across multiple successful cycles",
          "[feature:browser][browser][cycle_outputs][evaluate]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"ui"}, util::symbol{"clock"}};
    auto source = node<TimerSource>();
    std::shared_ptr<const browser::AdaptorDescription> description;
    std::shared_ptr<const CompiledGraph> graph;
    {
        auto context = WiringContext{wiring};
        adaptor.sink(util::symbol{"ticks"}, source());
    }
    wiring.finalize();
    graph = std::make_shared<CompiledGraph>(wiring);
    description = adaptor.freeze(wiring);

    auto host = browser::GraphHost{graph, {description}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{450}};
    host.start(start_time);
    REQUIRE(host.evaluate(start_time, 0).outputs.size() == 1);

    const auto now = start_time + std::chrono::microseconds{2};
    const auto result = host.evaluate(now, 2);
    REQUIRE(result.cycles == 2);
    REQUIRE(result.outputs.size() == 2);
    CHECK(scalar_payload(result.outputs[0]->frames()[0], host.values()) == 2);
    CHECK(scalar_payload(result.outputs[1]->frames()[0], host.values()) == 3);
}

TEST_CASE("browser host drains successful cycle outputs after a later cycle fails",
          "[feature:browser][browser][cycle_outputs][failure]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"ui"}, util::symbol{"clock"}};
    auto source = node<FailingTimerSource>();
    std::shared_ptr<const browser::AdaptorDescription> description;
    std::shared_ptr<const CompiledGraph> graph;
    {
        auto context = WiringContext{wiring};
        adaptor.sink(util::symbol{"ticks"}, source());
    }
    wiring.finalize();
    graph = std::make_shared<CompiledGraph>(wiring);
    description = adaptor.freeze(wiring);

    auto host = browser::GraphHost{graph, {description}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{475}};
    host.start(start_time);
    REQUIRE(host.evaluate(start_time, 0).outputs.size() == 1);

    CHECK_THROWS_WITH(host.evaluate(start_time + std::chrono::microseconds{2}, 2), "later cycle failed");
    CHECK_FALSE(host.running());
    const auto completed = host.drain_outputs();
    REQUIRE(completed.size() == 1);
    CHECK(scalar_payload(completed[0]->frames()[0], host.values()) == 1);
}

TEST_CASE("browser graph host reports pending queue work after a zero cycle budget",
          "[feature:browser][browser][queue][evaluate]") {
    const auto fixture = make_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{500}};
    host.start(start_time);
    REQUIRE(write_queue_value(host, 0, i64{17}));

    const auto deferred = host.evaluate(start_time, 0);
    CHECK(deferred.cycles == 0);
    REQUIRE(deferred.next_deadline.has_value());
    CHECK(*deferred.next_deadline == start_time + std::chrono::microseconds{1});
    const auto consumed = host.evaluate(*deferred.next_deadline, 1);
    CHECK(consumed.cycles == 1);
    REQUIRE(consumed.outputs.size() == 1);
}

TEST_CASE("browser graph host stop before start is terminal", "[feature:browser][browser][lifecycle]") {
    const auto fixture = make_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};

    host.stop();

    CHECK_FALSE(host.running());
    CHECK_THROWS_AS(host.start(EvaluationTime{std::chrono::microseconds{510}}), std::logic_error);
}

TEST_CASE("browser graph wakeup preserves the first failure and closes callbacks",
          "[feature:browser][browser][lifecycle][failure]") {
    auto wakeup = browser::internal::GraphHostWakeup{};
    auto wakeups = 0;
    wakeup.set_callback([&] { ++wakeups; });

    wakeup.report_failure(std::make_exception_ptr(std::runtime_error{"first failure"}));
    wakeup.report_failure(std::make_exception_ptr(std::runtime_error{"second failure"}));
    CHECK(wakeups == 2);
    const auto failure = wakeup.take_failure();
    REQUIRE(failure != nullptr);
    try {
        std::rethrow_exception(failure);
    } catch (const std::runtime_error &error) {
        CHECK(error.what() == std::string{"first failure"});
    }
    CHECK(wakeup.take_failure() == nullptr);

    wakeup.close();
    wakeup.notify();
    wakeup.report_failure(std::make_exception_ptr(std::runtime_error{"closed failure"}));
    CHECK(wakeups == 2);
    CHECK_THROWS_AS(wakeup.set_callback([] {}), std::logic_error);
}

TEST_CASE("browser graph host fails evaluation after an asynchronous queue failure",
          "[feature:browser][browser][failure][evaluate]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"failure"}};
    {
        auto context = WiringContext{wiring};
        adaptor.sink(util::symbol{"failed"}, report_graph_host_failure());
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    auto description = adaptor.freeze(wiring);
    auto host = browser::GraphHost{graph, {description}};
    auto wakeups = 0;
    host.set_wakeup_callback([&] { ++wakeups; });
    const auto start_time = EvaluationTime{std::chrono::microseconds{515}};
    host.start(start_time);
    CHECK(wakeups == 1);

    CHECK_THROWS_WITH(host.evaluate(start_time + std::chrono::microseconds{1}, 1),
                      "remote queue admission failed");
    CHECK_FALSE(host.running());
}

TEST_CASE("browser adaptor descriptions reject duplicate identities and port IDs",
          "[feature:browser][browser][description]") {
    auto wiring = GraphWiring{};
    auto first = browser::AdaptorDefinition{util::symbol{"same"}, util::symbol{"contract"}};
    auto second = browser::AdaptorDefinition{util::symbol{"same"}, util::symbol{"contract"}};
    auto source = node<InitialSource>();
    {
        auto context = WiringContext{wiring};
        first.sink(util::symbol{"first"}, source());
        second.sink(util::symbol{"second"}, source());
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    const auto first_description = first.freeze(wiring, 0);
    const auto second_description = second.freeze(wiring, 0);

    CHECK_THROWS_AS((browser::GraphHost{graph, {first_description, second_description}}), std::invalid_argument);
}

TEST_CASE("browser adaptor descriptions reserve the tombstone port ID",
          "[feature:browser][browser][description]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"ui"}, util::symbol{"ports"}};
    const auto source = node<InitialSource>();
    {
        auto context = WiringContext{wiring};
        adaptor.sink(util::symbol{"first"}, source());
        adaptor.sink(util::symbol{"second"}, source());
    }
    wiring.finalize();
    const auto graph = std::make_shared<CompiledGraph>(wiring);
    const auto tombstone = std::numeric_limits<std::uint32_t>::max();

    CHECK_THROWS_AS(adaptor.freeze(wiring, tombstone), std::length_error);
    CHECK_THROWS_AS(adaptor.freeze(wiring, tombstone - 1), std::length_error);

    auto invalid = std::make_shared<browser::AdaptorDescription>(
        util::symbol{"manual"}, util::symbol{"manual-contract"}, std::nullopt,
        std::vector<browser::PortDescription>{{.id = tombstone,
                                               .slot = 0,
                                               .name = "invalid",
                                               .direction = browser::PortDirection::queue,
                                               .mode = QueueMode::standard,
                                               .type = &TS<i64>::type()}});
    CHECK_THROWS_AS((browser::GraphHost{graph, {invalid}}), std::invalid_argument);
}

TEST_CASE("browser sink definition rejects nested references", "[feature:browser][browser][sink][reference]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"ui"}, util::symbol{"nested-reference"}};
    const auto source = node([](Out<TSD<i64, REF<TS<i64>>>>) {});
    auto context = WiringContext{wiring};

    CHECK_THROWS_AS(adaptor.sink(util::symbol{"nested"}, source()), std::invalid_argument);
}

TEST_CASE("browser adaptor permits one queue and one sink with the same port name",
          "[feature:browser][browser][description]") {
    auto wiring = GraphWiring{};
    auto adaptor = browser::AdaptorDefinition{util::symbol{"service"}, util::symbol{"service"}};
    auto source = node<InitialSource>();
    WiringContext context{wiring};
    static_cast<void>(adaptor.queue(util::symbol{"result"}, TS<i64>::type()));
    adaptor.sink(util::symbol{"result"}, source());
    wiring.finalize();
    const auto description = adaptor.freeze(wiring);
    REQUIRE(description->ports().size() == 2);
    CHECK(description->port(0).name == "result");
    CHECK(description->port(1).name == "result");
}

TEST_CASE("browser service adaptors compile for every service category",
          "[feature:browser][feature:service][integration]") {
    auto echo = service<auto(TS<i64>)->TS<i64>>{"browser_echo", {"result"}};
    auto subscription = subscription_service<auto(TS<i64, TimeSeriesGuarantee::final>)->TS<i64>>{
        "browser_subscription", {"key"}};
    auto reference = reference_service<auto()->TS<i64>>{"browser_reference"};
    auto outputless = service<auto(TS<i64>)->void>{"browser_outputless", {"value"}};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(echo, browser::implementation(echo));
    catalogue.register_impl(subscription, browser::implementation(subscription));
    catalogue.register_impl(reference, browser::implementation(reference));
    catalogue.register_impl(outputless, browser::implementation(outputless));
    auto application = graph([&] {
        static_cast<void>(browser::client(echo));
        static_cast<void>(browser::client(subscription));
        static_cast<void>(browser::client(reference));
        static_cast<void>(browser::client(outputless));
    });

    browser::register_graph("browser-service-categories", application, catalogue);
    browser::register_graph("browser-service-categories-recompiled", application, catalogue);
    auto first = browser::make_graph_host("browser-service-categories");
    auto second = browser::make_graph_host("browser-service-categories");
    auto recompiled = browser::make_graph_host("browser-service-categories-recompiled");
    REQUIRE(first->adaptors().size() == 8);
    REQUIRE(second->adaptors().size() == 8);
    REQUIRE(recompiled->adaptors().size() == 8);
    CHECK(std::ranges::count_if(first->adaptors(), [](const auto &adaptor) {
              return adaptor.role == "client";
          }) == 4);
    CHECK(std::ranges::count_if(first->adaptors(), [](const auto &adaptor) {
              return adaptor.role == "implementation";
          }) == 4);
    const auto same_ports = first->ports();
    REQUIRE(same_ports.size() == second->ports().size());
    CHECK(std::ranges::equal(same_ports, second->ports(), {}, &browser::BrowserPortDescription::id,
                             &browser::BrowserPortDescription::id));
    CHECK(std::ranges::equal(same_ports, recompiled->ports(), {}, &browser::BrowserPortDescription::id,
                             &browser::BrowserPortDescription::id));
}

TEST_CASE("browser generic service adaptors retain resolved and scalar instance metadata",
          "[feature:browser][feature:service][declaration:generic]") {
    using namespace hg::literals;
    using VALUE = ScalarVariable<"BROWSER_VALUE">;
    using ROUTE = ScalarVariable<"BROWSER_ROUTE">;
    auto route = service<VALUE, ROUTE, auto(TS<VALUE>, ROUTE)->TS<VALUE>>{"browser_generic", {"value", "route"}};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(route, browser::implementation(route));
    auto application = graph([&] {
        static_cast<void>(browser::client(route[type<i64>], "route"_n = "integers"));
        static_cast<void>(browser::client(route[type<float>], "route"_n = "floats"));
    });

    browser::register_graph("browser-generic-service", application, catalogue);
    const auto host = browser::make_graph_host("browser-generic-service");
    const auto adaptors = host->adaptors();
    REQUIRE(adaptors.size() == 4);
    CHECK(std::ranges::count_if(adaptors, [](const auto &adaptor) {
              return adaptor.role == "client";
          }) == 2);
    CHECK(std::ranges::count_if(adaptors, [](const auto &adaptor) {
              return adaptor.role == "implementation";
          }) == 2);
    CHECK(std::ranges::count_if(adaptors, [](const auto &adaptor) {
              return adaptor.arguments.size() == 1 && adaptor.arguments.front().name == "route";
          }) == 4);

    const auto ports = host->ports();
    const auto check_series_leaf = [&](const browser::BrowserPortDescription &port,
                                       browser::BrowserTypeCategory expected) {
        const auto &series = host->types().descriptor(port.type_id);
        REQUIRE(series.category == browser::BrowserTypeCategory::time_series);
        REQUIRE(series.children.size() == 1);
        CHECK(host->types().descriptor(series.children.front()).category == expected);
    };
    for (const auto &[route_value, expected] :
         std::array{std::pair{std::string{"integers"}, browser::BrowserTypeCategory::integer64},
                    std::pair{std::string{"floats"}, browser::BrowserTypeCategory::float32}}) {
        const auto client = std::ranges::find_if(adaptors, [&](const auto &adaptor) {
            return adaptor.role == "client" && adaptor.arguments.size() == 1 &&
                   scalar_cast<string>(adaptor.arguments.front().value).value() == route_value;
        });
        REQUIRE(client != adaptors.end());
        const auto input = std::ranges::find_if(ports, [&](const auto &port) {
            return port.adaptor_key == client->key && port.name == "value" &&
                   port.direction == browser::PortDirection::queue;
        });
        const auto output = std::ranges::find_if(ports, [&](const auto &port) {
            return port.adaptor_key == client->key && port.name == "result" &&
                   port.direction == browser::PortDirection::sink;
        });
        REQUIRE(input != ports.end());
        REQUIRE(output != ports.end());
        check_series_leaf(*input, expected);
        check_series_leaf(*output, expected);

        const auto implementation = std::ranges::find_if(adaptors, [&](const auto &adaptor) {
            return adaptor.role == "implementation" && adaptor.arguments.size() == 1 &&
                   scalar_cast<string>(adaptor.arguments.front().value).value() == route_value;
        });
        REQUIRE(implementation != adaptors.end());
        const auto request = std::ranges::find_if(ports, [&](const auto &port) {
            return port.adaptor_key == implementation->key && port.name == "value" &&
                   port.direction == browser::PortDirection::sink;
        });
        const auto reply = std::ranges::find_if(ports, [&](const auto &port) {
            return port.adaptor_key == implementation->key && port.name == "result" &&
                   port.direction == browser::PortDirection::queue;
        });
        REQUIRE(request != ports.end());
        REQUIRE(reply != ports.end());
        for (const auto *port : {&*request, &*reply}) {
            const auto &dictionary = host->types().descriptor(port->type_id);
            REQUIRE(dictionary.category == browser::BrowserTypeCategory::time_series_dictionary);
            REQUIRE(dictionary.children.size() == 2);
            const auto &series = host->types().descriptor(dictionary.children[1]);
            REQUIRE(series.category == browser::BrowserTypeCategory::time_series);
            REQUIRE(series.children.size() == 1);
            CHECK(host->types().descriptor(series.children.front()).category == expected);
        }
    }
}

TEST_CASE("browser service clients preserve scalar parameter defaults",
          "[feature:browser][feature:service][defaults]") {
    const auto defaults = std::array{WiringParameter{"route", std::string{"default-route"}}};
    auto route = Service{Signature{util::symbol{"browser_default"},
                                   {{util::symbol{"value"}, &TS<i64>::type()},
                                    {util::symbol{"route"}, &cpp_scalar_type<string>()}},
                                   TS<i64>::type()}
                             .with_defaults(defaults)};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(route, browser::implementation(route));
    auto application = graph([&] { static_cast<void>(browser::client(route)); });
    browser::register_graph("browser-default-service", application, catalogue);
    const auto host = browser::make_graph_host("browser-default-service");
    const auto adaptors = host->adaptors();
    REQUIRE(adaptors.size() == 2);
    CHECK(std::ranges::all_of(adaptors, [](const auto &adaptor) {
        return adaptor.arguments.size() == 1 && adaptor.arguments.front().name == "route" &&
               scalar_cast<string>(adaptor.arguments.front().value).value() == "default-route";
    }));
    const auto ports = host->ports();
    REQUIRE(ports.size() == 4);
    for (const auto &port : ports) {
        const auto &type = host->types().descriptor(port.type_id);
        const auto owner = std::ranges::find(adaptors, port.adaptor_key, &browser::BrowserAdaptorInfo::key);
        REQUIRE(owner != adaptors.end());
        if (owner->role == "client") {
            REQUIRE(type.category == browser::BrowserTypeCategory::time_series);
            REQUIRE(type.children.size() == 1);
            CHECK(host->types().descriptor(type.children.front()).category == browser::BrowserTypeCategory::integer64);
            continue;
        }

        REQUIRE(type.category == browser::BrowserTypeCategory::time_series_dictionary);
        REQUIRE(type.children.size() == 2);
        const auto &series = host->types().descriptor(type.children[1]);
        REQUIRE(series.category == browser::BrowserTypeCategory::time_series);
        REQUIRE(series.children.size() == 1);
        CHECK(host->types().descriptor(series.children.front()).category == browser::BrowserTypeCategory::integer64);
    }
}

TEST_CASE("browser request and reply service clients preserve both runtime directions",
          "[feature:browser][feature:service][evaluation]") {
    using namespace hg::literals;
    auto echo = service<auto(TS<i64>)->TS<i64>>{"browser_runtime_echo", {"value"}};
    const auto respond = node([](In<TSD<service_client_id_t, TS<i64>>> requests,
                                 Out<TSD<service_client_id_t, TS<i64>>> replies) {
        requests.for_each_removed([&](const auto &id) { replies.erase(id); });
        requests.for_each_key_value([&](const auto &id, const auto &value) { replies[id].set(*value + 5); });
    });
    const auto implementation = graph("name"_n = "browser_runtime_echo_impl",
                                      [&](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> requests) {
                                          return respond(requests);
                                      });
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(echo, implementation);
    auto application = graph([&] { static_cast<void>(browser::client(echo)); });
    browser::register_graph("browser-runtime-request-reply", application, catalogue);
    auto host = browser::make_graph_host("browser-runtime-request-reply");

    const auto adaptors = host->adaptors();
    REQUIRE(adaptors.size() == 1);
    const auto ports = host->ports();
    REQUIRE(ports.size() == 2);
    const auto request = std::ranges::find_if(ports, [](const auto &port) {
        return port.name == "value" && port.direction == browser::PortDirection::queue;
    });
    const auto reply = std::ranges::find_if(ports, [](const auto &port) {
        return port.name == "result" && port.direction == browser::PortDirection::sink;
    });
    REQUIRE(request != ports.end());
    REQUIRE(reply != ports.end());

    const auto start_time = EvaluationTime{std::chrono::microseconds{750}};
    host->start(start_time);
    REQUIRE(write_queue_value(*host, request->id, 37));
    const auto evaluation = host->evaluate(start_time + std::chrono::microseconds{1}, 16);
    auto replies = std::vector<i64>{};
    for (const auto &cycle : evaluation.outputs) {
        for (const auto &frame : cycle->frames()) {
            if (frame.target() == reply->id) {
                replies.push_back(scalar_payload(frame, host->values()));
            }
        }
    }
    CHECK(replies == std::vector<i64>{42});
}

TEST_CASE("browser service graphs preserve heterogeneous requests around scalar parameters",
          "[feature:browser][feature:service][evaluation][declaration:interleaved]") {
    using namespace hg::literals;
    const auto defaults = std::array{WiringParameter{"region", std::string{"north"}}};
    auto mixed = Service{Signature{util::symbol{"browser_runtime_mixed"},
                                   {{util::symbol{"first"}, &TS<i64>::type()},
                                    {util::symbol{"route"}, &cpp_scalar_type<string>()},
                                    {util::symbol{"second"}, &TS<float>::type()},
                                    {util::symbol{"region"}, &cpp_scalar_type<string>()}},
                                   TS<i64>::type()}
                             .with_defaults(defaults)};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(mixed, browser::implementation(mixed));
    auto application = graph([&] { static_cast<void>(browser::client(mixed, "route"_n = "west")); });
    browser::register_graph("browser-runtime-mixed-service", application, catalogue);
    auto host = browser::make_graph_host("browser-runtime-mixed-service");

    const auto adaptors = host->adaptors();
    const auto client = std::ranges::find(adaptors, "client", &browser::BrowserAdaptorInfo::role);
    const auto implementation = std::ranges::find(adaptors, "implementation", &browser::BrowserAdaptorInfo::role);
    REQUIRE(client != adaptors.end());
    REQUIRE(implementation != adaptors.end());
    for (const auto *adaptor : {&*client, &*implementation}) {
        REQUIRE(adaptor->arguments.size() == 2);
        CHECK(adaptor->arguments[0].name == "route");
        CHECK(scalar_cast<string>(adaptor->arguments[0].value).value() == "west");
        CHECK(adaptor->arguments[1].name == "region");
        CHECK(scalar_cast<string>(adaptor->arguments[1].value).value() == "north");
    }

    const auto ports = host->ports();
    const auto find_port = [&](const auto &adaptor, std::string_view name, browser::PortDirection direction) {
        return std::ranges::find_if(ports, [&](const auto &port) {
            return port.adaptor_key == adaptor.key && port.name == name && port.direction == direction;
        });
    };
    const auto first_queue = find_port(*client, "first", browser::PortDirection::queue);
    const auto second_queue = find_port(*client, "second", browser::PortDirection::queue);
    const auto first_sink = find_port(*implementation, "first", browser::PortDirection::sink);
    const auto second_sink = find_port(*implementation, "second", browser::PortDirection::sink);
    REQUIRE(first_queue != ports.end());
    REQUIRE(second_queue != ports.end());
    REQUIRE(first_sink != ports.end());
    REQUIRE(second_sink != ports.end());

    auto second_value = browser::BrowserPreparedValue{};
    second_value.category = browser::BrowserPreparedValue::Category::float32;
    second_value.descriptor_id = host->types().describe(cpp_scalar_type<float>()).id;
    second_value.payload = 19.5;
    const auto start_time = EvaluationTime{std::chrono::microseconds{770}};
    host->start(start_time);
    REQUIRE(write_queue_value(*host, first_queue->id, 37));
    REQUIRE(host->write(second_queue->id, second_value));

    auto received_first = std::optional<std::int64_t>{};
    auto received_second = std::optional<double>{};
    const auto collect = [&](const browser::EvaluationResult &evaluation) {
        for (const auto &cycle : evaluation.outputs) {
            for (const auto &frame : cycle->frames()) {
                if (frame.target() != first_sink->id && frame.target() != second_sink->id) {
                    continue;
                }
                const auto value = frame.read(host->values());
                REQUIRE(value.has_value());
                auto release_read_handles = release_frame_read_handles(*value, host->values());
                REQUIRE(value->value.category == browser::BrowserPreparedValue::Category::time_series_dictionary);
                const auto &entries = std::get<browser::BrowserPreparedValueEntries>(value->value.payload);
                if (entries.empty()) {
                    continue;
                }
                REQUIRE(entries.size() == 1);
                if (frame.target() == first_sink->id) {
                    REQUIRE(entries.front().value.category == browser::BrowserPreparedValue::Category::integer64);
                    received_first = std::get<std::int64_t>(entries.front().value.payload);
                } else {
                    REQUIRE(entries.front().value.category == browser::BrowserPreparedValue::Category::float32);
                    received_second = std::get<double>(entries.front().value.payload);
                }
            }
        }
    };
    collect(host->evaluate(start_time + std::chrono::microseconds{1}, 16));
    collect(host->evaluate(start_time + std::chrono::microseconds{2}, 16));
    CHECK(received_first == 37);
    CHECK(received_second == 19.5);
}

TEST_CASE("browser outputless service clients deliver queue values to implementation sinks",
          "[feature:browser][feature:service][evaluation][outputless]") {
    auto outputless = service<auto(TS<i64>)->void>{"browser_runtime_outputless", {"value"}};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(outputless, browser::implementation(outputless));
    auto application = graph([&] { static_cast<void>(browser::client(outputless)); });
    browser::register_graph("browser-runtime-outputless", application, catalogue);
    auto host = browser::make_graph_host("browser-runtime-outputless");

    const auto adaptors = host->adaptors();
    const auto implementation = std::ranges::find(adaptors, "implementation", &browser::BrowserAdaptorInfo::role);
    REQUIRE(implementation != adaptors.end());
    const auto ports = host->ports();
    REQUIRE(ports.size() == 2);
    const auto request = std::ranges::find_if(ports, [](const auto &port) {
        return port.name == "value" && port.direction == browser::PortDirection::queue;
    });
    const auto sink = std::ranges::find_if(ports, [&](const auto &port) {
        return port.adaptor_key == implementation->key && port.name == "value" &&
               port.direction == browser::PortDirection::sink;
    });
    REQUIRE(request != ports.end());
    REQUIRE(sink != ports.end());

    const auto start_time = EvaluationTime{std::chrono::microseconds{760}};
    host->start(start_time);
    REQUIRE(write_queue_value(*host, request->id, 23));
    auto received = std::vector<std::int64_t>{};
    const auto collect = [&](const browser::EvaluationResult &evaluation) {
        for (const auto &cycle : evaluation.outputs) {
            for (const auto &frame : cycle->frames()) {
                if (frame.target() != sink->id) {
                    continue;
                }
                const auto value = frame.read(host->values());
                REQUIRE(value.has_value());
                auto release_read_handles = release_frame_read_handles(*value, host->values());
                REQUIRE(value->value.category == browser::BrowserPreparedValue::Category::time_series_dictionary);
                const auto &entries = std::get<browser::BrowserPreparedValueEntries>(value->value.payload);
                if (entries.empty()) {
                    continue;
                }
                REQUIRE(entries.size() == 1);
                REQUIRE(entries.front().value.category == browser::BrowserPreparedValue::Category::integer64);
                received.push_back(std::get<std::int64_t>(entries.front().value.payload));
            }
        }
    };
    collect(host->evaluate(start_time + std::chrono::microseconds{1}, 8));
    collect(host->evaluate(start_time + std::chrono::microseconds{2}, 8));
    CHECK(received == std::vector<std::int64_t>{23});
}

TEST_CASE("browser subscription clients use ordinary root keys and update mapped requests",
          "[feature:browser][feature:service][evaluation][subscription]") {
    using namespace hg::literals;
    auto lookup = subscription_service<auto(TS<i64, TimeSeriesGuarantee::final>)->TS<i64>>{
        "browser_runtime_lookup", {"key"}};
    auto added = std::vector<i64>{};
    auto removed = std::vector<i64>{};
    const auto respond = node([&](In<TSS<i64>> requests, Out<TSD<i64, TS<i64>>> replies) {
        requests.for_each_removed([&](const auto &key) {
            removed.push_back(*key);
            replies.erase(key);
        });
        requests.for_each_added([&](const auto &key) {
            added.push_back(*key);
            replies[key].set(*key * 10);
        });
    });
    const auto implementation = graph("name"_n = "browser_runtime_lookup_impl",
                                      [&](wp<TSS<i64>, "key"_n> requests) { return respond(requests); });
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(lookup, feedback_service_implementation(lookup, implementation));
    auto application = graph([&] { static_cast<void>(browser::client(lookup)); });
    browser::register_graph("browser-runtime-subscription", application, catalogue);
    auto host = browser::make_graph_host("browser-runtime-subscription");

    const auto ports = host->ports();
    REQUIRE(ports.size() == 2);
    const auto key = std::ranges::find_if(ports, [](const auto &port) {
        return port.name == "key" && port.direction == browser::PortDirection::queue;
    });
    const auto result = std::ranges::find_if(ports, [](const auto &port) {
        return port.name == "result" && port.direction == browser::PortDirection::sink;
    });
    REQUIRE(key != ports.end());
    REQUIRE(result != ports.end());
    const auto &key_type = type_cast<TimeSeriesType>(host->types().type(key->type_id));
    CHECK(key_type.guarantee() == TimeSeriesGuarantee::ordinary);

    const auto start_time = EvaluationTime{std::chrono::microseconds{775}};
    host->start(start_time);
    auto outputs = std::vector<std::optional<i64>>{};
    auto last_offset = std::chrono::microseconds{};
    auto collect_outputs = [&](EvaluationTime time) {
        const auto evaluation = host->evaluate(time, 16);
        for (const auto &cycle : evaluation.outputs) {
            for (const auto &frame : cycle->frames()) {
                if (frame.target() == result->id) {
                    const auto value = frame.read(host->values());
                    if (!value) {
                        outputs.emplace_back();
                        continue;
                    }
                    auto release_read_handles = release_frame_read_handles(*value, host->values());
                    REQUIRE(value->value.category == browser::BrowserPreparedValue::Category::integer64);
                    outputs.emplace_back(std::get<std::int64_t>(value->value.payload));
                }
            }
        }
    };
    const auto evaluate_through = [&](std::chrono::microseconds until) {
        for (auto offset = last_offset + std::chrono::microseconds{1}; offset <= until; ++offset) {
            collect_outputs(start_time + offset);
        }
        last_offset = until;
    };

    REQUIRE(write_queue_value(*host, key->id, 7));
    evaluate_through(std::chrono::microseconds{3});
    CHECK(outputs == std::vector<std::optional<i64>>{70});
    CHECK(added == std::vector<i64>{7});

    REQUIRE(write_queue_value(*host, key->id, 8));
    evaluate_through(std::chrono::microseconds{6});
    CHECK(outputs == std::vector<std::optional<i64>>{70, std::nullopt, 80});
    CHECK(added == std::vector<i64>{7, 8});
    CHECK(removed == std::vector<i64>{7});

    auto invalid = browser::BrowserPreparedValue{};
    invalid.category = browser::BrowserPreparedValue::Category::null_value;
    REQUIRE(host->write(key->id, invalid));
    evaluate_through(std::chrono::microseconds{9});
    CHECK(removed == std::vector<i64>{7, 8});

    REQUIRE(write_queue_value(*host, key->id, 7));
    evaluate_through(std::chrono::microseconds{12});
    CHECK(outputs == std::vector<std::optional<i64>>{70, std::nullopt, 80, std::nullopt, 70});
    CHECK(added == std::vector<i64>{7, 8, 7});
}

TEST_CASE("browser subscription implementations expose request independent result queues",
          "[feature:browser][feature:service][evaluation][subscription][implementation]") {
    auto lookup = subscription_service<auto(TS<i64, TimeSeriesGuarantee::final>)->TS<i64>>{
        "browser_runtime_external_lookup", {"key"}};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(lookup, browser::implementation(lookup));
    auto application = graph([&] { static_cast<void>(browser::client(lookup)); });
    browser::register_graph("browser-runtime-external-subscription", application, catalogue);
    auto host = browser::make_graph_host("browser-runtime-external-subscription");

    const auto adaptors = host->adaptors();
    const auto client = std::ranges::find(adaptors, "client", &browser::BrowserAdaptorInfo::role);
    const auto implementation = std::ranges::find(adaptors, "implementation", &browser::BrowserAdaptorInfo::role);
    REQUIRE(client != adaptors.end());
    REQUIRE(implementation != adaptors.end());
    const auto ports = host->ports();
    const auto key = std::ranges::find_if(ports, [&](const auto &port) {
        return port.adaptor_key == client->key && port.direction == browser::PortDirection::queue;
    });
    const auto result = std::ranges::find_if(ports, [&](const auto &port) {
        return port.adaptor_key == client->key && port.direction == browser::PortDirection::sink;
    });
    const auto replies = std::ranges::find_if(ports, [&](const auto &port) {
        return port.adaptor_key == implementation->key && port.direction == browser::PortDirection::queue;
    });
    const auto requests = std::ranges::find_if(ports, [&](const auto &port) {
        return port.adaptor_key == implementation->key && port.direction == browser::PortDirection::sink;
    });
    REQUIRE(key != ports.end());
    REQUIRE(result != ports.end());
    REQUIRE(replies != ports.end());
    REQUIRE(requests != ports.end());

    const auto make_integer = [&](std::int64_t value) {
        auto result = browser::BrowserPreparedValue{};
        result.category = browser::BrowserPreparedValue::Category::integer64;
        result.descriptor_id = host->types().describe(int64_type()).id;
        result.payload = value;
        return result;
    };
    auto reply = browser::BrowserPreparedValue{};
    reply.category = browser::BrowserPreparedValue::Category::time_series_dictionary;
    reply.descriptor_id = replies->type_id;
    auto reply_entries = browser::BrowserPreparedValueEntries{};
    for (const auto &[key_value, result_value] : {std::pair{std::int64_t{7}, std::int64_t{70}},
                                                  std::pair{std::int64_t{8}, std::int64_t{80}}}) {
        auto entry = browser::BrowserPreparedValueEntry{};
        entry.operation = browser::BrowserPreparedValueEntry::Operation::add;
        entry.key = make_integer(key_value);
        entry.value = make_integer(result_value);
        reply_entries.push_back(std::move(entry));
    }
    reply.payload = std::move(reply_entries);

    const auto start_time = EvaluationTime{std::chrono::microseconds{785}};
    host->start(start_time);
    REQUIRE(host->write(replies->id, reply));
    auto outputs = std::vector<std::optional<i64>>{};
    auto requested = std::vector<i64>{};
    auto withdrawn = std::vector<i64>{};
    const auto collect = [&](const browser::EvaluationResult &evaluation) {
        for (const auto &cycle : evaluation.outputs) {
            for (const auto &frame : cycle->frames()) {
                if (frame.target() == result->id) {
                    const auto value = frame.read(host->values());
                    if (!value) {
                        outputs.emplace_back();
                        continue;
                    }
                    auto release_read_handles = release_frame_read_handles(*value, host->values());
                    REQUIRE(value->value.category == browser::BrowserPreparedValue::Category::integer64);
                    outputs.emplace_back(std::get<std::int64_t>(value->value.payload));
                    continue;
                }
                if (frame.target() != requests->id) {
                    continue;
                }

                const auto value = frame.read(host->values());
                REQUIRE(value.has_value());
                auto release_read_handles = release_frame_read_handles(*value, host->values());
                REQUIRE(value->value.category == browser::BrowserPreparedValue::Category::time_series_set);
                for (const auto &entry : std::get<browser::BrowserPreparedValueEntries>(value->value.payload)) {
                    const auto key_value = std::get<std::int64_t>(entry.key.payload);
                    if (entry.operation == browser::BrowserPreparedValueEntry::Operation::add) {
                        requested.push_back(key_value);
                    } else {
                        withdrawn.push_back(key_value);
                    }
                }
            }
        }
    };
    collect(host->evaluate(start_time + std::chrono::microseconds{1}, 16));

    REQUIRE(write_queue_value(*host, key->id, 7));
    collect(host->evaluate(start_time + std::chrono::microseconds{2}, 16));
    CHECK(outputs == std::vector<std::optional<i64>>{70});
    CHECK(requested == std::vector<i64>{7});

    REQUIRE(write_queue_value(*host, key->id, 8));
    collect(host->evaluate(start_time + std::chrono::microseconds{3}, 16));
    CHECK(outputs == std::vector<std::optional<i64>>{70, 80});
    CHECK(requested == std::vector<i64>{7, 8});
    CHECK(withdrawn == std::vector<i64>{7});

    auto invalid = browser::BrowserPreparedValue{};
    invalid.category = browser::BrowserPreparedValue::Category::null_value;
    REQUIRE(host->write(key->id, invalid));
    collect(host->evaluate(start_time + std::chrono::microseconds{4}, 16));
    CHECK(outputs == std::vector<std::optional<i64>>{70, 80, std::nullopt});
    CHECK(withdrawn == std::vector<i64>{7, 8});

    REQUIRE(write_queue_value(*host, key->id, 7));
    collect(host->evaluate(start_time + std::chrono::microseconds{5}, 16));
    CHECK(outputs == std::vector<std::optional<i64>>{70, 80, std::nullopt, 70});
    CHECK(requested == std::vector<i64>{7, 8, 7});
}

TEST_CASE("browser reference service queue output reaches its ordinary client sink",
          "[feature:browser][feature:service][evaluation]") {
    auto source = reference_service<auto()->TS<i64>>{"browser_runtime_reference"};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(source, browser::implementation(source));
    auto application = graph([&] { static_cast<void>(browser::client(source)); });
    browser::register_graph("browser-runtime-reference", application, catalogue);
    auto first_host = browser::make_graph_host("browser-runtime-reference");
    auto second_host = browser::make_graph_host("browser-runtime-reference");

    const auto adaptors = first_host->adaptors();
    const auto implementation = std::ranges::find(adaptors, "implementation", &browser::BrowserAdaptorInfo::role);
    const auto client = std::ranges::find(adaptors, "client", &browser::BrowserAdaptorInfo::role);
    REQUIRE(implementation != adaptors.end());
    REQUIRE(client != adaptors.end());
    const auto ports = first_host->ports();
    const auto queue = std::ranges::find_if(ports, [&](const auto &port) {
        return port.adaptor_key == implementation->key && port.direction == browser::PortDirection::queue &&
               port.name == "result";
    });
    const auto sink = std::ranges::find_if(ports, [&](const auto &port) {
        return port.adaptor_key == client->key && port.direction == browser::PortDirection::sink &&
               port.name == "result";
    });
    REQUIRE(queue != ports.end());
    REQUIRE(sink != ports.end());

    const auto start_time = EvaluationTime{std::chrono::microseconds{700}};
    first_host->start(start_time);
    second_host->start(start_time);
    REQUIRE(write_queue_value(*first_host, queue->id, 42));
    REQUIRE(write_queue_value(*second_host, queue->id, 84));
    const auto first_result = first_host->evaluate(start_time + std::chrono::microseconds{1}, 8);
    const auto second_result = second_host->evaluate(start_time + std::chrono::microseconds{1}, 8);
    REQUIRE(first_result.outputs.size() == 1);
    REQUIRE(second_result.outputs.size() == 1);
    REQUIRE(first_result.outputs.front()->frames().size() == 1);
    REQUIRE(second_result.outputs.front()->frames().size() == 1);
    CHECK(first_result.outputs.front()->frames().front().target() == sink->id);
    CHECK(second_result.outputs.front()->frames().front().target() == sink->id);
    CHECK(scalar_payload(first_result.outputs.front()->frames().front(), first_host->values()) == 42);
    CHECK(scalar_payload(second_result.outputs.front()->frames().front(), second_host->values()) == 84);
}

TEST_CASE("browser type descriptors preserve nested types and field order",
          "[feature:browser][browser][types][descriptor]") {
    auto types = browser::BrowserTypes{};
    const auto &dictionary = types.describe(scalar_type_traits<Dict<string, List<i64>>>::type());
    REQUIRE(dictionary.category == browser::BrowserTypeCategory::dictionary);
    REQUIRE(dictionary.children.size() == 2);
    CHECK(types.descriptor(dictionary.children[0]).category == browser::BrowserTypeCategory::string);

    const auto &list = types.descriptor(dictionary.children[1]);
    const auto *dictionary_address = &dictionary;
    REQUIRE(list.category == browser::BrowserTypeCategory::list);
    REQUIRE(list.children.size() == 1);
    CHECK(types.descriptor(list.children[0]).category == browser::BrowserTypeCategory::integer64);
    CHECK(types.descriptor_count() == 4);

    types.describe(scalar_type_traits<List<string>>::type());
    CHECK(&types.descriptor(dictionary.id) == dictionary_address);
    CHECK(types.descriptor(dictionary.id).children[1] == list.id);
}

TEST_CASE("browser time series list descriptors include fixed extent",
          "[feature:browser][browser][types][descriptor]") {
    auto types = browser::BrowserTypes{};
    const auto &fixed = types.describe(TSL<TS<i64>, 3>::type());
    CHECK(fixed.category == browser::BrowserTypeCategory::time_series_list);
    REQUIRE(fixed.extent.has_value());
    CHECK(*fixed.extent == 3);

}

TEST_CASE("browser scalar hooks fall back per operation",
          "[feature:browser][browser][types][dispatch]") {
    using TestScalar = Opaque<std::vector<int>>;
    const auto &runtime = cpp_scalar_runtime_type<TestScalar>();
    auto semantic = browser::BrowserScalarOperations{};
    semantic.codec_id = "test.scalar";
    REQUIRE(semantic.set_construct([](const ScalarRuntimeType &, const browser::BrowserPreparedValue &,
                                      browser::BrowserValues &, allocator &memory) {
        const auto value = ScalarValue<i64>{i64{7}, memory};
        return ScalarValue<>{value, memory};
    }));

    auto exact = browser::BrowserScalarOperations{};
    exact.codec_id = "test.scalar.runtime";
    REQUIRE(exact.set_view([](Scalar<>, browser::BrowserValues &) {
        return browser::BrowserValueHandle{3};
    }));

    auto &dispatch = browser::browser_scalar_dispatch();
    REQUIRE(dispatch.add(cpp_scalar_type<TestScalar>(), std::move(semantic)));
    REQUIRE(dispatch.add(runtime, std::move(exact)));

    const auto types = browser::BrowserTypes{};
    const auto view = types.resolve(runtime, browser::BrowserScalarOperation::view);
    const auto construct = types.resolve(runtime, browser::BrowserScalarOperation::construct);
    REQUIRE(view != nullptr);
    REQUIRE(construct != nullptr);
    CHECK(view->codec_id == "test.scalar.runtime");
    CHECK(construct->codec_id == "test.scalar");
}

TEST_CASE("browser time series hooks select exact and semantic operations independently",
          "[feature:browser][browser][types][dispatch]") {
    using TestScalar = Opaque<std::vector<unsigned>>;
    const auto &type = time_series_value_type(cpp_scalar_type<TestScalar>(), TimeSeriesGuarantee::ordinary);
    const auto &runtime = time_series_value_runtime_type(type, cpp_scalar_runtime_type<TestScalar>());
    auto semantic = browser::BrowserTimeSeriesOperations{};
    semantic.codec_id = "test.time-series";
    REQUIRE(semantic.set_describe([](const TimeSeriesType &, browser::BrowserTypeDescriptor &,
                                     browser::BrowserTypes &) {}));
    REQUIRE(semantic.set_construct([](const TimeSeriesType &, const browser::BrowserPreparedValue &,
                                      browser::BrowserLiteralBuilder &, browser::BrowserValues &, allocator &) {
        return literal::TimeSeriesLiteral(literal::SKIP);
    }));
    REQUIRE(semantic.set_read([](NativeTickReadContext &, const TimeSeriesRuntimeType &,
                                    browser::BrowserValues &) { return browser::BrowserValueHandle{4}; }));

    auto exact = browser::BrowserTimeSeriesOperations{};
    exact.codec_id = "test.time-series.runtime";
    REQUIRE(exact.set_read([](NativeTickReadContext &, const TimeSeriesRuntimeType &,
                                 browser::BrowserValues &) { return browser::BrowserValueHandle{5}; }));

    auto &dispatch = browser::browser_time_series_dispatch();
    REQUIRE(dispatch.add(type, std::move(semantic)));
    REQUIRE(dispatch.add(runtime, std::move(exact)));

    auto types = browser::BrowserTypes{};
    const auto construct = types.resolve(runtime, browser::BrowserTimeSeriesOperation::construct);
    const auto read = types.resolve(runtime, browser::BrowserTimeSeriesOperation::read);
    REQUIRE(construct != nullptr);
    REQUIRE(read != nullptr);
    CHECK(construct->codec_id == "test.time-series");
    CHECK(read->codec_id == "test.time-series.runtime");
    CHECK(types.describe(type).codec_id == "test.time-series");
}

TEST_CASE("browser descriptor construction retries after a provider failure",
          "[feature:browser][browser][types][descriptor]") {
    using TestScalar = Opaque<std::vector<long long>>;
    auto calls = 0;
    auto operations = browser::BrowserScalarOperations{};
    REQUIRE(operations.set_describe([&](const ScalarType &, browser::BrowserTypeDescriptor &,
                                        browser::BrowserTypes &) {
        ++calls;
        throw std::runtime_error{"descriptor failed"};
    }));
    REQUIRE(browser::browser_scalar_dispatch().add(cpp_scalar_type<TestScalar>(), std::move(operations)));

    auto types = browser::BrowserTypes{};
    for (auto attempt = 0; attempt != 2; ++attempt) {
        CHECK_THROWS_WITH(types.describe(cpp_scalar_type<TestScalar>()), "descriptor failed");
        CHECK(types.descriptor_count() == 0);
    }
    CHECK(calls == 2);
}

TEST_CASE("browser native value quota follows native owners after JS release",
          "[feature:browser][browser][values][lifetime]") {
    auto native_owner = std::optional<ScalarValue<bytes>>{};
    {
        auto lifetime = std::make_shared<int>(1);
        auto upstream = std::make_shared<std::pmr::synchronized_pool_resource>();
        auto memory = std::make_shared<browser::BrowserAllocationResource>(upstream, 1024);
        {
            auto values = browser::BrowserValues{lifetime, memory, 1};
            const auto writable = values.reserve_bytes(8);
            writable.bytes[0] = std::byte{0x2a};
            const auto handle = values.seal_bytes(writable.handle, 1);
            const auto handle_capacity = values.retained_capacity();
            CHECK(handle_capacity > 0);
            CHECK(values.value_count() == 1);

            auto resource_allocator = allocator{*memory};
            native_owner.emplace(scalar_cast<bytes>(values.get(handle)), resource_allocator);
            CHECK(values.retained_capacity() == handle_capacity);

            CHECK(values.release(handle));
            CHECK(values.retained_capacity() == handle_capacity);
            CHECK(values.value_count() == 0);
            CHECK_THROWS_AS(values.get(handle), std::invalid_argument);
            CHECK_THROWS_AS(memory->allocate(memory->capacity_limit() - values.retained_capacity() + 1,
                                             alignof(std::max_align_t)), std::bad_alloc);

            const auto scalar = ScalarValue<i64>{i64{9}};
            const auto typed = scalar.view();
            const auto replacement = values.retain(Scalar<>::from(typed));
            CHECK(replacement.slot == handle.slot);
            CHECK(scalar_cast<i64>(values.get(replacement)).value() == 9);
            CHECK(values.release(replacement));
        }

        CHECK(memory->allocated_capacity() > 0);
        native_owner.reset();
        CHECK(memory->allocated_capacity() == 0);
        const auto available = memory->capacity_limit() - 128;
        auto *quota = memory->allocate(available, alignof(std::max_align_t));
        memory->deallocate(quota, available, alignof(std::max_align_t));
    }
}

TEST_CASE("browser time-series hooks resolve prepared byte handles",
          "[feature:browser][browser][values][provider]") {
    auto lifetime = std::make_shared<int>(1);
    auto upstream = std::make_shared<std::pmr::synchronized_pool_resource>();
    auto resource = std::make_shared<browser::BrowserAllocationResource>(upstream, 1024);
    auto values = browser::BrowserValues{lifetime, resource};
    const auto writable = values.reserve_bytes(3);
    writable.bytes[0] = std::byte{0x11};
    writable.bytes[1] = std::byte{0x22};
    writable.bytes[2] = std::byte{0x33};
    const auto handle = values.seal_bytes(writable.handle, 3);

    auto prepared = browser::BrowserPreparedValue{};
    prepared.category = browser::BrowserPreparedValue::Category::handle;
    prepared.descriptor_id = browser::BrowserTypes{}.describe(bytes_type()).id;
    prepared.payload = handle;

    auto resolved = false;
    auto operations = browser::BrowserTimeSeriesOperations{};
    REQUIRE(operations.set_construct([&](const TimeSeriesType &, const browser::BrowserPreparedValue &input,
                                         browser::BrowserLiteralBuilder &builder, browser::BrowserValues &owner,
                                         allocator &memory) {
        const auto payload = scalar_cast<bytes>(
                                 owner.get(std::get<browser::BrowserValueHandle>(input.payload)))
                                 .value();
        resolved = payload.size() == 3 && payload[0] == std::byte{0x11} && payload[2] == std::byte{0x33};
        return builder.scalar(ScalarValue<>{ScalarValue<bytes>{payload, memory}, memory});
    }));

    auto builder = browser::BrowserLiteralBuilder{};
    auto memory = allocator{};
    const auto output = operations.construct(browser_test::browser_provider_time_series_type(), prepared, builder,
                                             values, memory);
    CHECK(literal::Sentinel::from(output) == nullptr);
    CHECK(resolved);
    CHECK(values.release(handle));
}

TEST_CASE("browser prepared byte handles survive queue capture and host disposal",
          "[feature:browser][browser][values][queue][lifetime]") {
    const auto fixture = make_bytes_queue_graph();
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    const auto start_time = EvaluationTime{std::chrono::microseconds{150}};
    host.start(start_time);
    auto values = host.values();
    const auto writable = values->reserve_bytes(4);
    writable.bytes[0] = std::byte{0x03};
    writable.bytes[1] = std::byte{0x09};
    writable.bytes[2] = std::byte{0x1b};
    writable.bytes[3] = std::byte{0xff};
    const auto input_handle = values->seal_bytes(writable.handle, 4);

    auto input_value = browser::BrowserPreparedValue{};
    input_value.category = browser::BrowserPreparedValue::Category::handle;
    input_value.descriptor_id = host.types().describe(bytes_type()).id;
    input_value.payload = input_handle;
    REQUIRE(host.write(0, input_value));
    CHECK(values->release(input_handle));

    auto evaluation = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(evaluation.outputs.size() == 1);
    auto retained_cycle_outputs = evaluation.outputs.front();
    auto decoded = retained_cycle_outputs->frames().front().read(values, retained_cycle_outputs);
    REQUIRE(decoded.has_value());
    auto release_read_handles = release_frame_read_handles(*decoded, values);
    REQUIRE(decoded->handles.size() == 1);
    REQUIRE(decoded->value.category == browser::BrowserPreparedValue::Category::handle);
    const auto output_handle = std::get<browser::BrowserValueHandle>(decoded->value.payload);
    const auto output_bytes = scalar_cast<bytes>(values->get(output_handle)).value();
    REQUIRE(output_bytes.size() == 4);
    const auto *output_pointer = output_bytes.data();
    CHECK(output_bytes[0] == std::byte{0x03});
    CHECK(output_bytes[3] == std::byte{0xff});

    host.dispose();
    const auto retained_bytes = scalar_cast<bytes>(values->get(output_handle)).value();
    CHECK(retained_bytes.data() == output_pointer);
    CHECK(retained_bytes[2] == std::byte{0x1b});

    CHECK(values->release(output_handle));
    retained_cycle_outputs.reset();
    evaluation.outputs.clear();
}

TEST_CASE("browser scalar owners keep the allocation resource alive",
          "[feature:browser][browser][values][lifetime]") {
    auto native_owner = std::optional<ScalarValue<bytes>>{};
    auto resource_lifetime = std::weak_ptr<browser::BrowserAllocationResource>{};
    {
        auto lifetime = std::make_shared<int>(1);
        auto upstream = std::make_shared<std::pmr::synchronized_pool_resource>();
        {
            auto memory = std::make_shared<browser::BrowserAllocationResource>(upstream, 1024);
            resource_lifetime = memory;
            {
                auto values = browser::BrowserValues{lifetime, memory, 1};
                const auto writable = values.reserve_bytes(8);
                const auto handle = values.seal_bytes(writable.handle, 1);
                auto resource_allocator = allocator{*memory};
                native_owner.emplace(scalar_cast<bytes>(values.get(handle)), resource_allocator);
                CHECK(values.release(handle));
            }
        }
    }

    CHECK_FALSE(resource_lifetime.expired());
    native_owner.reset();
    CHECK(resource_lifetime.expired());
}

TEST_CASE("browser writable strings reject invalid UTF-8",
          "[feature:browser][browser][values][string]") {
    auto lifetime = std::make_shared<int>(1);
    auto upstream = std::make_shared<std::pmr::synchronized_pool_resource>();
    auto memory = std::make_shared<browser::BrowserAllocationResource>(upstream, 1024);
    auto values = browser::BrowserValues{lifetime, memory};

    const auto invalid = values.reserve_string(3);
    invalid.bytes[0] = static_cast<char>(0xc0);
    invalid.bytes[1] = static_cast<char>(0x80);
    CHECK_THROWS_AS(values.seal_string(invalid.handle, 2), std::invalid_argument);
    invalid.bytes[0] = 'o';
    invalid.bytes[1] = 'k';
    REQUIRE(values.seal_string(invalid.handle, 2) == invalid.handle);
    CHECK(scalar_cast<string>(values.get(invalid.handle)).value() == "ok");
    CHECK(values.release(invalid.handle));
    CHECK_FALSE(values.release(invalid.handle));
}
