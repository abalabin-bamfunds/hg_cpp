#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("serialise and deserialise preserve scalar ticks and invalidations",
          "[feature:operator][feature:time-series-storage][series:value]") {
    const auto round_trip = [](wp<TS<i64>> value) -> wp<> {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>("buffers"_n = encoded->buffers,
                                                                "symbols"_n = operators::nothing[
                                                                    type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return wp<>{operators::deserialise[type<TS<i64>>](message)};
    };

    CHECK(hg::run_graph(round_trip, {1, 2, literal::INVALID, literal::SKIP, 3})
              .equals({1, 2, literal::INVALID, literal::SKIP, 3}));
}

TEST_CASE("serialise and deserialise preserve dictionary changes",
          "[feature:operator][feature:time-series-storage][series:tsd]") {
    const auto round_trip = [](wp<TSD<i64, TS<i64>>> value) -> wp<TSD<i64, TS<i64>>> {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>("buffers"_n = encoded->buffers,
                                                                "symbols"_n = operators::nothing[
                                                                    type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TSD<i64, TS<i64>>>](message).as<TSD<i64, TS<i64>>>();
    };

    CHECK(hg::run_graph(round_trip,
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}, {2, 20}}, {{1, 11}},
                                                     {{2, literal::REMOVE}, {3, 30}},
                                                     literal::INVALID, {{4, 40}}}))
              .equals({{{1, 10}, {2, 20}}, {{1, 11}}, {{2, literal::REMOVE}, {3, 30}}, literal::INVALID,
                       {{4, 40}}}));
}

TEST_CASE("serialise and deserialise resolve sender symbols in collection payloads",
          "[feature:operator][feature:time-series-storage][series:tsd][scalar:symbol][transition:replay]") {
    const auto sender_key = symbol{"wire.sender.key"};
    const auto sender_value = symbol{"wire.sender.value"};
    const auto local_key = symbol{"wire.receiver.key"};
    const auto local_value = symbol{"wire.receiver.value"};
    const auto unused_sender = symbol{"wire.sender.unused"};
    const auto local_unused = symbol{"wire.receiver.unused"};

    const auto round_trip = [](wp<TSD<symbol, TS<List<symbol>>>> value,
                               wp<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>> mapping) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>("buffers"_n = encoded->buffers,
                                                                "symbols"_n = mapping);
        return operators::deserialise[type<TSD<symbol, TS<List<symbol>>>>](message)
            .as<TSD<symbol, TS<List<symbol>>>>();
    };

    const auto mapping_source = node(
        [=](In<TS<i64>> update, Out<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>> mapping) {
            if (update.value() == 0) {
                mapping[static_cast<i64>(sender_key.id())].set(local_key);
                mapping[static_cast<i64>(sender_value.id())].set(local_value);
                return;
            }
            mapping[static_cast<i64>(unused_sender.id())].set(local_unused);
        });
    const auto round_trip_with_mapping = [&](wp<TSD<symbol, TS<List<symbol>>>> value, wp<TS<i64>> update) {
        return round_trip(value, mapping_source(update));
    };

    const auto actual = hg::run_graph(
        round_trip_with_mapping,
        hg::input<TSD<symbol, TS<List<symbol>>>>({{{sender_key, {sender_value}}}, literal::SKIP}),
        hg::input<TS<i64>>({0, 1}));

    CHECK(actual.equals({{{local_key, {local_value}}}, literal::SKIP}));
}

TEST_CASE("deserialise rejects absent or invalid sender symbol mappings",
          "[feature:operator][feature:time-series-storage][scalar:symbol][transition:replay]") {
    const auto sender = symbol{"wire.sender.unmapped"};
    const auto unrelated_sender = symbol{"wire.sender.unrelated"};
    const auto receive = [](wp<TS<symbol>> value,
                            wp<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>> mapping) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>("buffers"_n = encoded->buffers,
                                                                "symbols"_n = mapping);
        return operators::deserialise[type<TS<symbol>>](message).as<TS<symbol>>();
    };

    const auto absent_mapping = node([](Out<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>> mapping) {});
    const auto absent_receive = [&](wp<TS<symbol>> value) { return receive(value, absent_mapping()); };
    CHECK_THROWS_AS(hg::run_graph(absent_receive, hg::input<TS<symbol>>({sender})), std::invalid_argument);

    const auto missing_mapping = node([&](Out<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>> mapping) {
        mapping[static_cast<i64>(unrelated_sender.id())].set(symbol{"wire.receiver.unrelated"});
    });
    const auto missing_receive = [&](wp<TS<symbol>> value) { return receive(value, missing_mapping()); };
    CHECK_THROWS_AS(hg::run_graph(missing_receive, hg::input<TS<symbol>>({sender})), std::invalid_argument);

    const auto invalid_mapping = node([&](Out<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>> mapping) {
        mapping[static_cast<i64>(sender.id())].invalidate();
    });
    const auto invalid_receive = [&](wp<TS<symbol>> value) { return receive(value, invalid_mapping()); };
    CHECK_THROWS_AS(hg::run_graph(invalid_receive, hg::input<TS<symbol>>({sender})), std::invalid_argument);
}

TEST_CASE("serialise publishes the symbols referenced by each payload",
          "[feature:operator][feature:time-series-storage][scalar:symbol][transition:invalidation]") {
    const auto repeated = symbol{"wire.sidecar.repeated"};
    const auto symbols_from_collection = [](wp<TS<List<symbol>>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        return operators::len_(encoded->symbols);
    };
    const auto symbol_result = hg::run_graph(
        symbols_from_collection,
        hg::input<TS<List<symbol>>>({{repeated, repeated, symbol{}, symbol{""}}, literal::INVALID}));

    CHECK(symbol_result.equals<i64>({2, 0}));

    const auto symbols_from_numbers = [](wp<TS<i64>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        return operators::len_(encoded->symbols);
    };
    const auto numeric_result = hg::run_graph(symbols_from_numbers, {1, literal::INVALID});
    CHECK(numeric_result.equals<i64>({0, 0}));
}

TEST_CASE("serialise and deserialise preserve sparse TSL membership changes",
          "[feature:operator][feature:time-series-storage][series:sparse-tsl]"
          "[transition:addition][transition:update][transition:removal]") {
    const auto round_trip = [](wp<TSL<TS<i64>>> value) -> wp<TSL<TS<i64>>> {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TSL<TS<i64>>>](message).as<TSL<TS<i64>>>();
    };
    const auto values = input<TSL<TS<i64>>>({{{5, 1}, {100, 10}},
                                              {{100, 20}, {5, literal::REMOVE}},
                                              {{100, literal::REMOVE}, {200, 30}}});

    CHECK(hg::run_graph(round_trip, values)
              .equals({{{5, 1}, {100, 10}}, {{100, 20}, {5, literal::REMOVE}},
                       {{100, literal::REMOVE}, {200, 30}}}));
}
