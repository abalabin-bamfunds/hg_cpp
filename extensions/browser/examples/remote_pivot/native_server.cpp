#include "inventory_rows.hpp"

#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/operators.hpp>
#include <hg/remote_service.hpp>
#include <hg/run_graph.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/web/http_server.hpp>
#include <hg/web/protocol.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;
using namespace hg::operators;

struct InventorySourceState {
    std::array<row_id_t, 4> rows{};
    std::array<i64, 4> units{20, 10, 30, 40};
    std::array<i64, 4> reserved{2, 1, 3, 4};
    i64 revision{};
    bool initialized{};
};

struct InventorySource {
    In<TS<bool>> tick;
    State<InventorySourceState> state;
    Out<TSF<remote_pivot::InventoryRows>> output;

    void evaluate() const {
        if (!state->initialized) {
            state->rows[0] = output.add(Row<remote_pivot::InventoryRows>{
                .id = 1,
                .warehouse = Cell<string>{std::string_view{"East"}},
                .category = Cell<string>{std::string_view{"Tools"}},
                .units = 20,
                .reserved = 2,
                .revision = 0,
            });
            state->rows[1] = output.add(Row<remote_pivot::InventoryRows>{
                .id = 2,
                .warehouse = Cell<string>{std::string_view{"East"}},
                .category = Cell<string>{std::string_view{"Parts"}},
                .units = 10,
                .reserved = 1,
                .revision = 0,
            });
            state->rows[2] = output.add(Row<remote_pivot::InventoryRows>{
                .id = 3,
                .warehouse = Cell<string>{std::string_view{"West"}},
                .category = Cell<string>{std::string_view{"Tools"}},
                .units = 30,
                .reserved = 3,
                .revision = 0,
            });
            state->rows[3] = output.add(Row<remote_pivot::InventoryRows>{
                .id = 4,
                .warehouse = Cell<string>{std::string_view{"West"}},
                .category = Cell<string>{std::string_view{"Parts"}},
                .units = 40,
                .reserved = 4,
                .revision = 0,
            });
            state->initialized = true;
            return;
        }

        const auto row = static_cast<std::size_t>(state->revision) % state->rows.size();
        const auto units = state->units[row] += 10 + static_cast<i64>(row) * 5;
        const auto reserved = ++state->reserved[row];
        const auto revision = ++state->revision;
        output.set(state->rows[row], RowPatch<remote_pivot::InventoryRows>{
            .units = units,
            .reserved = reserved,
            .revision = revision,
        });
    }
};

} // namespace

int main(int argc, char **argv) {
    const auto host = argc > 1 ? std::string{argv[1]} : std::string{"127.0.0.1"};
    const auto port = argc > 2 ? static_cast<std::uint16_t>(std::stoul(argv[2])) : std::uint16_t{8765};
    const auto site = argc > 3 ? std::filesystem::path{argv[3]} : std::filesystem::path{"build/remote-pivot-wasm/site"};

    auto catalogue = ServiceCatalogue{};
    web::register_http_server(catalogue, {
        .host = host,
        .port = port,
        .static_directories = {{.route_prefix = "/", .directory = site}},
    });

    auto published = RemoteServices{};
    published.publish("public_inventory_stream", remote_pivot::inventory_stream);
    const auto handler = web::protocol_handler(remote_service_handler(published));

    auto stop = std::stop_source{};
    auto failure = std::exception_ptr{};
    auto server = std::jthread([&] {
        try {
            run_graph(
                [&] {
                    const auto inventory = node<InventorySource>()(operators::schedule(timedelta_t{250'000}, false));
                    const auto respond = graph([](wp<TS<bool>> requested,
                                                  wp<TSF<remote_pivot::InventoryRows>> inventory) {
                        return operators::filter_(requested, inventory);
                    });
                    const auto implementation = graph(
                        [respond](wp<TSD<service_client_id_t, TS<bool>>, "subscribe"_n> requests,
                                  wp<TSF<remote_pivot::InventoryRows>> inventory) {
                            return map(respond, requests, pass_through(inventory));
                        });
                    catalogue.register_impl(remote_pivot::inventory_stream, implementation, inventory);

                    (void)web::websocket_handler("/remote", handler)();
                    const auto bound_port = web::http_server();
                    node([host](i64 value) {
                        std::cout << "PORT " << value << std::endl;
                        std::cout << "Browser page: http://" << host << ':' << value << '/' << std::endl;
                    })(bound_port);
                },
                GraphRunOptions{.services = &catalogue, .engine = EvaluationEngine::realtime,
                                .run_time = std::chrono::hours{24}, .stop_token = stop.get_token()});
        } catch (...) {
            failure = std::current_exception();
        }
    });

    std::string line;
    std::getline(std::cin, line);
    stop.request_stop();
    server.join();
    if (failure) std::rethrow_exception(failure);
}
