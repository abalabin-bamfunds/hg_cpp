#include <hg/util/occupancy_index.hpp>
#include <hg/util/sparse_bunch.hpp>

#include "counting_memory_resource.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>

using namespace hg;

TEST_CASE("sparse bunches share one occupancy index", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    auto keys = util::sparse_bunch<std::uint32_t>{};
    auto values = util::sparse_bunch<std::string>{};

    for (auto position = std::uint32_t{}; position < 9; ++position) {
        keys.emplace_at(position, memory, position);
        values.emplace_at(position, memory, std::to_string(position));
        CHECK(positions.set(position, memory));
    }

    auto *first_key = keys.get(0, positions);
    keys.emplace_at(40, memory, 40);
    values.emplace_at(40, memory, "40");
    CHECK(positions.set(40, memory));

    CHECK(keys.get(0, positions) == first_key);
    CHECK(*values.get(40, positions) == "40");

    for (auto position = std::uint32_t{}; position < 8; ++position) {
        keys.erase_at(position, memory);
        values.erase_at(position, memory);
        CHECK(positions.reset(position));
    }

    CHECK(keys.allocated_block_count() == 2);
    CHECK(values.allocated_block_count() == 2);
    CHECK(keys.get(0, positions) == nullptr);

    keys.release(positions, memory);
    values.release(positions, memory);
    positions.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch releases an empty element block", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    auto values = util::sparse_bunch<std::uint32_t>{};

    values.emplace_at(0, memory, 10);
    values.emplace_at(8, memory, 20);
    CHECK(positions.set(0, memory));
    CHECK(positions.set(8, memory));
    REQUIRE(values.allocated_block_count() == 2);

    values.erase_at(0, memory);
    CHECK(positions.reset(0));
    CHECK(values.allocated_block_count() == 1);

    values.release(positions, memory);
    positions.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch handles growth and capped-block boundaries", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    auto values = util::sparse_bunch<std::uint32_t>{};
    constexpr auto selected = std::array{std::uint32_t{0},      std::uint32_t{7},       std::uint32_t{8},
                                         std::uint32_t{23},     std::uint32_t{24},      std::uint32_t{65'527},
                                         std::uint32_t{65'528}, std::uint32_t{131'063}, std::uint32_t{131'064}};

    for (const auto position : selected) {
        values.emplace_at(position, memory, position + 1);
        CHECK(positions.set(position, memory));
    }

    for (const auto position : selected) {
        REQUIRE(values.get(position, positions) != nullptr);
        CHECK(*values.get(position, positions) == position + 1);
    }

    values.release(positions, memory);
    positions.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch uses its configured maximum block size", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    auto values = util::sparse_bunch<std::uint32_t, 8, 64>{};

    for (auto position = std::uint32_t{}; position != 40; ++position) {
        values.emplace_at(position, memory, position + 1);
        REQUIRE(positions.set(position, memory));
    }

    CHECK(values.block_containing(0).end == 8);
    CHECK(values.block_containing(8).end == 24);
    CHECK(values.block_containing(24).end == 40);
    const auto configured_bytes = memory.allocated_bytes();

    auto accessor = values.accessor();
    for (auto position = std::uint32_t{}; position != 40; ++position)
        CHECK(accessor[position] == position + 1);

    values.release(positions, memory);
    positions.release(memory);
    CHECK(memory.allocations() == 0);
    CHECK(memory.allocated_bytes() == 0);

    auto default_memory = counting_memory_resource{};
    auto default_positions = util::occupancy_index{};
    auto default_values = util::sparse_bunch<std::uint32_t>{};
    for (auto position = std::uint32_t{}; position != 40; ++position) {
        default_values.emplace_at(position, default_memory, position + 1);
        REQUIRE(default_positions.set(position, default_memory));
    }
    CHECK(default_values.block_containing(24).end == 56);
    CHECK(configured_bytes < default_memory.allocated_bytes());
    default_values.release(default_positions, default_memory);
    default_positions.release(default_memory);
    CHECK(default_memory.allocations() == 0);

    auto rounded = util::sparse_bunch<std::uint32_t, 8, 60>{};
    CHECK(rounded.block_containing(8).end == 16);
}

TEST_CASE("a sparse bunch clamps the initial block and allows an element larger than its cap",
          "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    auto small_blocks = util::sparse_bunch<std::uint32_t, 8, 16>{};

    small_blocks.emplace_at(0, memory, 10);
    small_blocks.emplace_at(4, memory, 20);
    REQUIRE(positions.set(0, memory));
    REQUIRE(positions.set(4, memory));
    CHECK(small_blocks.block_containing(0).end == 4);
    CHECK(small_blocks.block_containing(4).end == 8);
    small_blocks.release(positions, memory);
    positions.release(memory);
    CHECK(memory.allocations() == 0);

    auto large_elements = util::sparse_bunch<std::uint64_t, 8, 4>{};
    large_elements.emplace_at(0, memory, 30);
    large_elements.emplace_at(1, memory, 40);
    REQUIRE(positions.set(0, memory));
    REQUIRE(positions.set(1, memory));
    CHECK(large_elements.block_containing(0).end == 1);
    CHECK(large_elements.block_containing(1).end == 2);
    auto accessor = large_elements.accessor();
    CHECK(accessor[0] == 30);
    CHECK(accessor[1] == 40);
    large_elements.release(positions, memory);
    positions.release(memory);
    CHECK(memory.allocations() == 0);
    CHECK(memory.allocated_bytes() == 0);
}

namespace {

struct counted_value {
    explicit counted_value(std::uint32_t value) : value{value} { ++live; }
    ~counted_value() { --live; }

    counted_value(const counted_value &) = delete;
    counted_value &operator=(const counted_value &) = delete;

    std::uint32_t value;

    inline static std::uint32_t live{};
};

} // namespace

TEST_CASE("a sparse bunch constructs a run and rolls back a throwing prefix",
          "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto values = util::sparse_bunch<counted_value>{};
    auto constructed = std::size_t{};

    CHECK_THROWS_AS(values.emplace_run_with(
                        2, 5, memory,
                        [&](counted_value *value) {
                            if (constructed == 3)
                                throw std::runtime_error{"construction failed"};
                            std::construct_at(value, static_cast<std::uint32_t>(constructed++));
                        },
                        [](counted_value *value) noexcept { std::destroy_at(value); }),
                    std::runtime_error);

    CHECK(counted_value::live == 0);
    CHECK(values.allocated_block_count() == 0);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch run releases block storage after allocation failure",
          "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto values = util::sparse_bunch<std::uint32_t>{};
    memory.fail_after(0);

    CHECK_THROWS_AS(values.emplace_run_with(0, 4, memory, [](std::uint32_t *value) {
                        std::construct_at(value, 1);
                    },
                    [](std::uint32_t *value) noexcept { std::destroy_at(value); }),
                    std::bad_alloc);

    CHECK(values.allocated_block_count() == 0);
    memory.allow_allocations();
    values.release_prefix(0, memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch commits and erases a constructed run", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto values = util::sparse_bunch<counted_value>{};
    values.emplace_at(0, memory, 100);
    auto next = std::uint32_t{};
    auto *run = values.emplace_run_with(
        2, 3, memory, [&](counted_value *value) { std::construct_at(value, 200 + next++); },
        [](counted_value *value) noexcept { std::destroy_at(value); });

    REQUIRE(run != nullptr);
    REQUIRE(values.allocated_block_count() == 1);
    CHECK(run[0].value == 200);
    CHECK(run[1].value == 201);
    CHECK(run[2].value == 202);
    CHECK(counted_value::live == 4);

    values.erase_at(0, memory);
    for (auto position = std::uint32_t{2}; position != 5; ++position)
        values.erase_at(position, memory);
    CHECK(counted_value::live == 0);
    CHECK(values.allocated_block_count() == 0);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch run rollback preserves other values in its block",
          "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto values = util::sparse_bunch<counted_value>{};
    values.emplace_at(0, memory, 10);
    values.emplace_at(7, memory, 17);
    auto constructed = std::size_t{};

    CHECK_THROWS_AS(values.emplace_run_with(
                        2, 4, memory,
                        [&](counted_value *value) {
                            if (constructed == 2)
                                throw std::runtime_error{"construction failed"};
                            std::construct_at(value, static_cast<std::uint32_t>(20 + constructed++));
                        },
                        [](counted_value *value) noexcept { std::destroy_at(value); }),
                    std::runtime_error);

    CHECK(counted_value::live == 2);
    CHECK(values.allocated_block_count() == 1);
    CHECK(values[0].value == 10);
    CHECK(values[7].value == 17);
    values.erase_at(0, memory);
    values.erase_at(7, memory);
    CHECK(counted_value::live == 0);
    CHECK(values.allocated_block_count() == 0);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch destroys each occupied value once", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    auto values = util::sparse_bunch<counted_value>{};

    for (const auto position : std::array{std::uint32_t{0}, std::uint32_t{8}, std::uint32_t{40}}) {
        values.emplace_at(position, memory, position);
        CHECK(positions.set(position, memory));
    }
    REQUIRE(counted_value::live == 3);

    values.erase_at(8, memory);
    CHECK(positions.reset(8));
    CHECK(counted_value::live == 2);

    values.release(positions, memory);
    positions.release(memory);
    CHECK(counted_value::live == 0);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a capped sparse bunch destroys each occupied value once", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    auto values = util::sparse_bunch<counted_value, 8, 16>{};

    for (auto position = std::uint32_t{}; position != 10; ++position) {
        values.emplace_at(position, memory, position);
        REQUIRE(positions.set(position, memory));
    }
    REQUIRE(counted_value::live == 10);
    CHECK(values.block_containing(0).end == 4);
    CHECK(values.block_containing(4).end == 8);
    CHECK(values.block_containing(8).end == 12);

    values.erase_at(4, memory);
    CHECK(positions.reset(4));
    CHECK(counted_value::live == 9);
    values.release(positions, memory);
    positions.release(memory);
    CHECK(counted_value::live == 0);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch releases positions from an index", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::index<>{};
    auto values = util::sparse_bunch<counted_value>{};

    for (const auto position : std::array{std::uint32_t{0}, std::uint32_t{8}, std::uint32_t{40}}) {
        values.emplace_at(position, memory, position);
        CHECK(positions.set(position, memory));
    }
    REQUIRE(counted_value::live == 3);

    values.release(positions, memory);
    positions.release(memory);
    CHECK(counted_value::live == 0);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch releases a span with a custom destructor", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto values = util::sparse_bunch<counted_value>{};
    constexpr auto selected = std::array{std::uint32_t{8}, std::uint32_t{0}, std::uint32_t{40}, std::uint32_t{7}};
    auto released_sum = std::uint32_t{};

    for (const auto position : selected) {
        values.emplace_at(position, memory, position);
    }
    REQUIRE(counted_value::live == 4);

    values.release_with(std::span{selected}, memory, [&](counted_value *value) noexcept {
        released_sum += value->value;
        std::destroy_at(value);
    });

    CHECK(released_sum == 55);
    CHECK(counted_value::live == 0);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch releases a constructed prefix", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto values = util::sparse_bunch<counted_value, 1>{};

    for (auto position = std::uint32_t{}; position != 9; ++position) {
        values.emplace_at(position, memory, position);
    }
    REQUIRE(counted_value::live == 9);

    values.release_prefix(9, memory);
    CHECK(counted_value::live == 0);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch exposes raw storage block bounds", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    auto values = util::sparse_bunch<std::uint32_t>{};

    const auto first = values.block_containing(7);
    const auto geometric = values.block_containing(8);
    const auto capped = values.block_containing(65'528);
    const auto last = values.block_containing(std::numeric_limits<std::uint32_t>::max());
    static_assert(std::is_same_v<decltype(first.data), const void *>);

    CHECK(first.first == 0);
    CHECK(first.end == 8);
    CHECK(first.data == nullptr);
    CHECK(geometric.first == 8);
    CHECK(geometric.end == 24);
    CHECK(geometric.data == nullptr);
    CHECK(capped.first == 65'528);
    CHECK(capped.end == 131'064);
    CHECK(capped.data == nullptr);
    CHECK(last.first <= std::numeric_limits<std::uint32_t>::max());
    CHECK(last.end == std::uint64_t{std::numeric_limits<std::uint32_t>::max()} + 1);
    CHECK(last.data == nullptr);
    CHECK(memory.allocations() == 0);

    const auto bytes = util::sparse_bunch<std::byte>{};
    const auto byte_capped = bytes.block_containing(262'136);
    CHECK(byte_capped.first == 262'136);
    CHECK(byte_capped.end == 524'280);

    auto &value = values.emplace_at(8, memory, 42);
    const auto allocated = values.block_containing(8);
    CHECK(allocated.data == &value);

    const auto allocations = memory.allocations();
    CHECK(values.block_containing(9).data == allocated.data);
    CHECK(memory.allocations() == allocations);

    values.erase_at(8, memory);
    CHECK(values.block_containing(8).data == nullptr);

    values.release(positions, memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a sparse bunch relocates overlapping constructed cells", "[sparse_bunch][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    auto values = util::sparse_bunch<std::uint32_t, 64>{};

    for (auto position = std::uint32_t{10}; position != 30; ++position) {
        values.emplace_at(position, memory, position + 100);
        REQUIRE(positions.set(position, memory));
    }
    values.emplace_at(40, memory, 140);
    REQUIRE(positions.set(40, memory));
    REQUIRE(values.allocated_block_count() == 1);

    values.relocate(10, 20, 0);
    values.relocate(10, 10, 10);
    positions.relocate(10, 20, 0);
    positions.relocate(10, 10, 10);
    CHECK(*values.get(10, positions) == 110);
    CHECK(*values.get(29, positions) == 129);
    CHECK(*values.get(40, positions) == 140);

    values.relocate(10, 14, 20);
    positions.relocate(10, 14, 20);
    values.relocate(14, 3, 20);
    positions.relocate(14, 3, 20);

    for (auto position = std::uint32_t{}; position != 64; ++position) {
        if (position >= 3 && position < 23) {
            REQUIRE(values.get(position, positions) != nullptr);
            CHECK(*values.get(position, positions) == position + 107);
            continue;
        }

        if (position == 40) {
            CHECK(*values.get(position, positions) == 140);
            continue;
        }

        CHECK(values.get(position, positions) == nullptr);
    }
    CHECK(values.allocated_block_count() == 1);

    values.release(positions, memory);
    CHECK(values.allocated_block_count() == 0);
    positions.release(memory);
    CHECK(memory.allocations() == 0);
}
