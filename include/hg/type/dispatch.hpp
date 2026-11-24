#pragma once

#include <hg/allocator.hpp>
#include <hg/util/hash_dictionary.hpp>

#include <concepts>
#include <functional>
#include <typeindex>
#include <typeinfo>
#include <utility>

namespace hg {

// Engine operation registry. Descriptor-class registrations match the exact dynamic C++ class.
// Runtime lookup tries the runtime instance, runtime class, semantic instance, and semantic class in order.
// A selector observes an operation record and returns whether it supports the requested action. Lookup skips
// records that do not support that action. Returned pointers remain stable until registry destruction.
template <typename SemanticType, typename RuntimeType, typename Operations> class TypeDispatch {
  public:
    TypeDispatch() = default;
    explicit TypeDispatch(allocator memory) noexcept : memory_{memory} {}

    ~TypeDispatch() {
        runtime_operations_.release(memory_.memory_resource());
        type_operations_.release(memory_.memory_resource());
        class_operations_.release(memory_.memory_resource());
    }

    TypeDispatch(const TypeDispatch &) = delete;
    TypeDispatch &operator=(const TypeDispatch &) = delete;
    TypeDispatch(TypeDispatch &&) = delete;
    TypeDispatch &operator=(TypeDispatch &&) = delete;

    template <typename Source>
        requires std::constructible_from<Operations, Source>
    [[nodiscard]] bool add(const RuntimeType &runtime_type, Source &&operations) {
        return runtime_operations_
            .try_emplace(&runtime_type, memory_.memory_resource(), std::forward<Source>(operations))
            .second;
    }

    template <typename Source>
        requires std::constructible_from<Operations, Source>
    [[nodiscard]] bool add(const SemanticType &type, Source &&operations) {
        return type_operations_.try_emplace(&type, memory_.memory_resource(), std::forward<Source>(operations)).second;
    }

    template <typename DescriptorClass, typename Source>
        requires (std::derived_from<DescriptorClass, SemanticType> ||
                  std::derived_from<DescriptorClass, RuntimeType>) && std::constructible_from<Operations, Source>
    [[nodiscard]] bool add(Source &&operations) {
        return add(typeid(DescriptorClass), std::forward<Source>(operations));
    }

    template <typename Source>
        requires std::constructible_from<Operations, Source>
    [[nodiscard]] bool add(const std::type_info &descriptor_class, Source &&operations) {
        return class_operations_
            .try_emplace(std::type_index{descriptor_class}, memory_.memory_resource(),
                         std::forward<Source>(operations))
            .second;
    }

    const Operations *find_exact(const RuntimeType &runtime_type) const noexcept {
        return runtime_operations_.find(&runtime_type);
    }

    const Operations *find_exact(const SemanticType &type) const noexcept { return type_operations_.find(&type); }

    const Operations *find(const RuntimeType &runtime_type) const noexcept {
        return find(runtime_type, [](const Operations &) noexcept { return true; });
    }

    const Operations *find(const SemanticType &type) const noexcept {
        return find(type, [](const Operations &) noexcept { return true; });
    }

    template <typename Selector>
    const Operations *find(const RuntimeType &runtime_type, const Selector &selector) const
        noexcept(noexcept(static_cast<bool>(std::invoke(selector, std::declval<const Operations &>())))) {
        return find(runtime_type, runtime_type.type(), selector);
    }

    template <typename Selector>
    const Operations *find(const RuntimeType &runtime_type, const SemanticType &declared_type,
                           const Selector &selector) const
        noexcept(noexcept(static_cast<bool>(std::invoke(selector, std::declval<const Operations &>())))) {
        if (const auto *operations = find_exact(runtime_type);
            operations != nullptr && std::invoke(selector, *operations)) {
            return operations;
        }
        if (const auto *operations = class_operations_.find(std::type_index{typeid(runtime_type)});
            operations != nullptr && std::invoke(selector, *operations)) {
            return operations;
        }
        return find(declared_type, selector);
    }

    template <typename Selector>
    const Operations *find(const SemanticType &type, const Selector &selector) const
        noexcept(noexcept(static_cast<bool>(std::invoke(selector, std::declval<const Operations &>())))) {
        if (const auto *operations = find_exact(type); operations != nullptr && std::invoke(selector, *operations)) {
            return operations;
        }
        if (const auto *operations = class_operations_.find(std::type_index{typeid(type)});
            operations != nullptr && std::invoke(selector, *operations)) {
            return operations;
        }
        return nullptr;
    }

  private:
    allocator memory_;
    util::hash_dictionary<const RuntimeType *, Operations> runtime_operations_;
    util::hash_dictionary<const SemanticType *, Operations> type_operations_;
    util::hash_dictionary<std::type_index, Operations> class_operations_;
};

} // namespace hg
