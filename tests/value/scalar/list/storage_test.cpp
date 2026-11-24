#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../../../utils/counting_memory_resource.hpp"

#include <array>
#include <cstdint>
#include <memory_resource>
#include <new>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "../test_scalar_provider.hpp"

using namespace hg;

TEST_CASE("resolved scalar list storage supports mutation",
          "[value][scalar][list][scalar:list][storage][feature:scalar-storage]") {
    const auto &item = cpp_scalar_runtime_type<string>();
    const auto &type = list_scalar_type(item.type());
    const auto available = std::array<const ScalarRuntimeType *, 1>{&item};
    const auto &list = static_cast<const ScalarListRuntimeType &>(resolve_scalar_runtime_type(type, available));
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};
    auto *storage = allocator.allocate_bytes(list.size(), list.alignment());
    list.construct_initial_value(storage);

    const auto first = ScalarValue{"first"};
    const auto second = ScalarValue{"second"};
    list.append(storage, first, allocator);
    list.append(storage, second, allocator);
    list.set(storage, 0, second);
    list.erase(storage, 1, allocator);

    REQUIRE(list.item_count(storage) == 1);
    CHECK(Scalar<string>::from(item, list.item(storage, 0)).value() == "second");

    list.clear(storage, allocator);
    CHECK(list.item_count(storage) == 0);

    list.destroy(storage, allocator);
    allocator.deallocate_bytes(storage, list.size(), list.alignment());
}

TEST_CASE("scalar list erasure does not allocate for tail or nonthrowing middle copies",
          "[value][scalar][list][scalar:list][storage][feature:scalar-storage]") {
    using ListType = List<i64>;

    const auto &runtime = static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<ListType>());
    const auto first = ScalarValue<i64>{11};
    const auto second = ScalarValue<i64>{22};
    const auto third = ScalarValue<i64>{33};
    const auto erased_index = GENERATE(std::size_t{1}, std::size_t{2});

    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    auto *storage = memory.allocate_bytes(runtime.size(), runtime.alignment());
    runtime.construct_initial_value(storage);
    auto release = util::scope_exit{[&]() noexcept {
        resource.allow_allocations();
        runtime.destroy(storage, memory);
        memory.deallocate_bytes(storage, runtime.size(), runtime.alignment());
    }};
    runtime.append(storage, details::scalar_data(first.view()), memory);
    runtime.append(storage, details::scalar_data(second.view()), memory);
    runtime.append(storage, details::scalar_data(third.view()), memory);

    resource.fail_after(0);
    CHECK_NOTHROW(runtime.erase(storage, erased_index, memory));
    CHECK(runtime.item_count(storage) == 2);
    CHECK(Scalar<i64>::from(cpp_scalar_runtime_type<i64>(), runtime.item(storage, 0)).value() == 11);
    CHECK(Scalar<i64>::from(cpp_scalar_runtime_type<i64>(), runtime.item(storage, 1)).value() ==
          (erased_index == 1 ? 33 : 22));
}

TEST_CASE("scalar list erasure retains strings and preserves nested values on fallback failure",
          "[value][scalar][list][scalar:list][storage][scalar:string][feature:scalar-storage]") {
    SECTION("tail and middle erasure retain the remaining strings") {
        using ListType = List<string>;

        const auto &runtime = static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<ListType>());
        const auto erased_index = GENERATE(std::size_t{1}, std::size_t{2});
        auto resource = counting_memory_resource{};
        auto memory = allocator{resource};
        auto *storage = memory.allocate_bytes(runtime.size(), runtime.alignment());
        runtime.construct_initial_value(storage);
        auto release = util::scope_exit{[&]() noexcept {
            resource.allow_allocations();
            runtime.destroy(storage, memory);
            memory.deallocate_bytes(storage, runtime.size(), runtime.alignment());
        }};

        {
            const auto first = ScalarValue<string>{"first"};
            const auto removed = ScalarValue<string>{"removed"};
            const auto last = ScalarValue<string>{"last"};
            runtime.append(storage, details::scalar_data(first.view()), memory);
            runtime.append(storage, details::scalar_data(removed.view()), memory);
            runtime.append(storage, details::scalar_data(last.view()), memory);
        }

        resource.fail_after(0);
        CHECK_NOTHROW(runtime.erase(storage, erased_index, memory));
        const auto values = Scalar<ListType>::from(runtime, storage).value();
        REQUIRE(values.size() == 2);
        CHECK(values[0] == "first");
        CHECK(values[1] == (erased_index == 1 ? "last" : "removed"));
    }

    SECTION("a failed nested-list rebuild leaves the source list intact") {
        using Inner = List<string>;
        using Outer = List<Inner>;

        const auto &runtime = static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<Outer>());
        const auto first = ScalarValue<Inner>{std::array<std::string_view, 1>{"first"}};
        const auto removed = ScalarValue<Inner>{std::array<std::string_view, 1>{"removed"}};
        const auto last = ScalarValue<Inner>{std::array<std::string_view, 1>{"last"}};
        const auto source = ScalarValue<Outer>{
            std::array{first.view().value(), removed.view().value(), last.view().value()}};
        auto resource = counting_memory_resource{};
        auto memory = allocator{resource};
        auto *storage = memory.allocate_bytes(runtime.size(), runtime.alignment());
        runtime.construct_from_input(storage, details::scalar_data(source.view()), memory);
        auto release = util::scope_exit{[&]() noexcept {
            resource.allow_allocations();
            runtime.destroy(storage, memory);
            memory.deallocate_bytes(storage, runtime.size(), runtime.alignment());
        }};

        resource.fail_after(0);
        CHECK_THROWS_AS(runtime.erase(storage, 1, memory), std::bad_alloc);
        auto values = Scalar<Outer>::from(runtime, storage).value();
        REQUIRE(values.size() == 3);
        CHECK(values[0][0] == "first");
        CHECK(values[1][0] == "removed");
        CHECK(values[2][0] == "last");

        resource.allow_allocations();
        CHECK_NOTHROW(runtime.erase(storage, 1, memory));
        values = Scalar<Outer>::from(runtime, storage).value();
        REQUIRE(values.size() == 2);
        CHECK(values[0][0] == "first");
        CHECK(values[1][0] == "last");
    }
}

