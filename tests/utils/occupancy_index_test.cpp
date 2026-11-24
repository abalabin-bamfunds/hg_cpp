#include <hg/util/occupancy_index.hpp>

#include "counting_memory_resource.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace hg;

TEST_CASE("an occupancy index allocates and reuses positions", "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::occupancy_index{};

    for (auto expected = std::uint32_t{}; expected < 70; ++expected) {
        CHECK(index.acquire(memory) == expected);
    }

    CHECK(index.reset(17));
    CHECK(index.acquire(memory) == 17);
    CHECK(index.size() == 70);

    index.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index stores its first 56 positions without allocation", "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::occupancy_index{};

    for (auto expected = std::uint32_t{}; expected < 56; ++expected) {
        CHECK(index.acquire(memory) == expected);
    }

    CHECK(memory.allocations() == 0);
    CHECK(index.acquire(memory) == 56);
    CHECK(memory.allocations() == 1);

    index.release(memory);
}

TEST_CASE("an occupancy index supports explicit sparse positions", "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::occupancy_index{};

    CHECK(index.set(130, memory));
    CHECK(index.set(2, memory));
    CHECK_FALSE(index.set(130, memory));

    const auto positions = std::vector<std::uint32_t>{index.begin(), index.end()};
    CHECK(positions == std::vector<std::uint32_t>{2, 130});

    CHECK(index.reset(130));
    index.trim(memory);
    CHECK(index.capacity() == 56);

    index.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index handles distant positions and word boundaries", "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::occupancy_index{};

    for (const auto position : std::array{std::uint32_t{0}, std::uint32_t{63}, std::uint32_t{64}, std::uint32_t{65},
                                          std::uint32_t{1'000'000}}) {
        CHECK(index.set(position, memory));
    }

    CHECK(index.contains(0));
    CHECK(index.contains(64));
    CHECK(index.contains(1'000'000));
    CHECK_FALSE(index.contains(999'999));
    CHECK_FALSE(index.reset(1'000'001));
    CHECK_THROWS_AS(index.set(std::numeric_limits<std::uint32_t>::max(), memory), std::length_error);

    const auto positions = std::vector<std::uint32_t>{index.begin(), index.end()};
    CHECK(positions == std::vector<std::uint32_t>{0, 63, 64, 65, 1'000'000});

    index.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index retains its state when allocation fails", "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::occupancy_index{};

    CHECK(index.set(1, memory));
    memory.fail_after(0);
    CHECK_THROWS_AS(index.set(1'000, memory), std::bad_alloc);
    memory.allow_allocations();

    CHECK(index.size() == 1);
    CHECK(index.contains(1));
    CHECK_FALSE(index.contains(1'000));

    index.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index acquires batches in lowest-position order", "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    positions.acquire_many(std::span<std::uint32_t>{}, memory);
    positions.reset_many(std::span<const std::uint32_t>{});
    CHECK(positions.empty());
    CHECK(memory.allocations() == 0);
    const auto existing = std::array<std::uint32_t, 6>{0, 1, 4, 63, 64, 65};
    for (const auto position : existing)
        REQUIRE(positions.set(position, memory));

    auto acquired = std::array<std::uint32_t, 8>{};
    positions.acquire_many(acquired, memory);
    CHECK((acquired == std::array<std::uint32_t, 8>{2, 3, 5, 6, 7, 8, 9, 10}));
    CHECK(positions.size() == existing.size() + acquired.size());
    for (const auto position : acquired)
        CHECK(positions.contains(position));

    positions.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index clears one long increasing reset run", "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    for (std::uint32_t position = 0; position != 140; ++position)
        REQUIRE(positions.set(position, memory));

    auto removed = std::vector<std::uint32_t>{};
    removed.reserve(100);
    for (std::uint32_t position = 20; position != 120; ++position)
        removed.push_back(position);
    positions.reset_many(removed);

    CHECK(positions.size() == 40);
    CHECK(std::vector<std::uint32_t>{positions.begin(), positions.end()} == [&] {
        auto expected = std::vector<std::uint32_t>{};
        for (std::uint32_t position = 0; position != 20; ++position)
            expected.push_back(position);
        for (std::uint32_t position = 120; position != 140; ++position)
            expected.push_back(position);
        return expected;
    }());
    CHECK(positions.acquire(memory) == 20);

    positions.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index acquires across bitmap words and reuses holes", "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto batch = util::occupancy_index{};
    auto scalar = util::occupancy_index{};
    for (auto position = std::uint32_t{}; position != 140; ++position) {
        REQUIRE(batch.set(position, memory));
        REQUIRE(scalar.set(position, memory));
    }
    for (const auto position : std::array<std::uint32_t, 5>{1, 63, 64, 65, 139}) {
        REQUIRE(batch.reset(position));
        REQUIRE(scalar.reset(position));
    }

    auto acquired = std::array<std::uint32_t, 8>{};
    auto expected = std::array<std::uint32_t, 8>{};
    batch.acquire_many(acquired, memory);
    for (auto &position : expected)
        position = scalar.acquire(memory);
    CHECK(acquired == expected);
    CHECK(batch.size() == scalar.size());
    CHECK(std::vector<std::uint32_t>{batch.begin(), batch.end()} ==
          std::vector<std::uint32_t>{scalar.begin(), scalar.end()});

    batch.release(memory);
    scalar.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index batch acquisition leaves membership unchanged on allocation failure",
          "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    REQUIRE(positions.set(1, memory));
    const auto extent = positions.extent();
    auto acquired = std::array<std::uint32_t, 80>{};
    memory.fail_after(0);

    CHECK_THROWS_AS(positions.acquire_many(acquired, memory), std::bad_alloc);
    memory.allow_allocations();

    CHECK(positions.size() == 1);
    CHECK(positions.extent() == extent);
    CHECK(positions.contains(1));
    CHECK_FALSE(positions.contains(2));
    CHECK(positions.acquire(memory) == 0);
    CHECK(positions.size() == 2);

    positions.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index resets arbitrary batches once and reuses the first hole",
          "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    for (auto position = std::uint32_t{}; position != 140; ++position)
        REQUIRE(positions.set(position, memory));

    const auto resets = std::array<std::uint32_t, 11>{64, 10, 11, 12, 11, 65, 63, 64, 139,
                                                       util::occupancy_index::npos, 300};
    const auto allocations = memory.allocations();
    positions.reset_many(resets);
    CHECK(memory.allocations() == allocations);
    CHECK(positions.size() == 133);
    CHECK_FALSE(positions.contains(10));
    CHECK_FALSE(positions.contains(11));
    CHECK_FALSE(positions.contains(12));
    CHECK_FALSE(positions.contains(63));
    CHECK_FALSE(positions.contains(64));
    CHECK_FALSE(positions.contains(65));
    CHECK_FALSE(positions.contains(139));
    CHECK(positions.contains(62));
    CHECK(positions.contains(66));
    CHECK(positions.acquire(memory) == 10);

    positions.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index enumerates live position runs", "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::occupancy_index{};
    auto run_count = std::size_t{};

    index.for_each_run([&](std::uint32_t, std::uint32_t) { ++run_count; });
    CHECK(run_count == 0);

    for (auto position = std::uint32_t{}; position != 70; ++position) {
        REQUIRE(index.set(position, memory));
    }

    auto runs = std::array<std::pair<std::uint32_t, std::uint32_t>, 4>{};
    index.for_each_run([&](std::uint32_t first, std::uint32_t end) { runs[run_count++] = {first, end}; });
    REQUIRE(run_count == 1);
    CHECK(runs[0] == std::pair{std::uint32_t{0}, std::uint32_t{70}});

    for (const auto position : std::array{std::uint32_t{1}, std::uint32_t{2}, std::uint32_t{67}, std::uint32_t{68}}) {
        REQUIRE(index.reset(position));
    }
    for (const auto position : std::array{std::uint32_t{127}, std::uint32_t{128}}) {
        REQUIRE(index.set(position, memory));
    }

    run_count = 0;
    const auto allocations = memory.allocations();
    index.for_each_run([&](std::uint32_t first, std::uint32_t end) { runs[run_count++] = {first, end}; });
    CHECK(memory.allocations() == allocations);
    REQUIRE(run_count == 4);
    CHECK(runs[0] == std::pair{std::uint32_t{0}, std::uint32_t{1}});
    CHECK(runs[1] == std::pair{std::uint32_t{3}, std::uint32_t{67}});
    CHECK(runs[2] == std::pair{std::uint32_t{69}, std::uint32_t{70}});
    CHECK(runs[3] == std::pair{std::uint32_t{127}, std::uint32_t{129}});

    index.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an occupancy index relocates a bit range and updates the next position",
          "[occupancy_index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto positions = util::occupancy_index{};
    for (auto position = std::uint32_t{}; position != 10; ++position) {
        REQUIRE(positions.set(position, memory));
    }
    for (const auto position : std::array{std::uint32_t{10}, std::uint32_t{12}, std::uint32_t{14},
                                          std::uint32_t{40}}) {
        REQUIRE(positions.set(position, memory));
    }

    const auto extent = positions.extent();
    const auto count = positions.size();
    positions.relocate(10, 20, 10);

    CHECK(positions.extent() == extent);
    CHECK(positions.size() == count);
    for (auto position = std::uint32_t{10}; position != 20; ++position) {
        CHECK_FALSE(positions.contains(position));
    }
    CHECK(positions.contains(20));
    CHECK_FALSE(positions.contains(21));
    CHECK(positions.contains(22));
    CHECK_FALSE(positions.contains(23));
    CHECK(positions.contains(24));
    CHECK_FALSE(positions.contains(25));
    CHECK(positions.contains(40));
    CHECK(positions.acquire(memory) == 10);
    CHECK(positions.size() == count + 1);

    positions.release(memory);
    CHECK(memory.allocations() == 0);
}
