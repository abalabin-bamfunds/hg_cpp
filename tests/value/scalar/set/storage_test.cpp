#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/set/runtime_type.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <iterator>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include "../../../utils/counting_memory_resource.hpp"

using namespace hg;

namespace {

struct ThrowingIncrementRange {
    struct iterator {
        using value_type = std::string_view;
        using difference_type = std::ptrdiff_t;
        using iterator_concept = std::input_iterator_tag;

        const std::string_view &operator*() const noexcept { return *position; }

        iterator &operator++() { throw std::runtime_error{"range increment failed"}; }
        void operator++(int) { ++*this; }

        friend bool operator==(const iterator &, const iterator &) = default;

        const std::string_view *position{};
    };

    iterator begin() const noexcept { return {items.data()}; }
    iterator end() const noexcept { return {items.data() + items.size()}; }
    std::size_t size() const noexcept { return items.size(); }

    std::array<std::string_view, 1> items;
};

} // namespace

TEST_CASE("failed sized scalar set construction destroys the current item",
          "[value][scalar][set][scalar:set][storage][feature:scalar-storage][storage:variable]") {
    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    const auto source = std::string(128, 'a');
    const auto range = ThrowingIncrementRange{{std::string_view{source}}};

    STATIC_CHECK(std::ranges::input_range<const ThrowingIncrementRange>);
    STATIC_CHECK(std::ranges::sized_range<const ThrowingIncrementRange>);
    CHECK_THROWS_AS((ScalarValue<Set<string>>{range, memory}), std::runtime_error);
    CHECK(resource.allocations() == 0);
}

TEST_CASE("resolved scalar set storage supports mutation",
          "[value][scalar][set][scalar:set][storage][feature:scalar-storage]") {
    const auto &item = cpp_scalar_runtime_type<i64>();
    const auto &type = set_scalar_type(item.type());
    const auto available = std::array<const ScalarRuntimeType *, 1>{&item};
    const auto &set = static_cast<const ScalarSetRuntimeType &>(resolve_scalar_runtime_type(type, available));
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};
    auto *storage = allocator.allocate_bytes(set.size(), set.alignment());
    set.construct_initial_value(storage);

    const auto one = ScalarValue{1};
    const auto two = ScalarValue{2};
    CHECK(set.insert(storage, one, allocator));
    CHECK_FALSE(set.insert(storage, one, allocator));
    CHECK(set.insert(storage, two, allocator));
    CHECK(set.contains(storage, one));
    CHECK(set.erase(storage, one, allocator));
    CHECK_FALSE(set.erase(storage, one, allocator));

    set.clear(storage, allocator);
    CHECK(set.item_count(storage) == 0);

    set.destroy(storage, allocator);
    allocator.deallocate_bytes(storage, set.size(), set.alignment());
}

TEST_CASE("shared scalar set storage retains its allocation pool until release",
          "[value][scalar][set][scalar:set][storage][feature:scalar-storage]") {
    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    auto *allocation_pool = details::ScalarAllocationPool::create(memory);
    auto release_pool = util::scope_exit{[&]() noexcept { allocation_pool->release(); }};
    auto value = std::optional<ScalarValue<Set<i64>>>{};

    {
        auto context = details::ScalarAllocationContext{memory, *allocation_pool, nullptr, 0};
        value.emplace(std::array<i64, 2>{1, 2}, memory);
    }

    REQUIRE(value->view().size() == 2);
    allocation_pool->release();
    release_pool.release();
    CHECK(resource.allocations() != 0);

    value.reset();
    CHECK(resource.allocations() == 0);
}

TEST_CASE("copying a nonempty scalar set shares its item storage",
          "[value][scalar][set][scalar:set][storage][feature:scalar-storage]") {
    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    const auto source = ScalarValue<Set<i64>>{std::array<i64, 2>{1, 2}, memory};
    const auto allocations_before_copy = resource.allocations();
    const auto copy = ScalarValue<Set<i64>>{source.view(), memory};

    REQUIRE(source.view().size() == 2);
    REQUIRE(copy.view().size() == 2);
    CHECK(resource.allocations() == allocations_before_copy);

    const auto item_address = [](const Scalar<Set<i64>> &value) {
        auto result = static_cast<const void *>(nullptr);
        value.runtime_type().for_each(value.data(), &result, [](void *context, ScalarSetRuntimeType::Item item) {
            *static_cast<const void **>(context) = item.data;
        });
        return result;
    };
    const auto source_item_address = item_address(source.view());
    REQUIRE(source_item_address != nullptr);
    CHECK(source_item_address == item_address(copy.view()));
}

