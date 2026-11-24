#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/output_binding.hpp>
#include <hg/time_series/time_series_output.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/util/buffer.hpp>
#include <hg/util/byte_copy.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

using namespace hg;

static_assert(util::byte_copy_initializable<util::buffer>);

namespace {

util::buffer make_buffer(std::span<const std::byte> bytes) {
    auto result = util::buffer::chain(2);
    auto writer = util::buffer_writer{result};
    writer.write_bytes(bytes);
    writer.commit();
    return result;
}

std::vector<std::byte> read_buffer(const util::buffer &value) {
    auto reader = util::buffer_reader{value};
    auto result = std::vector<std::byte>{};
    while (true) {
        const auto bytes = reader.readable();
        if (bytes.empty()) {
            break;
        }
        result.insert(result.end(), bytes.begin(), bytes.end());
        reader.consume(bytes.size());
    }
    return result;
}

const std::byte *buffer_data(const util::buffer &value) {
    auto reader = util::buffer_reader{value};
    return reader.readable().data();
}

} // namespace

TEST_CASE("empty buffers remain safe through copies and readers", "[feature:scalar-api][scalar:buffer]") {
    auto empty = util::buffer{};
    CHECK(empty.empty());
    CHECK(empty.type() == util::buffer_type::empty);
    CHECK(empty.size() == 0);
    CHECK(empty.bytes().empty());

    auto copy = empty;
    auto moved = std::move(copy);
    CHECK(moved.empty());
    CHECK(copy.empty());

    auto reader = util::buffer_reader{moved};
    CHECK(reader.readable().empty());
    auto fork = reader.fork();
    CHECK(fork.readable().empty());
    CHECK(reader.current_buffer().empty());
    CHECK(reader.current_block().empty());
    reader.resume_from(fork);
    CHECK(reader.readable().empty());

    const auto bytes = std::array{std::byte{0x27}, std::byte{0x51}};
    auto live = make_buffer(bytes);
    auto retained = live;
    auto moved_live = std::move(live);
    CHECK(live.empty());
    CHECK(std::ranges::equal(read_buffer(moved_live), bytes));

    moved_live = util::buffer{};
    CHECK(moved_live.empty());
    CHECK(std::ranges::equal(read_buffer(retained), bytes));
    retained = util::buffer{};
    CHECK(retained.empty());
}

TEST_CASE("buffer scalar values retain chained storage", "[feature:scalar-api][scalar:buffer][storage:fixed]") {
    const auto expected = std::array{std::byte{0x00}, std::byte{0x7f}, std::byte{0xff}, std::byte{0x31}};
    auto retained = std::optional<ScalarValue<buffer>>{};
    auto *source_data = static_cast<const std::byte *>(nullptr);
    {
        auto source = make_buffer(expected);
        REQUIRE(source.type() == util::buffer_type::single_writer_chain);
        source_data = buffer_data(source);
        auto value = ScalarValue<buffer>{source};
        retained.emplace(value.view());
        CHECK(value.view().value().type() == util::buffer_type::single_writer_chain);
    }

    REQUIRE(retained.has_value());
    CHECK(buffer_data(retained->view().value()) == source_data);
    CHECK(std::ranges::equal(read_buffer(retained->view().value()), expected));
}

TEST_CASE("buffer lists retain each gathered buffer", "[feature:scalar-api][scalar:buffer][scalar:list]") {
    const auto first_bytes = std::array{std::byte{0x01}, std::byte{0x02}};
    const auto second_bytes = std::array{std::byte{0xfe}, std::byte{0xff}};
    auto retained = std::optional<ScalarValue<List<buffer>>>{};
    auto *first_data = static_cast<const std::byte *>(nullptr);
    auto *second_data = static_cast<const std::byte *>(nullptr);
    {
        const auto chunks = std::array{make_buffer(first_bytes), make_buffer(second_bytes)};
        first_data = buffer_data(chunks[0]);
        second_data = buffer_data(chunks[1]);
        auto value = ScalarValue<List<buffer>>{chunks};
        retained.emplace(value.view());
    }

    REQUIRE(retained.has_value());
    const auto chunks = retained->view();
    REQUIRE(chunks.size() == 2);
    CHECK(buffer_data(chunks[0].value()) == first_data);
    CHECK(buffer_data(chunks[1].value()) == second_data);
    CHECK(std::ranges::equal(read_buffer(chunks[0].value()), first_bytes));
    CHECK(std::ranges::equal(read_buffer(chunks[1].value()), second_bytes));
}

TEST_CASE("buffer time series storage initializes invalid and retains published values",
          "[feature:time-series-storage][series:value][scalar:buffer][storage:fixed]") {
    auto memory_resource = std::pmr::monotonic_buffer_resource{};
    auto memory = allocator{memory_resource};
    const auto &runtime_type = cpp_time_series_runtime_type<TS<buffer>>();
    {
        auto *unpublished_storage =
            memory.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
        runtime_type.construct_runtime_value(unpublished_storage, memory);
        runtime_type.destroy_value(unpublished_storage, memory);
        memory.deallocate_bytes(unpublished_storage, runtime_type.value_size(), runtime_type.value_alignment());
    }

    auto *storage = memory.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
    runtime_type.construct_runtime_value(storage, memory);
    auto destroy_storage = util::scope_exit{[&]() noexcept {
        runtime_type.destroy_value(storage, memory);
        memory.deallocate_bytes(storage, runtime_type.value_size(), runtime_type.value_alignment());
    }};

    auto last_updated = TimeSeriesState{};
    auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    auto output_state = OutputState{runtime_type};
    output_state.bind(last_updated, storage, evaluation_time);
    auto output = Out<TS<buffer>>{TimeSeriesOutputBinding{output_state}};
    CHECK_FALSE(output.valid());

    auto scalar_memory = allocator{};
    auto *allocation_owner = details::ScalarAllocationPool::create(scalar_memory);
    auto release_allocation_owner = util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
    const auto allocation_context =
        details::ScalarAllocationContext{scalar_memory, *allocation_owner, &output_state, 0};

    output.set_value(ScalarValue<buffer>{util::buffer{}});
    REQUIRE(output.valid());
    CHECK(output.value().empty());

    evaluation_time += std::chrono::microseconds{1};
    output.invalidate();
    CHECK_FALSE(output.valid());

    const auto first_bytes = std::array{std::byte{0x12}, std::byte{0x34}};
    auto first = make_buffer(first_bytes);
    output.set_value(ScalarValue<buffer>{first});
    REQUIRE(output.valid());
    CHECK(buffer_data(output.value()) == buffer_data(first));
    CHECK(std::ranges::equal(read_buffer(output.value()), first_bytes));

    evaluation_time += std::chrono::microseconds{1};
    output.invalidate();
    CHECK_FALSE(output.valid());

    const auto second_bytes = std::array{std::byte{0xab}, std::byte{0xcd}};
    auto second = make_buffer(second_bytes);
    output.set_value(ScalarValue<buffer>{second});
    REQUIRE(output.valid());
    CHECK(std::ranges::equal(read_buffer(output.value()), second_bytes));
    CHECK(std::ranges::equal(read_buffer(first), first_bytes));
}
