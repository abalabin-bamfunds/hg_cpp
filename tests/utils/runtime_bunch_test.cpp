#include <hg/util/occupancy_index.hpp>
#include <hg/util/runtime_bunch.hpp>

#include "counting_memory_resource.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <memory_resource>
#include <stdexcept>
#include <type_traits>
#include <vector>

using namespace hg;

namespace {

struct alignas(32) item {
    std::uint64_t value;
    std::byte padding[24];
};

struct tracked_item {
    explicit tracked_item(std::uint64_t value) : value{value} { ++live; }
    tracked_item(const tracked_item &) = delete;
    tracked_item &operator=(const tracked_item &) = delete;
    ~tracked_item() { --live; }

    std::uint64_t value;
    static inline auto live = std::size_t{};
};

constexpr auto item_layout = util::runtime_item_layout{sizeof(item), alignof(item)};
constexpr auto byte_layout = util::runtime_item_layout{sizeof(std::byte), alignof(std::byte)};
constexpr auto tracked_item_layout = util::runtime_item_layout{sizeof(tracked_item), alignof(tracked_item)};

} // namespace

TEST_CASE("a runtime contiguous bunch stores a resolved item layout", "[util][bunch][coverage-exempt]") {
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto bunch = util::runtime_contiguous_bunch{};
    auto addresses = std::vector<const void *>{};

    for (auto value = std::uint64_t{}; value < 100; ++value) {
        addresses.push_back(bunch.emplace_back_with(
            item_layout, memory, [&](void *storage) { std::construct_at(static_cast<item *>(storage), value); }));
    }

    REQUIRE(bunch.size() == 100);
    for (auto index = std::uint32_t{}; index < bunch.size(); ++index) {
        CHECK(bunch.get(index, item_layout) == addresses[index]);
        CHECK(static_cast<const item *>(bunch.get(index, item_layout))->value == index);
    }

    bunch.release_with(item_layout, memory,
                       [](void *storage) noexcept { std::destroy_at(static_cast<item *>(storage)); });
}

TEST_CASE("a runtime contiguous bunch releases and reuses trivial storage",
          "[util][bunch][coverage-exempt]") {
    static_assert(std::is_trivially_destructible_v<item>);

    auto memory = counting_memory_resource{};
    auto bunch = util::runtime_contiguous_bunch{};
    const auto append_items = [&](std::uint64_t first, std::uint64_t count) {
        for (auto value = first; value < first + count; ++value) {
            bunch.emplace_back_with(item_layout, memory, [&](void *storage) {
                std::construct_at(static_cast<item *>(storage), item{value, {}});
            });
        }
    };

    append_items(0, 100);
    REQUIRE(bunch.size() == 100);
    REQUIRE(bunch.allocated_block_count() == 4);
    CHECK(static_cast<const item *>(bunch.get(99, item_layout))->value == 99);
    CHECK(memory.allocations() != 0);

    bunch.release_without_destruction(item_layout, memory);
    CHECK(bunch.empty());
    CHECK(bunch.size() == 0);
    CHECK(bunch.allocated_block_count() == 0);
    CHECK(memory.allocations() == 0);

    bunch.release_without_destruction(item_layout, memory);
    CHECK(bunch.empty());
    CHECK(memory.allocations() == 0);

    append_items(100, 40);
    REQUIRE(bunch.size() == 40);
    CHECK(static_cast<const item *>(bunch.get(0, item_layout))->value == 100);
    CHECK(static_cast<const item *>(bunch.get(39, item_layout))->value == 139);

    bunch.release_with(item_layout, memory,
                       [](void *storage) noexcept { std::destroy_at(static_cast<item *>(storage)); });
    CHECK(bunch.empty());
    CHECK(bunch.allocated_block_count() == 0);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a runtime contiguous bunch tracks bulk construction after failure and can be reused",
          "[util][bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto bunch = util::runtime_contiguous_bunch{};
    const auto release_items = [&] {
        bunch.release_with(tracked_item_layout, memory,
                           [](void *storage) noexcept { std::destroy_at(static_cast<tracked_item *>(storage)); });
        CHECK(tracked_item::live == 0);
        CHECK(memory.allocations() == 0);
    };
    const auto check_failure = [&](std::size_t failure_index, std::size_t expected_size,
                                   std::uint32_t expected_blocks) {
        const auto construct = [failure_index](std::size_t index, void *storage) {
            if (index == failure_index) {
                throw std::runtime_error{"bulk item construction failed"};
            }
            std::construct_at(static_cast<tracked_item *>(storage), index);
        };

        CHECK_THROWS_AS(bunch.append_items_with(40, tracked_item_layout, memory, construct), std::runtime_error);
        CHECK(bunch.size() == expected_size);
        CHECK(bunch.allocated_block_count() == expected_blocks);
        CHECK(tracked_item::live == expected_size);
        release_items();
    };

    auto constructor_called = false;
    bunch.append_items_with(0, tracked_item_layout, memory, [&](std::size_t, void *) { constructor_called = true; });
    CHECK_FALSE(constructor_called);
    CHECK(bunch.empty());
    CHECK(memory.allocations() == 0);

    bunch.emplace_back_with(tracked_item_layout, memory, [](void *storage) {
        std::construct_at(static_cast<tracked_item *>(storage), 1000);
    });
    CHECK_THROWS_AS(bunch.append_items_with(2, tracked_item_layout, memory,
                                            [](std::size_t, void *) {
                                                throw std::runtime_error{"bulk item construction failed"};
                                            }),
                    std::runtime_error);
    CHECK(bunch.size() == 1);
    CHECK(bunch.allocated_block_count() == 1);
    CHECK(tracked_item::live == 1);
    release_items();

    check_failure(0, 0, 0);
    check_failure(8, 8, 1);
    check_failure(20, 20, 2);
    check_failure(24, 24, 2);

    const auto construct_until_failure = [](std::size_t index, void *storage) {
        if (index == 20) {
            throw std::runtime_error{"bulk item construction failed"};
        }
        std::construct_at(static_cast<tracked_item *>(storage), index);
    };
    CHECK_THROWS_AS(
        bunch.append_items_with(40, tracked_item_layout, memory, construct_until_failure), std::runtime_error);
    REQUIRE(bunch.size() == 20);
    bunch.append_items_with(5, tracked_item_layout, memory, [](std::size_t index, void *storage) {
        std::construct_at(static_cast<tracked_item *>(storage), index + 100);
    });
    REQUIRE(bunch.size() == 25);
    CHECK(static_cast<const tracked_item *>(bunch.get(7, tracked_item_layout))->value == 7);
    CHECK(static_cast<const tracked_item *>(bunch.get(8, tracked_item_layout))->value == 8);
    CHECK(static_cast<const tracked_item *>(bunch.get(19, tracked_item_layout))->value == 19);
    CHECK(static_cast<const tracked_item *>(bunch.get(24, tracked_item_layout))->value == 124);
    release_items();

    bunch.append_items_with(40, tracked_item_layout, memory, [](std::size_t index, void *storage) {
        std::construct_at(static_cast<tracked_item *>(storage), index + 100);
    });
    REQUIRE(bunch.size() == 40);
    CHECK(bunch.allocated_block_count() == 3);
    CHECK(static_cast<const tracked_item *>(bunch.get(0, tracked_item_layout))->value == 100);
    CHECK(static_cast<const tracked_item *>(bunch.get(39, tracked_item_layout))->value == 139);

    release_items();
}