TEST_CASE("empty scalar set values allocate no storage",
          "[value][scalar][set][scalar:set][storage][feature:scalar-storage]") {
    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    const auto items = std::span<const i64>{};
    const auto source = ScalarValue<Set<i64>>{items, memory};
    const auto copy = ScalarValue<Set<i64>>{source.view(), memory};

    CHECK(source.view().empty());
    CHECK(copy.view().empty());
    CHECK(resource.allocations() == 0);
}

TEST_CASE("raw empty scalar set equality checks the semantic type",
          "[value][scalar][set][scalar:set][storage][feature:scalar-storage]") {
    const auto &set = cpp_scalar_runtime_type<Set<i64>>();
    const auto &other_set = cpp_scalar_runtime_type<Set<double>>();
    auto memory = allocator{};

    auto *storage = memory.allocate_bytes(set.size(), set.alignment());
    set.construct_initial_value(storage);
    auto release_storage = util::scope_exit{[&]() noexcept {
        set.destroy(storage, memory);
        memory.deallocate_bytes(storage, set.size(), set.alignment());
    }};

    auto *other_storage = memory.allocate_bytes(other_set.size(), other_set.alignment());
    other_set.construct_initial_value(other_storage);
    auto release_other_storage = util::scope_exit{[&]() noexcept {
        other_set.destroy(other_storage, memory);
        memory.deallocate_bytes(other_storage, other_set.size(), other_set.alignment());
    }};

    CHECK(set.equals(storage, set.borrow(storage)));
    CHECK_FALSE(set.equals(storage, other_set.borrow(other_storage)));
}

TEST_CASE("a scalar set copies nested items between composed and C++ storage",
          "[value][scalar][set][scalar:set][storage][feature:scalar-storage]") {
    using Item = List<EvaluationTime>;
    using Set = Set<Item>;

    const auto &time = cpp_scalar_runtime_type<EvaluationTime>();
    const auto available = std::array<const ScalarRuntimeType *, 1>{&time};
    const auto &item_type = list_scalar_type(time.type());
    const auto &composed_item =
        static_cast<const ScalarListRuntimeType &>(resolve_scalar_runtime_type(item_type, available));
    const auto &set_type = set_scalar_type(item_type);
    const auto &composed_set =
        static_cast<const ScalarSetRuntimeType &>(resolve_scalar_runtime_type(set_type, available));
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};
    auto *item_storage = allocator.allocate_bytes(composed_item.size(), composed_item.alignment());
    composed_item.construct_initial_value(item_storage);
    const auto time_value = ScalarValue{EvaluationTime{EvaluationTime::duration{1}}};
    composed_item.append(item_storage, time_value, allocator);

    auto *set_storage = allocator.allocate_bytes(composed_set.size(), composed_set.alignment());
    composed_set.construct_initial_value(set_storage);
    const auto item = Scalar<Item>::from(composed_item, item_storage);
    REQUIRE(composed_set.insert(set_storage, item, allocator));

    const auto &native_set = cpp_scalar_runtime_type<Set>();
    auto *native_storage = allocator.allocate_bytes(native_set.size(), native_set.alignment());
    const auto set_view = Scalar<Set>::from(composed_set, set_storage);
    native_set.construct_from_input(native_storage, set_view, allocator);

    CHECK(static_cast<const ScalarSetRuntimeType &>(native_set).contains(native_storage, item));

    native_set.destroy(native_storage, allocator);
    allocator.deallocate_bytes(native_storage, native_set.size(), native_set.alignment());
    composed_set.destroy(set_storage, allocator);
    allocator.deallocate_bytes(set_storage, composed_set.size(), composed_set.alignment());
    composed_item.destroy(item_storage, allocator);
    allocator.deallocate_bytes(item_storage, composed_item.size(), composed_item.alignment());
}
