#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/protocol/details/in_process_transport.hpp>
#include <hg/queue.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/util/buffer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <condition_variable>
#include <exception>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace hg;
using namespace hg::literals;
using namespace hg::operators;

namespace {

struct ReceivedMessage {
    i64 connection_id;
    std::vector<std::string> buffers;
    std::vector<const std::byte *> storage;
};

ScalarValue<List<buffer>> message(std::span<const std::string_view> blocks) {
    auto buffers = std::vector<buffer>{};
    buffers.reserve(blocks.size());
    auto memory = allocator{*std::pmr::new_delete_resource()};
    for (const auto block : blocks) {
        auto bytes = util::buffer::contiguous(block.size(), memory);
        auto writer = util::buffer_writer{bytes};
        writer.write_bytes(std::as_bytes(std::span{block.data(), block.size()}));
        writer.commit();
        buffers.push_back(std::move(bytes));
    }
    return ScalarValue<List<buffer>>{buffers};
}

struct TransportGraph {
    std::shared_ptr<details::InProcessTransport> transport;
    std::vector<ReceivedMessage> messages;
    std::vector<i64> removed_connection_ids;
    GraphWiring wiring;
    WiringPoint output;
    std::unique_ptr<CompiledGraph> compiled;
    GlobalState global_state;
    std::unique_ptr<RuntimeGraph> runtime;

    explicit TransportGraph(std::shared_ptr<details::InProcessTransport> value) : transport{std::move(value)} {
        {
            const auto context = WiringContext{wiring};
            const auto incoming = details::in_process_transport_input(transport);
            const auto observe = node([this](In<TS<i64>> key, In<TS<List<buffer>>> value) {
                auto received = ReceivedMessage{*key, {}, {}};
                if (value.valid()) {
                    const auto buffers = value.value_view();
                    received.buffers.reserve(buffers.size());
                    received.storage.reserve(buffers.size());
                    for (auto index = std::size_t{}; index < buffers.size(); ++index) {
                        const auto buffer = buffers[index].value();
                        const auto bytes = buffer.bytes();
                        received.buffers.emplace_back(reinterpret_cast<const char *>(bytes.data()), bytes.size());
                        received.storage.push_back(bytes.data());
                    }
                }
                messages.push_back(std::move(received));
                return true;
            });
            output = map(observe, "__keys__"_n = keys_(incoming), incoming, "__key_arg__"_n = 0);
            const auto observe_removals = node([this](In<TSD<i64, TS<bool>>> values) {
                values.for_each_removed([&](const auto &key) { removed_connection_ids.push_back(*key); });
            });
            observe_removals(output);
        }
        wiring.finalize();
        compiled = std::make_unique<CompiledGraph>(wiring);
        runtime = std::make_unique<RuntimeGraph>(*compiled, global_state);
    }

    void start(EvaluationTime time) { runtime->start(time); }
    void evaluate(EvaluationTime time) { runtime->evaluate(time); }
    void stop() { runtime->stop(); }
};

} // namespace

