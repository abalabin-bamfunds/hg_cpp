#pragma once

#include <hg/scalar/details/handle_traits.hpp>
#include <hg/scalar/details/collection_storage.hpp>
#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/set/type.hpp>
#include <hg/util/scope_exit.hpp>

#include <memory>

namespace hg {

template <typename T> struct scalar_storage_traits<Set<T>> {
    using ItemTraits = scalar_storage_traits<T>;
    using stored_type = details::scalar_set_storage;
    using value_type = Set<T>;

    static constexpr bool supports_equality = details::scalar_handle_traits<T>::supports_equality;
    static constexpr bool supports_hash = details::scalar_handle_traits<T>::supports_hash;
    static constexpr bool supports_alternative_layouts = details::scalar_storage_supports_alternative_layouts<T>;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization = ItemTraits::requires_finalization;
    static constexpr bool assign_uses_memory_resource = true;

    static value_type read(const stored_type &value) noexcept {
        if constexpr (details::scalar_storage_supports_alternative_layouts<T>) {
            return value_type{value, static_cast<const ScalarSetRuntimeType &>(cpp_scalar_runtime_type<Set<T>>())};
        } else {
            return value_type{value};
        }
    }

    static value_type read_value(const ScalarData &value)
        requires(details::scalar_storage_supports_alternative_layouts<T>)
    {
        if (value.mode() == ScalarDataMode::source_view) {
            return *static_cast<const value_type *>(value.data());
        }

        return value_type{*static_cast<const stored_type *>(value.data()),
                          static_cast<const ScalarSetRuntimeType &>(value.runtime_type())};
    }

    static ScalarData borrow_value(const value_type &value) noexcept {
        if constexpr (details::scalar_storage_supports_alternative_layouts<T>) {
            return {*value.runtime_type_.value, value.storage_};
        } else {
            return {cpp_scalar_runtime_type<Set<T>>(), value.storage_};
        }
    }

    static std::size_t hash(value_type value) {
        auto result = std::size_t{};
        for (const auto item : value) {
            result ^= ItemTraits::hash(item);
        }

        return result;
    }

    static bool equals(value_type left, value_type right) { return left == right; }

    static void construct(stored_type *destination, value_type value, allocator &memory) {
        if constexpr (!details::scalar_storage_supports_alternative_layouts<T>) {
            copy_construct(destination, value.storage(), memory);
        } else {
            std::construct_at(destination);
            auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
            auto copy = SourceCopy{destination, &cpp_scalar_runtime_type<T>(), &memory};
            value.runtime_type_.value->for_each(value.storage_, &copy, copy_source_item);
            rollback.release();
        }
    }

    template <std::ranges::input_range Range>
        requires(details::scalar_view_source_for<std::ranges::range_reference_t<const Range>, T> ||
                 (!details::scalar_data_source<std::ranges::range_reference_t<const Range>> &&
                  requires(typename ItemTraits::stored_type *destination,
                           std::ranges::range_reference_t<const Range> item,
                           allocator &memory) { ItemTraits::construct(destination, item, memory); }))
    static void construct(stored_type *destination, const Range &value, allocator &memory) {
        std::construct_at(destination);
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        for (const auto &item : value) {
            insert(destination, item, memory);
        }
        rollback.release();
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &memory) {
        std::construct_at(destination);
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        const auto *runtime_type = details::scalar_storage_copy_runtime_type<T>();
        for (const auto position : source.positions) {
            const auto *source_item = source.item(position, details::scalar_set_item_layout<T>);
            decltype(auto) value = ItemTraits::read(
                *static_cast<const typename ItemTraits::stored_type *>(source_item));
            destination->emplace(
                ItemTraits::hash(value), details::scalar_set_item_layout<T>, memory.memory_resource(),
                [&](void *stored) {
                    details::copy_scalar_storage<T>(static_cast<typename ItemTraits::stored_type *>(stored),
                                                    *static_cast<const typename ItemTraits::stored_type *>(source_item),
                                                    memory, runtime_type);
                },
                [&](void *stored) noexcept {
                    ItemTraits::destroy(static_cast<typename ItemTraits::stored_type *>(stored), memory);
                });
        }
        rollback.release();
    }

    static void assign(stored_type &destination, value_type value, allocator &memory) {
        details::replace_collection_storage<Set<T>>(destination, value, memory);
    }

    static void destroy(stored_type *value, allocator &memory) noexcept {
        value->clear(details::scalar_set_item_layout<T>, memory.memory_resource(), [&](void *item) noexcept {
            ItemTraits::destroy(static_cast<typename ItemTraits::stored_type *>(item), memory);
        });
        std::destroy_at(value);
    }

  private:
    struct SourceCopy {
        stored_type *destination;
        const ScalarRuntimeType *item_runtime_type;
        allocator *memory;
    };

    static void copy_source_item(void *context, ScalarSetRuntimeType::Item item) {
        auto &copy = *static_cast<SourceCopy *>(context);
        const auto source = ScalarData{item.runtime_type, item.data};
        (void)copy.destination->insert(
            source.hash(), details::scalar_set_item_layout<T>, copy.memory->memory_resource(),
            [&](const void *stored) { return copy.item_runtime_type->equals(stored, source); },
            [&](void *stored) { source.copy_construct(stored, *copy.item_runtime_type, *copy.memory); },
            [&](void *stored) noexcept {
                ItemTraits::destroy(static_cast<typename ItemTraits::stored_type *>(stored), *copy.memory);
            });
    }

    template <typename Value> static void insert(stored_type *destination, const Value &value, allocator &memory) {
        const auto destroy = [&](void *stored) noexcept {
            ItemTraits::destroy(static_cast<typename ItemTraits::stored_type *>(stored), memory);
        };

        if constexpr (details::scalar_data_source<Value>) {
            const auto &source = details::scalar_data(value);
            (void)destination->insert(
                source.hash(), details::scalar_set_item_layout<T>, memory.memory_resource(),
                [&](const void *stored) { return cpp_scalar_runtime_type<T>().equals(stored, source); },
                [&](void *stored) { source.copy_construct(stored, cpp_scalar_runtime_type<T>(), memory); }, destroy);
        } else if constexpr (std::same_as<std::remove_cvref_t<Value>, typename ItemTraits::value_type> &&
                             requires(const Value &source) {
                                 { ItemTraits::borrow_value(source) } -> std::same_as<ScalarData>;
                             }) {
            const auto source = ItemTraits::borrow_value(value);
            (void)destination->insert(
                source.hash(), details::scalar_set_item_layout<T>, memory.memory_resource(),
                [&](const void *stored) { return cpp_scalar_runtime_type<T>().equals(stored, source); },
                [&](void *stored) { source.copy_construct(stored, cpp_scalar_runtime_type<T>(), memory); }, destroy);
        } else {
            (void)destination->insert(
                ItemTraits::hash(value), details::scalar_set_item_layout<T>, memory.memory_resource(),
                [&](const void *stored) {
                    return ItemTraits::equals(
                        ItemTraits::read(*static_cast<const typename ItemTraits::stored_type *>(stored)), value);
                },
                [&](void *stored) {
                    ItemTraits::construct(static_cast<typename ItemTraits::stored_type *>(stored), value, memory);
                },
                destroy);
        }
    }

};

} // namespace hg

namespace hg::details {

template <typename T> struct scalar_handle_traits<Set<T>> {
    static constexpr bool supports_equality = scalar_handle_traits<T>::supports_equality;
    static constexpr bool supports_hash = scalar_handle_traits<T>::supports_hash;
};

} // namespace hg::details
