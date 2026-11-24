#include <hg/browser/adaptor_definition.hpp>
#include <hg/browser/browser_types.hpp>
#include <hg/browser/browser_values.hpp>
#include <hg/browser/graph_host.hpp>

#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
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

QueueGraph make_record_queue_graph(const TimeSeriesType &type) {
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"input"}, util::symbol{"record-input"}};
    auto output = browser::AdaptorDefinition{util::symbol{"output"}, util::symbol{"record-output"}};
    {
        auto context = WiringContext{wiring};
        const auto queued = input.queue(util::symbol{"records"}, type);
        output.sink(util::symbol{"observed"}, queued);
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return {std::move(graph), input.freeze(wiring, 0), output.freeze(wiring, 1)};
}

browser::BrowserPreparedValue browser_integer_value(browser::BrowserTypes &types, i64 value) {
    auto result = browser::BrowserPreparedValue{};
    result.kind = browser::BrowserPreparedValue::Kind::integer64;
    result.descriptor_id = types.describe(int64_type()).id;
    result.payload = static_cast<std::int64_t>(value);
    return result;
}

browser::BrowserPreparedValue browser_derived_record(browser::BrowserTypes &types, i64 base, i64 extra) {
    auto result = browser::BrowserPreparedValue{};
    result.kind = browser::BrowserPreparedValue::Kind::record;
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
            descriptor.kind = browser::BrowserTypeKind::integer64;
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
    if (!value || value->value.kind != browser::BrowserPreparedValue::Kind::integer64) {
        throw std::logic_error{"browser frame did not decode to an integer64 value"};
    }
    auto release_read_handles = release_frame_read_handles(*value, values);
    return std::get<std::int64_t>(value->value.payload);
}

bool write_queue_value(browser::GraphHost &host, std::uint32_t port, i64 value) {
    auto input = browser::BrowserPreparedValue{};
    input.kind = browser::BrowserPreparedValue::Kind::integer64;
    input.descriptor_id = host.types().describe(int64_type()).id;
    input.payload = static_cast<std::int64_t>(value);
    return host.write(port, input);
}

} // namespace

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
    CHECK(observed->value.kind == browser::BrowserPreparedValue::Kind::record);
    CHECK(observed->value.descriptor_id == host.types().describe(derived_type).id);
    const auto &fields = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(fields.size() == 2);
    CHECK(fields[1].kind == browser::BrowserPreparedValue::Kind::integer64);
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
    input.kind = browser::BrowserPreparedValue::Kind::list;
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
    CHECK(observed->value.kind == browser::BrowserPreparedValue::Kind::list);
    const auto &items = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(items.size() == 1);
    CHECK(items.front().kind == browser::BrowserPreparedValue::Kind::record);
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
    missing.kind = browser::BrowserPreparedValue::Kind::record;
    missing.descriptor_id = host.types().describe(type).id;
    auto absent = browser::BrowserPreparedValue{};
    absent.kind = browser::BrowserPreparedValue::Kind::missing;
    missing.payload.emplace<browser::BrowserPreparedValueItems>().push_back(std::move(absent));
    REQUIRE(host.write(0, missing));

    const auto observe = [&](EvaluationTime time, browser::BrowserPreparedValue::Kind expected_kind,
                             std::int64_t expected_value = 0) {
        const auto result = host.evaluate(time, 1);
        REQUIRE(result.outputs.size() == 1);
        const auto observed = result.outputs.front()->frames().front().read(host.values());
        REQUIRE(observed.has_value());
        auto release_read_handles = release_frame_read_handles(*observed, host.values());
        CHECK(observed->value.kind == browser::BrowserPreparedValue::Kind::record);
        const auto &fields = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
        REQUIRE(fields.size() == 1);
        CHECK(fields.front().kind == expected_kind);
        if (expected_kind == browser::BrowserPreparedValue::Kind::integer64) {
            CHECK(std::get<std::int64_t>(fields.front().payload) == expected_value);
        }
    };

    observe(start_time + std::chrono::microseconds{1}, browser::BrowserPreparedValue::Kind::missing);

    auto present = browser::BrowserPreparedValue{};
    present.kind = browser::BrowserPreparedValue::Kind::record;
    present.descriptor_id = host.types().describe(type).id;
    present.payload.emplace<browser::BrowserPreparedValueItems>().push_back(browser_integer_value(host.types(), 47));
    REQUIRE(host.write(0, present));
    observe(start_time + std::chrono::microseconds{2}, browser::BrowserPreparedValue::Kind::integer64, 47);
}

