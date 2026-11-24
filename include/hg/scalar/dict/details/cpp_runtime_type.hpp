#pragma once

#include <hg/scalar/details/cpp_runtime_type.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/scalar/dict/storage_traits.hpp>
#include <hg/util/byte_copy.hpp>
#include <hg/util/scope_exit.hpp>

#include <stdexcept>

namespace hg::details {

template <typename K, typename V>
class CppScalarRuntimeType<Dict<K, V>> final : public CppScalarRuntimeTypeBase<Dict<K, V>, ScalarDictRuntimeType> {
    using Base = CppScalarRuntimeTypeBase<Dict<K, V>, ScalarDictRuntimeType>;

    static_assert(util::byte_copy_initializable<details::scalar_dict_storage>);

  public:
    CppScalarRuntimeType()
        : Base{cpp_scalar_type<Dict<K, V>>()} {}

    void initialize_runtime_type() {
        const auto &key_runtime_type = cpp_scalar_runtime_type<K>();
        const auto &mapped_runtime_type = cpp_scalar_runtime_type<V>();
        this->initialize_runtime_types(key_runtime_type, mapped_runtime_type);

        const auto &mutable_mapped_runtime_type = mapped_runtime_type.runtime_type_for_mutation();
        if (&mutable_mapped_runtime_type != &mapped_runtime_type) {
            mutation_runtime_type_ = &resolve_mutable_dict_runtime_type(
                cpp_scalar_type<Dict<K, V>>(), *this, key_runtime_type, mutable_mapped_runtime_type);
        }
    }

    const ScalarRuntimeType &runtime_type_for_mutation() const override {
        return mutation_runtime_type_ == nullptr ? *this : *mutation_runtime_type_;
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<details::scalar_dict_storage *>(destination));
    }

    void do_construct_from_input(void *destination, const details::ScalarData &value,
                                 allocator &memory) const override {
        construct_initial_value(destination);
        auto rollback = util::scope_exit{[&]() noexcept { clear(destination, memory); }};
        auto copy = DictCopy{this, destination, &memory};
        const auto &source_type = static_cast<const ScalarDictRuntimeType &>(value.runtime_type());
        source_type.for_each(value.data(), &copy, copy_entry);
        rollback.release();
    }

    void do_assign_from_input(void *destination, const details::ScalarData &value) const override {
        auto memory = current_scalar_allocator();
        auto replacement = details::scalar_dict_storage{};
        auto release_replacement = util::scope_exit{[&]() noexcept { clear(&replacement, memory); }};
        auto copy = DictCopy{this, &replacement, &memory};
        const auto &source_type = static_cast<const ScalarDictRuntimeType &>(value.runtime_type());
        source_type.for_each(value.data(), &copy, copy_entry);

        static_cast<details::scalar_dict_storage *>(destination)->swap(replacement);
    }

    bool assign_with(void *destination, ScalarConstruction construction, bool suppress_equal) const override {
        auto memory = current_scalar_allocator();
        alignas(details::scalar_dict_storage) std::byte replacement_bytes[sizeof(details::scalar_dict_storage)];
        construction.construct(construction.context, *this, replacement_bytes, memory);
        auto *replacement = std::launder(
            reinterpret_cast<details::scalar_dict_storage *>(replacement_bytes));
        auto release_replacement = util::scope_exit{[&]() noexcept { this->destroy(replacement, memory); }};
        const auto source = this->borrow(replacement);

        if (suppress_equal && this->ScalarRuntimeType::equals(destination, source)) {
            return false;
        }

        static_cast<details::scalar_dict_storage *>(destination)->swap(*replacement);
        return true;
    }

    bool try_assign_from_owned(void *destination, void *source, allocator &source_memory,
                               allocator &destination_memory) const noexcept override {
        if (!source_memory.memory_resource().is_equal(destination_memory.memory_resource())) {
            return false;
        }

        static_cast<details::scalar_dict_storage *>(destination)->swap(
            *static_cast<details::scalar_dict_storage *>(source));
        return true;
    }

    bool equals_same_type(const void *storage, const details::ScalarData &other) const override {
        const auto &source_type = static_cast<const ScalarDictRuntimeType &>(other.runtime_type());
        if (item_count(storage) != source_type.item_count(other.data())) {
            return false;
        }

        auto comparison = DictComparison{this, storage, true};
        source_type.for_each(other.data(), &comparison, compare_entry);
        return comparison.equal;
    }

    std::size_t item_count(const void *storage) const noexcept override {
        return static_cast<const details::scalar_dict_storage *>(storage)->size();
    }

