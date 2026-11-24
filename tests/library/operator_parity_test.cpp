#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>

#include <catch2/catch_test_macros.hpp>

#include <optional>

using namespace hg;

TEST_CASE("duration lag preserves partial fixed TSL updates",
          "[feature:operator][series:fixed-tsl][transition:update]") {
    const auto delayed_sum = [](wp<TSL<TS<i64>, 2>> values) {
        return operators::sum_(operators::lag(values, timedelta_t{1}));
    };

    CHECK(hg::run_graph(delayed_sum, {{{0, 1}, {1, 10}}, {{0, 2}}, {{1, 20}}})
              .equals<i64>({std::nullopt, 11, 12, 22}));
}