TEST_CASE("browser prepared records reject mismatched kinds and missing required fields",
          "[feature:browser][browser][queue][record][validation]") {
    const auto &base_type = browser_record_base_type();
    const auto &derived_type = browser_record_derived_type();
    const auto fixture = make_record_queue_graph(time_series_value_type(base_type, TimeSeriesGuarantee::ordinary));
    auto host = browser::GraphHost{fixture.graph, {fixture.input, fixture.output}};
    host.start(EvaluationTime{std::chrono::microseconds{720}});

    auto wrong_kind = browser_derived_record(host.types(), 1, 2);
    wrong_kind.kind = browser::BrowserPreparedValue::Kind::list;
    CHECK_THROWS_WITH(host.write(0, wrong_kind), "browser structure value does not match its type");

    auto missing_required = browser::BrowserPreparedValue{};
    missing_required.kind = browser::BrowserPreparedValue::Kind::record;
    missing_required.descriptor_id = host.types().describe(derived_type).id;
    auto &fields = missing_required.payload.emplace<browser::BrowserPreparedValueItems>();
    auto missing = browser::BrowserPreparedValue{};
    missing.kind = browser::BrowserPreparedValue::Kind::missing;
    fields.push_back(std::move(missing));
    fields.push_back(browser_integer_value(host.types(), 2));
    CHECK_THROWS_WITH(host.write(0, missing_required), "browser structure is missing a required field");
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
    input.kind = browser::BrowserPreparedValue::Kind::integer64;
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
    REQUIRE(observed->value.kind == browser::BrowserPreparedValue::Kind::handle);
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
    input.kind = browser::BrowserPreparedValue::Kind::integer64;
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
    REQUIRE(observed->value.kind == browser::BrowserPreparedValue::Kind::handle);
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
    first.kind = browser::BrowserPreparedValue::Kind::integer64;
    first.descriptor_id = host.types().describe(cpp_scalar_type<BrowserQueueWordType>()).id;
    first.payload = std::int64_t{13};
    auto second = first;
    second.payload = std::int64_t{21};
    auto input = browser::BrowserPreparedValue{};
    input.kind = browser::BrowserPreparedValue::Kind::tuple;
    input.descriptor_id = host.types().describe(cpp_scalar_type<BrowserQueueWordPair>()).id;
    input.payload = browser::BrowserPreparedValueItems{first, second};
    REQUIRE(host.write(0, input));
    CHECK(browser_queue_word_constructions == 2);

    const auto update = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(update.outputs.size() == 1);
    const auto observed = update.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.kind == browser::BrowserPreparedValue::Kind::tuple);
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
    input.kind = browser::BrowserPreparedValue::Kind::integer64;
    input.descriptor_id = host.types().describe(int64_type()).id;
    input.payload = std::int64_t{34};
    REQUIRE(host.write(0, input));

    const auto result = host.evaluate(start_time + std::chrono::microseconds{1}, 1);
    REQUIRE(result.outputs.size() == 1);
    const auto observed = result.outputs[0]->frames()[0].read(host.values());
    REQUIRE(observed.has_value());
    auto release_read_handles = release_frame_read_handles(*observed, host.values());
    REQUIRE(observed->value.kind == browser::BrowserPreparedValue::Kind::list);
    const auto &items = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(items.size() == 1);
    CHECK(items[0].kind == browser::BrowserPreparedValue::Kind::integer64);
    CHECK(std::get<std::int64_t>(items[0].payload) == 34);
}

