#include <hg/global_state.hpp>
#include "../shared_storage_test.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <utility>

using namespace hg;

TEST_CASE("a mutable scalar dictionary inserts and replaces entries",
          "[value][scalar][dict][scalar:dict][mutable][feature:scalar-collection][transition:addition]") {
    using Entry = std::pair<i64, i64>;

    auto state = GlobalState{};
    const auto initial = ScalarValue<Dict<i64, i64>>{std::array{Entry{1, 2}}};
    state.write([&](GlobalState::WriteAccess &values) {
        values.set(util::symbol{"items"}, initial);

        const auto items = values.mutable_at<Dict<i64, i64>>("items");
        items.insert_or_assign(1, 3);
        items.insert_or_assign(2, 4);

        CHECK(items.size() == 2);
        CHECK(items.at(1) == 3);
        CHECK(items.at(2) == 4);
    });
}

TEST_CASE("a mutable scalar dictionary erases and clears entries",
          "[value][scalar][dict][scalar:dict][mutable][feature:scalar-collection][transition:removal]") {
    using Entry = std::pair<i64, i64>;

    auto state = GlobalState{};
    const auto initial = ScalarValue<Dict<i64, i64>>{std::array{Entry{1, 2}, Entry{3, 4}}};
    state.write([&](GlobalState::WriteAccess &values) {
        values.set(util::symbol{"items"}, initial);

        const auto items = values.mutable_at<Dict<i64, i64>>("items");
        CHECK(items.erase(1));
        CHECK_FALSE(items.erase(1));
        CHECK_FALSE(items.contains(1));

        items.clear();
        CHECK(items.empty());
    });
}

TEST_CASE("a weakly observed scalar dictionary copies before mutation",
          "[feature:scalar-storage][scalar:dict][storage:variable]") {
    using Entry = std::pair<i64, i64>;

    auto probe = test::SharedStorageReleaseProbe{};
    auto value = ScalarValue<Dict<i64, i64>>{std::array{Entry{1, 2}, Entry{3, 4}}};
    const auto &runtime = static_cast<const ScalarDictRuntimeType &>(value.runtime_type());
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

    const auto key = ScalarValue<i64>{1};
    const auto replacement = ScalarValue<i64>{5};
    mutate([&](void *storage) {
        runtime.insert_or_assign(storage, details::scalar_data(key), details::scalar_data(replacement), memory);
    });
    REQUIRE(value.view().size() == 2);
    CHECK(value.view().at(key.view()).value() == 5);

    mutate([&](void *storage) { CHECK(runtime.erase(storage, details::scalar_data(key), memory)); });
    CHECK(value.view().size() == 1);
    CHECK_FALSE(value.view().contains(key.view()));

    mutate([&](void *storage) { runtime.clear(storage, memory); });
    CHECK(value.view().empty());

    CHECK_FALSE(runtime.shared_storage(details::scalar_data(value)));
}

TEST_CASE("a weakly observed scalar dictionary keeps its borrowed erase key alive",
          "[feature:scalar-storage][scalar:dict][storage:variable]") {
    using Key = Opaque<test::ScalarAliasProbe>;
    using Entry = std::pair<test::ScalarAliasProbe, i64>;

    auto release_probe = test::SharedStorageReleaseProbe{};
    auto value = ScalarValue<Dict<Key, i64>>{std::array{Entry{test::ScalarAliasProbe{1}, 10},
                                                         Entry{test::ScalarAliasProbe{2}, 20}}};
    const auto &runtime = static_cast<const ScalarDictRuntimeType &>(value.runtime_type());
    auto memory = allocator{};
    auto borrowed_key = details::ScalarData{};
    auto has_borrowed_key = false;
    value.view().for_each([&](Scalar<Key> key, Scalar<i64>) {
        if (!has_borrowed_key) {
            borrowed_key = details::scalar_data(key);
            has_borrowed_key = true;
        }
    });
    REQUIRE(has_borrowed_key);

    const auto storage = runtime.shared_storage(details::scalar_data(value));
    REQUIRE(storage);
    REQUIRE(storage.lifetime->install_final_release_hook(&release_probe.hook) == &release_probe.hook);
    test::ScalarAliasProbe::dead_accesses = 0;

    CHECK(runtime.erase(const_cast<void *>(details::scalar_data(value).data()), borrowed_key, memory));
    CHECK(test::ScalarAliasProbe::dead_accesses == 0);
    CHECK(release_probe.release_count == 1);
    CHECK(value.view().size() == 1);
}

TEST_CASE("a weakly observed scalar dictionary keeps its borrowed mapped value alive",
          "[feature:scalar-storage][scalar:dict][storage:variable]") {
    using Mapped = Opaque<test::ScalarAliasProbe>;
    using Entry = std::pair<i64, test::ScalarAliasProbe>;

    auto release_probe = test::SharedStorageReleaseProbe{};
    auto value = ScalarValue<Dict<i64, Mapped>>{std::array{Entry{1, test::ScalarAliasProbe{7}},
                                                            Entry{2, test::ScalarAliasProbe{9}}}};
    const auto &runtime = static_cast<const ScalarDictRuntimeType &>(value.runtime_type());
    auto memory = allocator{};
    const auto first_key = ScalarValue<i64>{1};
    const auto borrowed_value = details::scalar_data(value.view().at(first_key.view()));

    const auto storage = runtime.shared_storage(details::scalar_data(value));
    REQUIRE(storage);
    REQUIRE(storage.lifetime->install_final_release_hook(&release_probe.hook) == &release_probe.hook);
    test::ScalarAliasProbe::dead_accesses = 0;

    const auto new_key = ScalarValue<i64>{3};
    runtime.insert_or_assign(const_cast<void *>(details::scalar_data(value).data()), details::scalar_data(new_key),
                             borrowed_value, memory);
    CHECK(test::ScalarAliasProbe::dead_accesses == 0);
    CHECK(release_probe.release_count == 1);
    CHECK(value.view().at(new_key.view()).value().value == 7);
}