TEST_CASE("the default scalar list assignment constructs before replacing provider values",
          "[value][scalar][list][scalar:list][storage][feature:scalar-storage]") {
    using Value = test_scalar_provider::value;
    using List = List<Value>;

    const auto &runtime = cpp_scalar_runtime_type<List>();
    const auto &list_runtime = static_cast<const ScalarListRuntimeType &>(runtime);
    auto scalar_memory = counting_memory_resource{};
    auto scalar_allocator = allocator{scalar_memory};
    auto *allocation_owner = details::ScalarAllocationPool::create(scalar_allocator);
    auto release_allocation_owner = util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
    auto value_memory = std::pmr::unsynchronized_pool_resource{};
    auto value_allocator = allocator{value_memory};
    auto *destination = value_allocator.allocate_bytes(runtime.size(), runtime.alignment());
    runtime.construct_initial_value(destination);

    auto destroy_destination = util::scope_exit{[&]() noexcept {
        runtime.destroy(destination, scalar_allocator);
        value_allocator.deallocate_bytes(destination, runtime.size(), runtime.alignment());
    }};

    const auto first_source = ScalarValue<List>{std::array<Value, 1>{Value{42}}};
    const auto first_view = first_source.view();
    auto first_data = details::scalar_data(first_view);
    const auto construct_from_source = [](void *context, const ScalarRuntimeType &runtime_type, void *target,
                                          allocator &memory) {
        runtime_type.construct_from_input(target, *static_cast<const details::ScalarData *>(context), memory);
    };
    const auto first_construction = ScalarConstruction{&first_data, construct_from_source};

    {
        auto context = details::ScalarAllocationContext{scalar_allocator, *allocation_owner, nullptr, 0};
        CHECK(list_runtime.ScalarListRuntimeType::assign_with(destination, first_construction, false));
        const auto values = Scalar<List>::from(runtime, destination);
        REQUIRE(values.size() == 1);
        CHECK(values[0].value().get() == 42);

        const auto fail = [](void *, const ScalarRuntimeType &, void *, allocator &) {
            throw std::runtime_error{"list construction failed"};
        };
        const auto allocations_before_failure = scalar_memory.allocations();
        CHECK_THROWS_AS(list_runtime.ScalarListRuntimeType::assign_with(destination, {nullptr, fail}, false),
                        std::runtime_error);
        CHECK(scalar_memory.allocations() == allocations_before_failure);
        CHECK(values[0].value().get() == 42);

        CHECK_FALSE(list_runtime.ScalarListRuntimeType::assign_with(destination, first_construction, true));
        CHECK(values[0].value().get() == 42);

        const auto second_source = ScalarValue<List>{std::array<Value, 1>{Value{43}}};
        const auto second_view = second_source.view();
        auto second_data = details::scalar_data(second_view);
        const auto second_construction = ScalarConstruction{&second_data, construct_from_source};
        CHECK(list_runtime.ScalarListRuntimeType::assign_with(destination, second_construction, false));
        const auto updated = Scalar<List>::from(runtime, destination);
        CHECK(updated[0].value().get() == 43);

        runtime.destroy(destination, scalar_allocator);
        value_allocator.deallocate_bytes(destination, runtime.size(), runtime.alignment());
        destroy_destination.release();
    }

    allocation_owner->release();
    release_allocation_owner.release();
    CHECK(scalar_memory.allocations() == 0);
}

namespace {

struct RuntimeListItem {
    i64 first;
    i64 second;
};

struct ErasedDefaultCallbackItem {};

} // namespace

