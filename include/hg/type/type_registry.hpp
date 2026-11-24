#pragma once

#include <hg/export.hpp>
#include <hg/type/details/keyed_registry_cache.hpp>
#include <hg/type/type.hpp>
#include <hg/util/symbol.hpp>

#include <concepts>
#include <functional>
#include <memory>
#include <memory_resource>
#include <stdexcept>
#include <typeindex>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hg {

class ResolvedHierarchicalScalarType;
class Schema;

// Owns semantic types whose references can outlive the operation that created them.
// Static registration accepts only objects with process-static storage duration.
class HG_EXPORT TypeRegistry {
  private:
    struct SymbolHash {
        std::size_t operator()(util::symbol value) const noexcept { return value.id(); }
    };

    class CacheBase {
      public:
        virtual ~CacheBase() = default;
    };

    template <typename Descriptor, typename Key, typename Hash> class KeyedCache final : public CacheBase {
      public:
        template <typename Factory>
        const Descriptor &get_or_create(TypeRegistry &registry, Key key, Factory &&factory) {
            return descriptors_.get_or_create(
                std::move(key),
                [&] {
                    auto candidate = std::unique_ptr<Descriptor>{std::invoke(std::forward<Factory>(factory))};
                    if (candidate == nullptr) {
                        throw std::invalid_argument{"a type registry factory returned no descriptor"};
                    }
                    return candidate;
                },
                [&registry](std::unique_ptr<Descriptor> descriptor) -> const Descriptor & {
                    return registry.register_owned(std::move(descriptor));
                });
        }

      private:
        type_details::KeyedRegistryCache<Key, Descriptor, Hash> descriptors_{*std::pmr::get_default_resource()};
    };

  public:
    TypeRegistry(const TypeRegistry &) = delete;
    TypeRegistry &operator=(const TypeRegistry &) = delete;

    static TypeRegistry &instance() noexcept;

    // The factory runs only on a miss and returns a new, unregistered process-static descriptor.
    template <typename Declaration, typename Descriptor, typename Factory>
        requires std::derived_from<Descriptor, Type> &&
                 std::same_as<std::invoke_result_t<Factory>, const Descriptor &>
    const Descriptor &get_or_create_static(Factory &&factory) noexcept(std::is_nothrow_invocable_v<Factory>) {
        if (const auto *found = find_static_type(typeid(Declaration), typeid(Descriptor))) {
            return static_cast<const Descriptor &>(*found);
        }

        const auto &descriptor = std::invoke(std::forward<Factory>(factory));
        register_static_type(descriptor, typeid(Declaration), typeid(Descriptor));
        return descriptor;
    }

    // Registration runs on one thread, including during evaluation. Factories must return a new descriptor and
    // must not request their own key recursively. Completed descriptors support concurrent reads.
    template <typename Descriptor, typename Hash, typename Key, typename Factory>
        requires std::derived_from<Descriptor, Type> &&
                 requires(Factory &candidate_factory) {
                     { std::invoke(candidate_factory) } -> std::convertible_to<std::unique_ptr<Descriptor>>;
                 }
    const Descriptor &get_or_create(Key key, Factory &&factory) {
        return keyed_cache<Descriptor, Key, Hash>().get_or_create(*this, std::move(key),
                                                                  std::forward<Factory>(factory));
    }

    template <typename T>
        requires std::derived_from<T, Type>
    static const T &register_static(const T &type) noexcept {
        register_static_type(type);
        return type;
    }

    template <typename T>
        requires std::derived_from<T, Type>
    const T &register_owned(std::unique_ptr<T> type) {
        const auto *result = type.get();
        register_owned_type(std::move(type));
        return *result;
    }

    bool contains(const Type &type) const;

    const ResolvedHierarchicalScalarType *find_scalar_schema(util::symbol qualified_name) const noexcept;
    // Register a scalar schema after its semantic type registration completes.
    void register_scalar_schema(const ResolvedHierarchicalScalarType &type);
    // Bind a name for an already registered scalar schema before Schema publishes the name.
    void bind_scalar_schema_name(const Schema &schema, util::symbol qualified_name);
    void invalidate_qualified_name_caches() noexcept;

  private:
    template <typename Descriptor, typename Key, typename Hash>
    KeyedCache<Descriptor, Key, Hash> &keyed_cache() {
        using cache_type = KeyedCache<Descriptor, Key, Hash>;
        const auto key = std::type_index{typeid(cache_type)};
        if (const auto found = caches_.find(key); found != caches_.end()) {
            return static_cast<cache_type &>(*found->second);
        }

        auto cache = std::make_unique<cache_type>();
        auto *result = cache.get();
        caches_.try_emplace(key, std::move(cache));
        return *result;
    }

    TypeRegistry() = default;
    static void register_static_type(const Type &type) noexcept;
    void register_static_type(const Type &type, const std::type_info &declaration,
                              const std::type_info &descriptor);
    const Type *find_static_type(const std::type_info &declaration, const std::type_info &descriptor) const noexcept;
    void register_owned_type(std::unique_ptr<Type> type);

    std::unordered_map<std::type_index, std::unique_ptr<CacheBase>> caches_;
    std::unordered_map<util::symbol, const ResolvedHierarchicalScalarType *, SymbolHash> scalar_schemas_;
    std::unordered_map<const Schema *, const ResolvedHierarchicalScalarType *> scalar_schemas_by_schema_;
    details::StaticRegistryEntry<Type> *static_entries_{};
    std::vector<std::unique_ptr<Type>> owned_types_;
};

} // namespace hg
