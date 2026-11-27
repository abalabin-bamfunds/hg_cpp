#include <hg/browser/adaptor_definition.hpp>
#include <hg/browser/browser_types.hpp>
#include <hg/browser/browser_values.hpp>
#include <hg/browser/services.hpp>
#include <hg/browser/wasm.hpp>
#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tss/tss_type.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>

#include "../provider_time_series.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

using namespace hg;

namespace {

template <template <typename, auto...> typename Field> struct IntegrationBundleSchema {
    Field<TS<i64>> count;
    Field<TSL<TS<string>, 2>> labels;
};

struct IntegrationWord {
    i64 amount;
};

using IntegrationBlob = Tuple<bytes>;

const ResolvedHierarchicalScalarType &integration_blob_metadata_type() {
    static const auto fields = std::array{SchemaField{util::symbol{"size"}, &int64_type(), false}};
    static const auto &schema = hg::schema(util::symbol{"IntegrationBlobMetadata"}, new_runtime_schema_id(), nullptr,
                                           fields);
    return hierarchical_scalar_type(schema);
}

const Schema &integration_blob_view_schema() {
    static const auto fields =
        std::array{SchemaField{util::symbol{"body"}, &bytes_type(), false},
                   SchemaField{util::symbol{"__proto__"}, &integration_blob_metadata_type(), true}};
    static const auto &schema =
        hg::schema(util::symbol{"IntegrationBlobView"}, new_runtime_schema_id(), nullptr, fields);
    return schema;
}

const auto registered_word = [] {
    auto operations = browser::BrowserScalarOperations{};
    operations.codec_id = "integration.word";
    operations.encoding_version = 1;
    operations.set_describe([](const ScalarType &, browser::BrowserTypeDescriptor &descriptor,
                               browser::BrowserTypes &) {
        descriptor.category = browser::BrowserTypeCategory::integer64;
    });
    operations.set_construct([](const ScalarRuntimeType &, const browser::BrowserPreparedValue &value,
                                browser::BrowserValues &, allocator &memory) {
        auto typed = ScalarValue<Opaque<IntegrationWord>>{
            IntegrationWord{std::get<std::int64_t>(value.payload)}, memory};
        return ScalarValue<>{typed, memory};
    });
    operations.set_view([](Scalar<> value, browser::BrowserValues &values) {
        auto amount = ScalarValue<i64>{scalar_cast<Opaque<IntegrationWord>>(value).value().amount};
        return values.retain(Scalar<>::from(amount));
    });
    return browser::browser_scalar_dispatch().add(cpp_scalar_type<Opaque<IntegrationWord>>(),
                                                   std::move(operations));
}();

const auto registered_blob = [] {
    auto operations = browser::BrowserScalarOperations{};
    operations.codec_id = "integration.blob";
    operations.set_describe([](const ScalarType &, browser::BrowserTypeDescriptor &descriptor,
                               browser::BrowserTypes &types) {
        descriptor.category = browser::BrowserTypeCategory::record;
        descriptor.fields = {{"body", types.describe(bytes_type()).id, false},
                             {"__proto__", types.describe(integration_blob_metadata_type()).id, true}};
    });
    operations.set_construct([](const ScalarRuntimeType &, const browser::BrowserPreparedValue &value,
                                browser::BrowserValues &values, allocator &memory) {
        const auto &fields = std::get<browser::BrowserPreparedValueItems>(value.payload);
        const auto &body_value = fields.at(0);
        auto body = body_value.category == browser::BrowserPreparedValue::Category::handle
                        ? std::make_shared<ScalarValue<bytes>>(
                              scalar_cast<bytes>(values.get(std::get<browser::BrowserValueHandle>(body_value.payload))),
                              memory)
                        : std::make_shared<ScalarValue<bytes>>(
                              std::span<const std::byte>{std::get<std::vector<std::byte>>(body_value.payload)}, memory);
        auto typed = ScalarValue<IntegrationBlob>{std::tuple{body->view()}, memory};
        return ScalarValue<>{typed, memory};
    });
    operations.set_view([](Scalar<> value, browser::BrowserValues &values) {
        const auto body = scalar_cast<IntegrationBlob>(value).get<0>();
        const auto size = static_cast<i64>(scalar_cast<bytes>(body).value().size());
        auto memory = allocator{};
        auto metadata_value = ScalarValue<i64>{size};
        const auto metadata_value_view = metadata_value.view();
        const auto metadata_fields = std::array{
            std::optional<Scalar<>>{Scalar<>::from(metadata_value_view)},
        };
        auto metadata = bundle(memory, integration_blob_metadata_type().schema(), metadata_fields);
        const auto metadata_view = metadata.view();
        const auto view_fields = std::array{
            std::optional<Scalar<>>{Scalar<>::from(body)},
            std::optional<Scalar<>>{Scalar<>::from(metadata_view)},
        };
        auto representation = bundle(memory, integration_blob_view_schema(), view_fields);
        const auto representation_view = representation.view();
        return values.retain(Scalar<>::from(representation_view));
    });
    const auto browser_added = browser::browser_scalar_dispatch().add(cpp_scalar_type<IntegrationBlob>(),
                                                                       std::move(operations));

    auto buffer = ScalarBufferOperations{};
    buffer.set_project<IntegrationBlob>([](auto, ScalarBufferProjectionContext &extent) {
        extent.emplace<ScalarValue<>>();
    });
    buffer.set_write<IntegrationBlob>([](auto value, ScalarBufferWriteContext &writer, allocator &memory) {
        const auto body = value.template get<0>();
        writer.emplace<ScalarValue<>>(Scalar<>::from(body), memory);
    });
    buffer.set_read<IntegrationBlob>([](const ScalarType &, util::buffer_reader &reader, auto consume) {
        const auto &stored = reader.peek<ScalarValue<>>();
        reader.consume<ScalarValue<>>();
        auto memory = allocator{};
        auto body = std::make_shared<ScalarValue<bytes>>(scalar_cast<bytes>(stored), memory);
        auto value = ScalarValue<IntegrationBlob>{std::tuple{body->view()}, memory};
        consume(value.view());
    });
    buffer.set_discard([](const ScalarType &, util::buffer_reader &reader) { reader.skip<ScalarValue<>>(); });
    const auto buffer_added = ScalarDispatch<ScalarBufferOperations>::instance().add(
        cpp_scalar_type<IntegrationBlob>(), std::move(buffer));
    return browser_added && buffer_added;
}();

std::unique_ptr<browser::GraphHost> make_integration_graph(browser::BrowserLimits limits) {
    browser_test::register_browser_provider_time_series_operations();
    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"in"}, util::symbol{"integration"}};
    auto output = browser::AdaptorDefinition{util::symbol{"out"}, util::symbol{"integration"}};
    {
        auto context = WiringContext{wiring};
        output.sink(util::symbol{"tsl"}, input.queue(util::symbol{"tsl"}, TSL<TS<i64>, 3>::type()));
        output.sink(util::symbol{"tsd"}, input.queue(util::symbol{"tsd"},
                                                       TSD<string, TSL<TS<i64>, 2>>::type()));
        output.sink(util::symbol{"scalar"}, input.queue(util::symbol{"scalar"}, TS<i64>::type()));
        output.sink(util::symbol{"batch"},
                    input.queue(util::symbol{"batch"}, TS<List<i64>>::type(), QueueMode::batch));
        output.sink(util::symbol{"text"}, input.queue(util::symbol{"text"}, TS<string>::type()));
        output.sink(util::symbol{"tsb"}, input.queue(util::symbol{"tsb"}, TSB<IntegrationBundleSchema>::type()));
        output.sink(util::symbol{"tss"}, input.queue(util::symbol{"tss"}, TSS<string>::type()));
        output.sink(util::symbol{"providerSeries"},
                    input.queue(util::symbol{"providerSeries"},
                                browser_test::browser_provider_time_series_type()));
        output.sink(util::symbol{"word"}, input.queue(util::symbol{"word"},
                                                        TS<Opaque<IntegrationWord>>::type()));
        output.sink(util::symbol{"blob"}, input.queue(util::symbol{"blob"}, TS<IntegrationBlob>::type()));
    }
    wiring.finalize();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    return std::make_unique<browser::GraphHost>(
        graph, std::vector<std::shared_ptr<const browser::AdaptorDescription>>{
                   input.freeze(wiring, 0), output.freeze(wiring, 100)}, limits);
}

const auto registered_graph = [] {
    browser::register_graph_factory("integration", make_integration_graph);
    return true;
}();

} // namespace

int main() {
    if (!registered_word || !registered_blob || !registered_graph) return 1;

    using namespace hg::literals;
    using VALUE = ScalarVariable<"INTEGRATION_VALUE">;
    using ROUTE = ScalarVariable<"INTEGRATION_ROUTE">;
    auto echo = service<VALUE, ROUTE, auto(TS<VALUE>, ROUTE)->TS<VALUE>>{
        "integration_echo", {"value", "route"}};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(echo, browser::implementation(echo));
    auto application = graph([&] {
        static_cast<void>(browser::client(echo[type<VALUE> = type<i64>], "route"_n = "integration-route"));
    });
    browser::register_graph("service-integration", application, catalogue);
    return 0;
}
