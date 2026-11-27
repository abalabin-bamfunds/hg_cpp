#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/map.hpp>
#include <hg/operators.hpp>
#include <hg/remote_service.hpp>
#include <hg/run_graph.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/web/http_server.hpp>
#include <hg/web/protocol.hpp>

#include <exception>
#include <chrono>
#include <cstddef>
#include <iostream>
#include <span>
#include <stop_token>
#include <string>
#include <thread>

namespace {

using namespace hg;
using namespace hg::literals;
using namespace hg::operators;

const auto echo = service<auto(TS<i64>) -> TS<i64>>{"browser_remote_echo", {"value"}};
const auto echo_bytes = service<auto(TS<bytes>) -> TS<bytes>>{"browser_remote_bytes", {"value"}};

} // namespace

int main() {
    auto catalogue = ServiceCatalogue{};
    web::register_http_server(catalogue, {.host = "127.0.0.1", .port = 0});

    auto published = RemoteServices{};
    published.publish("public_echo", echo);
    published.publish("public_bytes", echo_bytes);
    const auto add_one = node([](i64 value) { return value + 1; });
    const auto implementation = graph([add_one](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> requests) {
        return map(add_one, requests);
    });
    catalogue.register_impl(echo, implementation);
    const auto echo_bytes_request = node([](In<TS<service_client_id_t>>, std::span<const std::byte> value) {
        return value;
    });
    const auto bytes_implementation = graph([echo_bytes_request](
                                                wp<TSD<service_client_id_t, TS<bytes>>, "value"_n> requests) {
        return map(echo_bytes_request, requests, "__key_arg__"_n = 0);
    });
    catalogue.register_impl(echo_bytes, bytes_implementation);

    const auto handler = web::protocol_handler(remote_service_handler(published));
    auto stop = std::stop_source{};
    auto failure = std::exception_ptr{};
    auto server = std::jthread([&] {
        try {
            run_graph(
                [&] {
                    (void)web::websocket_handler("/remote", handler)();
                    const auto port = web::http_server();
                    node([](i64 bound_port) { std::cout << "PORT " << bound_port << std::endl; })(port);
                },
                GraphRunOptions{.services = &catalogue, .engine = EvaluationEngine::realtime,
                                .run_time = std::chrono::hours{1}, .stop_token = stop.get_token()});
        } catch (...) {
            failure = std::current_exception();
        }
    });

    std::string line;
    std::getline(std::cin, line);
    stop.request_stop();
    server.join();
    if (failure) {
        std::rethrow_exception(failure);
    }
}