TEST_CASE("a runtime contiguous bunch appends across the capped block boundary", "[util][bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto bunch = util::runtime_contiguous_bunch{};
    const auto count = static_cast<std::size_t>(byte_layout.first_capped_position) + 2;

    bunch.append_items_with(count, byte_layout, memory, [](std::size_t index, void *storage) {
        std::construct_at(static_cast<std::byte *>(storage), std::byte{static_cast<unsigned char>(index)});
    });

    REQUIRE(bunch.size() == count);
    CHECK(bunch.allocated_block_count() == byte_layout.growth_levels + 1);
    CHECK(*static_cast<const std::byte *>(bunch.get(byte_layout.first_capped_position - 1, byte_layout)) ==
          std::byte{static_cast<unsigned char>(byte_layout.first_capped_position - 1)});
    CHECK(*static_cast<const std::byte *>(bunch.get(byte_layout.first_capped_position, byte_layout)) ==
          std::byte{static_cast<unsigned char>(byte_layout.first_capped_position)});

    bunch.release_without_destruction(byte_layout, memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a runtime sparse bunch shares external positions", "[util][bunch][coverage-exempt]") {
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto positions = util::occupancy_index{};
    auto bunch = util::runtime_sparse_bunch{};

    for (const auto position : {std::uint32_t{2}, std::uint32_t{70}}) {
        REQUIRE(positions.set(position, memory));
        bunch.emplace_at_with(position, item_layout, memory,
                              [&](void *storage) { std::construct_at(static_cast<item *>(storage), position); });
    }

    CHECK(static_cast<const item *>(bunch.get(2, item_layout))->value == 2);
    CHECK(static_cast<const item *>(bunch.get(70, item_layout))->value == 70);

    bunch.release_with(positions, item_layout, memory,
                       [](void *storage) noexcept { std::destroy_at(static_cast<item *>(storage)); });
    positions.release(memory);
}

TEST_CASE("a runtime bunch releases storage after construction fails", "[util][bunch][coverage-exempt]") {
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto bunch = util::runtime_contiguous_bunch{};

    CHECK_THROWS_AS(bunch.emplace_back_with(item_layout, memory, [](void *) { throw std::runtime_error{"failed"}; }),
                    std::runtime_error);
    CHECK(bunch.empty());
    CHECK(bunch.allocated_block_count() == 0);
}

TEST_CASE("a runtime sparse bunch exposes raw storage block bounds", "[util][bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto bunch = util::runtime_sparse_bunch{};

    const auto first = bunch.block_containing(8, item_layout);
    const auto capped = bunch.block_containing(8'184, item_layout);
    const auto last = bunch.block_containing(std::numeric_limits<std::uint32_t>::max(), byte_layout);
    static_assert(std::is_same_v<decltype(first.data), const void *>);

    CHECK(first.first == 8);
    CHECK(first.end == 24);
    CHECK(first.data == nullptr);
    CHECK(capped.first == 8'184);
    CHECK(capped.end == 16'376);
    CHECK(capped.data == nullptr);
    CHECK(last.first <= std::numeric_limits<std::uint32_t>::max());
    CHECK(last.end == std::uint64_t{std::numeric_limits<std::uint32_t>::max()} + 1);
    CHECK(last.data == nullptr);
    CHECK(memory.allocations() == 0);

    auto *item_storage = bunch.emplace_at_with(
        8, item_layout, memory, [](void *storage) { std::construct_at(static_cast<item *>(storage), item{42}); });
    const auto allocated = bunch.block_containing(8, item_layout);
    CHECK(allocated.data == item_storage);

    const auto allocations = memory.allocations();
    CHECK(bunch.block_containing(9, item_layout).data == allocated.data);
    CHECK(memory.allocations() == allocations);

    bunch.erase_at_with(8, item_layout, memory,
                        [](void *storage) noexcept { std::destroy_at(static_cast<item *>(storage)); });
    CHECK(bunch.block_containing(8, item_layout).data == nullptr);

    bunch.release(item_layout, memory);
    CHECK(memory.allocations() == 0);
}
