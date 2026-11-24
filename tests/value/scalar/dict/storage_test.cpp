#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "../../../utils/counting_memory_resource.hpp"

using namespace hg;

namespace {

struct ThrowingDictMapped {
    static inline std::size_t instances{};
    static inline std::size_t copies_before_throw{static_cast<std::size_t>(-1)};

    explicit ThrowingDictMapped(i64 value) : value{value} { ++instances; }
    ThrowingDictMapped(const ThrowingDictMapped &other) : value{other.value} {
        if (copies_before_throw == 0) {
            throw std::runtime_error{"dictionary mapped value copy failed"};
        }
        if (copies_before_throw != static_cast<std::size_t>(-1)) {
            --copies_before_throw;
        }
        ++instances;
    }
    ~ThrowingDictMapped() { --instances; }

    i64 value;
};

} // namespace

TEST_CASE("resolved scalar dictionary storage supports mutation",
          "[value][scalar][dict][scalar:dict][storage][feature:scalar-storage]") {
    const auto &key_storage = cpp_scalar_runtime_type<i64>();
    const auto &value_storage = cpp_scalar_runtime_type<string>();
    const auto available = std::array<const ScalarRuntimeType *, 2>{&key_storage, &value_storage};
    const auto &type = dict_scalar_type(key_storage.type(), value_storage.type());
    const auto &dict = static_cast<const ScalarDictRuntimeType &>(resolve_scalar_runtime_type(type, available));
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};
    auto *storage = allocator.allocate_bytes(dict.size(), dict.alignment());
    dict.construct_initial_value(storage);

    const auto key = ScalarValue{1};
    const auto first = ScalarValue{"first"};
    const auto second = ScalarValue{"second"};
    dict.insert_or_assign(storage, key, first, allocator);
    dict.insert_or_assign(storage, key, second, allocator);

    REQUIRE(dict.item_count(storage) == 1);
    CHECK(dict.contains(storage, key));
    CHECK(Scalar<string>::from(value_storage, dict.at(storage, key).data).value() == "second");
    CHECK(dict.erase(storage, key, allocator));
    CHECK_FALSE(dict.erase(storage, key, allocator));

    dict.clear(storage, allocator);
    CHECK(dict.item_count(storage) == 0);

    dict.destroy(storage, allocator);
    allocator.deallocate_bytes(storage, dict.size(), dict.alignment());
}

TEST_CASE("shared scalar dictionary storage retains its allocation pool until release",
          "[value][scalar][dict][scalar:dict][storage][feature:scalar-storage]") {
    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    auto *allocation_pool = details::ScalarAllocationPool::create(memory);
    auto release_pool = util::scope_exit{[&]() noexcept { allocation_pool->release(); }};
    auto value = std::optional<ScalarValue<Dict<i64, i64>>>{};

    {
        auto context = details::ScalarAllocationContext{memory, *allocation_pool, nullptr, 0};
        const auto entries = std::array{std::pair{i64{1}, i64{10}}, std::pair{i64{2}, i64{20}}};
        value.emplace(entries, memory);
    }

    REQUIRE(value->view().size() == 2);
    allocation_pool->release();
    release_pool.release();
    CHECK(resource.allocations() != 0);

    value.reset();
    CHECK(resource.allocations() == 0);
}

TEST_CASE("copying a nonempty scalar dictionary shares its entry storage",
          "[value][scalar][dict][scalar:dict][storage][feature:scalar-storage]") {
    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    const auto source = ScalarValue<Dict<i64, i64>>{
        std::array{std::pair{i64{1}, i64{10}}, std::pair{i64{2}, i64{20}}}, memory};
    const auto allocations_before_copy = resource.allocations();
    const auto copy = ScalarValue<Dict<i64, i64>>{source.view(), memory};

    CHECK(resource.allocations() == allocations_before_copy);

    struct EntryAddresses {
        const void *key{};
        const void *mapped{};
    };
    const auto entry_addresses = [](const Scalar<Dict<i64, i64>> &value) {
        auto result = EntryAddresses{};
        value.runtime_type().for_each(value.data(), &result, [](void *context, ScalarDictRuntimeType::Entry entry) {
            auto &addresses = *static_cast<EntryAddresses *>(context);
            addresses.key = entry.key.data;
            addresses.mapped = entry.value.data;
        });
        return result;
    };
    const auto source_addresses = entry_addresses(source.view());
    const auto copy_addresses = entry_addresses(copy.view());
    CHECK(source_addresses.key == copy_addresses.key);
    CHECK(source_addresses.mapped == copy_addresses.mapped);
}

