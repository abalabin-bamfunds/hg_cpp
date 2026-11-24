#include "test_scalar_provider.hpp"

#include <hg/scalar/bundle/runtime_type.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/schema.hpp>
#include <hg/util/static_storage.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

using namespace hg;

namespace {

template <int Index> struct RecursiveProviderSchema {
    template <template <typename, auto...> typename Field> struct Schema {
        Field<test_scalar_provider::value> value;
        Field<List<Bundle<Schema>>, optional> children;
    };
};

template <int Index> struct RecursiveDefaultSchema {
    template <template <typename, auto...> typename Field> struct Schema {
        Field<i64> value;
        Field<List<Bundle<Schema>>, optional> children;
    };
};

class AlternateHierarchicalRuntimeType final : public HierarchicalScalarRuntimeType {
  public:
    explicit AlternateHierarchicalRuntimeType(const ResolvedHierarchicalScalarType &type) noexcept
        : HierarchicalScalarRuntimeType{type, sizeof(void *), alignof(void *), false, false, true} {}

    void construct_fields_with(void *, allocator &, ScalarFieldConstruction) const override {
        throw std::logic_error{"alternate hierarchical runtime does not construct fields"};
    }

    const ScalarRuntimeType &field_runtime_type(std::size_t index) const override {
        return resolve_default_scalar_runtime_type(static_cast<const ScalarType &>(*type().field(index).type));
    }

    details::ScalarData field(const details::ScalarData &, std::size_t) const override { std::terminate(); }
    bool field_present(const details::ScalarData &, std::size_t) const override { return false; }

  private:
    void construct_initial_value(void *destination) const noexcept override {
        *static_cast<void **>(destination) = nullptr;
    }
    void do_construct_from_input(void *, const details::ScalarData &, allocator &) const override { std::terminate(); }
    void copy_construct(void *, const void *, allocator &) const override { std::terminate(); }
    void do_assign_from_input(void *, const details::ScalarData &) const override { std::terminate(); }
    std::size_t hash(const void *) const override { return 0; }
    bool equals_same_type(const void *, const details::ScalarData &) const override { return false; }
    void destroy(void *, allocator &) const noexcept override {}
};

const ScalarRuntimeType *alternate_hierarchical_default{};

const ScalarRuntimeType &alternate_hierarchical_default_factory(const ScalarType &) {
    return *alternate_hierarchical_default;
}

struct ReentrantRegistryKey {
    int id;
    const RuntimeType *descriptor;

    bool operator==(const ReentrantRegistryKey &) const = default;
};

struct ReentrantRegistryKeyHash {
    std::size_t operator()(const ReentrantRegistryKey &) const noexcept { return 1; }
};

class ReentrantRegistryRuntimeType final : public ScalarRuntimeType {
  public:
    ReentrantRegistryRuntimeType(const ScalarType &type, int id) noexcept
        : ScalarRuntimeType{type, sizeof(int), alignof(int), false, false, true}, id_{id} {}

    int id() const noexcept { return id_; }
    void construct_initial_value(void *destination) const noexcept override { *static_cast<int *>(destination) = 0; }
    void copy_construct(void *destination, const void *source, allocator &) const override {
        *static_cast<int *>(destination) = *static_cast<const int *>(source);
    }
    std::size_t hash(const void *value) const override { return std::hash<int>{}(*static_cast<const int *>(value)); }
    bool equals_same_type(const void *value, const details::ScalarData &other) const override {
        return static_cast<const int *>(value) == static_cast<const int *>(other.data());
    }
    void destroy(void *, allocator &) const noexcept override {}

