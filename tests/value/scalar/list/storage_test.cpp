#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/list/details/shared_runtime_type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/literal.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../../../utils/counting_memory_resource.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <string_view>
#include <vector>

#include "../test_scalar_provider.hpp"

using namespace hg;

namespace {

struct ThrowingListItem {
    static inline std::size_t instances{};
    static inline std::size_t copies_before_throw{static_cast<std::size_t>(-1)};

    ThrowingListItem() { ++instances; }
    ThrowingListItem(const ThrowingListItem &) {
        if (copies_before_throw == 0) {
            throw std::runtime_error{"list item copy failed"};
        }
        if (copies_before_throw != static_cast<std::size_t>(-1)) {
            --copies_before_throw;
        }
        ++instances;
    }
    ~ThrowingListItem() { --instances; }
};

} // namespace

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

TEST_CASE("shared scalar list mutation preserves snapshots",
          "[value][scalar][list][scalar:list][storage][feature:scalar-storage][storage:variable]") {
    using ListType = List<i64>;

    const auto &runtime = static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<ListType>());
    auto memory_resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = hg::allocator{memory_resource};
    auto *storage = memory.allocate_bytes(runtime.size(), runtime.alignment());
    runtime.construct_initial_value(storage);
    const auto release = util::scope_exit{[&]() noexcept {
        runtime.destroy(storage, memory);
        memory.deallocate_bytes(storage, runtime.size(), runtime.alignment());
    }};

    const auto first = ScalarValue<i64>{1};
    const auto second = ScalarValue<i64>{2};
    const auto third = ScalarValue<i64>{3};
    const auto replacement = ScalarValue<i64>{9};
    runtime.append(storage, details::scalar_data(first.view()), memory);
    runtime.append(storage, details::scalar_data(second.view()), memory);

    const auto snapshot = ScalarValue<ListType>{Scalar<ListType>::from(runtime, storage)};
    runtime.append(storage, details::scalar_data(third.view()), memory);
    const auto appended = ScalarValue<ListType>{Scalar<ListType>::from(runtime, storage)};
    runtime.set(storage, 0, details::scalar_data(replacement.view()));
    const auto before_erase = ScalarValue<ListType>{Scalar<ListType>::from(runtime, storage)};
    runtime.erase(storage, 1, memory);

    const auto current = Scalar<ListType>::from(runtime, storage).value();
    const auto retained = snapshot.view();
    const auto retained_appended = appended.view();
    const auto retained_before_erase = before_erase.view();
    REQUIRE(current.size() == 2);
    CHECK(current[0] == 9);
    CHECK(current[1] == 3);
    REQUIRE(retained.size() == 2);
    CHECK(retained[0].value() == 1);
    CHECK(retained[1].value() == 2);
    REQUIRE(retained_appended.size() == 3);
    CHECK(retained_appended[0].value() == 1);
    CHECK(retained_appended[1].value() == 2);
    CHECK(retained_appended[2].value() == 3);
    REQUIRE(retained_before_erase.size() == 3);
    CHECK(retained_before_erase[0].value() == 9);
    CHECK(retained_before_erase[1].value() == 2);
    CHECK(retained_before_erase[2].value() == 3);
}