TEST_CASE("empty scalar dictionary values allocate no storage",
          "[value][scalar][dict][scalar:dict][storage][feature:scalar-storage]") {
    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    const auto entries = std::span<const std::pair<i64, i64>>{};
    const auto source = ScalarValue<Dict<i64, i64>>{entries, memory};
    const auto copy = ScalarValue<Dict<i64, i64>>{source.view(), memory};

    CHECK(source.view().empty());
    CHECK(copy.view().empty());
    CHECK(resource.allocations() == 0);
}

TEST_CASE("raw empty scalar dictionary equality checks the semantic type",
          "[value][scalar][dict][scalar:dict][storage][feature:scalar-storage]") {
    const auto &dict = cpp_scalar_runtime_type<Dict<i64, i64>>();
    const auto &other_dict = cpp_scalar_runtime_type<Dict<i64, double>>();
    auto memory = allocator{};

    auto *storage = memory.allocate_bytes(dict.size(), dict.alignment());
    dict.construct_initial_value(storage);
    auto release_storage = util::scope_exit{[&]() noexcept {
        dict.destroy(storage, memory);
        memory.deallocate_bytes(storage, dict.size(), dict.alignment());
    }};

    auto *other_storage = memory.allocate_bytes(other_dict.size(), other_dict.alignment());
    other_dict.construct_initial_value(other_storage);
    auto release_other_storage = util::scope_exit{[&]() noexcept {
        other_dict.destroy(other_storage, memory);
        memory.deallocate_bytes(other_storage, other_dict.size(), other_dict.alignment());
    }};

    CHECK(dict.equals(storage, dict.borrow(storage)));
    CHECK_FALSE(dict.equals(storage, other_dict.borrow(other_storage)));
}

TEST_CASE("failed shared dictionary construction releases completed mapped values",
          "[value][scalar][dict][scalar:dict][storage][feature:scalar-storage]") {
    using DictType = hg::Dict<i64, Opaque<ThrowingDictMapped>>;
    const auto entries = std::array{std::pair{i64{1}, ThrowingDictMapped{10}},
                                    std::pair{i64{2}, ThrowingDictMapped{20}}};
    const auto instances_before_construction = ThrowingDictMapped::instances;
    ThrowingDictMapped::copies_before_throw = 1;

    CHECK_THROWS_AS((ScalarValue<DictType>{entries}), std::runtime_error);
    CHECK(ThrowingDictMapped::instances == instances_before_construction);
    ThrowingDictMapped::copies_before_throw = static_cast<std::size_t>(-1);
}

TEST_CASE("resolved dictionary storage owns nested collection values",
          "[value][scalar][dict][scalar:dict][storage][feature:scalar-storage]") {
    const auto &key_storage = cpp_scalar_runtime_type<i64>();
    const auto &item_storage = cpp_scalar_runtime_type<string>();
    const auto available = std::array<const ScalarRuntimeType *, 2>{&key_storage, &item_storage};
    const auto &list_type = list_scalar_type(item_storage.type());
    const auto &dict_type = dict_scalar_type(key_storage.type(), list_type);
    const auto &dict = static_cast<const ScalarDictRuntimeType &>(resolve_scalar_runtime_type(dict_type, available));
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};
    auto *storage = allocator.allocate_bytes(dict.size(), dict.alignment());
    dict.construct_initial_value(storage);

    const auto key = ScalarValue{1};
    const auto values = ScalarValue<List<string>>{std::array<std::string_view, 2>{"one", "two"}};
    dict.insert_or_assign(storage, key, values, allocator);

    const auto stored = dict.at(storage, key);
    const auto &list = static_cast<const ScalarListRuntimeType &>(stored.runtime_type);
    REQUIRE(list.item_count(stored.data) == 2);
    CHECK(Scalar<string>::from(item_storage, list.item(stored.data, 1)).value() == "two");

    dict.destroy(storage, allocator);
    allocator.deallocate_bytes(storage, dict.size(), dict.alignment());
}

namespace {

struct RuntimeDictValue {
    i64 first;
    i64 second;
};

} // namespace