    bool contains(const void *storage, const details::ScalarData &key) const override {
        return find(storage, key).has_value();
    }

    std::optional<ScalarDictRuntimeType::ConstItem> find(const void *storage,
                                                         const details::ScalarData &key) const override {
        const auto &items = *static_cast<const details::scalar_dict_storage *>(storage);
        const auto position = items.find(key.hash(), details::scalar_dict_item_layout<K>, [&](const void *stored) {
            return this->key_runtime_type().equals(stored, key);
        });
        if (!position) {
            return std::nullopt;
        }

        return ScalarDictRuntimeType::ConstItem{
            this->mapped_runtime_type(), items.mapped(*position, details::scalar_dict_item_layout<V>)};
    }

    ScalarDictRuntimeType::ConstItem at(const void *storage, const details::ScalarData &key) const override {
        const auto value = find(storage, key);
        if (!value) {
            throw std::out_of_range{"dictionary key was not found"};
        }
        return *value;
    }

    ScalarDictRuntimeType::Item at(void *storage, const details::ScalarData &key) const override {
        auto &items = *static_cast<details::scalar_dict_storage *>(storage);
        const auto position = items.find(key.hash(), details::scalar_dict_item_layout<K>, [&](const void *stored) {
            return this->key_runtime_type().equals(stored, key);
        });
        if (!position) {
            throw std::out_of_range{"dictionary key was not found"};
        }
        return {this->mapped_runtime_type(), items.mapped(*position, details::scalar_dict_item_layout<V>)};
    }

    void for_each(const void *storage, void *context, ScalarDictRuntimeType::EntryFunction function) const override {
        const auto &items = *static_cast<const details::scalar_dict_storage *>(storage);
        for (const auto position : items.positions) {
            function(context, {{this->key_runtime_type(), items.key(position, details::scalar_dict_item_layout<K>)},
                               {this->mapped_runtime_type(),
                                items.mapped(position, details::scalar_dict_item_layout<V>)}});
        }
    }

    std::unique_ptr<ScalarDictRuntimeType::Cursor> make_cursor(const void *storage) const override {
        return std::make_unique<DictionaryCursor>(*static_cast<const details::scalar_dict_storage *>(storage));
    }

    void insert_or_assign(void *storage, const details::ScalarData &key, const details::ScalarData &value,
                          allocator &memory) const override {
        auto &items = *static_cast<details::scalar_dict_storage *>(storage);
        items.insert_or_assign(
            key.hash(), details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>,
            memory.memory_resource(), [&](const void *stored) { return this->key_runtime_type().equals(stored, key); },
            [&](void *destination) { key.copy_construct(destination, this->key_runtime_type(), memory); },
            [&](void *destination) noexcept {
                scalar_storage_traits<K>::destroy(static_cast<typename scalar_storage_traits<K>::stored_type *>(
                                                      destination),
                                                  memory);
            },
            [&](void *destination) { value.copy_construct(destination, this->mapped_runtime_type(), memory); },
            [&](void *destination) noexcept {
                scalar_storage_traits<V>::destroy(static_cast<typename scalar_storage_traits<V>::stored_type *>(
                                                      destination),
                                                  memory);
            },
            [&](void *destination) { value.assign(destination, this->mapped_runtime_type()); });
    }

    [[nodiscard]] bool try_emplace_with(void *storage, allocator &memory, ScalarConstruction key,
                                        ScalarConstruction mapped) const override {
        auto &items = *static_cast<details::scalar_dict_storage *>(storage);
        return items.try_emplace_constructed(
            details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>, memory.memory_resource(),
            [&](void *destination) { key.construct(key.context, this->key_runtime_type(), destination, memory); },
            [&](void *destination) noexcept {
                scalar_storage_traits<K>::destroy(static_cast<typename scalar_storage_traits<K>::stored_type *>(
                                                      destination),
                                                  memory);
            },
            [&](void *destination) {
                mapped.construct(mapped.context, this->mapped_runtime_type(), destination, memory);
            },
            [&](void *destination) noexcept {
                scalar_storage_traits<V>::destroy(static_cast<typename scalar_storage_traits<V>::stored_type *>(
                                                      destination),
                                                  memory);
            },
            [&](const void *candidate) { return this->key_runtime_type().hash(candidate); },
            [&](const void *stored, const void *candidate) {
                return this->key_runtime_type().equals(stored, this->key_runtime_type().borrow(candidate));
            });
    }

