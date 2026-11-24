#pragma once

#include <hg/scalar/details/cpp_runtime_type.hpp>
#include <hg/scalar/set/details/shared_runtime_type.hpp>
#include <hg/scalar/set/storage_traits.hpp>

#include <exception>
#include <ranges>

namespace hg::details {

template <typename T> class CppScalarRuntimeType<Set<T>> final : public SharedSetRuntimeType {
    using Traits = scalar_storage_traits<Set<T>>;
    using Stored = typename Traits::stored_type;

  public:
    CppScalarRuntimeType() : SharedSetRuntimeType{cpp_scalar_type<Set<T>>()} {}

    void initialize_runtime_type() { initialize_item_runtime_type(cpp_scalar_runtime_type<T>()); }

    void read_value(ScalarDataMode mode, std::uintptr_t data, void *destination) const override {
        std::construct_at(static_cast<Set<T> *>(destination),
                          scalar_storage_traits<Set<T>>::read_value(ScalarData{*this, data, mode}));
    }

    void do_construct_from_input(void *destination, const ScalarData &value, allocator &memory) const override {
        if (&value.runtime_type() == this) {
            SharedSetRuntimeType::do_construct_from_input(destination, value, memory);
            return;
        }

        if constexpr (std::ranges::input_range<const Set<T>>) {
            const auto source = Traits::read_value(value);
            Traits::template construct<Set<T>>(static_cast<Stored *>(destination), source, memory);
        } else {
            SharedSetRuntimeType::do_construct_from_input(destination, value, memory);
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
        construct_from_input(destination, static_cast<const Set<T> *>(value)->data(), memory);
    }

    void assign_from_value(void *destination, const void *value) const override {
        static_cast<const Set<T> *>(value)->data().assign(destination, *this);
    }
};

} // namespace hg::details