TEST_CASE("a scalar dictionary copies between composed and C++ storage",
          "[value][scalar][dict][scalar:dict][storage][feature:scalar-storage]") {
    using Value = Opaque<RuntimeDictValue>;
    using Dict = Dict<i64, Value>;

    const auto &key = cpp_scalar_runtime_type<i64>();
    const auto &mapped = cpp_scalar_runtime_type<Value>();
    const auto &type = dict_scalar_type(key.type(), mapped.type());
    const auto available = std::array<const ScalarRuntimeType *, 2>{&key, &mapped};
    const auto &composed = static_cast<const ScalarDictRuntimeType &>(resolve_scalar_runtime_type(type, available));
    const auto source =
        ScalarValue<Dict>{std::vector<std::pair<i64, RuntimeDictValue>>{{1, {.first = 2, .second = 3}}}};
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};
    auto *storage = allocator.allocate_bytes(composed.size(), composed.alignment());
    composed.construct_from_input(storage, source, allocator);

    const auto composed_view = Scalar<Dict>::from(composed, storage);
    const auto found = composed_view.find(1);
    REQUIRE(found.has_value());
    CHECK(found->value().second == 3);

    auto cursor = composed_view.make_cursor();
    auto batch = std::array<ScalarDictRuntimeType::BatchEntry, 2>{};
    REQUIRE(cursor->next_batch(batch) == 1);
    CHECK(Scalar<i64>::from(composed.key_runtime_type(), batch[0].key).value() == 1);
    CHECK(Scalar<Value>::from(composed.mapped_runtime_type(), batch[0].mapped).value().second == 3);
    CHECK(cursor->next_batch(batch) == 0);

    const auto copy = ScalarValue<Dict>{composed_view, allocator};

    REQUIRE(copy.view().size() == 1);
    CHECK(copy.view().at(1).value().first == 2);
    CHECK(copy.view().at(1).value().second == 3);

    composed.destroy(storage, allocator);
    allocator.deallocate_bytes(storage, composed.size(), composed.alignment());
}

TEST_CASE("a scalar dictionary copies nested keys between composed and C++ storage",
          "[value][scalar][dict][scalar:dict][storage][feature:scalar-storage]") {
    using InnerKey = List<EvaluationTime>;
    using Key = List<InnerKey>;
    using Dict = Dict<Key, i64>;

    const auto &time = cpp_scalar_runtime_type<EvaluationTime>();
    const auto &integer = cpp_scalar_runtime_type<i64>();
    const auto available = std::array<const ScalarRuntimeType *, 2>{&time, &integer};
    const auto &inner_type = list_scalar_type(time.type());
    const auto &inner = static_cast<const ScalarListRuntimeType &>(resolve_scalar_runtime_type(inner_type, available));
    const auto &key_type = list_scalar_type(inner_type);
    const auto &key = static_cast<const ScalarListRuntimeType &>(resolve_scalar_runtime_type(key_type, available));
    const auto &dict_type = dict_scalar_type(key_type, integer.type());
    const auto &composed =
        static_cast<const ScalarDictRuntimeType &>(resolve_scalar_runtime_type(dict_type, available));
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};

    auto *inner_storage = allocator.allocate_bytes(inner.size(), inner.alignment());
    inner.construct_initial_value(inner_storage);
    const auto time_value = ScalarValue{EvaluationTime{EvaluationTime::duration{1}}};
    inner.append(inner_storage, time_value, allocator);
    const auto inner_view = Scalar<InnerKey>::from(inner, inner_storage);

    auto *key_storage = allocator.allocate_bytes(key.size(), key.alignment());
    key.construct_initial_value(key_storage);
    key.append(key_storage, inner_view, allocator);
    const auto key_view = Scalar<Key>::from(key, key_storage);

    auto *dict_storage = allocator.allocate_bytes(composed.size(), composed.alignment());
    composed.construct_initial_value(dict_storage);
    const auto mapped = ScalarValue{42};
    composed.insert_or_assign(dict_storage, key_view, mapped, allocator);

    const auto &native = cpp_scalar_runtime_type<Dict>();
    auto *native_storage = allocator.allocate_bytes(native.size(), native.alignment());
    const auto dict_view = Scalar<Dict>::from(composed, dict_storage);
    native.construct_from_input(native_storage, dict_view, allocator);
    const auto &native_dict = static_cast<const ScalarDictRuntimeType &>(native);

    REQUIRE(native_dict.contains(native_storage, key_view));
    CHECK(*static_cast<const i64 *>(native_dict.at(native_storage, key_view).data) == 42);

    native.destroy(native_storage, allocator);
    allocator.deallocate_bytes(native_storage, native.size(), native.alignment());
    composed.destroy(dict_storage, allocator);
    allocator.deallocate_bytes(dict_storage, composed.size(), composed.alignment());
    key.destroy(key_storage, allocator);
    allocator.deallocate_bytes(key_storage, key.size(), key.alignment());
    inner.destroy(inner_storage, allocator);
    allocator.deallocate_bytes(inner_storage, inner.size(), inner.alignment());
}