    [[nodiscard]] bool erase(void *storage, const details::ScalarData &key,
                             allocator &memory) const override {
        auto &items = *static_cast<details::scalar_dict_storage *>(storage);
        return items.erase(
            key.hash(), details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>,
            memory.memory_resource(), [&](void *item) noexcept {
                scalar_storage_traits<K>::destroy(static_cast<typename scalar_storage_traits<K>::stored_type *>(item),
                                                  memory);
            },
            [&](void *item) noexcept {
                scalar_storage_traits<V>::destroy(static_cast<typename scalar_storage_traits<V>::stored_type *>(item),
                                                  memory);
            },
            [&](const void *stored) { return this->key_runtime_type().equals(stored, key); });
    }

    void clear(void *storage, allocator &memory) const noexcept override {
        static_cast<details::scalar_dict_storage *>(storage)->clear(
            details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>, memory.memory_resource(),
            [&](void *item) noexcept {
                scalar_storage_traits<K>::destroy(static_cast<typename scalar_storage_traits<K>::stored_type *>(item),
                                                  memory);
            },
            [&](void *item) noexcept {
                scalar_storage_traits<V>::destroy(static_cast<typename scalar_storage_traits<V>::stored_type *>(item),
                                                  memory);
            });
    }

  private:
    class DictionaryCursor final : public ScalarDictRuntimeType::Cursor {
      public:
        explicit DictionaryCursor(const details::scalar_dict_storage &items)
            : items_{&items}, position_{items.begin()}, end_{items.end()} {}

        std::size_t next_batch(std::span<ScalarDictRuntimeType::BatchEntry> buffer) override {
            auto count = std::size_t{};
            while (count < buffer.size() && position_ != end_) {
                const auto position = *position_++;
                buffer[count++] = {items_->key(position, details::scalar_dict_item_layout<K>),
                                   items_->mapped(position, details::scalar_dict_item_layout<V>)};
            }

            return count;
        }

      private:
        const details::scalar_dict_storage *items_;
        util::occupancy_index::iterator position_;
        util::occupancy_index::iterator end_;
    };

    struct DictCopy {
        const CppScalarRuntimeType *runtime_type;
        void *storage;
        allocator *memory;
    };

    struct DictComparison {
        const CppScalarRuntimeType *runtime_type;
        const void *storage;
        bool equal;
    };

    static void copy_entry(void *context, ScalarDictRuntimeType::Entry entry) {
        auto &copy = *static_cast<DictCopy *>(context);
        const auto key = details::ScalarData{entry.key.runtime_type, entry.key.data};
        const auto value = details::ScalarData{entry.value.runtime_type, entry.value.data};
        const auto &key_runtime_type = copy.runtime_type->key_runtime_type();
        const auto &mapped_runtime_type = copy.runtime_type->mapped_runtime_type();
        auto &items = *static_cast<details::scalar_dict_storage *>(copy.storage);

        const auto construct_key = [&](void *destination) {
            key.copy_construct(destination, key_runtime_type, *copy.memory);
        };
        const auto destroy_key = [&](void *destination) noexcept {
            scalar_storage_traits<K>::destroy(static_cast<typename scalar_storage_traits<K>::stored_type *>(destination),
                                              *copy.memory);
        };
        const auto construct_value = [&](void *destination) {
            value.copy_construct(destination, mapped_runtime_type, *copy.memory);
        };
        const auto destroy_value = [&](void *destination) noexcept {
            scalar_storage_traits<V>::destroy(static_cast<typename scalar_storage_traits<V>::stored_type *>(destination),
                                              *copy.memory);
        };

        if (&entry.key.runtime_type == &key_runtime_type) {
            items.emplace(key.hash(), details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>,
                          copy.memory->memory_resource(), construct_key, destroy_key, construct_value, destroy_value);
            return;
        }

        copy.runtime_type->insert_or_assign(copy.storage, key, value, *copy.memory);
    }

    static void compare_entry(void *context, ScalarDictRuntimeType::Entry entry) {
        auto &comparison = *static_cast<DictComparison *>(context);
        const auto key = details::ScalarData{entry.key.runtime_type, entry.key.data};
        const auto mapped = details::ScalarData{entry.value.runtime_type, entry.value.data};
        const auto &items = *static_cast<const details::scalar_dict_storage *>(comparison.storage);
        const auto position = items.find(key.hash(), details::scalar_dict_item_layout<K>, [&](const void *candidate) {
            return comparison.runtime_type->key_runtime_type().equals(candidate, key);
        });
        comparison.equal &= position && comparison.runtime_type->mapped_runtime_type().equals(
                                             items.mapped(*position, details::scalar_dict_item_layout<V>), mapped);
    }

    const ScalarRuntimeType *mutation_runtime_type_{};
};

} // namespace hg::details