TEST_CASE("native scalar list values read and assign through borrowed runtime views",
          "[value][scalar][list][scalar:list][storage][feature:scalar-storage][storage:variable]") {
    using ListType = List<i64>;

    const auto &runtime = static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<ListType>());
    const auto &mutable_runtime = static_cast<const ScalarListRuntimeType &>(runtime.runtime_type_for_mutation());
    auto memory_resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{memory_resource};
    auto *allocation_owner = details::ScalarAllocationPool::create(memory);
    auto release_allocation_owner = util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
    auto *source = memory.allocate_bytes(runtime.size(), runtime.alignment());
    runtime.construct_initial_value(source);
    auto release_source = util::scope_exit{[&]() noexcept {
        runtime.destroy(source, memory);
        memory.deallocate_bytes(source, runtime.size(), runtime.alignment());
    }};

    const auto first = ScalarValue<i64>{11};
    const auto second = ScalarValue<i64>{22};
    runtime.append(source, details::scalar_data(first.view()), memory);
    runtime.append(source, details::scalar_data(second.view()), memory);

    alignas(ListType) auto read_storage = std::array<std::byte, sizeof(ListType)>{};
    const auto source_data = runtime.borrow(source);
    runtime.read_value(source_data.mode(), source_data.data_word(), read_storage.data());
    auto *read_value = std::launder(reinterpret_cast<ListType *>(read_storage.data()));
    const auto destroy_read_value = util::scope_exit{[&]() noexcept { std::destroy_at(read_value); }};
    REQUIRE(read_value->size() == 2);
    CHECK((*read_value)[0] == 11);
    CHECK((*read_value)[1] == 22);

    auto *mutable_source = memory.allocate_bytes(mutable_runtime.size(), mutable_runtime.alignment());
    mutable_runtime.construct_initial_value(mutable_source);
    auto release_mutable_source = util::scope_exit{[&]() noexcept {
        mutable_runtime.destroy(mutable_source, memory);
        memory.deallocate_bytes(mutable_source, mutable_runtime.size(), mutable_runtime.alignment());
    }};
    mutable_runtime.append(mutable_source, details::scalar_data(second.view()), memory);

    const auto mutable_source_view = Scalar<ListType>::from(mutable_runtime, mutable_source);
    const auto mutable_view = mutable_source_view.value();
    auto *destination = memory.allocate_bytes(runtime.size(), runtime.alignment());
    runtime.construct_initial_value(destination);
    auto release_destination = util::scope_exit{[&]() noexcept {
        runtime.destroy(destination, memory);
        memory.deallocate_bytes(destination, runtime.size(), runtime.alignment());
    }};
    {
        auto allocation_context = details::ScalarAllocationContext{memory, *allocation_owner, nullptr, 0};
        runtime.assign_from_value(destination, &mutable_view);
    }

    const auto assigned = Scalar<ListType>::from(runtime, destination).value();
    REQUIRE(assigned.size() == 1);
    CHECK(assigned[0] == 22);
}

TEST_CASE("scalar list erasure shifts three nontrivial items for shared and mutable storage",
          "[value][scalar][list][scalar:list][storage][feature:scalar-storage][storage:variable]") {
    using ListType = List<string>;

    const auto &runtime = static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<ListType>());
    const auto &mutable_runtime = static_cast<const ScalarListRuntimeType &>(runtime.runtime_type_for_mutation());
    const auto values = std::array<std::string_view, 5>{"first", "removed", "third", "fourth", "fifth"};

    SECTION("shared storage") {
        auto memory_resource = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{memory_resource};
        auto *storage = memory.allocate_bytes(runtime.size(), runtime.alignment());
        runtime.construct_initial_value(storage);
        auto release = util::scope_exit{[&]() noexcept {
            runtime.destroy(storage, memory);
            memory.deallocate_bytes(storage, runtime.size(), runtime.alignment());
        }};

        for (const auto value : values) {
            const auto item = ScalarValue<string>{value};
            runtime.append(storage, details::scalar_data(item.view()), memory);
        }

        runtime.erase(storage, 1, memory);
        const auto owner = Scalar<ListType>::from(runtime, storage);
        const auto result = owner.value();
        REQUIRE(result.size() == 4);
        CHECK(result[0] == "first");
        CHECK(result[1] == "third");
        CHECK(result[2] == "fourth");
        CHECK(result[3] == "fifth");
    }

    SECTION("mutable storage") {
        auto memory_resource = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{memory_resource};
        auto *storage = memory.allocate_bytes(mutable_runtime.size(), mutable_runtime.alignment());
        mutable_runtime.construct_initial_value(storage);
        auto release = util::scope_exit{[&]() noexcept {
            mutable_runtime.destroy(storage, memory);
            memory.deallocate_bytes(storage, mutable_runtime.size(), mutable_runtime.alignment());
        }};

        for (const auto value : values) {
            const auto item = ScalarValue<string>{value};
            mutable_runtime.append(storage, details::scalar_data(item.view()), memory);
        }

        mutable_runtime.erase(storage, 1, memory);
        const auto owner = Scalar<ListType>::from(mutable_runtime, storage);
        const auto result = owner.value();
        REQUIRE(result.size() == 4);
        CHECK(result[0] == "first");
        CHECK(result[1] == "third");
        CHECK(result[2] == "fourth");
        CHECK(result[3] == "fifth");
    }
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

