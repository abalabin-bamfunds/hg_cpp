#include <hg/web/http_client.hpp>
#include <hg/web/protocol.hpp>
#include <hg/web/websocket_client.hpp>

int main() {
    using namespace hg;

    const auto http = hg::web::http_client_impl();
    const auto websocket = hg::web::websocket_client_impl();

    const auto process_requests = graph([](wp<TSD<i64, TSD<i64, TSB<operators::ReceivedMessage>>>>) {
        return operators::nothing[type<TSD<i64, TSD<i64, TSB<operators::SerialisedMessage>>>>]();
    });
    const auto protocol = hg::web::protocol_handler(process_requests);

    return http && websocket && protocol.signature().parameter_count() == 1 ? 0 : 1;
}
