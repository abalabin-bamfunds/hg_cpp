#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/time_series/tsl/tsl_storage.hpp>
#include <hg/time_series/details/contained_time_series_layout.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <memory_resource>
#include <vector>

using namespace hg;

TEST_CASE("fixed list changes cross bitset word boundaries",
          "[value][time_series][tsl][series:fixed-tsl][feature:time-series-storage][transition:update]") {
    auto changes = details::fixed_time_series_list_changes<65>{};
    const auto first_time = MIN_DT + std::chrono::microseconds{1};

    CHECK(changes.mark(0, first_time));
    CHECK(changes.mark(63, first_time));
    CHECK(changes.mark(64, first_time));
    CHECK_FALSE(changes.mark(64, first_time));
    CHECK(std::vector<std::size_t>{changes.begin(), changes.end()} == std::vector<std::size_t>{0, 63, 64});

    const auto second_time = first_time + std::chrono::microseconds{1};
    CHECK(changes.mark(1, second_time));
    CHECK(std::vector<std::size_t>{changes.begin(), changes.end()} == std::vector<std::size_t>{1});
}

TEST_CASE("fixed list validity is derived from its items",
          "[value][time_series][tsl][series:fixed-tsl][feature:time-series-storage]") {
    const auto &runtime_type = cpp_time_series_runtime_type<TSL<TS<i64>, 3>>();
    auto memory = std::pmr::monotonic_buffer_resource{};
    auto allocator = hg::allocator{memory};
    auto *storage = allocator.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
    runtime_type.construct_runtime_value(storage, allocator);

    CHECK_FALSE(runtime_type.collection_valid(storage));

    const auto item = runtime_type.item_layout(1);
    auto &last_updated =
        *reinterpret_cast<TimeSeriesState *>(static_cast<std::byte *>(storage) + item.last_updated_offset);
    const auto published_time = MIN_DT + std::chrono::microseconds{1};
    last_updated.publish(published_time);
    REQUIRE(runtime_type.mark_item_modified(storage, 1, published_time, false, allocator));
    CHECK(runtime_type.collection_valid(storage));

    const auto invalidated_time = MIN_DT + std::chrono::microseconds{2};
    last_updated.invalidate(invalidated_time);
    REQUIRE(runtime_type.mark_item_modified(storage, 1, invalidated_time, true, allocator));
    CHECK_FALSE(runtime_type.collection_valid(storage));

    runtime_type.destroy_value(storage, allocator);
}

TEST_CASE("fixed list runtime items use positional IDs",
          "[value][time_series][tsl][series:fixed-tsl][runtime_type][feature:time-series-storage]") {
    const auto &runtime_type = cpp_time_series_runtime_type<TSL<TS<i64>, 3>>();
    auto memory = std::pmr::monotonic_buffer_resource{};
    auto allocator = hg::allocator{memory};
    auto *storage = allocator.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
    runtime_type.construct_runtime_value(storage, allocator);

    auto ids = std::vector<item_id_t>{};
    runtime_type.for_each_item_id(storage, &ids, [](void *context, item_id_t id) {
        static_cast<std::vector<item_id_t> *>(context)->push_back(id);
    });
    CHECK(runtime_type.item_count(storage) == 3);
    CHECK(ids == std::vector<item_id_t>{0, 1, 2});

    const auto update_time = MIN_DT + std::chrono::microseconds{1};
    auto item = runtime_type.item(storage, 1);
    item.last_updated.publish(update_time);
    *static_cast<int *>(item.value) = 42;

    const auto const_item = runtime_type.item(TimeSeriesState{update_time}, static_cast<const void *>(storage), 1);
    CHECK(&const_item.runtime_type == &cpp_time_series_runtime_type<TS<i64>>());
    CHECK(const_item.last_updated.time() == update_time);
    CHECK(*static_cast<const int *>(const_item.value) == 42);

    runtime_type.destroy_value(storage, allocator);
}

TEST_CASE("fixed list storage reports item cleanup requirements",
          "[value][time_series][tsl][series:fixed-tsl][storage][feature:time-series-storage]") {
    const auto &storage = cpp_time_series_runtime_type<TSL<TS<i64>, 2>>();

    CHECK_FALSE(storage.uses_variable_memory());
    CHECK_FALSE(storage.requires_finalization());
}

TEST_CASE("sparse list storage manages variable item IDs",
          "[value][time_series][tsl][series:sparse-tsl][storage][feature:time-series-storage]") {
    const auto &item_runtime_type = cpp_time_series_runtime_type<TS<i64>>();
    const auto &list_type = static_cast<const TimeSeriesListType &>(TSL<TS<i64>>::type());
    const auto &runtime_type = details::sparse_time_series_list_runtime_type(list_type, item_runtime_type);
    const auto item_layout = details::contained_time_series_layout(item_runtime_type);
    const auto item_value_offset = details::contained_time_series_value_offset(item_runtime_type);

    CHECK(runtime_type.uses_variable_memory());
    CHECK_FALSE(runtime_type.requires_finalization());

    auto memory = std::pmr::monotonic_buffer_resource{};
    auto allocator = hg::allocator{memory};
    auto *value = allocator.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
    runtime_type.construct_runtime_value(value, allocator);
    auto release_value = util::scope_exit{[&]() noexcept { runtime_type.destroy_value(value, allocator); }};

    auto &storage = *static_cast<details::sparse_time_series_list_storage *>(value);
    CHECK(runtime_type.item_count(value) == 0);
    CHECK_FALSE(runtime_type.collection_valid(value));

    const auto insert_time = MIN_DT + std::chrono::microseconds{1};
    REQUIRE(storage.ensure_item(100, item_runtime_type, item_layout, item_value_offset, insert_time, allocator));
    CHECK(storage.contains(100));
    CHECK(runtime_type.item_count(value) == 1);
    CHECK(runtime_type.collection_valid(value));

    auto item = runtime_type.item(value, 100);
    REQUIRE(item.value != nullptr);
    *static_cast<i64 *>(item.value) = 42;
    const auto update_time = insert_time + std::chrono::microseconds{1};
    item.last_updated.publish(update_time);
    CHECK(runtime_type.mark_item_modified(value, 100, update_time, false, allocator));
    CHECK(runtime_type.all_valid(TimeSeriesState{update_time}, value));
    CHECK(*static_cast<const i64 *>(
              runtime_type.item(TimeSeriesState{update_time}, static_cast<const void *>(value), 100).value) == 42);
}
