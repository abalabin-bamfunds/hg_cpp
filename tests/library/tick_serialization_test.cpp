#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("serialise and deserialise preserve scalar ticks and invalidations",
          "[feature:operator][feature:time-series-storage][series:value]") {
    const auto round_trip = [](wp<TS<i64>> value) -> wp<> {
        return wp<>{operators::deserialise[type<TS<i64>>](operators::serialise(value))};
    };

    CHECK(hg::run_graph(round_trip, {1, 2, literal::INVALID, literal::SKIP, 3})
              .equals({1, 2, literal::INVALID, literal::SKIP, 3}));
}

TEST_CASE("serialise and deserialise preserve dictionary changes",
          "[feature:operator][feature:time-series-storage][series:tsd]") {
    const auto round_trip = [](wp<TSD<i64, TS<i64>>> value) -> wp<TSD<i64, TS<i64>>> {
        return operators::deserialise[type<TSD<i64, TS<i64>>>](operators::serialise(value))
            .as<TSD<i64, TS<i64>>>();
    };

    CHECK(hg::run_graph(round_trip,
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}, {2, 20}}, {{1, 11}},
                                                     {{2, literal::REMOVE}, {3, 30}},
                                                     literal::INVALID, {{4, 40}}}))
              .equals({{{1, 10}, {2, 20}}, {{1, 11}}, {{2, literal::REMOVE}, {3, 30}}, literal::INVALID,
                       {{4, 40}}}));
}
