#include <hg/global_state.hpp>
#include "../shared_storage_test.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>

using namespace hg;

TEST_CASE("a mutable scalar list appends and replaces items",
          "[value][scalar][list][scalar:list][mutable][feature:scalar-collection]") {
    auto state = GlobalState{};
    const auto initial = ScalarValue<List<i64>>{std::array<i64, 1>{1}};
    state.write([&](GlobalState::WriteAccess &values) {
        values.set(util::symbol{"items"}, initial);

        const auto items = values.mutable_at<List<i64>>("items");
        items.append(3);
        items.set(1, 2);

        REQUIRE(items.size() == 2);
        CHECK(items[0] == 1);
        CHECK(items[1] == 2);
    });
}

TEST_CASE("a mutable scalar list erases and clears items",
          "[value][scalar][list][scalar:list][mutable][feature:scalar-collection][transition:removal]") {
    auto state = GlobalState{};
    const auto initial = ScalarValue<List<i64>>{std::array<i64, 3>{1, 2, 3}};
    state.write([&](GlobalState::WriteAccess &values) {
        values.set(util::symbol{"items"}, initial);

        const auto items = values.mutable_at<List<i64>>("items");
        items.erase(1);

        REQUIRE(items.size() == 2);
        CHECK(items[0] == 1);
        CHECK(items[1] == 3);

        items.clear();
        CHECK(items.empty());
    });
}

TEST_CASE("mutable global list storage does not change source or copied values",
          "[value][global_state][scalar][list][mutable][feature:scalar-collection][storage:variable]") {
    auto state = GlobalState{};
    const auto initial = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};

    state.write([&](GlobalState::WriteAccess &values) {
        values.set(util::symbol{"items"}, initial);
        auto snapshot = ScalarValue<List<i64>>{scalar_cast<List<i64>>(values.at("items"))};
        values.set(util::symbol{"snapshot"}, snapshot);

        values.mutable_at<List<i64>>("items").append(3);
        CHECK(snapshot.view().size() == 2);
        CHECK(snapshot.view()[0].value() == 1);
        CHECK(snapshot.view()[1].value() == 2);
    });

    CHECK(initial.view().size() == 2);
    state.read([](const GlobalState::ReadAccess &values) {
        const auto items = scalar_cast<List<i64>>(values.at("items"));
        const auto snapshot = scalar_cast<List<i64>>(values.at("snapshot"));
        CHECK(items.size() == 3);
        CHECK(items[2].value() == 3);
        CHECK(snapshot.size() == 2);
        CHECK(snapshot[0].value() == 1);
        CHECK(snapshot[1].value() == 2);
    });
}

TEST_CASE("a weakly observed scalar list copies before mutation",
          "[feature:scalar-storage][scalar:list][storage:variable]") {
    auto probe = test::SharedStorageReleaseProbe{};
    auto value = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};
    const auto &runtime = static_cast<const ScalarListRuntimeType &>(value.runtime_type());
    auto memory = allocator{};
    auto expected_releases = std::size_t{};

    const auto mutate = [&](auto operation) {
        const auto before = runtime.shared_storage(details::scalar_data(value));
        REQUIRE(before);
        CHECK(before.lifetime->is_unique());
        REQUIRE(before.lifetime->install_final_release_hook(&probe.hook) == &probe.hook);
        CHECK_FALSE(before.lifetime->is_unique());

        operation(const_cast<void *>(details::scalar_data(value).data()));

        const auto after = runtime.shared_storage(details::scalar_data(value));
        CHECK(after.identity != before.identity);
        ++expected_releases;
        CHECK(probe.release_count == expected_releases);
    };

    const auto appended = ScalarValue<i64>{3};
    mutate([&](void *storage) { runtime.append(storage, appended, memory); });
    REQUIRE(value.view().size() == 3);
    CHECK(value.view()[0].value() == 1);
    CHECK(value.view()[1].value() == 2);
    CHECK(value.view()[2].value() == 3);

    const auto replacement = ScalarValue<i64>{4};
    mutate([&](void *storage) { runtime.set(storage, 1, replacement); });
    CHECK(value.view()[1].value() == 4);

    mutate([&](void *storage) { runtime.erase(storage, 0, memory); });
    REQUIRE(value.view().size() == 2);
    CHECK(value.view()[0].value() == 4);
    CHECK(value.view()[1].value() == 3);

    mutate([&](void *storage) { runtime.clear(storage, memory); });
    CHECK(value.view().empty());

    CHECK_FALSE(runtime.shared_storage(details::scalar_data(value)));
}
