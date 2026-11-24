#pragma once

#include <hg/util/hash_dictionary.hpp>

#include <concepts>
#include <cstddef>
#include <cassert>
#include <functional>
#include <memory>
#include <memory_resource>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg::type_details {

template <typename Key, typename Descriptor, typename Hash> class KeyedRegistryCache {
  public:
    struct NoInitializer {
        void operator()(const Descriptor &) const noexcept {}
    };

    template <typename Lookup, typename Factory, typename Register, typename Initialize>
    const Descriptor &get_or_create(Lookup &&lookup, Factory &&factory, Register &&register_descriptor,
                                   Initialize &&initialize) {
        if (const auto *found = descriptors_.find(lookup); found != nullptr) {
            return **found;
        }

        const auto hash = Hash{}(lookup);
        return create(hash, [&](const Descriptor &) { return Key{std::forward<Lookup>(lookup)}; },
                      std::forward<Factory>(factory), std::forward<Register>(register_descriptor),
                      std::forward<Initialize>(initialize));
    }

    template <typename Matches, typename MakeKey, typename Factory, typename Register, typename Initialize>
        requires std::predicate<Matches &, const Key &> && std::invocable<MakeKey &, const Descriptor &>
    const Descriptor &get_or_create_with(std::size_t hash, Matches &&matches, MakeKey &&make_key, Factory &&factory,
                                         Register &&register_descriptor, Initialize &&initialize) {
        while (true) {
            const auto initial_size = descriptors_.size();
            auto candidates = std::vector<const Key *>{};
            // Matching can register descriptors, so run it after collection and retry if the cache grows.
            descriptors_.find_with(hash, [&](const Key &key) {
                candidates.push_back(&key);
                return false;
            });

            for (const auto *candidate : candidates) {
                if (!std::invoke(matches, *candidate)) {
                    continue;
                }

                const auto *found = descriptors_.find_with(hash, [&](const Key &key) { return &key == candidate; });
                assert(found != nullptr);
                return **found;
            }

            if (descriptors_.size() == initial_size) {
                break;
            }
        }

        return create(hash, std::forward<MakeKey>(make_key), std::forward<Factory>(factory),
                      std::forward<Register>(register_descriptor), std::forward<Initialize>(initialize));
    }

    template <typename Lookup, typename Factory, typename Register>
    const Descriptor &get_or_create(Lookup &&lookup, Factory &&factory, Register &&register_descriptor) {
        return get_or_create(std::forward<Lookup>(lookup), std::forward<Factory>(factory),
                             std::forward<Register>(register_descriptor), NoInitializer{});
    }

    explicit KeyedRegistryCache(std::pmr::memory_resource &memory) noexcept : memory_{&memory} {}

    ~KeyedRegistryCache() { descriptors_.release(*memory_); }

  private:
    template <typename MakeKey, typename Factory, typename Register, typename Initialize>
    const Descriptor &create(std::size_t hash, MakeKey &&make_key, Factory &&factory, Register &&register_descriptor,
                             Initialize &&initialize) {
        decltype(auto) candidate = std::invoke(std::forward<Factory>(factory));
        auto &descriptor = std::invoke(std::forward<Register>(register_descriptor),
                                       std::forward<decltype(candidate)>(candidate));
        auto key = std::invoke(std::forward<MakeKey>(make_key), descriptor);
        const auto inserted = descriptors_.try_emplace_with(
            hash, [](const Key &) { return false; }, *memory_,
            [&](Key *destination) { std::construct_at(destination, std::move(key)); },
            [](Key *value) noexcept { std::destroy_at(value); },
            [&](const Descriptor **value) { std::construct_at(value, &descriptor); }).second;
        assert(inserted);

        std::invoke(std::forward<Initialize>(initialize), descriptor);
        return descriptor;
    }
    std::pmr::memory_resource *memory_;
    util::hash_dictionary<Key, const Descriptor *, Hash> descriptors_;
};

} // namespace hg::type_details