TEST_CASE("browser composite scalar provider controls nested tick materialization",
          "[feature:browser][browser][types][provider][sink][nested]") {
    auto operations = browser::BrowserScalarOperations{};
    operations.codec_id = "test.browser-provider-tuple";
    REQUIRE(operations.set_describe([](const ScalarType &, browser::BrowserTypeDescriptor &descriptor,
                                       browser::BrowserTypes &) {
        descriptor.kind = browser::BrowserTypeKind::tuple;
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
    REQUIRE(observed->value.kind == browser::BrowserPreparedValue::Kind::list);
    const auto &items = std::get<browser::BrowserPreparedValueItems>(observed->value.payload);
    REQUIRE(items.size() == 1);
    REQUIRE(items[0].kind == browser::BrowserPreparedValue::Kind::handle);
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
    invalid.kind = browser::BrowserPreparedValue::Kind::null_value;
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
    valid.kind = browser::BrowserPreparedValue::Kind::integer64;
    valid.descriptor_id = host.types().describe(int64_type()).id;
    valid.payload = std::int64_t{5};
    auto other_valid = browser::BrowserPreparedValue{};
    other_valid.kind = browser::BrowserPreparedValue::Kind::integer64;
    other_valid.descriptor_id = host.types().describe(int64_type()).id;
    other_valid.payload = std::int64_t{7};
    auto initial = browser::BrowserPreparedValue{};
    initial.kind = browser::BrowserPreparedValue::Kind::time_series_list;
    initial.descriptor_id = host.types().describe(TSL<TS<i64>, 3>::type()).id;
    auto &initial_entries = initial.payload.emplace<browser::BrowserPreparedValueEntries>();
    initial_entries.push_back(
        {browser::BrowserPreparedValueEntry::Operation::tick, 0, {}, std::move(other_valid)});
    initial_entries.push_back({browser::BrowserPreparedValueEntry::Operation::tick, 1, {}, std::move(valid)});
    REQUIRE(host.write(0, initial));
    REQUIRE(host.evaluate(start_time + std::chrono::microseconds{1}, 1).outputs.size() == 1);

    auto invalid = browser::BrowserPreparedValue{};
    invalid.kind = browser::BrowserPreparedValue::Kind::null_value;
    auto update = browser::BrowserPreparedValue{};
    update.kind = browser::BrowserPreparedValue::Kind::time_series_list;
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
    REQUIRE(observed->value.kind == browser::BrowserPreparedValue::Kind::time_series_list);
    const auto &entries = std::get<browser::BrowserPreparedValueEntries>(observed->value.payload);
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].index == 1);
    CHECK(entries[0].value.kind == browser::BrowserPreparedValue::Kind::null_value);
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

TEST_CASE("browser type descriptors preserve nested types and field order",
          "[feature:browser][browser][types][descriptor]") {
    auto types = browser::BrowserTypes{};
    const auto &dictionary = types.describe(scalar_type_traits<Dict<string, List<i64>>>::type());
    REQUIRE(dictionary.kind == browser::BrowserTypeKind::dictionary);
    REQUIRE(dictionary.children.size() == 2);
    CHECK(types.descriptor(dictionary.children[0]).kind == browser::BrowserTypeKind::string);

    const auto &list = types.descriptor(dictionary.children[1]);
    const auto *dictionary_address = &dictionary;
    REQUIRE(list.kind == browser::BrowserTypeKind::list);
    REQUIRE(list.children.size() == 1);
    CHECK(types.descriptor(list.children[0]).kind == browser::BrowserTypeKind::integer64);
    CHECK(types.descriptor_count() == 4);

    types.describe(scalar_type_traits<List<string>>::type());
    CHECK(&types.descriptor(dictionary.id) == dictionary_address);
    CHECK(types.descriptor(dictionary.id).children[1] == list.id);
}

TEST_CASE("browser time series list descriptors include fixed extent",
          "[feature:browser][browser][types][descriptor]") {
    auto types = browser::BrowserTypes{};
    const auto &fixed = types.describe(TSL<TS<i64>, 3>::type());
    CHECK(fixed.kind == browser::BrowserTypeKind::time_series_list);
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
    prepared.kind = browser::BrowserPreparedValue::Kind::handle;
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
    input_value.kind = browser::BrowserPreparedValue::Kind::handle;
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
    REQUIRE(decoded->value.kind == browser::BrowserPreparedValue::Kind::handle);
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
