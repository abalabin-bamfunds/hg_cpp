#pragma once

#include <hg/scalar/struct/scalar.hpp>
#include <hg/scalar/value.hpp>

#include <functional>
#include <memory>

namespace hg {

template <typename Provider>
    requires std::invocable<Provider &, std::size_t> &&
             std::same_as<std::invoke_result_t<Provider &, std::size_t>, std::optional<Scalar<>>>
ScalarValue<> Scalar<STRUCT>::copy_with(Provider &&provider) const {
    return copy_with_in(provider, nullptr);
}

template <typename Provider>
    requires std::invocable<Provider &, std::size_t> &&
             std::same_as<std::invoke_result_t<Provider &, std::size_t>, std::optional<Scalar<>>>
ScalarValue<> Scalar<STRUCT>::copy_with(allocator &memory, Provider &&provider) const {
    return copy_with_in(provider, &memory);
}

template <typename Provider>
ScalarValue<> Scalar<STRUCT>::copy_with_in(Provider &provider, allocator *memory) const {
    struct ConstructionContext {
        const Scalar<STRUCT> *source;
        Provider *provider;
    } context{this, std::addressof(provider)};

    const auto construct = [](void *opaque, const ScalarRuntimeType &runtime_type, void *destination,
                              allocator &allocation) {
        auto &context = *static_cast<ConstructionContext *>(opaque);
        const auto &structure_runtime = static_cast<const StructScalarRuntimeType &>(runtime_type);
        structure_runtime.construct_fields_with(
            destination, allocation,
            {&context, [](void *field_context, std::size_t index, const ScalarRuntimeType &field_runtime,
                          void *field_destination, allocator &field_allocation) {
                 auto &context = *static_cast<ConstructionContext *>(field_context);
                 auto field = std::invoke(*context.provider, index);
                 if (!field) {
                     const auto source_field = (*context.source)[index];
                     field.emplace(Scalar<>::from(source_field));
                 }
                 field_runtime.construct_from_input(field_destination, details::scalar_data(*field), field_allocation);
                 return true;
             }});
    };
    const auto construction = ScalarConstruction{&context, construct};
    if (memory == nullptr) {
        return ScalarValue<>::from_construction(runtime_type(), construction);
    }
    return ScalarValue<>::from_construction(runtime_type(), construction, *memory);
}

} // namespace hg
