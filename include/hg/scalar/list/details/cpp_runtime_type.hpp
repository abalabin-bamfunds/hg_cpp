#pragma once

#include <hg/scalar/details/cpp_runtime_type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/storage_traits.hpp>
#include <hg/util/byte_copy.hpp>
#include <hg/util/scope_exit.hpp>

#include <cstddef>
#include <memory>

namespace hg::details {

template <typename T>
class CppScalarRuntimeType<List<T>> final : public CppScalarRuntimeTypeBase<List<T>, ScalarListRuntimeType> {
    using Base = CppScalarRuntimeTypeBase<List<T>, ScalarListRuntimeType>;

    static_assert(util::byte_copy_initializable<details::scalar_list_storage>);

  public:
    CppScalarRuntimeType() : Base{cpp_scalar_type<List<T>>()} {}

    void initialize_runtime_type() { this->initialize_item_runtime_type(cpp_scalar_runtime_type<T>()); }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<details::scalar_list_storage *>(destination));
    }

    void do_construct_from_input(void *destination, const details::ScalarData &value,
                                 allocator &memory) const override {
        construct_initial_value(destination);
        auto rollback = util::scope_exit{[&]() noexcept { this->destroy(destination, memory); }};
        const auto &source_type = static_cast<const ScalarListRuntimeType &>(value.runtime_type());
        for (auto index = std::size_t{}; index < source_type.item_count(value.data()); ++index) {
            append(destination, ScalarData{source_type.item_runtime_type(), source_type.item(value.data(), index)},
                   memory);
        }
        rollback.release();
    }

    void do_assign_from_input(void *destination, const details::ScalarData &value) const override {
        auto input = value;
        const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *target,
                                  allocator &memory) {
            runtime_type.construct_from_input(target, *static_cast<const details::ScalarData *>(context), memory);
        };
        (void)assign_with(destination, {&input, construct}, false);
    }

    bool equals_same_type(const void *storage, const details::ScalarData &other) const override {
        const auto &source_type = static_cast<const ScalarListRuntimeType &>(other.runtime_type());
        const auto &items = static_cast<const details::scalar_list_storage *>(storage)->items;
        if (items.size() != source_type.item_count(other.data())) {
            return false;
        }

        for (auto index = std::uint32_t{}; index < items.size(); ++index) {
            const auto item = ScalarData{source_type.item_runtime_type(), source_type.item(other.data(), index)};
            if (!this->item_runtime_type().equals(items.get(index, details::scalar_list_item_layout<T>), item)) {
                return false;
            }
        }
        return true;
    }

    std::size_t item_count(const void *storage) const noexcept override {
        return static_cast<const details::scalar_list_storage *>(storage)->items.size();
    }

    const void *item(const void *storage, std::size_t index) const noexcept override {
        const auto &items = static_cast<const details::scalar_list_storage *>(storage)->items;
        return items.get(static_cast<std::uint32_t>(index), details::scalar_list_item_layout<T>);
    }

    void *item(void *storage, std::size_t index) const noexcept override {
        auto &items = static_cast<details::scalar_list_storage *>(storage)->items;
        return items.get(static_cast<std::uint32_t>(index), details::scalar_list_item_layout<T>);
    }

    void emplace_back_with(void *storage, allocator &memory, ScalarConstruction construction) const override {
        auto &items = static_cast<details::scalar_list_storage *>(storage)->items;
        items.emplace_back_with(details::scalar_list_item_layout<T>, memory.memory_resource(), [&](void *destination) {
            construction.construct(construction.context, this->item_runtime_type(), destination, memory);
        });
    }

    bool assign_with(void *destination, ScalarConstruction construction, bool suppress_equal) const override {
        auto memory = current_scalar_allocator();
        alignas(details::scalar_list_storage) std::byte replacement_bytes[sizeof(details::scalar_list_storage)];
        construction.construct(construction.context, *this, replacement_bytes, memory);
        auto *replacement = std::launder(reinterpret_cast<details::scalar_list_storage *>(replacement_bytes));
        auto release_replacement = util::scope_exit{[&]() noexcept { this->destroy(replacement, memory); }};
        const auto source = details::ScalarData{*this, replacement};

        if (suppress_equal && this->ScalarRuntimeType::equals(destination, source)) {
            return false;
        }

        auto &target_items = static_cast<details::scalar_list_storage *>(destination)->items;
        target_items.swap(replacement->items);
        return true;
    }

    bool try_assign_from_owned(void *destination, void *source, allocator &source_memory,
                               allocator &destination_memory) const noexcept override {
        if (!source_memory.memory_resource().is_equal(destination_memory.memory_resource())) {
            return false;
        }

        auto &target_items = static_cast<details::scalar_list_storage *>(destination)->items;
        auto &source_items = static_cast<details::scalar_list_storage *>(source)->items;
        target_items.swap(source_items);
        return true;
    }

    void append(void *storage, const details::ScalarData &value, allocator &memory) const override {
        auto &items = static_cast<details::scalar_list_storage *>(storage)->items;
        items.emplace_back_with(details::scalar_list_item_layout<T>, memory.memory_resource(), [&](void *destination) {
            value.copy_construct(destination, this->item_runtime_type(), memory);
        });
    }

    void set(void *storage, std::size_t index, const details::ScalarData &value) const override {
        auto &items = static_cast<details::scalar_list_storage *>(storage)->items;
        value.assign(items.get(static_cast<std::uint32_t>(index), details::scalar_list_item_layout<T>),
                     this->item_runtime_type());
    }

    void erase(void *storage, std::size_t index, allocator &memory) const override {
        auto &items = static_cast<details::scalar_list_storage *>(storage)->items;
        const auto destroy_item = [&](void *item) noexcept {
            scalar_storage_traits<T>::destroy(static_cast<typename scalar_storage_traits<T>::stored_type *>(item),
                                              memory);
        };
        const auto *copy_runtime_type = [&]() -> const ScalarRuntimeType * {
            if constexpr (details::scalar_storage_copy_uses_runtime_type<T>) {
                return &this->item_runtime_type();
            } else {
                return nullptr;
            }
        }();

        const auto last = items.size() - 1;
        if (index == last) {
            items.pop_back_with(details::scalar_list_item_layout<T>, memory.memory_resource(), destroy_item);
            return;
        }

        if constexpr (details::scalar_storage_copy_is_nothrow<T>()) {
            destroy_item(items.get(static_cast<std::uint32_t>(index), details::scalar_list_item_layout<T>));
            for (auto position = static_cast<std::uint32_t>(index); position < last; ++position) {
                auto *destination = items.get(position, details::scalar_list_item_layout<T>);
                auto *source = items.get(position + 1, details::scalar_list_item_layout<T>);
                details::copy_scalar_storage<T>(
                    static_cast<typename scalar_storage_traits<T>::stored_type *>(destination),
                    *static_cast<const typename scalar_storage_traits<T>::stored_type *>(source), memory,
                    copy_runtime_type);
                destroy_item(source);
            }
            items.pop_back_with(details::scalar_list_item_layout<T>, memory.memory_resource(), [](void *) noexcept {});
            return;
        }

        auto replacement = details::scalar_list_storage{};
        auto rollback = util::scope_exit{[&]() noexcept {
            replacement.items.release_with(details::scalar_list_item_layout<T>, memory.memory_resource(), destroy_item);
        }};
        for (auto position = std::uint32_t{}; position < items.size(); ++position) {
            if (position == index) {
                continue;
            }
            replacement.items.emplace_back_with(
                details::scalar_list_item_layout<T>, memory.memory_resource(), [&](void *item) {
                    details::copy_scalar_storage<T>(
                        static_cast<typename scalar_storage_traits<T>::stored_type *>(item),
                        *static_cast<const typename scalar_storage_traits<T>::stored_type *>(
                            items.get(position, details::scalar_list_item_layout<T>)),
                        memory, copy_runtime_type);
                });
        }
        items.swap(replacement.items);
    }

    void clear(void *storage, allocator &memory) const noexcept override {
        static_cast<details::scalar_list_storage *>(storage)->items.release_with(
            details::scalar_list_item_layout<T>, memory.memory_resource(), [&](void *item) noexcept {
                scalar_storage_traits<T>::destroy(static_cast<typename scalar_storage_traits<T>::stored_type *>(item),
                                                  memory);
            });
    }

};

} // namespace hg::details