TEST_CASE("in-process transport queues complete messages on receiver-local connection IDs",
          "[feature:protocol][feature:queue][series:tsd][scalar:list][scalar:buffer]"
          "[shape:multiple][transition:addition][transition:removal]") {
    const auto server_transport = std::make_shared<details::InProcessTransport>("inproc://server");
    const auto client_transport = std::make_shared<details::InProcessTransport>();
    auto server = TransportGraph{server_transport};
    auto client = TransportGraph{client_transport};

    const auto start = MIN_DT + EvaluationTime::duration{1};
    server.start(start);
    client.start(start);

    const auto first_client_id = client_transport->connect("inproc://server");
    const auto second_client_id = client_transport->connect("inproc://server");
    REQUIRE(first_client_id.has_value());
    REQUIRE(second_client_id.has_value());
    CHECK(*first_client_id != *second_client_id);

    server.evaluate(start + EvaluationTime::duration{1});
    client.evaluate(start + EvaluationTime::duration{1});

    REQUIRE(server.messages.size() == 2);
    REQUIRE(client.messages.size() == 2);
    const auto first_server_id = server.messages[0].connection_id;
    const auto second_server_id = server.messages[1].connection_id;
    CHECK(server.messages[0].buffers.empty());
    CHECK(server.messages[1].buffers.empty());
    CHECK(client.messages[0].connection_id == *first_client_id);
    CHECK(client.messages[1].connection_id == *second_client_id);

    const auto first_request = message(std::array<std::string_view, 2>{"request-", "one"});
    const auto second_request = message(std::array<std::string_view, 2>{"request-", "two"});
    auto first_request_destination = client_transport->destination(*first_client_id);
    auto second_request_destination = client_transport->destination(*second_client_id);
    REQUIRE(first_request_destination.has_value());
    REQUIRE(second_request_destination.has_value());
    REQUIRE(first_request_destination->write(first_request.view()));
    REQUIRE(second_request_destination->write(second_request.view()));
    server.evaluate(start + EvaluationTime::duration{2});

    REQUIRE(server.messages.size() == 4);
    CHECK(server.messages[2].connection_id == first_server_id);
    CHECK(server.messages[2].buffers == std::vector<std::string>{"request-", "one"});
    CHECK(server.messages[2].storage[0] == first_request.view()[0].value().bytes().data());
    CHECK(server.messages[2].storage[1] == first_request.view()[1].value().bytes().data());
    CHECK(server.messages[3].connection_id == second_server_id);
    CHECK(server.messages[3].buffers == std::vector<std::string>{"request-", "two"});

    const auto first_reply = message(std::array<std::string_view, 2>{"reply-", "one"});
    const auto second_reply = message(std::array<std::string_view, 2>{"reply-", "two"});
    auto first_reply_destination = server_transport->destination(first_server_id);
    auto second_reply_destination = server_transport->destination(second_server_id);
    REQUIRE(first_reply_destination.has_value());
    REQUIRE(second_reply_destination.has_value());
    REQUIRE(first_reply_destination->write(first_reply.view()));
    REQUIRE(second_reply_destination->write(second_reply.view()));
    client.evaluate(start + EvaluationTime::duration{2});

    REQUIRE(client.messages.size() == 4);
    CHECK(client.messages[2].connection_id == *first_client_id);
    CHECK(client.messages[2].buffers == std::vector<std::string>{"reply-", "one"});
    CHECK(client.messages[2].storage[0] == first_reply.view()[0].value().bytes().data());
    CHECK(client.messages[2].storage[1] == first_reply.view()[1].value().bytes().data());
    CHECK(client.messages[3].connection_id == *second_client_id);
    CHECK(client.messages[3].buffers == std::vector<std::string>{"reply-", "two"});

    REQUIRE(first_request_destination->queue.write(::literal::TimeSeriesLiteral{
        {first_request_destination->connection_id, ::literal::REMOVE}}));
    server.evaluate(start + EvaluationTime::duration{3});
    CHECK_FALSE(server_transport->destination(first_server_id).has_value());

    client.stop();
    server.evaluate(start + EvaluationTime::duration{4});
    const auto removed_ids = std::array{first_server_id, second_server_id};
    CHECK(std::is_permutation(server.removed_connection_ids.begin(), server.removed_connection_ids.end(),
                              removed_ids.begin(), removed_ids.end()));
    server.stop();
}

TEST_CASE("in-process transport rejects unavailable peers and duplicate listener addresses",
          "[feature:protocol][feature:queue][transition:lifecycle]") {
    const auto first_transport = std::make_shared<details::InProcessTransport>("inproc://duplicate");
    const auto second_transport = std::make_shared<details::InProcessTransport>("inproc://duplicate");
    const auto client_transport = std::make_shared<details::InProcessTransport>();
    auto first = TransportGraph{first_transport};
    auto second = TransportGraph{second_transport};
    auto client = TransportGraph{client_transport};
    const auto start = MIN_DT + EvaluationTime::duration{1};

    client.start(start);
    CHECK_FALSE(client_transport->connect("inproc://missing").has_value());

    first.start(start);
    CHECK_THROWS_AS(second.start(start), std::invalid_argument);
    first.stop();
    client.stop();
}

TEST_CASE("in-process transport disconnect removes both sides and permits reconnect",
          "[feature:protocol][feature:queue][transition:lifecycle][transition:removal]") {
    const auto server_transport = std::make_shared<details::InProcessTransport>("inproc://disconnect");
    const auto client_transport = std::make_shared<details::InProcessTransport>();
    auto server = TransportGraph{server_transport};
    auto client = TransportGraph{client_transport};
    const auto start = MIN_DT + EvaluationTime::duration{1};
    server.start(start);
    client.start(start);

    const auto client_id = client_transport->connect("inproc://disconnect");
    REQUIRE(client_id.has_value());
    client.evaluate(start + EvaluationTime::duration{1});
    server.evaluate(start + EvaluationTime::duration{1});

    const auto client_destination = client_transport->destination(*client_id);
    REQUIRE(client_destination.has_value());
    const auto server_id = client_destination->connection_id;
    REQUIRE(server_transport->destination(server_id).has_value());

    client_transport->disconnect(*client_id);
    client_transport->disconnect(*client_id);
    client_transport->disconnect(-1);
    client.evaluate(start + EvaluationTime::duration{2});
    server.evaluate(start + EvaluationTime::duration{2});

    CHECK_FALSE(client_transport->destination(*client_id).has_value());
    CHECK_FALSE(server_transport->destination(server_id).has_value());
    CHECK(std::find(client.removed_connection_ids.begin(), client.removed_connection_ids.end(), *client_id) !=
          client.removed_connection_ids.end());
    CHECK(std::find(server.removed_connection_ids.begin(), server.removed_connection_ids.end(), server_id) !=
          server.removed_connection_ids.end());

    const auto reconnected_id = client_transport->connect("inproc://disconnect");
    REQUIRE(reconnected_id.has_value());
    CHECK(*reconnected_id != *client_id);
    const auto reconnected_destination = client_transport->destination(*reconnected_id);
    REQUIRE(reconnected_destination.has_value());
    const auto reconnected_server_id = reconnected_destination->connection_id;
    CHECK(reconnected_server_id != server_id);
    client.evaluate(start + EvaluationTime::duration{3});
    server.evaluate(start + EvaluationTime::duration{3});
    CHECK(client_transport->destination(*reconnected_id).has_value());
    CHECK(server_transport->destination(reconnected_server_id).has_value());

    client.stop();
    server.evaluate(start + EvaluationTime::duration{4});
    server.stop();
}

