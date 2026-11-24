#pragma once

#include <hg/export.hpp>
#include <hg/runtime_type.hpp>
#include <hg/type/details/keyed_registry_cache.hpp>

#include <concepts>
#include <cstddef>
#include <functional>
#include <memory>
#include <memory_resource>
#include <typeindex>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg {

class HG_EXPORT RuntimeTypeRegistry {
  private:
    class CacheBase {
      public:
        virtual ~CacheBase() = default;
    };

    template <typename Descriptor, typename Key, typename Hash> class KeyedCache final : public CacheBase {
      public:
        explicit KeyedCache(std::pmr::memory_resource &memory) : descriptors{memory} {}

        type_details::KeyedRegistryCache<Key, Descriptor, Hash> descriptors;
    };

  public:
    RuntimeTypeRegistry(const RuntimeTypeRegistry &) = delete;
    RuntimeTypeRegistry &operator=(const RuntimeTypeRegistry &) = delete;

    static RuntimeTypeRegistry &instance() noexcept;

    // On a miss, factory creates the shell, which the registry publishes before initialize runs.
    // Factory must not request its own key; initialize may recurse after publication.
    template <typename Descriptor, typename Key, typename Hash, typename Lookup, typename Factory,
              typename Initialize = typename type_details::KeyedRegistryCache<Key, Descriptor, Hash>::NoInitializer>
        requires std::derived_from<Descriptor, RuntimeType> &&
                 std::constructible_from<Key, Lookup> &&
                 std::invocable<Hash, const std::remove_reference_t<Lookup> &> &&
                 requires(Factory &factory) {
                     { std::invoke(factory) } -> std::convertible_to<std::unique_ptr<Descriptor>>;
                 }
    const Descriptor &get_or_create(Lookup &&lookup, Factory &&factory, Initialize &&initialize = {}) {
        auto &cache = keyed_cache<Descriptor, Key, Hash>();
        return cache.descriptors.get_or_create(
            std::forward<Lookup>(lookup), std::forward<Factory>(factory),
            [this](std::unique_ptr<Descriptor> descriptor) -> Descriptor & {
                return retain_owned(std::move(descriptor));
            },
            std::forward<Initialize>(initialize));
    }

    // matches runs outside cache traversal and may register other keys. Factory must not request its own key.
    template <typename Descriptor, typename Key, typename Hash, typename Matches, typename MakeKey, typename Factory,
              typename Initialize = typename type_details::KeyedRegistryCache<Key, Descriptor, Hash>::NoInitializer>
        requires std::derived_from<Descriptor, RuntimeType> &&
                 requires(Factory &factory) {
                     { std::invoke(factory) } -> std::convertible_to<std::unique_ptr<Descriptor>>;
                 }
    const Descriptor &get_or_create_with(std::size_t hash, Matches &&matches, MakeKey &&make_key, Factory &&factory,
                                         Initialize &&initialize = {}) {
        auto &cache = keyed_cache<Descriptor, Key, Hash>();
        return cache.descriptors.get_or_create_with(
            hash, std::forward<Matches>(matches), std::forward<MakeKey>(make_key), std::forward<Factory>(factory),
            [this](std::unique_ptr<Descriptor> descriptor) -> Descriptor & {
                return retain_owned(std::move(descriptor));
            },
            std::forward<Initialize>(initialize));
    }

    // The registry stores the key and reference, not the descriptor. Factory must not request its own key.
    template <typename Descriptor, typename Key, typename Hash, typename Factory,
              typename Initialize = typename type_details::KeyedRegistryCache<Key, Descriptor, Hash>::NoInitializer>
        requires std::derived_from<Descriptor, RuntimeType> &&
                 (std::same_as<std::invoke_result_t<Factory>, Descriptor &> ||
                  std::same_as<std::invoke_result_t<Factory>, const Descriptor &>)
    const Descriptor &get_or_create_static(Key key, Factory &&factory, Initialize &&initialize = {}) {
        return keyed_cache<Descriptor, Key, Hash>().descriptors.get_or_create(
            std::move(key), std::forward<Factory>(factory),
            [](auto &&descriptor) -> decltype(auto) { return std::forward<decltype(descriptor)>(descriptor); },
            std::forward<Initialize>(initialize));
    }

  private:
    RuntimeTypeRegistry() = default;

    template <typename Descriptor>
        requires std::derived_from<Descriptor, RuntimeType>
    Descriptor &retain_owned(std::unique_ptr<Descriptor> descriptor) {
        auto *result = descriptor.get();
        owned_types_.push_back(std::unique_ptr<RuntimeType>{std::move(descriptor)});
        return *result;
    }

    template <typename Descriptor, typename Key, typename Hash>
    KeyedCache<Descriptor, Key, Hash> &keyed_cache() {
        using cache_type = KeyedCache<Descriptor, Key, Hash>;
        static auto *canonical_cache = static_cast<cache_type *>(nullptr);
        if (canonical_cache != nullptr) {
            return *canonical_cache;
        }

        const auto key = std::type_index{typeid(cache_type)};
        if (const auto *found = caches_.find(key); found != nullptr) {
            canonical_cache = &static_cast<cache_type &>(**found);
            return *canonical_cache;
        }

        auto cache = std::make_unique<cache_type>(*memory_);
        const auto stored = caches_.try_emplace(key, *memory_, std::move(cache));
        canonical_cache = &static_cast<cache_type &>(**stored.first);
        return *canonical_cache;
    }

    std::pmr::memory_resource *memory_{std::pmr::get_default_resource()};
    util::hash_dictionary<std::type_index, std::unique_ptr<CacheBase>> caches_;
    std::vector<std::unique_ptr<RuntimeType>> owned_types_;
};

} // namespace hg