TEST_CASE("scalar list erasure retains strings and nested values",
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

    SECTION("nested-list erasure retains the surviving values without allocation") {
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
        CHECK_NOTHROW(runtime.erase(storage, 1, memory));
        auto values = Scalar<Outer>::from(runtime, storage).value();
        REQUIRE(values.size() == 2);
        CHECK(values[0][0] == "first");
        CHECK(values[1][0] == "last");
    }
}

TEST_CASE("failed scalar list construction releases partially copied string items",
          "[value][scalar][list][scalar:list][storage][scalar:string][feature:scalar-storage][storage:variable]") {
    using ListType = List<string>;

    const auto &runtime = static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<ListType>());
    auto list_resource = counting_memory_resource{};
    auto list_memory = allocator{list_resource};
    auto *destination = list_memory.allocate_bytes(runtime.size(), runtime.alignment());
    auto release_destination = util::scope_exit{[&]() noexcept {
        list_memory.deallocate_bytes(destination, runtime.size(), runtime.alignment());
    }};
    const auto allocations_before_construction = list_resource.allocations();

    auto source_resource = counting_memory_resource{};
    {
        auto source_memory = allocator{source_resource};
        const auto first_text = std::string(128, 'a');
        const auto second_text = std::string(128, 'b');
        const auto first = ScalarValue<string>{first_text, source_memory};
        const auto second = ScalarValue<string>{second_text, source_memory};
        struct Context {
            std::array<details::ScalarData, 2> sources;
        } context{{details::scalar_data(first), details::scalar_data(second)}};

        const auto construct_item = [](void *opaque_context, std::size_t index,
                                       const ScalarRuntimeType &item_runtime_type, void *item_destination,
                                       allocator &item_memory) {
            if (index == 2) {
                throw std::runtime_error{"list item construction failed"};
            }

            const auto &context = *static_cast<const Context *>(opaque_context);
            context.sources[index].copy_construct(item_destination, item_runtime_type, item_memory);
            return true;
        };

        CHECK_THROWS_AS(runtime.construct_items_with(destination, list_memory, 3,
                                                     {&context, construct_item}),
                        std::runtime_error);
        CHECK(list_resource.allocations() == allocations_before_construction);
    }

    CHECK(source_resource.allocations() == 0);
    list_memory.deallocate_bytes(destination, runtime.size(), runtime.alignment());
    release_destination.release();
    CHECK(list_resource.allocations() == 0);
}

TEST_CASE("failed typed scalar list construction releases copied items and storage",
          "[value][scalar][list][scalar:list][storage][feature:scalar-storage][storage:variable]") {
    using ListType = List<Opaque<ThrowingListItem>>;
    auto list_resource = counting_memory_resource{};
    auto list_memory = allocator{list_resource};
    const auto source = std::array<ThrowingListItem, 2>{};
    const auto instances_before_construction = ThrowingListItem::instances;
    ThrowingListItem::copies_before_throw = 1;

    CHECK_THROWS_AS((ScalarValue<ListType>{source, list_memory}), std::runtime_error);
    CHECK(ThrowingListItem::instances == instances_before_construction);
    CHECK(list_resource.allocations() == 0);
    ThrowingListItem::copies_before_throw = static_cast<std::size_t>(-1);
}