TEST_CASE("a typed list default runtime replaces a previously resolved erased default",
          "[value][scalar][list][scalar:list][runtime-type][feature:scalar-storage]") {
    using Item = Opaque<ErasedDefaultCallbackItem>;
    using Value = List<Item>;

    const auto &type = list_scalar_type(cpp_scalar_type<Item>());
    const auto &erased_runtime = resolve_default_scalar_runtime_type(type);

    CHECK(&erased_runtime.type() == &type);

    CHECK(&cpp_scalar_type<Value>() == &type);
    CHECK(&resolve_default_scalar_runtime_type(type) == &cpp_scalar_runtime_type<Value>());
    CHECK(&resolve_default_scalar_runtime_type(type) != &erased_runtime);
}

TEST_CASE("ordinary list composition preserves a supplied item runtime",
          "[value][scalar][list][scalar:list][runtime-type][feature:scalar-storage]") {
    using Item = test_scalar_provider::value;

    const auto &canonical_item = cpp_scalar_runtime_type<Item>();
    const auto &supplied_item = test_scalar_provider::preserving_runtime_type();
    const auto &type = list_scalar_type(canonical_item.type());
    const auto available = std::array<const ScalarRuntimeType *, 1>{&supplied_item};
    const auto &runtime = static_cast<const ScalarListRuntimeType &>(resolve_scalar_runtime_type(type, available));

    CHECK(&runtime.item_runtime_type() == &supplied_item);
}

TEST_CASE("ordinary list composition uses a registered child runtime",
          "[value][scalar][list][scalar:list][runtime-type][feature:scalar-storage]") {
    using Item = test_scalar_provider::value;

    const auto &supplied_item = test_scalar_provider::preserving_runtime_type();
    register_scalar_runtime_type(supplied_item);
    const auto &type = list_scalar_type(supplied_item.type());
    const auto &ordinary_runtime =
        static_cast<const ScalarListRuntimeType &>(resolve_scalar_runtime_type(type, {}));

    CHECK(&ordinary_runtime.item_runtime_type() == &supplied_item);

    const auto &default_runtime = static_cast<const ScalarListRuntimeType &>(resolve_default_scalar_runtime_type(type));
    CHECK(&default_runtime.item_runtime_type() == &cpp_scalar_runtime_type<Item>());
}

TEST_CASE("a scalar list copies between composed and C++ storage",
          "[value][scalar][list][scalar:list][storage][feature:scalar-storage]") {
    using Item = Opaque<RuntimeListItem>;
    using List = List<Item>;

    const auto &item = cpp_scalar_runtime_type<Item>();
    const auto &type = list_scalar_type(item.type());
    const auto available = std::array<const ScalarRuntimeType *, 1>{&item};
    const auto &composed = static_cast<const ScalarListRuntimeType &>(resolve_scalar_runtime_type(type, available));
    const auto source =
        ScalarValue<List>{std::vector<RuntimeListItem>{{.first = 1, .second = 2}, {.first = 3, .second = 4}}};
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};
    auto *storage = allocator.allocate_bytes(composed.size(), composed.alignment());
    composed.construct_from_input(storage, source, allocator);

    const auto composed_view = Scalar<List>::from(composed, storage);
    const auto copy = ScalarValue<List>{composed_view, allocator};

    REQUIRE(copy.view().size() == 2);
    CHECK(copy.view()[0].value().first == 1);
    CHECK(copy.view()[1].value().second == 4);

    composed.destroy(storage, allocator);
    allocator.deallocate_bytes(storage, composed.size(), composed.alignment());
}

TEST_CASE("a scalar list copy releases retained items when allocation fails",
          "[value][scalar:list][scalar:string][feature:scalar-storage][storage:variable]") {
    using List = List<string>;

    const auto items = std::array<std::string_view, 16>{
        "zero", "one", "two", "three", "four", "five", "six", "seven",
        "eight", "nine", "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen"};
    const auto &runtime_type = cpp_scalar_runtime_type<List>();
    auto source_memory = counting_memory_resource{};
    auto copy_memory = counting_memory_resource{};
    auto destination_memory = std::pmr::unsynchronized_pool_resource{};
    auto *destination = destination_memory.allocate(runtime_type.size(), runtime_type.alignment());

    {
        auto source_allocator = allocator{source_memory};
        const auto source = ScalarValue<List>{items, source_allocator};
        const auto source_view = source.view();

        SECTION("stored copy") {
            copy_memory.fail_after(1);
            auto copy_allocator = allocator{copy_memory};

            CHECK_THROWS_AS(runtime_type.copy_construct(destination, source_view.data(), copy_allocator),
                            std::bad_alloc);
        }

        SECTION("native value construction") {
            const auto &source_storage =
                *static_cast<const scalar_storage_traits<List>::stored_type *>(source_view.data());
            const auto source_list = scalar_storage_traits<List>::read(source_storage);
            copy_memory.fail_after(1);
            auto copy_allocator = allocator{copy_memory};

            CHECK_THROWS_AS(runtime_type.construct_from_value(destination, &source_list, copy_allocator),
                            std::bad_alloc);
        }

        CHECK(copy_memory.allocations() == 0);
    }

    destination_memory.deallocate(destination, runtime_type.size(), runtime_type.alignment());
    CHECK(source_memory.allocations() == 0);
}
