#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/protocol.hpp>
#include <hg/protocol/connection.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/util/buffer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <memory>
#include <optional>
#include <tuple>

using namespace hg;
using namespace hg::literals;

namespace generic_scalar_wire_test {

using ARGS = ScalarVariable<"WIRE_ARGS">;

template <template <typename, auto...> typename Field> struct Identity {
    Field<symbol> identity;
    Field<List<symbol>> metadata;
};

template <template <typename, auto...> typename Field> struct Binding : schema_extends<Identity, Field> {
    Field<ARGS> arguments;
};

} // namespace generic_scalar_wire_test

namespace {

template <template <typename, auto...> typename Field> struct SwitchSerializationRow {
    Field<i64> value;
};

template <bool Native> auto make_switch_serialization_graph() {
    const auto encode = graph([](wp<TSD<i64, TSB<SwitchSerializationRow>>> requests) {
        if constexpr (Native) {
            return operators::serialise(requests, "encoding"_n = operators::native_tick)
                .as<TSB<operators::SerialisedMessage>>();
        } else {
            return operators::serialise(requests).as<TSB<operators::SerialisedMessage>>();
        }
    });

    const auto observe = node([](In<TSD<i64, TSD<i64, TSB<SwitchSerializationRow>>>> requests) {
        const auto request_value = [](const In<TSD<i64, TSB<SwitchSerializationRow>>> &connection) {
            if (!connection.contains(i64{2})) return i64{-1};
            const auto request = connection[i64{2}];
            if (!request.valid() || !request->value.valid()) return i64{-1};
            return request->value.value_view().value();
        };
        if (!requests.contains(i64{2})) return i64{-1};
        if (request_value(requests[i64{1}]) != i64{43}) return i64{-10};
        if (request_value(requests[i64{2}]) != i64{43}) return i64{-20};
        return i64{43};
    });

    return [encode, observe](wp<TSD<i64, TS<i64>>> request_values, wp<TSS<i64>> connections) {
        const auto request_rows = operators::combine(bundle("value"_n = request_values))
                                     .as<TSD<i64, TSB<SwitchSerializationRow>>>();
        const auto send = graph([encode](wp<TS<i64>> connection,
                                        wp<TSD<i64, TSB<SwitchSerializationRow>>> requests) {
            const auto selected = connection == i64{1};
            const auto message = switch_(selected,
                                         cases{case_(true, encode), case_(false, encode)}, requests)
                                     .template as<TSB<operators::SerialisedMessage>>();
            const auto received = bundle<operators::ReceivedMessage>("buffers"_n = message->buffers,
                "symbols"_n = operators::nothing[
                    type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
            if constexpr (Native) {
                return operators::deserialise[type<TSD<i64, TSB<SwitchSerializationRow>>>](
                    received, "encoding"_n = operators::native_tick);
            } else {
                return operators::deserialise[type<TSD<i64, TSB<SwitchSerializationRow>>>](received);
            }
        });
        const auto decoded = map(send, connections, pass_through(request_rows), "__key_arg__"_n = 0)
                                 .template as<TSD<i64, TSD<i64, TSB<SwitchSerializationRow>>>>();
        return observe(decoded);
    };
}

} // namespace

TEST_CASE("a switched mapped encoder includes a newly added request bundle field",
          "[feature:operator][feature:map][feature:switch][feature:reference]"
          "[series:tsd][series:tsb][transition:addition][encoding:wire][encoding:native]") {
    const auto request_values = input<TSD<i64, TS<i64>>>({{{1, 42}}, {{2, 43}}});
    const auto connections = input<TSS<i64>>({{1}, {2}});

    CHECK(run_graph(make_switch_serialization_graph<false>(), request_values, connections).equals<i64>({-1, 43}));
    CHECK(run_graph(make_switch_serialization_graph<true>(), request_values, connections).equals<i64>({-1, 43}));
}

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

TEST_CASE("serialise selects native tick encoding by named wiring argument",
          "[feature:operator][feature:time-series-storage][series:value][encoding:native]") {
    const auto symbol_counts = [](wp<TS<symbol>> value) {
        const auto encoded = operators::serialise(value, "encoding"_n = operators::native_tick)
                                 .as<TSB<operators::SerialisedMessage>>();
        return operators::sample(operators::len_(encoded->buffers), operators::len_(encoded->symbols));
    };

    CHECK(run_graph(symbol_counts, {symbol{"native"}, literal::INVALID}).equals<i64>({0, 0}));
}

TEST_CASE("deserialise selects native tick encoding by named wiring argument",
          "[feature:operator][feature:time-series-storage][series:value][encoding:native]") {
    const auto round_trip = [](wp<TS<i64>> value) {
        const auto encoded = operators::serialise(value, "encoding"_n = operators::native_tick)
                                 .as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TS<i64>>](message, "encoding"_n = operators::native_tick);
    };

    CHECK(run_graph(round_trip, {1, 2, literal::INVALID, literal::SKIP, 3})
              .equals({1, 2, literal::INVALID, literal::SKIP, 3}));
}

TEST_CASE("native deserialise rejects trailing bytes after a tick",
          "[feature:operator][feature:time-series-storage][series:value][encoding:native]") {
    const auto append_trailing = node([](In<TS<List<buffer>>> input, Out<TS<List<buffer>>> output) {
        auto buffers = std::vector<buffer>{};
        const auto input_buffers = input.value_view();
        buffers.reserve(input_buffers.size() + 1);
        for (auto index = std::size_t{}; index < input_buffers.size(); ++index) {
            buffers.push_back(input_buffers[index].value());
        }

        auto storage = buffer::contiguous(1);
        auto trailing = storage;
        auto writer = util::buffer_writer{std::move(storage)};
        writer.write_bytes(std::array{std::byte{0xff}});
        writer.commit();
        buffers.push_back(std::move(trailing));
        output.set_value(ScalarValue<List<buffer>>{std::move(buffers)});
    });
    const auto decode = [append_trailing](wp<TS<i64>> value) {
        const auto encoded = operators::serialise(value, "encoding"_n = operators::native_tick)
                                 .as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = append_trailing(encoded->buffers),
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TS<i64>>](message, "encoding"_n = operators::native_tick);
    };

