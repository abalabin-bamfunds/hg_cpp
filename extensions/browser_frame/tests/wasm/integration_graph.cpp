#include <hg/browser/adaptor_definition.hpp>
#include <hg/browser/wasm.hpp>
#include <hg/browser_frame/register.hpp>
#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/type/schema.hpp>

#include <memory>
#include <vector>

namespace {

using namespace hg;

template <template <typename, auto...> typename Field> struct BrowserFrameRows {
    Field<i64> id;
    Field<bool> enabled;
    Field<i64> count;
    Field<double> price;
    Field<string> text;
    Field<symbol> code;

    static SchemaMetadata metadata() { return frame::key_metadata<"id">(); }
};

std::unique_ptr<browser::GraphHost> make_frame_graph(browser::BrowserLimits limits) {
    browser_frame::register_codecs();

    auto wiring = GraphWiring{};
    auto input = browser::AdaptorDefinition{util::symbol{"in"}, util::symbol{"browser-frame"}};
    auto output = browser::AdaptorDefinition{util::symbol{"out"}, util::symbol{"browser-frame"}};
    {
        auto context = WiringContext{wiring};
        output.sink(util::symbol{"columnBoolean"},
                    input.queue(util::symbol{"columnBoolean"}, frame::TSC<bool>::type()));
        output.sink(util::symbol{"column"}, input.queue(util::symbol{"column"}, frame::TSC<i64>::type()));
        output.sink(util::symbol{"columnReal"},
                    input.queue(util::symbol{"columnReal"}, frame::TSC<double>::type()));
        output.sink(util::symbol{"columnText"},
                    input.queue(util::symbol{"columnText"}, frame::TSC<string>::type()));
        output.sink(util::symbol{"columnSymbol"},
                    input.queue(util::symbol{"columnSymbol"}, frame::TSC<symbol>::type()));
        output.sink(util::symbol{"columnValue"},
                    input.queue(util::symbol{"columnValue"}, TS<frame::Column<string>>::type()));
        output.sink(util::symbol{"frame"}, input.queue(util::symbol{"frame"}, frame::TSF<BrowserFrameRows>::type()));
        output.sink(util::symbol{"frameValue"}, input.queue(util::symbol{"frameValue"},
                                                              TS<frame::Frame<BrowserFrameRows>>::type()));
    }
    wiring.finalize();

    auto graph = std::make_shared<CompiledGraph>(wiring);
    return std::make_unique<browser::GraphHost>(
        graph, std::vector<std::shared_ptr<const browser::AdaptorDescription>>{
                   input.freeze(wiring, 0), output.freeze(wiring, 100)}, limits);
}

const auto registered_graph = [] {
    browser::register_graph_factory("browser-frame", make_frame_graph);
    return true;
}();

} // namespace

int main() { return registered_graph ? 0 : 1; }
