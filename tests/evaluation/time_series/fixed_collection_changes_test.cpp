#include <hg/graph.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_input.hpp>
#include <hg/time_series/tsl/tsl_input.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <vector>

using namespace hg;
using namespace hg::literals;

namespace {

template <template <typename, auto...> typename Field> struct BaseBundle {
    Field<TS<i64>> count;
};

template <template <typename, auto...> typename Field> struct DerivedBundle : bundle_extends<BaseBundle, Field> {
    Field<TS<float>> value;
};

} // namespace

TEST_CASE("a typed TSB input reports updates only on its modified tick",
          "[feature:collection-change][series:tsb][schema:named][transition:update][shape:single-node]") {
    auto observations = std::vector<std::array<int, 3>>{};
    const auto inspect = node([&](In<TSB<DerivedBundle>, passive> input, In<TS<i64>>) {
        auto updated_count = std::size_t{};
        input.for_each_updated([&](std::size_t) { ++updated_count; });
        observations.push_back({input.modified(), input.item_updated(0), static_cast<int>(updated_count)});
    });
    const auto graph = [&](wp<TSB<DerivedBundle>> input, wp<TS<i64>> pulse) { inspect(input, pulse); };

    (void)run_graph(graph, {{{"count", 10}, {"value", 2.5F}}, literal::SKIP, literal::SKIP}, {1, 2, 3});

    CHECK(observations == std::vector<std::array<int, 3>>{{1, 1, 2}, {0, 0, 0}, {0, 0, 0}});
}

TEST_CASE("a generic TSB input reports updates only on its modified tick",
          "[feature:collection-change][series:tsb][schema:generic][declaration:generic]"
          "[transition:update][shape:single-node]") {
    auto observations = std::vector<std::array<int, 3>>{};
    const auto inspect = node([&](In<TSB<SCHEMA>, passive> input, In<TS<i64>>) {
        auto updated_count = std::size_t{};
        input.for_each_updated([&](std::size_t) { ++updated_count; });
        observations.push_back({input.modified(), input.item_updated(0), static_cast<int>(updated_count)});
    });
    const auto graph = [&](wp<TSB<DerivedBundle>> input, wp<TS<i64>> pulse) { inspect(input, pulse); };

    (void)run_graph(graph, {{{"count", 10}, {"value", 2.5F}}, literal::SKIP, literal::SKIP}, {1, 2, 3});

    CHECK(observations == std::vector<std::array<int, 3>>{{1, 1, 2}, {0, 0, 0}, {0, 0, 0}});
}

TEST_CASE("a fixed TSL input reports updates only on its modified tick",
          "[feature:collection-change][series:fixed-tsl][transition:update][shape:single-node]") {
    auto observations = std::vector<std::array<int, 3>>{};
    const auto inspect = node([&](In<TSL<TS<i64>, 1>, passive> input, In<TS<i64>>) {
        auto updated_count = std::size_t{};
        input.for_each_updated([&](std::size_t) { ++updated_count; });
        observations.push_back({input.modified(), input[0].modified(), static_cast<int>(updated_count)});
    });
    const auto graph = [&](wp<TSL<TS<i64>, 1>> input, wp<TS<i64>> pulse) { inspect(input, pulse); };

    (void)run_graph(graph, {{{0, 10}}, literal::SKIP, literal::SKIP}, {1, 2, 3});

    CHECK(observations == std::vector<std::array<int, 3>>{{1, 1, 1}, {0, 0, 0}, {0, 0, 0}});
}
