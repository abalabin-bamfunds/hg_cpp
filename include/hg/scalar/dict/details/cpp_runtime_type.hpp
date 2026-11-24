#pragma once

#include <hg/scalar/details/cpp_runtime_type.hpp>
#include <hg/scalar/dict/details/shared_runtime_type.hpp>
#include <hg/scalar/dict/storage_traits.hpp>

#include <exception>
#include <ranges>
#include <utility>

namespace hg::details {

template <typename K, typename V>
class CppScalarRuntimeType<Dict<K, V>> final : public SharedDictRuntimeType {
    using Traits = scalar_storage_traits<Dict<K, V>>;
    using KeyTraits = scalar_storage_traits<K>;
    using ValueTraits = scalar_storage_traits<V>;
    using Stored = typename Traits::stored_type;

  public:
    CppScalarRuntimeType() : SharedDictRuntimeType{cpp_scalar_type<Dict<K, V>>()} {}

    void initialize_runtime_type() {
        initialize_runtime_types(cpp_scalar_runtime_type<K>(), cpp_scalar_runtime_type<V>());
    }

    void read_value(ScalarDataMode mode, std::uintptr_t data, void *destination) const override {
        std::construct_at(static_cast<Dict<K, V> *>(destination),
                          scalar_storage_traits<Dict<K, V>>::read_value(ScalarData{*this, data, mode}));
    }

    void do_construct_from_input(void *destination, const ScalarData &value, allocator &memory) const override {
        if (&value.runtime_type() == this) {
            SharedDictRuntimeType::do_construct_from_input(destination, value, memory);
            return;
        }

        if constexpr (std::ranges::input_range<const Dict<K, V>>) {
            const auto source = Traits::read_value(value);
            auto entries = source | std::views::transform(
                               [](auto &&entry) {
                                   return std::pair<typename KeyTraits::value_type,
                                                    typename ValueTraits::value_type>{
                                       std::forward<typename KeyTraits::value_type>(entry.key),
                                       std::forward<typename ValueTraits::value_type>(entry.value)};
                               });
            Traits::construct(static_cast<Stored *>(destination), entries, memory);
        } else {
            SharedDictRuntimeType::do_construct_from_input(destination, value, memory);
        }
    }

    std::size_t hash(ScalarDataMode mode, std::uintptr_t data) const override {
        if constexpr (Traits::supports_hash) {
            return Traits::hash(Traits::read_value(ScalarData{*this, data, mode}));
        } else {
            std::terminate();
        }
    }

    bool equals(ScalarDataMode mode, std::uintptr_t data, const ScalarData &other) const override {
        if constexpr (Traits::supports_equality) {
            return &type() == &other.type() &&
                   Traits::equals(Traits::read_value(ScalarData{*this, data, mode}), Traits::read_value(other));
        } else {
            std::terminate();
        }
    }

    std::size_t hash(const void *value) const override {
        if constexpr (Traits::supports_hash) {
            return Traits::hash(Traits::read(*static_cast<const Stored *>(value)));
        } else {
            std::terminate();
        }
    }

    void construct_from_value(void *destination, const void *value, allocator &memory) const override {
        construct_from_input(destination, static_cast<const Dict<K, V> *>(value)->data(), memory);
    }

    void assign_from_value(void *destination, const void *value) const override {
        static_cast<const Dict<K, V> *>(value)->data().assign(destination, *this);
    }
};

} // namespace hg::details
