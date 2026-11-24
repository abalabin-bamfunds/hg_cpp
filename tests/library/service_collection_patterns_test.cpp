#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/run_graph.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/service_feedback.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tss/tss_type.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;
using namespace hg::util::literals;

namespace {

template <template <typename, auto...> typename Field> struct CollectionReply {
    Field<TSD<i64, TS<i64>>> values;
    Field<TSS<i64>> keys;
};

} // namespace

TEST_CASE("a service returns collection-valued bundle fields",
          "[feature:service][feature:map][series:tsb][series:tsd][series:tss]"
          "[schema:named][shape:nested][transition:update][transition:invalidation]") {
    const auto lookup =
        service<auto(TSD<i64, TS<i64>>, TSS<i64>)->TSB<CollectionReply>>{"collections", {"values", "keys"}};

    const auto make_reply =
        graph("name"_n = "make_collection_reply", [](wp<TSD<i64, TS<i64>>> values, wp<TSS<i64>> keys) {
            return bundle<CollectionReply>("values"_n = values, "keys"_n = keys);
        });

    const auto implementation =
        graph("name"_n = "collections_impl",
              [&](wp<TSD<service_client_id_t, TSD<i64, TS<i64>>>, "values"_n> values,
                  wp<TSD<service_client_id_t, TSS<i64>>, "keys"_n> keys) { return map(make_reply, values, keys); });

    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(lookup, implementation);

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSS<i64>> keys) { return lookup(values, keys); };

    const auto actual =
        run_graph(tested, GraphRunOptions{.services = &catalogue},
                  {{{1, 10}, {2, 20}},
                   {{1, 11}},
                   {{2, literal::REMOVE}},
                   literal::INVALID,
                   {{1, 12}},
                   literal::INVALID,
                   {{1, 13}}},
                  {{1, 2}, literal::SKIP, {literal::REMOVED(2)}, literal::SKIP, literal::SKIP, literal::INVALID, {1}});

    CAPTURE(actual);
    CHECK(actual.equals({{{"values", {{1, 10}, {2, 20}}}, {"keys", {1, 2}}},
                         {{"values", {{1, 11}}}},
                         {{"values", {{2, literal::REMOVE}}}, {"keys", {literal::REMOVED(2)}}},
                         {{"values", literal::INVALID}},
                         {{"values", {{1, 12}}}},
                         literal::INVALID,
                         {{"values", {{1, 13}}}, {"keys", {1}}}}));
}

const auto capture_collection_replies =
    node([](In<TSD<i64, TSB<CollectionReply>>> input, Out<TSD<i64, TSB<CollectionReply>>> output) {
        output.copy_tick(input);
    });

