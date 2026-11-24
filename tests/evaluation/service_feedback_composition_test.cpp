#include "service_test_helpers.hpp"

#include <hg/service_feedback.hpp>

#include <algorithm>
#include <vector>

TEST_CASE("a feedback service reply can drive a second service request",
          "[feature:service][feature:feedback][series:tsd][shape:chain][transition:addition]") {
    const auto service = hg::service<auto(TS<i64>)->TS<i64>>{"increment", {"value"}};
    auto handled_client_ids = std::vector<service_client_id_t>{};
    auto handled_values = std::vector<i64>{};

    const auto respond = node([&](In<TSD<service_client_id_t, TS<i64>>> requests,
                                  Out<TSD<service_client_id_t, TS<i64>>> responses) {
        requests.for_each_removed([&](const auto &client_id) { responses.erase(client_id); });
        requests.for_each_modified_key_value([&](const auto &client_id, const auto &value) {
            handled_client_ids.push_back(*client_id);
            handled_values.push_back(*value);
            responses[client_id].set(*value + 1);
        });
    });
    const auto implementation = graph(
        "name"_n = "increment_feedback_impl", [&](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> values) {
            return respond(values);
        });

    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(service, feedback_service_implementation(service, implementation));
    const auto tested = [&](wp<TS<i64>> input) {
        const auto first_reply = service(input);
        return service(first_reply);
    };
    const auto actual = hg::run_graph(tested, GraphRunOptions{.services = &catalogue}, {10});

    CHECK(actual.equals<i64>({std::nullopt, std::nullopt, 12}));
    CHECK(handled_values == std::vector<i64>{10, 11});
    REQUIRE(handled_client_ids.size() == 2);
    CHECK(handled_client_ids[0] != handled_client_ids[1]);
}

TEST_CASE("feedback batches multiple subscription keys for one implementation cycle",
          "[feature:service][feature:feedback][series:tss][series:tsd][shape:multiple]"
          "[transition:addition]") {
    const auto service =
        subscription_service<auto(TS<i64, TimeSeriesGuarantee::final>)->TS<i64>>{"lookup", {"key"}};
    struct RequestCycle {
        std::size_t size;
        std::vector<i64> added;
        std::vector<i64> removed;
    };
    auto request_cycles = std::vector<RequestCycle>{};

    const auto respond = node([&](In<TSS<i64>> requests, Out<TSD<i64, TS<i64>>> responses) {
        auto cycle = RequestCycle{.size = requests.size()};
        requests.for_each_added([&](const auto &key) {
            cycle.added.push_back(*key);
            responses[key].set(*key * 10);
        });
        requests.for_each_removed([&](const auto &key) {
            cycle.removed.push_back(*key);
            responses.erase(key);
        });
        std::ranges::sort(cycle.added);
        std::ranges::sort(cycle.removed);
        request_cycles.push_back(std::move(cycle));
    });
    const auto implementation = graph("name"_n = "lookup_feedback_impl", [&](wp<TSS<i64>> requests) {
        return respond(requests);
    });

    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(service, feedback_service_implementation(service, implementation));
    const auto key_source = node<FinalKeySource<i64>>();
    const auto sum = node([](i64 first, i64 second) { return first + second; });
    const auto tested = [&](wp<TS<i64>> tick) {
        (void)tick;
        const auto first = service(key_source(7));
        const auto second = service(key_source(9));
        return sum(first, second);
    };

    const auto actual = hg::run_graph(tested, GraphRunOptions{.services = &catalogue}, {0});

    CHECK(actual.equals<i64>({std::nullopt, 160}));
    REQUIRE(request_cycles.size() == 1);
    CHECK(request_cycles[0].size == 2);
    CHECK(request_cycles[0].added == std::vector<i64>{7, 9});
    CHECK(request_cycles[0].removed.empty());
}
