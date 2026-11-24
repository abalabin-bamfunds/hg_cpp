#pragma once

#include <hg/scalar/details/shared_storage.hpp>
#include <hg/scalar/storage_traits.hpp>

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <unordered_set>

namespace hg::test {

struct SharedStorageReleaseProbe {
    SharedStorageReleaseProbe() noexcept : hook{&SharedStorageReleaseProbe::released, this} {}

    static void released(void *context, const void *) noexcept {
        ++static_cast<SharedStorageReleaseProbe *>(context)->release_count;
    }

    details::SharedStorageFinalReleaseHook hook;
    std::size_t release_count{};
};

struct ScalarAliasProbe {
    explicit ScalarAliasProbe(int value = 0) : value{value} { live.insert(this); }
    ScalarAliasProbe(const ScalarAliasProbe &other) : value{other.value} {
        if (throw_on_copy) {
            throw std::runtime_error{"scalar alias probe copy failed"};
        }
        live.insert(this);
    }
    ScalarAliasProbe &operator=(const ScalarAliasProbe &) = default;
    ~ScalarAliasProbe() { live.erase(this); }

    static bool is_live(const ScalarAliasProbe &value) { return live.contains(&value); }

    int value;
    static inline bool throw_on_copy{};
    static inline std::unordered_set<const ScalarAliasProbe *> live;
    static inline std::size_t dead_accesses{};
};

} // namespace hg::test

namespace hg {

template <> struct scalar_storage_traits<Opaque<test::ScalarAliasProbe>> {
    using stored_type = test::ScalarAliasProbe;
    using value_type = const stored_type &;

    static constexpr bool supports_equality = true;
    static constexpr bool supports_hash = true;
    static constexpr bool supports_alternative_layouts = false;
    static constexpr bool uses_shared_handle = false;
    static constexpr bool uses_variable_memory = false;
    static constexpr bool requires_finalization = true;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &value) noexcept { return value; }

    static std::size_t hash(value_type value) {
        if (!test::ScalarAliasProbe::is_live(value)) {
            ++test::ScalarAliasProbe::dead_accesses;
            return 0;
        }
        return std::hash<int>{}(value.value);
    }

    static bool equals(value_type left, value_type right) {
        if (!test::ScalarAliasProbe::is_live(left) || !test::ScalarAliasProbe::is_live(right)) {
            ++test::ScalarAliasProbe::dead_accesses;
            return false;
        }
        return left.value == right.value;
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &) {
        if (!test::ScalarAliasProbe::is_live(source)) {
            ++test::ScalarAliasProbe::dead_accesses;
            std::construct_at(destination);
            return;
        }
        std::construct_at(destination, source);
    }

    template <typename Source> static void construct(stored_type *destination, Source &&value, allocator &) {
        if constexpr (std::same_as<std::remove_cvref_t<Source>, stored_type>) {
            if (!test::ScalarAliasProbe::is_live(value)) {
                ++test::ScalarAliasProbe::dead_accesses;
                std::construct_at(destination);
                return;
            }
        }
        std::construct_at(destination, std::forward<Source>(value));
    }

    static void assign(stored_type &destination, const stored_type &source, allocator &) { destination = source; }
    static void destroy(stored_type *value, allocator &) noexcept { std::destroy_at(value); }
};

} // namespace hg