TEST_CASE("a scalar list uses its supplied allocator without creating an allocation pool",
          "[value][scalar][list][scalar:list][storage][feature:scalar-storage][storage:variable]") {
    using ListType = List<i64>;
    static_assert(sizeof(details::SharedListStorage) == 72);

    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    {
        const auto value = ScalarValue<ListType>{std::array<i64, 3>{1, 2, 3}, memory};
        const auto item_block_bytes = static_cast<std::size_t>(details::scalar_list_item_layout<i64>.size) *
                                      util::runtime_item_layout::initial_element_count;

        CHECK(resource.allocations() == 2);
        CHECK(resource.allocated_bytes() == sizeof(details::SharedListStorage) + item_block_bytes);
        REQUIRE(value.view().size() == 3);
        CHECK(value.view()[2].value() == 3);
    }
    CHECK(resource.allocations() == 0);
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
          "[value][scalar][list][scalar:list][runtime-type][feature:scalar-storage][storage:variable]") {
    using Item = test_scalar_provider::value;
    using ListType = List<Item>;

    const auto &canonical_item = cpp_scalar_runtime_type<Item>();
    const auto &supplied_item = test_scalar_provider::immutable_snapshot_runtime_type();
    const auto &type = list_scalar_type(canonical_item.type());
    const auto available = std::array<const ScalarRuntimeType *, 1>{&supplied_item};
    const auto &runtime = static_cast<const ScalarListRuntimeType &>(resolve_scalar_runtime_type(type, available));

    CHECK(&runtime.item_runtime_type() == &supplied_item);
    CHECK(supplied_item.size() != canonical_item.size());
    CHECK(supplied_item.alignment() != canonical_item.alignment());

    auto memory_resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{memory_resource};
    auto *storage = memory.allocate_bytes(runtime.size(), runtime.alignment());
    runtime.construct_initial_value(storage);
    auto release_storage = util::scope_exit{[&]() noexcept {
        runtime.destroy(storage, memory);
        memory.deallocate_bytes(storage, runtime.size(), runtime.alignment());
    }};

    auto first_item_storage = test_scalar_provider::immutable_snapshot_storage{.number = 17};
    auto second_item_storage = test_scalar_provider::immutable_snapshot_storage{.number = 29};
    const auto first_item = Scalar<Item>::from(supplied_item, &first_item_storage);
    const auto second_item = Scalar<Item>::from(supplied_item, &second_item_storage);
    runtime.append(storage, details::scalar_data(first_item), memory);
    runtime.append(storage, details::scalar_data(second_item), memory);

    auto copy = std::optional<ScalarValue<ListType>>{};
    {
        const auto source = Scalar<ListType>::from(runtime, storage);
        const auto list = source.value();
        copy.emplace(list, memory);
        REQUIRE(list.size() == 2);
        CHECK(list[0].get() == 17);
        CHECK(list[1].get() == 29);
    }

    runtime.destroy(storage, memory);
    memory.deallocate_bytes(storage, runtime.size(), runtime.alignment());
    release_storage.release();

    REQUIRE(copy.has_value());
    const auto copied_view = copy->view();
    REQUIRE(copied_view.size() == 2);
    CHECK(&copied_view.runtime_type().item_runtime_type() == &supplied_item);
    CHECK(&copied_view[0].runtime_type() == &supplied_item);
    CHECK(copied_view[0].value().get() == 17);
    CHECK(copied_view[1].value().get() == 29);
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

TEST_CASE("a scalar list copy retains storage without allocating",
          "[value][scalar:list][scalar:string][feature:scalar-storage][storage:variable]") {
    using List = List<string>;

    const auto items = std::array<std::string_view, 16>{
        "zero", "one", "two", "three", "four", "five", "six", "seven",
        "eight", "nine", "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen"};
    const auto &runtime_type = cpp_scalar_runtime_type<List>();
    auto source_memory = counting_memory_resource{};
    auto copy_memory = counting_memory_resource{};
    alignas(std::uintptr_t) auto destination = std::array<std::byte, sizeof(std::uintptr_t)>{};

    {
        auto source_allocator = allocator{source_memory};
        const auto source = ScalarValue<List>{items, source_allocator};
        const auto source_view = source.view();
        copy_memory.fail_after(0);
        auto copy_allocator = allocator{copy_memory};

        SECTION("stored copy") {
            CHECK_NOTHROW(runtime_type.copy_construct(destination.data(), source_view.data(), copy_allocator));
            const auto copy = Scalar<List>::from(runtime_type, destination.data()).value();
            REQUIRE(copy.size() == items.size());
            CHECK(copy[0] == "zero");
            CHECK(copy[15] == "fifteen");
            runtime_type.destroy(destination.data(), copy_allocator);
        }

        SECTION("native value construction") {
            const auto source_list = source_view.value();
            CHECK_NOTHROW(runtime_type.construct_from_value(destination.data(), &source_list, copy_allocator));
            const auto copy = Scalar<List>::from(runtime_type, destination.data()).value();
            REQUIRE(copy.size() == items.size());
            CHECK(copy[0] == "zero");
            CHECK(copy[15] == "fifteen");
            runtime_type.destroy(destination.data(), copy_allocator);
        }

        CHECK(copy_memory.allocations() == 0);
    }

    CHECK(source_memory.allocations() == 0);
}

TEST_CASE("literal and constructed scalar List copies preserve shared storage",
          "[value][scalar:list][scalar:string][feature:scalar-storage][storage:variable]") {
    using List = List<string>;

    auto source_memory = counting_memory_resource{};
    auto copy_memory = counting_memory_resource{};
    auto source_allocator = allocator{source_memory};
    auto copy_allocator = allocator{copy_memory};

    {
        const auto text = std::array<std::string_view, 2>{"zero", "one"};
        const auto items = std::array{literal::ScalarLiteral(text[0]), literal::ScalarLiteral(text[1])};
        const auto scalar_literal = literal::ScalarLiteral(std::span<const literal::ScalarLiteral>{items});
        const auto literal = ScalarValue<List>::from_literal(scalar_literal, source_allocator);
        copy_memory.fail_after(0);
        const auto copy = ScalarValue<List>{literal.view(), copy_allocator};
        CHECK(copy_memory.allocations() == 0);
        REQUIRE(copy.view().size() == 2);
        CHECK(copy.view()[1].value() == "one");
    }
    CHECK(copy_memory.allocations() == 0);

    {
        auto source = ScalarValue<List>{std::array<std::string_view, 2>{"first", "second"}, source_allocator};
        copy_memory.allow_allocations();
        copy_memory.fail_after(1);
        const auto construction = ScalarConstruction{
            &source, [](void *context, const ScalarRuntimeType &runtime_type, void *destination, allocator &memory) {
                const auto &source = *static_cast<const ScalarValue<List> *>(context);
                runtime_type.construct_from_input(destination, details::scalar_data(source), memory);
            }};
        const auto copy = ScalarValue<List>::from_construction(construction, copy_allocator);
        CHECK(copy_memory.allocations() == 1);
        REQUIRE(copy.view().size() == 2);
        CHECK(copy.view()[1].value() == "second");
        const auto copy_view = copy.view();
        const auto copy_of_copy = ScalarValue<List>{copy_view, copy_allocator};
        CHECK(copy_memory.allocations() == 1);
        REQUIRE(copy_of_copy.view().size() == 2);
        CHECK(copy_of_copy.view()[0].value().data() == source.view()[0].value().data());
        CHECK(copy_of_copy.view()[1].value().data() == source.view()[1].value().data());
    }
    CHECK(copy_memory.allocations() == 0);
    CHECK(source_memory.allocations() == 0);
}

TEST_CASE("a scalar list with tuple items uses its explicit allocator in a mismatched context",
          "[value][scalar][list][scalar:list][scalar:tuple][scalar:string][feature:scalar-storage]"
          "[storage:variable]") {
    using ListType = List<Tuple<string>>;

    auto context_resource = counting_memory_resource{};
    auto list_resource = counting_memory_resource{};
    auto context_memory = allocator{context_resource};
    auto list_memory = allocator{list_resource};
    auto *allocation_owner = details::ScalarAllocationPool::create(context_memory);
    auto release_allocation_owner = util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
    const auto text = std::string(128, 'v');
    const auto items = std::array{std::tuple<std::string_view>{text}};

    {
        const auto list = [&] {
            const auto context = details::ScalarAllocationContext{context_memory, *allocation_owner, nullptr, 0};
            return ScalarValue<ListType>{items, list_memory};
        }();

        allocation_owner->release();
        release_allocation_owner.release();
        CHECK(context_resource.allocations() == 0);
        CHECK(list_resource.allocations() != 0);
        REQUIRE(list.view().size() == 1);
        CHECK(list.view()[0].get<0>().value() == text);
    }

    CHECK(list_resource.allocations() == 0);
}

TEST_CASE("a direct string list mutates with its allocator under an unrelated pooled context",
          "[value][scalar][list][scalar:list][scalar:string][feature:scalar-storage][storage:variable]") {
    using ListType = List<string>;

    auto context_resource = counting_memory_resource{};
    auto list_resource = counting_memory_resource{};
    auto context_memory = allocator{context_resource};
    auto list_memory = allocator{list_resource};
    auto *allocation_owner = details::ScalarAllocationPool::create(context_memory);
    auto release_allocation_owner = util::scope_exit{[&]() noexcept { allocation_owner->release(); }};

    const auto &runtime = static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<ListType>());
    using StoredList = typename scalar_storage_traits<ListType>::stored_type;
    auto storage = StoredList{};
    scalar_storage_traits<ListType>::construct(&storage, std::array<std::string_view, 2>{"first", "second"},
                                               list_memory);
    auto release_storage = util::scope_exit{[&]() noexcept {
        scalar_storage_traits<ListType>::destroy(&storage, list_memory);
    }};

    const auto replacement_text = std::string(128, 'r');
    const auto replacement_view = std::string_view{replacement_text};
    const auto replacement = ScalarData{cpp_scalar_runtime_type<string>(), &replacement_view,
                                        ScalarDataMode::source_view};
    const auto appended_text = std::string(128, 'a');
    const auto appended_view = std::string_view{appended_text};
    const auto appended = ScalarData{cpp_scalar_runtime_type<string>(), &appended_view,
                                     ScalarDataMode::source_view};
    const auto context_allocations = context_resource.allocations();

    {
        const auto context = details::ScalarAllocationContext{context_memory, *allocation_owner, nullptr, 0};
        runtime.set(&storage, 0, replacement);
        const auto snapshot = ScalarValue<ListType>{Scalar<ListType>::from(runtime, &storage)};

        runtime.append(&storage, appended, list_memory);
        const auto appended_snapshot = ScalarValue<ListType>{Scalar<ListType>::from(runtime, &storage)};
        runtime.erase(&storage, 1, list_memory);

        const auto values = Scalar<ListType>::from(runtime, &storage).value();
        REQUIRE(values.size() == 2);
        CHECK(values[0] == replacement_view);
        CHECK(values[1] == appended_view);
        REQUIRE(snapshot.view().size() == 2);
        CHECK(snapshot.view()[0].value() == replacement_view);
        CHECK(snapshot.view()[1].value() == "second");
        REQUIRE(appended_snapshot.view().size() == 3);
        CHECK(appended_snapshot.view()[2].value() == appended_view);
        CHECK(context_resource.allocations() == context_allocations);
        CHECK(list_resource.allocations() != 0);
    }

    allocation_owner->release();
    release_allocation_owner.release();
    CHECK(context_resource.allocations() == 0);

    scalar_storage_traits<ListType>::destroy(&storage, list_memory);
    release_storage.release();
    CHECK(list_resource.allocations() == 0);
}
