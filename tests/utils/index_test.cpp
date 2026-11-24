#include <hg/util/index.hpp>

#include "counting_memory_resource.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <vector>

using namespace hg;

TEST_CASE("an empty fixed-size index has no set positions", "[index][coverage-exempt]") {
    const auto index = util::index<0>{};

    CHECK(index.empty());
    CHECK(index.all());
    CHECK(index.begin() == index.end());
}

TEST_CASE("a runtime-sized index stores up to 56 positions without allocation", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::index<>{};

    for (auto position = std::uint32_t{}; position < util::index<>::inline_capacity; ++position) {
        CHECK(index.set(position, memory));
    }

    CHECK(index.size() == 56);
    CHECK(index.count() == 56);
    CHECK(index.all());
    CHECK(memory.allocations() == 0);

    index.release(memory);
}

TEST_CASE("a runtime-sized index preserves bits when it starts using allocated storage",
          "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::index<>{};

    CHECK(index.set(0, memory));
    CHECK(index.set(55, memory));
    CHECK(index.set(56, memory));

    CHECK(memory.allocations() == 1);
    CHECK(index.size() == 57);
    CHECK(index.contains(0));
    CHECK(index.contains(55));
    CHECK(index.contains(56));
    CHECK(index.count() == 3);

    index.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a runtime-sized index grows, resets, clears, and iterates set positions",
          "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::index<>{};

    for (const auto position : {std::uint32_t{0}, std::uint32_t{63}, std::uint32_t{64}, std::uint32_t{511}}) {
        CHECK(index.set(position, memory));
    }

    CHECK_FALSE(index.set(64, memory));
    CHECK(index.reset(63));
    CHECK_FALSE(index.reset(63));
    CHECK(index.first_set() == 0);
    CHECK(index.first_unset() == 1);
    CHECK(std::vector<std::uint32_t>{index.begin(), index.end()} == std::vector<std::uint32_t>{0, 64, 511});

    index.clear();
    CHECK(index.size() == 512);
    CHECK(index.empty());

    index.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an index assigns and sets ranges across bitmap and word boundaries", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::index<>{};
    CHECK(index.set(60, memory));
    CHECK(index.set(145, memory));
    CHECK(index.set(170, memory));
    const auto bitmap = std::array<std::uint8_t, 12>{0b10110101, 0b01100011, 0b10010110,
                                                     0b01011001, 0b11100010, 0b00110110,
                                                     0b10101001, 0b01110100, 0b10001101,
                                                     0b00101111, 0b11010010, 0b00000001};
    constexpr auto first = std::uint32_t{61};
    constexpr auto count = std::uint32_t{80};
    constexpr auto bit_offset = std::uint64_t{3};
    index.assign_bits(first, count, bitmap.data(), bit_offset, memory);

    CHECK(index.contains(60));
    CHECK(index.contains(145));
    CHECK(index.contains(170));
    for (auto offset = std::uint32_t{}; offset != count; ++offset) {
        const auto bit = bit_offset + offset;
        const auto expected = (bitmap[bit / 8] & (std::uint8_t{1} << (bit % 8))) != 0;
        CHECK(index.contains(first + offset) == expected);
    }

    index.set_range(63, 70, memory);
    CHECK(index.contains(60));
    CHECK(index.contains(145));
    CHECK(index.contains(170));
    for (auto position = std::uint32_t{63}; position != 133; ++position)
        CHECK(index.contains(position));

    index.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("index range operations handle inline bits, exact words, and empty ranges",
          "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto dynamic = util::index<>{};
    CHECK(dynamic.set(2, memory));
    const auto inline_bitmap = std::array<std::uint8_t, 8>{0b10010110, 0b01101001, 0b11000011, 0b01011100,
                                                           0b00110101, 0b11100010, 0b01001011, 0b10110100};
    dynamic.assign_bits(8, 48, inline_bitmap.data(), 0, memory);
    CHECK(dynamic.size() == util::index<>::inline_capacity);
    CHECK(dynamic.contains(2));
    for (auto offset = std::uint32_t{}; offset != 48; ++offset)
        CHECK(dynamic.contains(8 + offset) ==
              ((inline_bitmap[offset / 8] & (std::uint8_t{1} << (offset % 8))) != 0));
    dynamic.set_range(56, 0, memory);
    dynamic.assign_bits(56, 0, nullptr, 0, memory);
    CHECK(dynamic.size() == util::index<>::inline_capacity);
    dynamic.release(memory);
    CHECK(memory.allocations() == 0);

    auto fixed = util::index<128>{};
    const auto word_bitmap = std::array<std::uint8_t, 8>{0b11001010, 0b00010111, 0b10110001, 0b01000110,
                                                         0b01110100, 0b10001001, 0b00101101, 0b11100010};
    fixed.assign_bits(0, 64, word_bitmap.data(), 0);
    fixed.set_range(64, 64);
    for (auto position = std::uint32_t{}; position != 64; ++position)
        CHECK(fixed.contains(position) ==
              ((word_bitmap[position / 8] & (std::uint8_t{1} << (position % 8))) != 0));
    for (auto position = std::uint32_t{64}; position != 128; ++position)
        CHECK(fixed.contains(position));
    fixed.assign_bits(128, 0, nullptr, 0);
    CHECK_THROWS_AS(fixed.set_range(127, 2), std::out_of_range);
}

TEST_CASE("dynamic index range operations reject overflow before changing bits",
          "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::index<>{};
    CHECK(index.set(3, memory));
    const auto previous_size = index.size();

    CHECK_THROWS_AS(index.set_range(util::dynamic_index_extent - 1, 2, memory), std::length_error);
    CHECK_THROWS_AS(index.assign_bits(0, 1, nullptr, 0, memory), std::invalid_argument);
    index.set_range(util::dynamic_index_extent, 0, memory);
    index.assign_bits(util::dynamic_index_extent, 0, nullptr, 0, memory);
    CHECK(index.size() == previous_size);
    CHECK(index.contains(3));

    index.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an index reads and resets bounded ranges across words", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto inline_index = util::index<>{};
    REQUIRE(inline_index.set(1, memory));
    REQUIRE(inline_index.set(3, memory));
    REQUIRE(inline_index.set(9, memory));
    CHECK(inline_index.read_bits(1, 10) == 0b100000101);
    inline_index.reset_range(2, 2);
    CHECK(inline_index.read_bits(1, 10) == 0b100000001);
    CHECK(memory.allocations() == 0);
    inline_index.release(memory);

    auto dynamic = util::index<>{};
    for (const auto position : std::array{std::uint32_t{1}, std::uint32_t{3}, std::uint32_t{62},
                                          std::uint32_t{63}, std::uint32_t{64}, std::uint32_t{65},
                                          std::uint32_t{126}})
        REQUIRE(dynamic.set(position, memory));

    CHECK(dynamic.read_bits(1, 6) == 0b00000101);
    CHECK(dynamic.read_bits(62, 6) == 0b001111);
    CHECK(dynamic.read_bits(124, 8) == 0b00000100);
    CHECK(dynamic.read_bits(126, 64) == 0b1);
    CHECK(dynamic.read_bits(127, 64) == 0);
    CHECK(dynamic.read_bits(1, 0) == 0);

    const auto allocations = memory.allocations();
    dynamic.reset_range(3, 59);
    CHECK(dynamic.read_bits(1, 64) == ((std::uint64_t{1} << 0) | (std::uint64_t{0b111} << 61)));
    CHECK(dynamic.contains(63));
    CHECK(dynamic.contains(64));
    CHECK(dynamic.contains(65));
    CHECK(dynamic.contains(126));
    dynamic.reset_range(62, 65);
    CHECK(dynamic.read_bits(62, 64) == 0);
    dynamic.reset_range(std::numeric_limits<std::uint32_t>::max(), 64);
    CHECK(memory.allocations() == allocations);
    CHECK(dynamic.size() == 127);

    dynamic.release(memory);
    CHECK(memory.allocations() == 0);

    const auto fixed = util::index<70>{};
    CHECK(fixed.read_bits(69, 64) == 0);
    CHECK(fixed.read_bits(70, 64) == 0);
    auto populated = util::index<70>{};
    for (const auto position : std::array{std::uint32_t{0}, std::uint32_t{63}, std::uint32_t{64},
                                          std::uint32_t{69}})
        REQUIRE(populated.set(position));
    CHECK(populated.read_bits(63, 64) == 0b1000011);
    populated.reset_range(63, 64);
    CHECK(populated.read_bits(63, 64) == 0);
    CHECK(populated.contains(0));
}

TEST_CASE("an index finds the next set position", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto dynamic = util::index<>{};
    CHECK(dynamic.set(3, memory));
    CHECK(dynamic.set(64, memory));
    CHECK(dynamic.set(130, memory));

    CHECK(dynamic.first_set(0) == 3);
    CHECK(dynamic.first_set(4) == 64);
    CHECK(dynamic.first_set(65) == 130);
    CHECK(dynamic.first_set(131) == dynamic.size());
    dynamic.release(memory);

    auto fixed = util::index<129>{};
    CHECK(fixed.set(3));
    CHECK(fixed.set(64));
    CHECK(fixed.set(128));
    CHECK(fixed.first_set(4) == 64);
    CHECK(fixed.first_set(65) == 128);
    CHECK(fixed.first_set(129) == fixed.size());
}

TEST_CASE("an index finds the first set position in either index", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto empty = util::index<>{};
    CHECK(empty.first_set_union(empty) == 0);
    CHECK(empty.first_set_union(empty, 1) == 0);

    auto inline_left = util::index<>{};
    auto inline_right = util::index<>{};
    CHECK(inline_left.set(3, memory));
    CHECK(inline_right.set(55, memory));
    CHECK(inline_left.first_set_union(inline_right) == 3);
    CHECK(inline_left.first_set_union(inline_right, 4) == 55);
    CHECK(inline_left.first_set_union(inline_right, 56) == 56);
    CHECK(inline_left.first_set_union(inline_right, 60) == 56);

    auto mixed_inline = util::index<>{};
    auto mixed_allocated = util::index<>{};
    CHECK(mixed_inline.set(2, memory));
    CHECK(mixed_inline.set(55, memory));
    CHECK(mixed_allocated.set(2, memory));
    CHECK(mixed_allocated.set(64, memory));
    CHECK(mixed_allocated.set(129, memory));
    CHECK(mixed_inline.first_set_union(mixed_allocated) == 2);
    CHECK(mixed_inline.first_set_union(mixed_allocated, 3) == 55);
    CHECK(mixed_inline.first_set_union(mixed_allocated, 56) == 64);
    CHECK(mixed_inline.first_set_union(mixed_allocated, 65) == 129);
    mixed_allocated.release(memory);

    auto allocated_left = util::index<>{};
    auto allocated_right = util::index<>{};
    CHECK(allocated_left.set(63, memory));
    CHECK(allocated_left.set(130, memory));
    CHECK(allocated_right.set(64, memory));
    CHECK(allocated_right.set(511, memory));
    CHECK(allocated_left.first_set_union(allocated_right) == 63);
    CHECK(allocated_left.first_set_union(allocated_right, 64) == 64);
    CHECK(allocated_left.first_set_union(allocated_right, 65) == 130);
    CHECK(allocated_left.first_set_union(allocated_right, 131) == 511);
    CHECK(allocated_left.first_set_union(allocated_right, 512) == 512);

    allocated_left.release(memory);
    allocated_right.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an index union traversal handles empty and repeated inline inputs", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto empty = util::index<>{};
    auto left = util::index<>{};
    auto right = util::index<>{};
    auto positions = std::vector<std::uint32_t>{};
    const auto collect = [&](std::uint32_t position) { positions.push_back(position); };

    util::index<>::for_each_set_union({}, collect);
    CHECK(positions.empty());
    const auto empty_inputs = std::array<const util::index<> *, 2>{&empty, &left};
    util::index<>::for_each_set_union(empty_inputs, collect);
    CHECK(positions.empty());

    left.set(0, memory);
    left.set(55, memory);
    right.set(3, memory);
    right.set(55, memory);
    const auto inputs = std::array<const util::index<> *, 4>{&left, &empty, &right, &left};
    util::index<>::for_each_set_union(inputs, collect);
    CHECK(positions == std::vector<std::uint32_t>{0, 3, 55});
    CHECK(left.count() == 2);
    CHECK(right.count() == 2);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an index union traversal combines mixed storage and unequal extents", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto inline_bits = util::index<>{};
    auto allocated = util::index<>{};
    auto longer = util::index<>{};
    auto cleared = util::index<>{};
    inline_bits.set(55, memory);
    for (const auto position : {0u, 55u, 56u, 63u, 64u, 127u, 128u}) {
        allocated.set(position, memory);
    }
    for (const auto position : {55u, 64u, 511u, 4096u}) {
        longer.set(position, memory);
    }
    cleared.set(8191, memory);
    cleared.clear();
    const auto inputs = std::array<const util::index<> *, 4>{&inline_bits, &allocated, &longer, &cleared};
    auto positions = std::vector<std::uint32_t>{};
    util::index<>::for_each_set_union(inputs, [&](std::uint32_t position) { positions.push_back(position); });
    CHECK(positions == std::vector<std::uint32_t>{0, 55, 56, 63, 64, 127, 128, 511, 4096});
    CHECK(allocated.count() == 7);
    CHECK(longer.count() == 4);
    CHECK(cleared.empty());
    CHECK_THROWS_AS(util::index<>::for_each_set_union(inputs, [](std::uint32_t) {
        throw std::runtime_error{"callback failed"};
    }), std::runtime_error);

    allocated.release(memory);
    longer.release(memory);
    cleared.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("an index union traversal visits overlapping dense words once", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto even = util::index<>{};
    auto odd = util::index<>{};
    auto overlap = util::index<>{};
    for (auto position = std::uint32_t{}; position != 257; ++position) {
        (position % 2 == 0 ? even : odd).set(position, memory);
        if (position % 3 == 0) {
            overlap.set(position, memory);
        }
    }

    const auto inputs = std::array<const util::index<> *, 3>{&odd, &overlap, &even};
    auto next = std::uint32_t{};
    util::index<>::for_each_set_union(inputs, [&](std::uint32_t position) { CHECK(position == next++); });
    CHECK(next == 257);

    even.release(memory);
    odd.release(memory);
    overlap.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a bounded unset search clips the range and treats missing bits as unset", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto dynamic = util::index<>{};
    for (auto position = std::uint32_t{}; position != 56; ++position) {
        CHECK(dynamic.set(position, memory));
    }

    CHECK(dynamic.first_unset(53, 56) == 56);
    CHECK(dynamic.first_unset(55, 57) == 56);

    CHECK(dynamic.set(56, memory));
    for (auto position = std::uint32_t{57}; position != 130; ++position) {
        if (position != 64 && position != 95) {
            CHECK(dynamic.set(position, memory));
        }
    }

    CHECK(dynamic.first_unset(63, 64) == 64);
    CHECK(dynamic.first_unset(63, 65) == 64);
    CHECK(dynamic.set(64, memory));
    CHECK(dynamic.first_unset(64, 95) == 95);
    CHECK(dynamic.first_unset(64, 96) == 95);
    CHECK(dynamic.first_unset(3, 128) == 95);
    CHECK(dynamic.first_unset(128, 140) == 130);
    CHECK(dynamic.first_unset(132, 140) == 132);
    CHECK(dynamic.first_unset(132) == dynamic.size());
    CHECK(dynamic.first_unset(130, 130) == 130);
    CHECK(dynamic.first_unset(131, 130) == 130);

    dynamic.release(memory);
}

TEST_CASE("bounded unset search scans full words and handles maximum bounds", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto dynamic = util::index<>{};
    for (auto position = std::uint32_t{}; position != 129; ++position) {
        CHECK(dynamic.set(position, memory));
    }

    for (auto start = std::uint32_t{}; start != dynamic.size(); ++start) {
        for (auto width = std::uint32_t{1}; width <= 3; ++width) {
            const auto end = std::min<std::uint32_t>(start + width, dynamic.size());
            CHECK(dynamic.first_unset(start, end) == end);
        }
    }

    CHECK(dynamic.first_unset(0, 129) == 129);
    CHECK(dynamic.first_unset(63, 66) == 66);
    CHECK(dynamic.first_unset(127, 200) == 129);
    CHECK(dynamic.first_unset(129, 200) == 129);
    dynamic.release(memory);

    auto empty = util::index<>{};
    const auto maximum = std::numeric_limits<std::uint32_t>::max();
    CHECK(empty.first_unset(maximum - 1, maximum) == maximum - 1);
    CHECK(empty.first_unset(maximum, maximum - 1) == maximum - 1);
}

TEST_CASE("a runtime-sized index relocates overlapping bit ranges in both directions", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto right = util::index<>{};
    right.grow(200, memory);
    auto expected = std::vector<bool>(200);
    for (auto position = std::uint32_t{5}; position != 105; ++position) {
        expected[position] = position % 5 != 0;
        if (expected[position]) {
            CHECK(right.set(position, memory));
        }
    }
    expected[180] = true;
    CHECK(right.set(180, memory));

    auto source = std::vector<bool>{expected.begin() + 5, expected.begin() + 105};
    for (auto offset = std::uint32_t{}; offset != source.size(); ++offset) {
        expected[13 + offset] = source[offset];
    }
    for (auto position = std::uint32_t{5}; position != 13; ++position) {
        expected[position] = false;
    }

    const auto count_before_right = right.count();
    right.relocate(5, 13, 100);
    CHECK(right.size() == 200);
    CHECK(right.count() == count_before_right);
    for (auto position = std::uint32_t{}; position != right.size(); ++position) {
        CHECK(right.contains(position) == expected[position]);
    }

    auto left = util::index<>{};
    left.grow(200, memory);
    expected.assign(200, false);
    for (auto position = std::uint32_t{81}; position != 177; ++position) {
        expected[position] = position % 7 != 0;
        if (expected[position]) {
            CHECK(left.set(position, memory));
        }
    }
    expected[3] = true;
    CHECK(left.set(3, memory));

    source.assign(expected.begin() + 81, expected.begin() + 177);
    for (auto offset = std::uint32_t{}; offset != source.size(); ++offset) {
        expected[17 + offset] = source[offset];
    }
    for (auto position = std::uint32_t{113}; position != 177; ++position) {
        expected[position] = false;
    }

    const auto count_before_left = left.count();
    left.relocate(81, 17, 96);
    CHECK(left.size() == 200);
    CHECK(left.count() == count_before_left);
    for (auto position = std::uint32_t{}; position != left.size(); ++position) {
        CHECK(left.contains(position) == expected[position]);
    }

    right.release(memory);
    left.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a runtime-sized index relocates across inline and allocated word boundaries", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto inline_index = util::index<>{};
    inline_index.grow(util::index<>::inline_capacity, memory);
    auto expected_inline = std::vector<bool>(util::index<>::inline_capacity);
    for (auto position = std::uint32_t{3}; position != 35; ++position) {
        expected_inline[position] = position % 4 != 1;
        if (expected_inline[position]) {
            CHECK(inline_index.set(position, memory));
        }
    }
    auto source_inline = std::vector<bool>{expected_inline.begin() + 3, expected_inline.begin() + 35};
    for (auto offset = std::uint32_t{}; offset != source_inline.size(); ++offset) {
        expected_inline[11 + offset] = source_inline[offset];
    }
    for (auto position = std::uint32_t{3}; position != 11; ++position) {
        expected_inline[position] = false;
    }

    inline_index.relocate(3, 11, 32);
    CHECK(inline_index.size() == util::index<>::inline_capacity);
    CHECK(inline_index.capacity() == util::index<>::inline_capacity);
    CHECK(memory.allocations() == 0);
    for (auto position = std::uint32_t{}; position != inline_index.size(); ++position) {
        CHECK(inline_index.contains(position) == expected_inline[position]);
    }

    auto allocated = util::index<>{};
    allocated.grow(129, memory);
    auto expected_allocated = std::vector<bool>(129);
    for (auto position = std::uint32_t{48}; position != 118; ++position) {
        expected_allocated[position] = position % 6 != 2;
        if (expected_allocated[position]) {
            CHECK(allocated.set(position, memory));
        }
    }
    expected_allocated[5] = true;
    expected_allocated[128] = true;
    CHECK(allocated.set(5, memory));
    CHECK(allocated.set(128, memory));
    auto source_allocated = std::vector<bool>{expected_allocated.begin() + 48, expected_allocated.begin() + 118};
    for (auto offset = std::uint32_t{}; offset != source_allocated.size(); ++offset) {
        expected_allocated[55 + offset] = source_allocated[offset];
    }
    for (auto position = std::uint32_t{48}; position != 55; ++position) {
        expected_allocated[position] = false;
    }
    allocated.relocate(48, 55, 70);
    CHECK(allocated.size() == 129);
    for (auto position = std::uint32_t{}; position != allocated.size(); ++position) {
        CHECK(allocated.contains(position) == expected_allocated[position]);
    }

    const auto count_before_noops = allocated.count();
    allocated.relocate(0, 129, 0);
    allocated.relocate(128, 128, 1);
    CHECK(allocated.size() == 129);
    CHECK(allocated.count() == count_before_noops);
    CHECK(allocated.contains(128));
    inline_index.release(memory);
    allocated.release(memory);
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a fixed-size index relocates an overlapping bit range", "[index][coverage-exempt]") {
    auto bits = util::index<160>{};
    auto expected = std::vector<bool>(160);
    for (auto position = std::uint32_t{65}; position != 130; ++position) {
        expected[position] = position % 3 != 0;
        if (expected[position]) {
            CHECK(bits.set(position));
        }
    }

    const auto source = std::vector<bool>{expected.begin() + 65, expected.begin() + 130};
    for (auto offset = std::uint32_t{}; offset != source.size(); ++offset) {
        expected[73 + offset] = source[offset];
    }
    for (auto position = std::uint32_t{65}; position != 73; ++position) {
        expected[position] = false;
    }

    bits.relocate(65, 73, 65);
    for (auto position = std::uint32_t{}; position != bits.size(); ++position) {
        CHECK(bits.contains(position) == expected[position]);
    }
}

TEST_CASE("bit relocation handles every word offset and range width", "[index][coverage-exempt]") {
    constexpr auto extent = std::uint32_t{384};
    constexpr auto lengths = std::array{std::uint32_t{63}, std::uint32_t{64}, std::uint32_t{65},
                                        std::uint32_t{127}};
    auto bits = util::index<extent>{};
    auto expected = std::vector<bool>(extent);

    for (const auto direction : {false, true}) {
        for (auto source_offset = std::uint32_t{}; source_offset != 64; ++source_offset) {
            for (auto destination_offset = std::uint32_t{}; destination_offset != 64; ++destination_offset) {
                for (const auto count : lengths) {
                    bits.clear();
                    expected.assign(extent, false);
                    const auto source = (direction ? 0 : 128) + source_offset;
                    const auto destination = (direction ? 128 : 0) + destination_offset;
                    for (auto offset = std::uint32_t{}; offset != count; ++offset) {
                        expected[source + offset] = offset % 3 != 1;
                        if (expected[source + offset]) {
                            REQUIRE(bits.set(source + offset));
                        }
                    }

                    const auto source_values = std::vector<bool>{expected.begin() + source,
                                                                 expected.begin() + source + count};
                    for (auto offset = std::uint32_t{}; offset != count; ++offset) {
                        expected[destination + offset] = source_values[offset];
                    }

                    const auto source_end = source + count;
                    const auto destination_end = destination + count;
                    auto clear_start = std::uint32_t{};
                    auto clear_end = std::uint32_t{};
                    if (destination < source) {
                        clear_start = std::max(source, destination_end);
                        clear_end = source_end;
                    } else {
                        clear_start = source;
                        clear_end = std::min(source_end, destination);
                    }
                    for (auto position = clear_start; position != clear_end; ++position) {
                        expected[position] = false;
                    }

                    const auto count_before = bits.count();
                    bits.relocate(source, destination, count);
                    CHECK(bits.count() == count_before);
                    const auto first = std::min(source, destination);
                    const auto end = std::max(source_end, destination_end);
                    for (auto position = first; position != end; ++position) {
                        CHECK(bits.contains(position) == expected[position]);
                    }
                }
            }
        }
    }
}

TEST_CASE("inline bit relocation handles every valid starting offset", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto bits = util::index<>{};
    bits.grow(util::index<>::inline_capacity, memory);
    auto expected = std::vector<bool>(util::index<>::inline_capacity);

    for (auto source = std::uint32_t{}; source != bits.size(); ++source) {
        for (auto destination = std::uint32_t{}; destination != bits.size(); ++destination) {
            bits.clear();
            expected.assign(bits.size(), false);
            const auto available = bits.size() - std::max(source, destination);
            const auto count = std::min(available, 1 + (source + destination) % 32);
            for (auto offset = std::uint32_t{}; offset != count; ++offset) {
                expected[source + offset] = offset % 3 != 1;
                if (expected[source + offset]) {
                    REQUIRE(bits.set(source + offset, memory));
                }
            }

            const auto source_values = std::vector<bool>{expected.begin() + source,
                                                         expected.begin() + source + count};
            for (auto offset = std::uint32_t{}; offset != count; ++offset) {
                expected[destination + offset] = source_values[offset];
            }

            const auto source_end = source + count;
            const auto destination_end = destination + count;
            auto clear_start = std::uint32_t{};
            auto clear_end = std::uint32_t{};
            if (destination < source) {
                clear_start = std::max(source, destination_end);
                clear_end = source_end;
            } else {
                clear_start = source;
                clear_end = std::min(source_end, destination);
            }
            for (auto position = clear_start; position != clear_end; ++position) {
                expected[position] = false;
            }

            bits.relocate(source, destination, count);
            for (auto position = std::uint32_t{}; position != bits.size(); ++position) {
                CHECK(bits.contains(position) == expected[position]);
            }
        }
    }

    CHECK(memory.allocations() == 0);
    bits.release(memory);
}

TEST_CASE("a runtime-sized index retains its state when growth fails", "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::index<>{};

    CHECK(index.set(4, memory));
    memory.fail_after(0);
    CHECK_THROWS_AS(index.set(100, memory), std::bad_alloc);
    memory.allow_allocations();

    CHECK(index.size() == 5);
    CHECK(index.count() == 1);
    CHECK(index.contains(4));
    CHECK_FALSE(index.contains(100));

    index.release(memory);
}

TEST_CASE("a runtime-sized index returns to inline storage after trimming",
          "[index][coverage-exempt]") {
    auto memory = counting_memory_resource{};
    auto index = util::index<>{};

    CHECK(index.set(100, memory));
    CHECK(index.set(12, memory));
    CHECK(index.reset(100));
    index.trim(memory);

    CHECK(index.size() == 13);
    CHECK(index.capacity() == 56);
    CHECK(index.contains(12));
    CHECK(memory.allocations() == 0);

    index.release(memory);
}

TEST_CASE("a fixed-size index crosses word boundaries without allocation", "[index][coverage-exempt]") {
    auto index = util::index<129>{};

    CHECK(index.set(0));
    CHECK(index.set(63));
    CHECK(index.set(64));
    CHECK(index.set(128));
    CHECK_FALSE(index.set(64));

    CHECK(index.count() == 4);
    CHECK(index.first_set() == 0);
    CHECK(std::vector<std::uint32_t>{index.begin(), index.end()} == std::vector<std::uint32_t>{0, 63, 64, 128});

    CHECK(index.reset(64));
    CHECK_FALSE(index.contains(64));
    index.clear();
    CHECK(index.empty());
    CHECK_THROWS_AS(index.set(129), std::out_of_range);
}