TEST_CASE("in-process transport accepts concurrent writes from independent destination handles",
          "[feature:protocol][feature:realtime][feature:queue][shape:multiple]") {
    const auto transport = std::make_shared<details::InProcessTransport>("inproc://concurrent");
    auto ready_mutex = std::mutex{};
    auto ready_changed = std::condition_variable{};
    auto ready = false;
    auto received_mutex = std::mutex{};
    auto received_changed = std::condition_variable{};
    auto received = std::vector<i64>{};
    auto failure = std::exception_ptr{};
    auto stop_source = std::stop_source{};

    auto receiver = std::jthread{[&] {
        try {
            run_graph(
                [&] {
                    const auto incoming = details::in_process_transport_input(transport);
                    const auto observe = node([&](In<TSD<i64, TS<List<buffer>>>> messages) {
                        messages.for_each_modified_key_value([&](const auto &key, const auto &value) {
                            if (value.valid() && value.value_view().size() != 0) {
                                const auto lock = std::scoped_lock{received_mutex};
                                received.push_back(*key);
                                received_changed.notify_all();
                            }
                        });
                    });
                    observe(incoming);
                    const auto announce_ready = node([&] {
                        const auto lock = std::scoped_lock{ready_mutex};
                        ready = true;
                        ready_changed.notify_all();
                    });
                    announce_ready();
                },
                GraphRunOptions{.engine = EvaluationEngine::realtime,
                                .run_time = std::chrono::seconds{5},
                                .stop_token = stop_source.get_token()});
        } catch (...) {
            {
                const auto lock = std::scoped_lock{ready_mutex, received_mutex};
                failure = std::current_exception();
            }
            ready_changed.notify_all();
            received_changed.notify_all();
        }
    }};

    auto ready_lock = std::unique_lock{ready_mutex};
    const auto started = ready_changed.wait_for(ready_lock, std::chrono::seconds{5}, [&] {
        return ready || failure != nullptr;
    }) && ready;
    ready_lock.unlock();
    if (!started) {
        stop_source.request_stop();
        receiver.join();
        if (failure != nullptr) {
            std::rethrow_exception(failure);
        }
        FAIL("in-process transport receiver graph did not start");
    }

    const auto first_client_id = transport->connect("inproc://concurrent");
    const auto second_client_id = transport->connect("inproc://concurrent");
    REQUIRE(first_client_id.has_value());
    REQUIRE(second_client_id.has_value());
    auto first_destination = transport->destination(*first_client_id);
    auto second_destination = transport->destination(*second_client_id);
    REQUIRE(first_destination.has_value());
    REQUIRE(second_destination.has_value());
    const auto expected_ids = std::array{first_destination->connection_id, second_destination->connection_id};

    const auto first_payload = message(std::array<std::string_view, 1>{"first"});
    const auto second_payload = message(std::array<std::string_view, 1>{"second"});
    auto start_writers = std::barrier{3};
    auto first_accepted = false;
    auto second_accepted = false;
    auto first_writer = std::jthread{[&destination = *first_destination, &first_payload, &start_writers,
                                      &first_accepted]() mutable {
        start_writers.arrive_and_wait();
        first_accepted = destination.write(first_payload.view());
    }};
    auto second_writer = std::jthread{[&destination = *second_destination, &second_payload, &start_writers,
                                       &second_accepted]() mutable {
        start_writers.arrive_and_wait();
        second_accepted = destination.write(second_payload.view());
    }};
    start_writers.arrive_and_wait();
    first_writer.join();
    second_writer.join();
    CHECK(first_accepted);
    CHECK(second_accepted);

    auto received_lock = std::unique_lock{received_mutex};
    const auto both_received = received_changed.wait_for(received_lock, std::chrono::seconds{5}, [&] {
        return received.size() == 2 || failure != nullptr;
    }) && received.size() == 2;
    received_lock.unlock();
    stop_source.request_stop();
    receiver.join();
    if (failure != nullptr) {
        std::rethrow_exception(failure);
    }
    REQUIRE(both_received);
    CHECK(std::is_permutation(received.begin(), received.end(), expected_ids.begin(), expected_ids.end()));
}

TEST_CASE("in-process transport can register again after its graph stops",
          "[feature:protocol][feature:queue][transition:lifecycle]") {
    const auto transport = std::make_shared<details::InProcessTransport>("inproc://reusable");
    const auto start = MIN_DT + EvaluationTime::duration{1};

    {
        auto graph = TransportGraph{transport};
        graph.start(start);
        graph.stop();
    }
    {
        auto graph = TransportGraph{transport};
        graph.start(start + EvaluationTime::duration{1});
        graph.stop();
    }
}