TEST_CASE("a late subscription client samples held collection fields",
          "[feature:service][feature:map][feature:nested-graph]"
          "[series:tss][series:tsd][series:tsb][schema:named][transition:addition][transition:removal]") {
    const auto lookup =
        subscription_service<auto(TS<i64, TimeSeriesGuarantee::final>)->TSB<CollectionReply>>{"held", {"key"}};

    const auto make_reply = node([](Out<TSD<i64, TSB<CollectionReply>>> output) {
        output[7]->values[1].set(10);
        output[7]->values[2].set(20);
        output[7]->keys.apply({1, 2});
    });

    const auto implementation = graph("name"_n = "held_collection_impl", [&](wp<TSS<i64>>) { return make_reply(); });

    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(lookup, implementation);

    const auto final_key = node([](i64 key, Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(key); });

    const auto client =
        graph("name"_n = "held_collection_client", [&](wp<TS<i64>> value) { return lookup(final_key(value)); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> clients) { return capture_collection_replies(map(client, clients)); };

    CHECK(run_graph(tested, GraphRunOptions{.services = &catalogue},
                    {{{1, 7}}, literal::SKIP, {{2, 7}}, {{1, literal::REMOVE}}, {{1, 7}}})
              .equals({{{1, {{"values", {{1, 10}, {2, 20}}}, {"keys", {1, 2}}}}},
                       literal::SKIP,
                       {{2, {{"values", {{1, 10}, {2, 20}}}, {"keys", {1, 2}}}}},
                       {{1, literal::REMOVE}},
                       {{1, {{"values", {{1, 10}, {2, 20}}}, {"keys", {1, 2}}}}}}));
}

TEST_CASE("a reference service forwards collection references in bundle fields",
          "[feature:service][feature:reference][series:tsb][series:tsd][series:tss]"
          "[schema:named][representation:free][binding:reference-to-reference]"
          "[transition:update][transition:removal]") {
    const auto snapshot = reference_service<auto()->TSB<CollectionReply>>{"collection_snapshot"};

    const auto implementation =
        graph("name"_n = "collection_snapshot_impl", [](wp<TSD<i64, TS<i64>>> values, wp<TSS<i64>> keys) {
            return bundle<CollectionReply>("values"_n = values.as<REF<TSD<i64, TS<i64>>>>(),
                                           "keys"_n = keys.as<REF<TSS<i64>>>());
        });

    auto catalogue = ServiceCatalogue{};

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSS<i64>> keys) {
        catalogue.register_impl(snapshot, implementation, values, keys);
        return snapshot();
    };

    CHECK(run_graph(tested, GraphRunOptions{.services = &catalogue},
                    {{{1, 10}, {2, 20}}, {{1, 11}}, {{2, literal::REMOVE}}},
                    {{1, 2}, literal::SKIP, {literal::REMOVED(2)}})
              .equals({{{"values", {{1, 10}, {2, 20}}}, {"keys", {1, 2}}},
                       {{"values", {{1, 11}}}},
                       {{"values", {{2, literal::REMOVE}}}, {"keys", {literal::REMOVED(2)}}}}));
}

TEST_CASE("shared subscription clients keep collection replies until the last client leaves",
          "[feature:service][feature:map][feature:nested-graph][series:tss][series:tsd][series:tsb]"
          "[schema:named][transition:addition][transition:removal]") {
    const auto lookup =
        subscription_service<auto(TS<i64, TimeSeriesGuarantee::final>)->TSB<CollectionReply>>{"shared", {"key"}};

    const auto respond = node([](In<TSS<i64>> requests, Out<TSD<i64, TSB<CollectionReply>>> replies) {
        requests.for_each_removed([&](const auto &key) { replies.erase(key); });
        requests.for_each_added([&](const auto &key) {
            replies[key]->values[*key].set(*key * 10);
            replies[key]->keys.insert(*key);
        });
    });

    const auto implementation =
        graph("name"_n = "shared_collection_impl", [&](wp<TSS<i64>> requests) { return respond(requests); });

    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(lookup, feedback_service_implementation(lookup, implementation));

    const auto final_key = node([](i64 key, Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(key); });

    const auto client =
        graph("name"_n = "shared_collection_client", [&](wp<TS<i64>> value) { return lookup(final_key(value)); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> clients) { return capture_collection_replies(map(client, clients)); };

    CHECK(run_graph(tested, GraphRunOptions{.services = &catalogue},
                    {{{1, 7}},
                     literal::SKIP,
                     {{2, 7}},
                     {{1, literal::REMOVE}},
                     {{2, literal::REMOVE}},
                     {{1, 7}},
                     literal::SKIP})
              .equals({{{1, literal::INVALID}},
                       {{1, {{"values", {{7, 70}}}, {"keys", {7}}}}},
                       {{2, {{"values", {{7, 70}}}, {"keys", {7}}}}},
                       {{1, literal::REMOVE}},
                       {{2, literal::REMOVE}},
                       {{1, literal::INVALID}},
                       {{1, {{"values", {{7, 70}}}, {"keys", {7}}}}}}));
}
