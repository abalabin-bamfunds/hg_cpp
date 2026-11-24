#pragma once

#include <hg/scalar/details/cpp_runtime_type.hpp>
#include <hg/scalar/list/details/shared_runtime_type.hpp>
#include <hg/scalar/list/storage_traits.hpp>

namespace hg::details {

template <typename T>
class CppScalarRuntimeType<List<T>> final : public SharedListRuntimeType {
  public:
    CppScalarRuntimeType() : SharedListRuntimeType{cpp_scalar_type<List<T>>()} {}

    void initialize_runtime_type() {
        initialize_item_runtime_type(cpp_scalar_runtime_type<T>(), scalar_storage_copy_is_nothrow<T>());
    }

    void read_value(ScalarDataMode mode, std::uintptr_t data, void *destination) const override {
        std::construct_at(static_cast<List<T> *>(destination),
                          scalar_data_value<List<T>>(ScalarData{*this, data, mode}));
    }

    void construct_from_value(void *destination, const void *value, allocator &memory) const override {
        const auto &source = *static_cast<const List<T> *>(value);
        construct_from_input(destination, source.data(), memory);
    }

    void assign_from_value(void *destination, const void *value) const override {
        static_cast<const List<T> *>(value)->data().assign(destination, *this);
    }
};

} // namespace hg::details