  private:
    void do_construct_from_input(void *, const details::ScalarData &, allocator &) const override { std::terminate(); }
    void do_assign_from_input(void *, const details::ScalarData &) const override { std::terminate(); }
    int id_;
};

template <int Index> void check_alternate_provider_order(std::size_t order) {
    using Value = Bundle<RecursiveProviderSchema<Index>::template Schema>;
    using Children = List<Value>;

    const auto &alternate = test_scalar_provider::canonicalizing_runtime_type();
    const auto &provider_default = cpp_scalar_runtime_type<test_scalar_provider::value>();
    const auto &type = cpp_scalar_type<Value>();
    const auto &children_type = cpp_scalar_type<Children>();

    if (order == 0) {
        (void)resolve_default_scalar_runtime_type(type);
    } else if (order == 1) {
        (void)resolve_default_scalar_runtime_type(children_type);
    } else {
        (void)resolve_scalar_runtime_type(type, {});
    }

    const auto &ordinary = static_cast<const HierarchicalScalarRuntimeType &>(
        resolve_scalar_runtime_type(type, {}));
    const auto &default_type = static_cast<const HierarchicalScalarRuntimeType &>(
        resolve_default_scalar_runtime_type(type));
    const auto &ordinary_children =
        static_cast<const ScalarListRuntimeType &>(ordinary.field_runtime_type(1));
    const auto &default_children =
        static_cast<const ScalarListRuntimeType &>(default_type.field_runtime_type(1));

    CHECK(&ordinary.field_runtime_type(0) == &alternate);
    CHECK(&default_type.field_runtime_type(0) == &provider_default);
    CHECK(&ordinary_children == &default_children);
    CHECK(&ordinary_children.item_runtime_type() == &default_type);
    CHECK(&ordinary != &default_type);
}

template <int Index> void check_default_provider_order(std::size_t order) {
    using Value = Bundle<RecursiveDefaultSchema<Index>::template Schema>;
    using Children = List<Value>;

    const auto &type = cpp_scalar_type<Value>();
    const auto &children_type = cpp_scalar_type<Children>();

    if (order == 0) {
        (void)resolve_default_scalar_runtime_type(type);
    } else if (order == 1) {
        (void)resolve_default_scalar_runtime_type(children_type);
    } else {
        (void)resolve_scalar_runtime_type(type, {});
    }

    const auto &ordinary = resolve_scalar_runtime_type(type, {});
    const auto &default_type = resolve_default_scalar_runtime_type(type);
    const auto &ordinary_hierarchical = static_cast<const HierarchicalScalarRuntimeType &>(ordinary);
    const auto &ordinary_children =
        static_cast<const ScalarListRuntimeType &>(ordinary_hierarchical.field_runtime_type(1));

    CHECK(&ordinary == &default_type);
    CHECK(&ordinary_children.item_runtime_type() == &default_type);
}

} // namespace

TEST_CASE("native recursive scalar defaults do not reuse an ordinary alternate child",
          "[value][feature:scalar-storage][scalar:list][scalar:hierarchical]") {
    const auto &alternate = test_scalar_provider::canonicalizing_runtime_type();
    register_scalar_runtime_type(alternate);

    check_alternate_provider_order<0>(0);
    check_alternate_provider_order<1>(1);
    check_alternate_provider_order<2>(2);
}

TEST_CASE("equivalent ordinary and default recursive scalar layouts share their runtime",
          "[value][feature:scalar-storage][scalar:list][scalar:hierarchical]") {
    check_default_provider_order<0>(0);
    check_default_provider_order<1>(1);
    check_default_provider_order<2>(2);
}

TEST_CASE("default dictionary selection keeps a typed list child",
          "[value][feature:scalar-storage][scalar:dict][scalar:list]") {
    const auto &integer_runtime = cpp_scalar_runtime_type<i64>();
    const auto &list_type = list_scalar_type(integer_runtime.type());
    const auto &dictionary_type = dict_scalar_type(integer_runtime.type(), list_type);
    const auto available = std::array<const ScalarRuntimeType *, 1>{&integer_runtime};
    const auto &generic_dictionary = static_cast<const ScalarDictRuntimeType &>(
        resolve_scalar_runtime_type(dictionary_type, available));
    const auto &generic_list = generic_dictionary.mapped_runtime_type();
    const auto &typed_list = cpp_scalar_runtime_type<List<i64>>();
    const auto &default_dictionary = static_cast<const ScalarDictRuntimeType &>(
        resolve_default_scalar_runtime_type(dictionary_type));

    CHECK(&generic_list != &typed_list);
    CHECK(&default_dictionary.mapped_runtime_type() == &typed_list);
    CHECK(&default_dictionary != &generic_dictionary);
}