    CHECK_THROWS_AS(run_graph(decode, {42}), std::invalid_argument);
}

TEST_CASE("native deserialise preserves opaque owning list items without a wire codec",
          "[feature:operator][feature:time-series-storage][scalar:opaque][encoding:native]") {
    auto lifetime = std::weak_ptr<i64>{};
    {
        const auto owner = std::make_shared<i64>(42);
        lifetime = owner;
        const auto source = node([owner](Out<TS<List<Opaque<std::shared_ptr<i64>>>>> output) {
            output.set_value(ScalarValue<List<Opaque<std::shared_ptr<i64>>>>{std::array{owner}});
        });
        const auto observe = node([owner](In<TS<List<Opaque<std::shared_ptr<i64>>>>> input) {
            const auto value = input.value_view()[0].value();
            return value == owner && *value == 42;
        });
        const auto round_trip = [&] {
            const auto encoded = operators::serialise(source(), "encoding"_n = operators::native_tick)
                                     .as<TSB<operators::SerialisedMessage>>();
            const auto message = bundle<operators::ReceivedMessage>(
                "buffers"_n = encoded->buffers,
                "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
            const auto decoded = operators::deserialise[type<TS<List<Opaque<std::shared_ptr<i64>>>>>](
                message, "encoding"_n = operators::native_tick);
            return observe(decoded);
        };

        CHECK(run_graph(round_trip).equals<bool>({true}));
    }
    CHECK(lifetime.expired());
}

TEST_CASE("native deserialise preserves dictionary changes and symbols",
          "[feature:operator][feature:time-series-storage][series:tsd][scalar:symbol][encoding:native]") {
    const auto round_trip = [](wp<TSD<symbol, TS<symbol>>> value) {
        const auto encoded = operators::serialise(value, "encoding"_n = operators::native_tick)
                                 .as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TSD<symbol, TS<symbol>>>](
                   message, "encoding"_n = operators::native_tick)
            .as<TSD<symbol, TS<symbol>>>();
    };

    const auto values = input<TSD<symbol, TS<symbol>>>({{{symbol{"one"}, symbol{"first"}},
                                                         {symbol{"two"}, symbol{"second"}}},
                                                        {{symbol{"one"}, symbol{"updated"}}},
                                                        {{symbol{"two"}, literal::REMOVE},
                                                         {symbol{"three"}, symbol{"third"}}},
                                                        literal::INVALID,
                                                        {{symbol{"four"}, symbol{"fourth"}}}});
    CHECK(run_graph(round_trip, values)
              .equals({{{symbol{"one"}, symbol{"first"}}, {symbol{"two"}, symbol{"second"}}},
                       {{symbol{"one"}, symbol{"updated"}}},
                       {{symbol{"two"}, literal::REMOVE}, {symbol{"three"}, symbol{"third"}}},
                       literal::INVALID,
                       {{symbol{"four"}, symbol{"fourth"}}}}));
}

