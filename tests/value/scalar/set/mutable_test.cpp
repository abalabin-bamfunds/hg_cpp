#include <hg/global_state.hpp>
#include "../shared_storage_test.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>

using namespace hg;

TEST_CASE("a mutable scalar set inserts unique items",
          "[value][scalar][set][scalar:set][mutable][feature:scalar-collection][transition:addition]") {
    auto state = GlobalState{};
    const auto initial = ScalarValue<Set<i64>>{std::array<i64, 1>{1}};
    state.write([&](GlobalState::WriteAccess &values) {
        values.set(util::symbol{"items"}, initial);

        const auto items = values.mutable_at<Set<i64>>("items");
        CHECK(items.insert(2));
        CHECK_FALSE(items.insert(2));
        CHECK(items.contains(1));
        CHECK(items.contains(2));
        CHECK(items.size() == 2);
    });
}

TEST_CASE("a mutable scalar set erases and clears items",
          "[value][scalar][set][scalar:set][mutable][feature:scalar-collection][transition:removal]") {
    auto state = GlobalState{};
    const auto initial = ScalarValue<Set<i64>>{std::array<i64, 2>{1, 2}};
    state.write([&](GlobalState::WriteAccess &values) {
        values.set(util::symbol{"items"}, initial);

        const auto items = values.mutable_at<Set<i64>>("items");
        CHECK(items.erase(1));
        CHECK_FALSE(items.erase(1));
        CHECK_FALSE(items.contains(1));

        items.clear();
        CHECK(items.empty());
    });
}

TEST_CASE("a weakly observed scalar set copies before mutation",
          "[feature:scalar-storage][scalar:set][storage:variable]") {
    auto probe = test::SharedStorageReleaseProbe{};
    auto value = ScalarValue<Set<i64>>{std::array<i64, 2>{1, 2}};
    const auto &runtime = static_cast<const ScalarSetRuntimeType &>(value.runtime_type());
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

    const auto added = ScalarValue<i64>{3};
    mutate([&](void *storage) { CHECK(runtime.insert(storage, details::scalar_data(added), memory)); });
    CHECK(value.view().size() == 3);
    CHECK(value.view().contains(added.view()));

    const auto removed = ScalarValue<i64>{1};
    mutate([&](void *storage) { CHECK(runtime.erase(storage, details::scalar_data(removed), memory)); });
    CHECK(value.view().size() == 2);
    CHECK_FALSE(value.view().contains(removed.view()));

    mutate([&](void *storage) { runtime.clear(storage, memory); });
    CHECK(value.view().empty());

    CHECK_FALSE(runtime.shared_storage(details::scalar_data(value)));
}

TEST_CASE("a weakly observed scalar set keeps its borrowed erase item alive",
          "[feature:scalar-storage][scalar:set][storage:variable]") {
    using Item = Opaque<test::ScalarAliasProbe>;

    auto release_probe = test::SharedStorageReleaseProbe{};
    auto item = ScalarValue<Item>{test::ScalarAliasProbe{7}};
    auto value = ScalarValue<Set<Item>>{std::array{item.view()}};
    const auto &runtime = static_cast<const ScalarSetRuntimeType &>(value.runtime_type());
    auto memory = allocator{};
    auto borrowed_item = details::ScalarData{};
    value.view().for_each([&](Scalar<Item> stored_item) { borrowed_item = details::scalar_data(stored_item); });

    const auto storage = runtime.shared_storage(details::scalar_data(value));
    REQUIRE(storage);
    REQUIRE(storage.lifetime->install_final_release_hook(&release_probe.hook) == &release_probe.hook);
    test::ScalarAliasProbe::dead_accesses = 0;

    CHECK(runtime.erase(const_cast<void *>(details::scalar_data(value).data()), borrowed_item, memory));
    CHECK(test::ScalarAliasProbe::dead_accesses == 0);
    CHECK(release_probe.release_count == 1);
    CHECK(value.view().empty());
}

TEST_CASE("a scalar set releases its temporary retain when copying throws",
          "[feature:scalar-storage][scalar:set][storage:variable]") {
    using Item = Opaque<test::ScalarAliasProbe>;

    auto release_probe = test::SharedStorageReleaseProbe{};
    {
        auto item = ScalarValue<Item>{test::ScalarAliasProbe{7}};
        auto value = ScalarValue<Set<Item>>{std::array{item.view()}};
        const auto &runtime = static_cast<const ScalarSetRuntimeType &>(value.runtime_type());
        auto memory = allocator{};
        const auto storage = runtime.shared_storage(details::scalar_data(value));
        REQUIRE(storage);
        REQUIRE(storage.lifetime->install_final_release_hook(&release_probe.hook) == &release_probe.hook);

        auto inserted = ScalarValue<Item>{test::ScalarAliasProbe{9}};
        test::ScalarAliasProbe::throw_on_copy = true;
        CHECK_THROWS_AS(runtime.insert(const_cast<void *>(details::scalar_data(value).data()),
                                       details::scalar_data(inserted), memory),
                        std::runtime_error);
        test::ScalarAliasProbe::throw_on_copy = false;

        CHECK(release_probe.release_count == 0);
        CHECK(value.view().size() == 1);
        CHECK(value.view().contains(item.view()));
    }
    CHECK(release_probe.release_count == 1);
}