TEST_CASE("forced composed hierarchy uses a stable descriptor with a custom default",
          "[value][feature:scalar-storage][scalar:hierarchical]") {
    const auto &integer_runtime = cpp_scalar_runtime_type<i64>();
    const auto fields = std::array{SchemaField{util::symbol{"custom_default_value"}, &integer_runtime.type(), false}};
    const auto &type = static_cast<const ResolvedHierarchicalScalarType &>(
        hierarchical_scalar_type(anonymous_schema(fields)));
    static auto alternate = util::static_storage<AlternateHierarchicalRuntimeType>{type};
    alternate_hierarchical_default = &alternate.get();
    type.set_default_runtime_type_factory(&alternate_hierarchical_default_factory);

    const auto &first = details::resolve_composed_hierarchical_scalar_runtime_type(type);
    const auto &second = details::resolve_composed_hierarchical_scalar_runtime_type(type);

    CHECK(&resolve_default_scalar_runtime_type(type) == alternate_hierarchical_default);
    CHECK(&first != alternate_hierarchical_default);
    CHECK(&first == &second);
}

TEST_CASE("composed matching preserves runtime implementation identity",
          "[value][feature:scalar-storage][scalar:dict][scalar:hierarchical]") {
    const auto &integer_runtime = cpp_scalar_runtime_type<i64>();
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &integer_runtime.type(), false}};
    const auto &value_type = hierarchical_scalar_type(anonymous_schema(fields));
    static auto alternate_storage = util::static_storage<AlternateHierarchicalRuntimeType>{value_type};
    const auto &alternate = alternate_storage.get();
    const auto &dictionary_type = dict_scalar_type(integer_runtime.type(), value_type);
    const auto available = std::array<const ScalarRuntimeType *, 1>{&alternate};

    const auto &ordinary = static_cast<const ScalarDictRuntimeType &>(
        resolve_scalar_runtime_type(dictionary_type, available));
    const auto &default_runtime = static_cast<const ScalarDictRuntimeType &>(
        resolve_default_scalar_runtime_type(dictionary_type));

    CHECK(&ordinary.mapped_runtime_type() == &alternate);
    CHECK(&default_runtime.mapped_runtime_type() != &alternate);
    CHECK(&ordinary != &default_runtime);
}

TEST_CASE("shared registry retries matching after recursive registration",
          "[value][feature:scalar-storage]") {
    auto factory_calls = 0;
    auto initializer_calls = 0;
    auto outer_factory_called = false;
    auto outer_initializer_called = false;
    const auto &semantic_type = cpp_scalar_type<i64>();
    auto &registry = RuntimeTypeRegistry::instance();

    const auto lookup = [&](int id, auto &&matches, auto &&factory, auto &&initialize)
        -> const ReentrantRegistryRuntimeType & {
        return registry.get_or_create_with<ReentrantRegistryRuntimeType, ReentrantRegistryKey,
                                            ReentrantRegistryKeyHash>(
            1, std::forward<decltype(matches)>(matches),
            [id](const ReentrantRegistryRuntimeType &runtime_type) {
                return ReentrantRegistryKey{id, &runtime_type};
            },
            std::forward<decltype(factory)>(factory),
            [&](ReentrantRegistryRuntimeType &runtime_type) {
                std::invoke(std::forward<decltype(initialize)>(initialize), runtime_type);
            });
    };

    const auto &first = lookup(
        1, [](const ReentrantRegistryKey &key) { return key.id == 1; },
        [&] {
            ++factory_calls;
            return std::make_unique<ReentrantRegistryRuntimeType>(semantic_type, 1);
        },
        [&](const ReentrantRegistryRuntimeType &) { ++initializer_calls; });
    CHECK(first.id() == 1);

    auto reentered = false;
    const ReentrantRegistryRuntimeType *inner = nullptr;
    const auto outer_matches = [&](const ReentrantRegistryKey &key) {
        if (!reentered) {
            reentered = true;
            for (auto id = 2; id <= 33; ++id) {
                inner = &lookup(
                    id, [id](const ReentrantRegistryKey &candidate) { return candidate.id == id; },
                    [&] {
                        ++factory_calls;
                        return std::make_unique<ReentrantRegistryRuntimeType>(semantic_type, id);
                    },
                    [&](const ReentrantRegistryRuntimeType &) { ++initializer_calls; });
            }
        }
        return key.id == 33;
    };
    const auto &outer = lookup(
        33, outer_matches,
        [&] {
            outer_factory_called = true;
            return std::make_unique<ReentrantRegistryRuntimeType>(semantic_type, 33);
        },
        [&](const ReentrantRegistryRuntimeType &) { outer_initializer_called = true; });

    CHECK(&outer == inner);
    CHECK(outer.id() == 33);
    CHECK(factory_calls == 33);
    CHECK(initializer_calls == 33);
    CHECK_FALSE(outer_factory_called);
    CHECK_FALSE(outer_initializer_called);
}