TEST_CASE("serialise and deserialise preserve a resolved generic scalar schema",
          "[feature:operator][feature:time-series-storage][scalar:hierarchical][schema:generic]") {
    using namespace generic_scalar_wire_test;

    const auto &generic = cpp_scalar_type<Bundle<Binding>>();
    auto type_map = TypeMap{};
    type_map.set(ARGS::type(), &cpp_scalar_type<Tuple<i64, symbol>>());
    const auto &hierarchical = type_cast<HierarchicalScalarType>(generic.resolve(type_map));
    REQUIRE(hierarchical.is_resolved());
    const auto &resolved = static_cast<const ResolvedHierarchicalScalarType &>(hierarchical);

    const auto identity_symbol = symbol{"wire.generic.identity"};
    const auto metadata_symbol = symbol{"wire.generic.metadata"};
    const auto argument_symbol = symbol{"wire.generic.argument"};
    auto identity = ScalarValue<symbol>{identity_symbol};
    auto metadata = ScalarValue<List<symbol>>{std::array{metadata_symbol}};
    auto arguments = ScalarValue<Tuple<i64, symbol>>{std::tuple{i64{42}, argument_symbol}};
    auto memory = allocator{};
    const auto fields = std::array{
        std::optional<Scalar<>>{Scalar<>::from(identity)},
        std::optional<Scalar<>>{Scalar<>::from(metadata)},
        std::optional<Scalar<>>{Scalar<>::from(arguments)},
    };
    const auto value = bundle(memory, resolved.schema(), fields);
    const auto value_view = value.view();
    const auto base_value = Scalar<Bundle<Identity>>::from(value_view);
    const auto make_client = node([base_value](Out<TSD<i64, TS<Bundle<Identity>>>> clients) {
        clients[1].set_value(base_value);
    });
    const auto serialise_value = graph([](wp<TS<Bundle<Identity>>> input) {
        return operators::serialise(input).as<TSB<operators::SerialisedMessage>>();
    });
    const auto deserialise_value = graph([](wp<TSB<operators::ReceivedMessage>> message) {
        return operators::deserialise[type<TS<Bundle<Identity>>>](message);
    });
    const auto round_trip = [&] {
        const auto outgoing = map(serialise_value, make_client())
                                  .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto sent = protocol::protocol_sender(outgoing, operators::nothing[type<TS<bool>>]().as<TS<bool>>());
        const auto incoming = operators::emit(sent->messages).as<TS<List<buffer>>>();
        const auto received = protocol::protocol_receiver(incoming, operators::nothing[type<TS<bool>>]().as<TS<bool>>());
        const auto messages = protocol::protocol_received_messages(
            received->clients, received->symbols.as<TSD<i64, TS<symbol>>>());
        return operators::getitem(map(deserialise_value, messages), i64{1});
    };

    const auto actual = run_graph(round_trip);

    auto valid_outputs = std::size_t{};
    for (auto index = std::size_t{}; index < actual.size(); ++index) {
        const auto output = actual[index];
        if (!output.has_value()) {
            continue;
        }

        ++valid_outputs;
        const auto decoded = output->view();
        CHECK(decoded.equals(value_view));
        CHECK(&decoded.type() == &resolved);
    }
    CHECK(valid_outputs == 1);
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
