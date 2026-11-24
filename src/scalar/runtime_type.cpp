#include <hg/scalar/bundle/runtime_type.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/scalar/dict/details/shared_runtime_type.hpp>
#include <hg/scalar/dict/details/storage.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/details/shared_runtime_type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/set/runtime_type.hpp>
#include <hg/scalar/set/details/shared_runtime_type.hpp>
#include <hg/scalar/set/details/storage.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/struct/runtime_type.hpp>
#include <hg/scalar/tuple/runtime_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/util/byte_copy.hpp>
#include <hg/util/linear_hash_table.hpp>
#include <hg/util/occupancy_index.hpp>
#include <hg/util/runtime_bunch.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/static_storage.hpp>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <memory_resource>
#include <limits>
#include <optional>
#include <stdexcept>
#include <typeindex>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg {

ScalarRuntimeType::~ScalarRuntimeType() = default;

const ScalarType &ScalarRuntimeType::concrete_type(const details::ScalarData &value) const {
    return value.type();
}

bool ScalarRuntimeType::accepts_input(const ScalarRuntimeType &source) const noexcept {
    return &type() == &source.type();
}

bool ScalarListRuntimeType::accepts_input(const ScalarRuntimeType &source) const noexcept {
    if (type_cast<ListScalarType>(&source.type()) == nullptr) {
        return false;
    }

    const auto &source_list = static_cast<const ScalarListRuntimeType &>(source);
    return item_runtime_type().accepts_input(source_list.item_runtime_type());
}

const void *ScalarListRuntimeType::view_storage(const details::ScalarData &value) const noexcept {
    return value.data();
}

details::ScalarData ScalarListRuntimeType::borrow_view(const void *value) const noexcept {
    return details::ScalarData{*this, value};
}

const void *ScalarSetRuntimeType::view_storage(const details::ScalarData &value) const noexcept {
    return value.data();
}

details::ScalarData ScalarSetRuntimeType::borrow_view(const void *value) const noexcept {
    return details::ScalarData{*this, value};
}

const void *ScalarDictRuntimeType::view_storage(const details::ScalarData &value) const noexcept {
    return value.data();
}

details::ScalarData ScalarDictRuntimeType::borrow_view(const void *value) const noexcept {
    return details::ScalarData{*this, value};
}

void ScalarListRuntimeType::construct_items_with(void *value, allocator &memory, std::size_t count,
                                                 ScalarFieldConstruction construction) const {
    if (count > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error{"list scalar item count exceeds the supported limit"};
    }

    construct_runtime_value(value, memory);
    auto rollback = util::scope_exit{[&]() noexcept { destroy(value, memory); }};
    struct ItemConstruction {
        ScalarFieldConstruction construction;
        std::size_t index;
    };

    for (auto index = std::size_t{}; index < count; ++index) {
        auto item = ItemConstruction{construction, index};
        const auto construct_item = [](void *context, const ScalarRuntimeType &item_runtime_type, void *destination,
                                       allocator &item_memory) {
            const auto &item = *static_cast<const ItemConstruction *>(context);
            if (!item.construction.construct(item.construction.context, item.index,
                                             item_runtime_type, destination, item_memory)) {
                throw std::invalid_argument{"list scalar item was not supplied"};
            }
        };
        emplace_back_with(value, memory, {&item, construct_item});
    }

    rollback.release();
}

bool ScalarRuntimeType::assign_with(void *destination, ScalarConstruction construction,
                                   bool suppress_equal) const {
    auto memory = details::current_scalar_allocator();
    auto *replacement = memory.allocate_bytes(size(), alignment());
    auto release_replacement = util::scope_exit{[&]() noexcept {
        memory.deallocate_bytes(replacement, size(), alignment());
    }};
    construction.construct(construction.context, *this, replacement, memory);
    auto destroy_replacement = util::scope_exit{[&]() noexcept { destroy(replacement, memory); }};
    const auto source = borrow(replacement);

    if (suppress_equal && equals(destination, source)) {
        return false;
    }

    assign_from_input(destination, source);
    return true;
}

bool ScalarDictRuntimeType::accepts_input(const ScalarRuntimeType &source) const noexcept {
    const auto *source_type = type_cast<DictScalarType>(&source.type());
    const auto &destination_type = static_cast<const DictScalarType &>(type());
    if (source_type == nullptr || &destination_type.key_type() != &source_type->key_type()) {
        return false;
    }

    const auto &source_dict = static_cast<const ScalarDictRuntimeType &>(source);
    return key_runtime_type().accepts_input(source_dict.key_runtime_type()) &&
           mapped_runtime_type().accepts_input(source_dict.mapped_runtime_type());
}

void ScalarRuntimeType::construct_from_input(void *destination, const details::ScalarData &value,
                                             allocator &memory) const {
    if (!accepts_input(value.runtime_type())) {
        throw std::invalid_argument{"incompatible scalar runtime representations"};
    }
    do_construct_from_input(destination, value, memory);
}

void ScalarRuntimeType::assign_from_input(void *destination, const details::ScalarData &value) const {
    if (!accepts_input(value.runtime_type())) {
        throw std::invalid_argument{"incompatible scalar runtime representations"};
    }
    do_assign_from_input(destination, value);
}

void ScalarRuntimeType::assign_from_owned(void *destination, details::ScalarData &value,
                                          std::optional<allocator> source_memory) const {
    if (!accepts_input(value.runtime_type())) {
        throw std::invalid_argument{"incompatible scalar runtime representations"};
    }

    const auto owns_storage = value.mode() == ScalarDataMode::owned_explicit_allocator ||
                              value.mode() == ScalarDataMode::owned_context_allocator ||
                              value.mode() == ScalarDataMode::owned_default_allocator;
    if (this == &value.runtime_type() && owns_storage && source_memory) {
        auto &destination_memory = details::current_scalar_allocator();
        if (try_assign_from_owned(destination, const_cast<void *>(value.data()), *source_memory,
                                  destination_memory)) {
            return;
        }
    }

    do_assign_from_input(destination, value);
}

details::ScalarData ScalarRuntimeType::borrow(const void *storage) const noexcept {
    if (has_runtime_type_flag(shared_handle_flag)) {
        return borrow_shared(storage);
    }
    return details::ScalarData{*this, storage};
}

details::ScalarData ScalarRuntimeType::borrow_shared(const void *) const noexcept {
    std::terminate();
}

namespace details {

using RuntimeListStorage = scalar_list_storage;

static_assert(util::byte_copy_initializable<RuntimeListStorage>);

SharedListStorage::SharedListStorage(ScalarAllocationPool &allocation_pool) noexcept
    : allocation_owner{&allocation_pool} {
    allocation_pool.retain();
}

SharedListStorage::SharedListStorage(std::pmr::memory_resource &memory) noexcept
    : allocation_owner{&memory} {}

bool SharedListStorage::append_if_unique(const ScalarRuntimeType &item_runtime_type,
                                         const util::runtime_item_layout &layout,
                                         ScalarConstruction construction) {
    if (!lifetime.is_unique()) {
        return false;
    }

    auto memory = this->memory();
    const auto append = [&] {
        items.items.emplace_back_with(layout, memory.memory_resource(), [&](void *destination) {
            construction.construct(construction.context, item_runtime_type, destination, memory);
        });
    };
    if (!item_runtime_type.uses_variable_memory()) {
        append();
        return true;
    }

    const auto *owner = current_scalar_allocation_owner();
    const auto allocation_context = ScalarAllocationContext{
        memory, pool(), owner == nullptr ? nullptr : owner->graph,
        owner == nullptr ? std::size_t{} : owner->node_index};
    append();
    return true;
}

static_assert(std::is_standard_layout_v<SharedListStorage>);
static_assert(offsetof(SharedListStorage, items) == 0);
static_assert(sizeof(SharedListStorage) == 72);

class MutableListRuntimeType final : public ScalarListRuntimeType {
  public:
    MutableListRuntimeType(const ListScalarType &type, const ScalarRuntimeType &owner) noexcept
        : ScalarListRuntimeType{type, sizeof(RuntimeListStorage), alignof(RuntimeListStorage), true, false, true},
          owner_{&owner} {}

    const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &) const override { return *owner_; }

    void initialize_item_runtime_type(const ScalarRuntimeType &item, bool item_copy_is_nothrow) noexcept {
        ScalarListRuntimeType::initialize_item_runtime_type(item);
        item_layout_.emplace(item.size(), item.alignment());
        set_storage_layout(sizeof(RuntimeListStorage), alignof(RuntimeListStorage), true,
                           item.requires_finalization(), true);
        item_copy_is_nothrow_ = item_copy_is_nothrow;
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<RuntimeListStorage *>(destination));
    }

    void construct_from_value(void *, const void *, allocator &) const override { std::terminate(); }

    void do_construct_from_input(void *destination, const ScalarData &value, allocator &memory) const override {
        const auto source = Scalar<List<SCALAR>>::from(value.runtime_type(), value.data());
        struct Context {
            const ScalarListRuntimeType *runtime_type;
            const void *data;
        } context{&source.runtime_type(), source.data()};
        const auto construct_item = [](void *opaque_context, std::size_t index,
                                       const ScalarRuntimeType &item_runtime_type, void *target,
                                       allocator &item_memory) {
            const auto &context = *static_cast<const Context *>(opaque_context);
            const auto item = context.runtime_type->item_runtime_type().borrow(
                context.runtime_type->item(context.data, index));
            item.copy_construct(target, item_runtime_type, item_memory);
            return true;
        };
        construct_items_with(destination, memory, source.size(), {&context, construct_item});
    }

    void copy_construct(void *destination, const void *source, allocator &memory) const override {
        const auto &items = static_cast<const RuntimeListStorage *>(source)->items;
        struct Context {
            const MutableListRuntimeType *runtime_type;
            const RuntimeListStorage *source;
        } context{this, static_cast<const RuntimeListStorage *>(source)};
        const auto construct_item = [](void *opaque_context, std::size_t index,
                                       const ScalarRuntimeType &runtime_type, void *destination,
                                       allocator &item_memory) {
            const auto &context = *static_cast<const Context *>(opaque_context);
            const auto source_item = context.runtime_type->item_runtime_type().borrow(
                context.source->items.get(static_cast<std::uint32_t>(index), context.runtime_type->item_layout()));
            source_item.copy_construct(destination, runtime_type, item_memory);
            return true;
        };
        construct_items_with(destination, memory, items.size(), {&context, construct_item});
    }

    void assign_from_value(void *, const void *) const override { std::terminate(); }

    void do_assign_from_input(void *destination, const ScalarData &value) const override {
        auto input = value;
        const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *target,
                                  allocator &memory) {
            runtime_type.construct_from_input(target, *static_cast<const ScalarData *>(context), memory);
        };
        (void)assign_with(destination, {&input, construct}, false);
    }

    bool assign_with(void *destination, ScalarConstruction construction, bool suppress_equal) const override {
        auto memory = current_scalar_allocator();
        alignas(RuntimeListStorage) std::byte replacement_bytes[sizeof(RuntimeListStorage)];
        construction.construct(construction.context, *this, replacement_bytes, memory);
        auto *replacement = std::launder(reinterpret_cast<RuntimeListStorage *>(replacement_bytes));
        auto release_replacement = util::scope_exit{[&]() noexcept { destroy(replacement, memory); }};
        const auto source = ScalarData{*this, replacement};

        if (suppress_equal && equals(destination, source)) {
            return false;
        }

        storage(destination).swap(*replacement);
        return true;
    }

    bool try_assign_from_owned(void *destination, void *source, allocator &source_memory,
                               allocator &destination_memory) const noexcept override {
        if (!source_memory.memory_resource().is_equal(destination_memory.memory_resource())) {
            return false;
        }

        storage(destination).swap(*static_cast<RuntimeListStorage *>(source));
        return true;
    }

    std::size_t hash(const void *value) const override {
        constexpr auto combine_constant = std::size_t{0x9e3779b9};
        const auto &items = storage(value).items;
        auto result = std::size_t{};
        for (auto index = std::uint32_t{}; index < items.size(); ++index) {
            result ^= item_runtime_type().hash(items.get(index, item_layout())) + combine_constant + (result << 6) +
                      (result >> 2);
        }
        return result;
    }

    bool equals_same_type(const void *value, const ScalarData &other) const override {
        const auto source = Scalar<List<SCALAR>>::from(other.runtime_type(), other.data());
        const auto &items = storage(value).items;
        if (items.size() != source.size()) {
            return false;
        }

        for (auto index = std::uint32_t{}; index < items.size(); ++index) {
            const auto source_item = source[index];
            if (!item_runtime_type().equals(items.get(index, item_layout()), scalar_data(source_item))) {
                return false;
            }
        }
        return true;
    }

    void destroy(void *value, allocator &memory) const noexcept override {
        clear(value, memory);
        std::destroy_at(static_cast<RuntimeListStorage *>(value));
    }

    std::size_t item_count(const void *value) const noexcept override { return storage(value).items.size(); }

    const void *item(const void *value, std::size_t index) const noexcept override {
        return storage(value).items.get(static_cast<std::uint32_t>(index), item_layout());
    }

    void *item(void *value, std::size_t index) const noexcept override {
        return storage(value).items.get(static_cast<std::uint32_t>(index), item_layout());
    }

    void emplace_back_with(void *value, allocator &memory, ScalarConstruction construction) const override {
        storage(value).items.emplace_back_with(item_layout(), memory.memory_resource(), [&](void *destination) {
            construction.construct(construction.context, item_runtime_type(), destination, memory);
        });
    }

    void append(void *value, const ScalarData &item, allocator &memory) const override {
        storage(value).items.emplace_back_with(item_layout(), memory.memory_resource(), [&](void *target) {
            item.copy_construct(target, item_runtime_type(), memory);
        });
    }

    void set(void *value, std::size_t index, const ScalarData &item) const override {
        item.assign(storage(value).items.get(static_cast<std::uint32_t>(index), item_layout()), item_runtime_type());
    }

    void erase(void *value, std::size_t index, allocator &memory) const override {
        auto &items = storage(value).items;
        const auto position = static_cast<std::uint32_t>(index);
        const auto last = items.size() - 1;
        const auto destroy_item = [&](void *item) noexcept { item_runtime_type().destroy(item, memory); };
        if (position == last) {
            items.pop_back_with(item_layout(), memory.memory_resource(), destroy_item);
            return;
        }

        if (item_copy_is_nothrow_) {
            destroy_item(items.get(position, item_layout()));
            for (auto current = position; current < last; ++current) {
                auto *destination = items.get(current, item_layout());
                auto *source = items.get(current + 1, item_layout());
                item_runtime_type().copy_construct(destination, source, memory);
                destroy_item(source);
            }
            items.pop_back_with(item_layout(), memory.memory_resource(), [](void *) noexcept {});
            return;
        }

        auto replacement = RuntimeListStorage{};
        const auto release_replacement = util::scope_exit{[&]() noexcept { clear(&replacement, memory); }};
        for (auto current = std::uint32_t{}; current < items.size(); ++current) {
            if (current == position) {
                continue;
            }

            replacement.items.emplace_back_with(item_layout(), memory.memory_resource(), [&](void *target) {
                item_runtime_type().copy_construct(target, items.get(current, item_layout()), memory);
            });
        }

        storage(value).swap(replacement);
    }

    void clear(void *value, allocator &memory) const noexcept override {
        storage(value).items.release_with(item_layout(), memory.memory_resource(),
                                          [&](void *item) noexcept { item_runtime_type().destroy(item, memory); });
    }

  private:
    const util::runtime_item_layout &item_layout() const noexcept {
        assert(item_layout_.has_value());
        return *item_layout_;
    }

    static RuntimeListStorage &storage(void *value) noexcept { return *static_cast<RuntimeListStorage *>(value); }
    static const RuntimeListStorage &storage(const void *value) noexcept {
        return *static_cast<const RuntimeListStorage *>(value);
    }

    const ScalarRuntimeType *owner_;
    std::optional<util::runtime_item_layout> item_layout_;
    bool item_copy_is_nothrow_{};
};

SharedListRuntimeType::SharedListRuntimeType(const ScalarType &type)
    : ScalarListRuntimeType{type, sizeof(SharedListStorage *), alignof(SharedListStorage *), true, true, true,
                            shared_handle_flag},
      mutable_runtime_type_{std::make_unique<MutableListRuntimeType>(static_cast<const ListScalarType &>(type), *this)} {}

SharedListRuntimeType::~SharedListRuntimeType() = default;

void SharedListRuntimeType::initialize_item_runtime_type(const ScalarRuntimeType &item,
                                                         bool item_copy_is_nothrow) noexcept {
    ScalarListRuntimeType::initialize_item_runtime_type(item);
    item_layout_.emplace(item.size(), item.alignment());
    mutable_runtime_type_->initialize_item_runtime_type(item.runtime_type_for_mutation(), item_copy_is_nothrow);
    item_copy_is_nothrow_ = item_copy_is_nothrow;
}

const ScalarRuntimeType &SharedListRuntimeType::runtime_type_for_mutation() const { return *mutable_runtime_type_; }

void SharedListRuntimeType::construct_initial_value(void *destination) const noexcept { store(destination, nullptr); }

void SharedListRuntimeType::construct_items_with(void *destination, allocator &memory, std::size_t count,
                                                 ScalarFieldConstruction construction) const {
    construct_items_with_layout(destination, memory, count, [this]() -> const auto & { return item_layout(); },
                                [this, construction](std::size_t index, void *item, allocator &item_memory) {
                                    if (!construction.construct(construction.context, index, item_runtime_type(), item,
                                                                item_memory)) {
                                        throw std::invalid_argument{"list scalar item was not supplied"};
                                    }
                                });
}

void SharedListRuntimeType::do_construct_from_input(void *destination, const ScalarData &value,
                                                    allocator &memory) const {
    if (&value.runtime_type() == this) {
        auto *stored = storage(value);
        if (stored != nullptr) {
            stored->lifetime.retain();
        }
        store(destination, stored);
        return;
    }

    const auto &source_type = static_cast<const ScalarListRuntimeType &>(value.runtime_type());
    struct Context {
        const ScalarData *source;
        const ScalarListRuntimeType *runtime_type;
    } context{&value, &source_type};
    const auto construct_item = [](void *opaque_context, std::size_t index,
                                   const ScalarRuntimeType &item_runtime_type, void *item_destination,
                                   allocator &item_memory) {
        const auto &context = *static_cast<const Context *>(opaque_context);
        const auto source_item = context.runtime_type->item_runtime_type().borrow(
            context.runtime_type->item(context.source->data(), index));
        source_item.copy_construct(item_destination, item_runtime_type, item_memory);
        return true;
    };
    construct_items_with(destination, memory, source_type.item_count(value.data()), {&context, construct_item});
}

void SharedListRuntimeType::copy_construct(void *destination, const void *source, allocator &) const {
    auto *stored = storage(source);
    if (stored != nullptr) {
        stored->lifetime.retain();
    }
    store(destination, stored);
}

void SharedListRuntimeType::do_assign_from_input(void *destination, const ScalarData &value) const {
    auto source = value;
    (void)assign_with(destination, {&source, &construct_scalar}, false);
}

bool SharedListRuntimeType::assign_with(void *destination, ScalarConstruction construction, bool suppress_equal) const {
    auto memory = current_scalar_allocator();
    auto replacement = static_cast<SharedListStorage *>(nullptr);
    construction.construct(construction.context, *this, &replacement, memory);
    auto release_replacement = util::scope_exit{[&]() noexcept { release(replacement); }};
    const auto source = borrow(&replacement);
    if (suppress_equal && equals(destination, source)) {
        return false;
    }

    replace(destination, replacement);
    release_replacement.release();
    return true;
}

bool SharedListRuntimeType::try_assign_from_owned(void *destination, void *source, allocator &,
                                                  allocator &) const noexcept {
    auto *previous = storage(destination);
    store(destination, storage(source));
    store(source, previous);
    return true;
}

std::size_t SharedListRuntimeType::hash(ScalarDataMode mode, std::uintptr_t data) const {
    const auto *stored = storage(mode, data);
    if (stored == nullptr) {
        return 0;
    }

    constexpr auto combine_constant = std::size_t{0x9e3779b9};
    auto result = std::size_t{};
    for (auto index = std::uint32_t{}; index < stored->items.items.size(); ++index) {
        result ^= item_runtime_type().hash(stored->items.items.get(index, item_layout())) + combine_constant +
                  (result << 6) + (result >> 2);
    }
    return result;
}

bool SharedListRuntimeType::equals(ScalarDataMode mode, std::uintptr_t data, const ScalarData &other) const {
    if (&type() != &other.type()) {
        return false;
    }
    const auto *left = storage(mode, data);
    const auto count = left == nullptr ? std::size_t{} : left->items.items.size();

    if (&other.runtime_type() == this) {
        const auto *right = storage(other);
        const auto right_count = right == nullptr ? std::size_t{} : right->items.items.size();
        if (count != right_count) {
            return false;
        }

        const auto &item_runtime = item_runtime_type();
        const auto &layout = item_layout();
        const auto item_size = layout.size;
        auto index = std::uint64_t{};
        const auto item_count = static_cast<std::uint64_t>(count);
        while (index < item_count) {
            const auto left_block = left->items.items.block_containing(static_cast<std::uint32_t>(index),
                                                                       layout);
            const auto right_block = right->items.items.block_containing(static_cast<std::uint32_t>(index),
                                                                         layout);
            auto *left_item = static_cast<const std::byte *>(left_block.data);
            auto *right_item = static_cast<const std::byte *>(right_block.data);
            const auto block_end = std::min(item_count, left_block.end);

            while (index < block_end) {
                if (!item_runtime.equals(left_item, item_runtime.borrow(right_item))) {
                    return false;
                }
                left_item += item_size;
                right_item += item_size;
                ++index;
            }
        }
        return true;
    }

    const auto &right_runtime = static_cast<const ScalarListRuntimeType &>(other.runtime_type());
    if (count != right_runtime.item_count(other.data())) {
        return false;
    }

    for (auto index = std::size_t{}; index < count; ++index) {
        const auto right_item = right_runtime.item_runtime_type().borrow(right_runtime.item(other.data(), index));
        if (!item_runtime_type().equals(left->items.items.get(static_cast<std::uint32_t>(index), item_layout()),
                                        right_item)) {
            return false;
        }
    }
    return true;
}

std::size_t SharedListRuntimeType::hash(const void *value) const {
    return hash(ScalarDataMode::stored_view, reinterpret_cast<std::uintptr_t>(value));
}

bool SharedListRuntimeType::equals(const void *value, const ScalarData &other) const {
    return equals(ScalarDataMode::stored_view, reinterpret_cast<std::uintptr_t>(value), other);
}

bool SharedListRuntimeType::equals_same_type(const void *value, const ScalarData &other) const {
    return equals(value, other);
}

void SharedListRuntimeType::destroy(void *value, allocator &) const noexcept {
    auto *stored = storage(value);
    store(value, nullptr);
    release(stored);
}

std::size_t SharedListRuntimeType::item_count(const void *value) const noexcept {
    const auto *stored = storage(value);
    return stored == nullptr ? 0 : stored->items.items.size();
}

const void *SharedListRuntimeType::view_storage(const ScalarData &value) const noexcept {
    if (const auto *stored = storage(value)) {
        return std::addressof(stored->items);
    }
    static const auto empty = scalar_list_storage{};
    return std::addressof(empty);
}

ScalarData SharedListRuntimeType::borrow_view(const void *value) const noexcept {
    const auto &items = static_cast<const scalar_list_storage *>(value)->items;
    if (items.empty()) {
        return ScalarData{*this, std::uintptr_t{}, ScalarDataMode::shared_view};
    }
    const auto *stored = reinterpret_cast<const SharedListStorage *>(value);
    return ScalarData{*this, reinterpret_cast<std::uintptr_t>(stored), ScalarDataMode::shared_view};
}

SharedStorageView SharedListRuntimeType::shared_storage(const ScalarData &value) const noexcept {
    auto *stored = storage(value);
    if (stored == nullptr) {
        return {};
    }
    return {stored, &stored->lifetime, this, reinterpret_cast<std::uintptr_t>(stored)};
}

const void *SharedListRuntimeType::item(const void *value, std::size_t index) const noexcept {
    return storage(value)->items.items.get(static_cast<std::uint32_t>(index), item_layout());
}

void *SharedListRuntimeType::item(void *value, std::size_t index) const noexcept {
    return storage(value)->items.items.get(static_cast<std::uint32_t>(index), item_layout());
}

void SharedListRuntimeType::emplace_back_with(void *value, allocator &memory, ScalarConstruction construction) const {
    if (auto *stored = storage(value);
        stored != nullptr && stored->append_if_unique(item_runtime_type(), item_layout(), construction)) {
        return;
    }

    const auto count = item_count(value);
    struct Context {
        const SharedListRuntimeType *runtime_type;
        const void *source;
        std::size_t count;
        ScalarConstruction item;
    } context{this, value, count, construction};
    const auto construct_item = [](void *opaque_context, std::size_t index,
                                   const ScalarRuntimeType &item_runtime_type, void *destination,
                                   allocator &item_memory) {
        const auto &context = *static_cast<const Context *>(opaque_context);
        if (index < context.count) {
            const auto item = context.runtime_type->item_runtime_type().borrow(
                context.runtime_type->item(context.source, index));
            item.copy_construct(destination, item_runtime_type, item_memory);
        } else {
            context.item.construct(context.item.context, item_runtime_type, destination, item_memory);
        }
        return true;
    };
    const auto field_construction = ScalarFieldConstruction{&context, construct_item};
    if (auto *stored = storage(value)) {
        auto stored_memory = stored->memory();
        const auto *owner = current_scalar_allocation_owner();
        const auto allocation_context = ScalarAllocationContext{
            stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
            owner == nullptr ? std::size_t{} : owner->node_index};
        replace_with(value, stored_memory, count + 1, field_construction);
        return;
    }
    replace_with(value, memory, count + 1, field_construction);
}

void SharedListRuntimeType::append(void *value, const ScalarData &item, allocator &memory) const {
    auto source = item;
    emplace_back_with(value, memory, {&source, &construct_scalar});
}

void SharedListRuntimeType::set(void *value, std::size_t index, const ScalarData &item) const {
    auto *stored = storage(value);
    auto memory = stored->memory();
    const auto *owner = current_scalar_allocation_owner();
    const auto allocation_context = ScalarAllocationContext{
        memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
        owner == nullptr ? std::size_t{} : owner->node_index};
    if (stored->lifetime.is_unique()) {
        item.assign(stored->items.items.get(static_cast<std::uint32_t>(index), item_layout()), item_runtime_type());
        return;
    }

    const auto count = item_count(value);
    struct Context {
        const SharedListRuntimeType *runtime_type;
        const void *source;
        std::size_t index;
        const ScalarData *item;
    } context{this, value, index, &item};
    const auto construct_item = [](void *opaque_context, std::size_t position,
                                   const ScalarRuntimeType &item_runtime_type, void *destination,
                                   allocator &memory) {
        const auto &context = *static_cast<const Context *>(opaque_context);
        if (position == context.index) {
            context.item->copy_construct(destination, item_runtime_type, memory);
        } else {
            const auto source = context.runtime_type->item_runtime_type().borrow(
                context.runtime_type->item(context.source, position));
            source.copy_construct(destination, item_runtime_type, memory);
        }
        return true;
    };
    replace_with(value, memory, count, {&context, construct_item});
}

void SharedListRuntimeType::erase(void *value, std::size_t index, allocator &memory) const {
    auto *stored = storage(value);
    const auto count = item_count(value);
    const auto position = static_cast<std::uint32_t>(index);
    const auto last = static_cast<std::uint32_t>(count - 1);
    if (stored != nullptr && stored->lifetime.is_unique() &&
        (position == last || item_copy_is_nothrow_)) {
        auto stored_memory = stored->memory();
        const auto *owner = current_scalar_allocation_owner();
        const auto destroy_item = [&](void *item) noexcept { item_runtime_type().destroy(item, stored_memory); };
        auto &items = stored->items.items;
        {
            const auto allocation_context = ScalarAllocationContext{
                stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
                owner == nullptr ? std::size_t{} : owner->node_index};
            if (position == last) {
                items.pop_back_with(item_layout(), stored_memory.memory_resource(), destroy_item);
            } else {
                destroy_item(items.get(position, item_layout()));
                for (auto current = position; current < last; ++current) {
                    auto *destination = items.get(current, item_layout());
                    auto *source = items.get(current + 1, item_layout());
                    item_runtime_type().copy_construct(destination, source, stored_memory);
                    destroy_item(source);
                }
                items.pop_back_with(item_layout(), stored_memory.memory_resource(), [](void *) noexcept {});
            }
        }

        if (items.empty()) {
            replace(value, nullptr);
        }
        return;
    }

    struct Context {
        const SharedListRuntimeType *runtime_type;
        const void *source;
        std::size_t erased;
    } context{this, value, index};
    const auto construct_item = [](void *opaque_context, std::size_t position,
                                   const ScalarRuntimeType &item_runtime_type, void *destination,
                                   allocator &item_memory) {
        const auto &context = *static_cast<const Context *>(opaque_context);
        const auto source_index = position < context.erased ? position : position + 1;
        const auto source = context.runtime_type->item_runtime_type().borrow(
            context.runtime_type->item(context.source, source_index));
        source.copy_construct(destination, item_runtime_type, item_memory);
        return true;
    };
    const auto construction = ScalarFieldConstruction{&context, construct_item};
    if (stored != nullptr) {
        auto stored_memory = stored->memory();
        const auto *owner = current_scalar_allocation_owner();
        const auto allocation_context = ScalarAllocationContext{
            stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
            owner == nullptr ? std::size_t{} : owner->node_index};
        replace_with(value, stored_memory, count - 1, construction);
        return;
    }
    replace_with(value, memory, count - 1, construction);
}

void SharedListRuntimeType::clear(void *value, allocator &) const noexcept {
    auto *stored = storage(value);
    store(value, nullptr);
    release(stored);
}

void SharedListRuntimeType::construct_scalar(void *context, const ScalarRuntimeType &runtime_type,
                                             void *destination, allocator &memory) {
    runtime_type.construct_from_input(destination, *static_cast<const ScalarData *>(context), memory);
}

void SharedListRuntimeType::replace_with(void *value, allocator &memory, std::size_t count,
                                         ScalarFieldConstruction construction) const {
    auto replacement = static_cast<SharedListStorage *>(nullptr);
    construct_items_with(&replacement, memory, count, construction);
    auto *previous = storage(value);
    store(value, replacement);
    release(previous);
}

void SharedListRuntimeType::replace(void *value, SharedListStorage *replacement) const noexcept {
    auto *previous = storage(value);
    store(value, replacement);
    release(previous);
}

void SharedListRuntimeType::store(void *value, SharedListStorage *stored) noexcept {
    *static_cast<SharedListStorage **>(value) = stored;
}

SharedListStorage *SharedListRuntimeType::storage(const void *value) noexcept {
    return *static_cast<SharedListStorage *const *>(value);
}

SharedListStorage *SharedListRuntimeType::storage(const ScalarData &value) noexcept {
    if (value.mode() == ScalarDataMode::shared_view || value.mode() == ScalarDataMode::shared_value) {
        return reinterpret_cast<SharedListStorage *>(value.data_word());
    }
    return storage(value.data());
}

const SharedListStorage *SharedListRuntimeType::storage(ScalarDataMode mode, std::uintptr_t data) noexcept {
    if (mode == ScalarDataMode::shared_view || mode == ScalarDataMode::shared_value) {
        return reinterpret_cast<const SharedListStorage *>(data);
    }
    return storage(reinterpret_cast<const void *>(data));
}

ScalarData SharedListRuntimeType::borrow_shared(const void *value) const noexcept {
    auto *stored = storage(value);
    return ScalarData{*this, reinterpret_cast<std::uintptr_t>(stored), ScalarDataMode::shared_view};
}

const ScalarRuntimeType *SharedListRuntimeType::retain_shared(const ScalarData &value,
                                                              std::uintptr_t &data) const noexcept {
    auto *stored = storage(value);
    if (stored == nullptr) {
        data = 0;
        return this;
    }
    stored->lifetime.retain();
    data = reinterpret_cast<std::uintptr_t>(stored);
    return this;
}

void SharedListRuntimeType::release_shared(std::uintptr_t data) const noexcept {
    release(reinterpret_cast<SharedListStorage *>(data));
}

void SharedListRuntimeType::release(SharedListStorage *stored) const noexcept {
    if (stored == nullptr || !stored->lifetime.release(stored)) {
        return;
    }
    auto memory = stored->memory();
    const auto &item_runtime = item_runtime_type();
    if (item_runtime.requires_destruction()) {
        stored->items.items.release_with(item_layout(), memory.memory_resource(), [&](void *item) noexcept {
            item_runtime.destroy(item, memory);
        });
    } else {
        stored->items.items.release_without_destruction(item_layout(), memory.memory_resource());
    }
    auto *pool = stored->pool();
    std::destroy_at(stored);
    memory.deallocate_bytes(stored, sizeof(SharedListStorage), alignof(SharedListStorage));
    if (pool != nullptr) {
        pool->release();
    }
}

const util::runtime_item_layout &SharedListRuntimeType::item_layout() const noexcept {
    assert(item_layout_.has_value());
    return *item_layout_;
}

} // namespace details

namespace {

using RuntimeSetStorage = details::scalar_set_storage;

class ComposedSetRuntimeType final : public ScalarSetRuntimeType {
  public:
    explicit ComposedSetRuntimeType(const SetScalarType &type, const ScalarRuntimeType *owner = nullptr) noexcept
        : ScalarSetRuntimeType{type, sizeof(RuntimeSetStorage), alignof(RuntimeSetStorage), true, false, true},
          owner_{owner} {}

    const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &) const override {
        return owner_ == nullptr ? *this : *owner_;
    }

    void initialize_item_runtime_type(const ScalarRuntimeType &item) noexcept {
        ScalarSetRuntimeType::initialize_item_runtime_type(item);
        item_layout_.emplace(item.size(), item.alignment());
        set_storage_layout(sizeof(RuntimeSetStorage), alignof(RuntimeSetStorage), true,
                           item.requires_finalization(), true);
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<RuntimeSetStorage *>(destination));
    }

    void construct_from_value(void *, const void *, allocator &) const override { std::terminate(); }

    void do_construct_from_input(void *destination, const details::ScalarData &value,
                                 allocator &memory) const override {
        construct_initial_value(destination);
        const auto source = Scalar<Set<SCALAR>>::from(value.runtime_type(), value.data());
        auto copy = RuntimeSetCopy{this, destination, &memory};
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        source.for_each([&](const Scalar<SCALAR> &item) {
            (void)copy.runtime_type->insert(copy.storage, details::scalar_data(item), *copy.memory);
        });
        rollback.release();
    }

    void copy_construct(void *destination, const void *source, allocator &memory) const override {
        construct_initial_value(destination);
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        for (const auto position : storage(source).positions) {
            insert_stored(destination, storage(source).items.get(position, item_layout()), memory);
        }
        rollback.release();
    }

    void assign_from_value(void *, const void *) const override { std::terminate(); }

    void do_assign_from_input(void *destination, const details::ScalarData &value) const override {
        auto memory = details::current_scalar_allocator();
        auto replacement = RuntimeSetStorage{};
        const auto release_replacement = util::scope_exit{[&]() noexcept { clear(&replacement, memory); }};
        auto copy = RuntimeSetCopy{this, &replacement, &memory};
        Scalar<Set<SCALAR>>::from(value.runtime_type(), value.data()).for_each([&](const Scalar<SCALAR> &item) {
            (void)copy.runtime_type->insert(copy.storage, details::scalar_data(item), *copy.memory);
        });

        storage(destination).swap(replacement);
    }

    bool assign_with(void *destination, ScalarConstruction construction, bool suppress_equal) const override {
        auto memory = details::current_scalar_allocator();
        alignas(RuntimeSetStorage) std::byte replacement_bytes[sizeof(RuntimeSetStorage)];
        construction.construct(construction.context, *this, replacement_bytes, memory);
        auto *replacement = std::launder(reinterpret_cast<RuntimeSetStorage *>(replacement_bytes));
        auto release_replacement = util::scope_exit{[&]() noexcept { destroy(replacement, memory); }};
        const auto source = borrow(replacement);

        if (suppress_equal && equals(destination, source)) {
            return false;
        }

        storage(destination).swap(*replacement);
        return true;
    }

    bool try_assign_from_owned(void *destination, void *source, allocator &source_memory,
                               allocator &destination_memory) const noexcept override {
        if (!source_memory.memory_resource().is_equal(destination_memory.memory_resource())) {
            return false;
        }

        storage(destination).swap(*static_cast<RuntimeSetStorage *>(source));
        return true;
    }

    std::size_t hash(const void *value) const override {
        auto result = std::size_t{};
        for (const auto position : storage(value).positions) {
            result ^= item_runtime_type().hash(storage(value).items.get(position, item_layout()));
        }
        return result;
    }

    bool equals_same_type(const void *value, const details::ScalarData &other) const override {
        const auto source = Scalar<Set<SCALAR>>::from(other.runtime_type(), other.data());
        if (item_count(value) != source.size()) {
            return false;
        }

        auto comparison = RuntimeSetComparison{this, value, true};
        source.for_each([&](const Scalar<SCALAR> &item) {
            comparison.equal &= comparison.runtime_type->contains(comparison.storage, details::scalar_data(item));
        });
        return comparison.equal;
    }

    void destroy(void *value, allocator &memory) const noexcept override {
        clear(value, memory);
        std::destroy_at(static_cast<RuntimeSetStorage *>(value));
    }

    std::size_t item_count(const void *value) const noexcept override { return storage(value).positions.size(); }

    bool contains(const void *value, const details::ScalarData &item) const override {
        return find(storage(value), item) != util::occupancy_index::npos;
    }

    void for_each(const void *value, void *context, ScalarSetRuntimeType::ItemFunction function) const override {
        for (const auto position : storage(value).positions) {
            function(context, {item_runtime_type(), storage(value).items.get(position, item_layout())});
        }
    }

    [[nodiscard]] bool insert(void *value, const details::ScalarData &item, allocator &memory) const override {
        auto &target = storage(value);
        return target.insert(
            item.hash(), item_layout(), memory.memory_resource(),
            [&](const void *stored) { return item_runtime_type().equals(stored, item); },
            [&](void *stored) { item.copy_construct(stored, item_runtime_type(), memory); },
            [&](void *stored) noexcept { item_runtime_type().destroy(stored, memory); });
    }

    [[nodiscard]] bool insert_with(void *value, allocator &memory,
                                   ScalarConstruction construction) const override {
        auto &target = storage(value);
        return target.insert_constructed(
            item_layout(), memory.memory_resource(),
            [&](const void *stored) { return item_runtime_type().hash(stored); },
            [&](const void *stored, const void *candidate) {
                return item_runtime_type().equals(stored, item_runtime_type().borrow(candidate));
            },
            [&](void *stored) { construction.construct(construction.context, item_runtime_type(), stored, memory); },
            [&](void *stored) noexcept { item_runtime_type().destroy(stored, memory); });
    }

    [[nodiscard]] bool erase(void *value, const details::ScalarData &item, allocator &memory) const override {
        return storage(value).erase(
            item.hash(), item_layout(), memory.memory_resource(),
            [&](void *stored) noexcept { item_runtime_type().destroy(stored, memory); },
            [&](const void *stored) { return item_runtime_type().equals(stored, item); });
    }

    void clear(void *value, allocator &memory) const noexcept override {
        auto &items = storage(value);
        if (item_runtime_type().requires_destruction()) {
            items.clear(item_layout(), memory.memory_resource(),
                        [&](void *item) noexcept { item_runtime_type().destroy(item, memory); });
            return;
        }

        items.lookup.release(memory.memory_resource());
        items.items.release_without_destruction(item_layout(), memory.memory_resource());
        items.positions.release(memory.memory_resource());
    }

  private:
    const util::runtime_item_layout &item_layout() const noexcept {
        assert(item_layout_.has_value());
        return *item_layout_;
    }

    struct RuntimeSetCopy {
        const ComposedSetRuntimeType *runtime_type;
        void *storage;
        allocator *memory;
    };

    struct RuntimeSetComparison {
        const ComposedSetRuntimeType *runtime_type;
        const void *storage;
        bool equal;
    };

    static RuntimeSetStorage &storage(void *value) noexcept { return *static_cast<RuntimeSetStorage *>(value); }
    static const RuntimeSetStorage &storage(const void *value) noexcept {
        return *static_cast<const RuntimeSetStorage *>(value);
    }

    std::uint32_t find(const RuntimeSetStorage &source, const details::ScalarData &item) const {
        const auto result = source.find(item.hash(), item_layout(), [&](const void *stored) {
            return item_runtime_type().equals(stored, item);
        });
        return result.value_or(util::occupancy_index::npos);
    }

    void insert_stored(void *value, const void *item, allocator &memory) const {
        auto &target = storage(value);
        const auto hash = item_runtime_type().hash(item);
        target.emplace(hash, item_layout(), memory.memory_resource(),
                       [&](void *stored) { item_runtime_type().copy_construct(stored, item, memory); },
                       [&](void *stored) noexcept { item_runtime_type().destroy(stored, memory); });
    }

    std::optional<util::runtime_item_layout> item_layout_;
    const ScalarRuntimeType *owner_;
};

using RuntimeDictStorage = details::scalar_dict_storage;

class ComposedDictRuntimeType final : public ScalarDictRuntimeType {
  public:
    explicit ComposedDictRuntimeType(const DictScalarType &type,
                                     const ScalarRuntimeType *copy_runtime_type = nullptr) noexcept
        : ScalarDictRuntimeType{type, sizeof(RuntimeDictStorage), alignof(RuntimeDictStorage), true, false, true},
          copy_runtime_type_{copy_runtime_type} {}

    const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &) const override {
        return copy_runtime_type_ == nullptr ? *this : *copy_runtime_type_;
    }

    const ScalarRuntimeType &runtime_type_for_mutation() const override {
        const auto &mutable_mapped_runtime_type = mapped_runtime_type().runtime_type_for_mutation();
        if (&mutable_mapped_runtime_type == &mapped_runtime_type()) {
            return *this;
        }

        return details::resolve_mutable_dict_runtime_type(type(), *this, key_runtime_type(),
                                                          mutable_mapped_runtime_type);
    }

    void initialize_runtime_types(const ScalarRuntimeType &key, const ScalarRuntimeType &mapped) noexcept {
        ScalarDictRuntimeType::initialize_runtime_types(key, mapped);
        key_layout_.emplace(key.size(), key.alignment());
        mapped_layout_.emplace(mapped.size(), mapped.alignment());
        set_storage_layout(sizeof(RuntimeDictStorage), alignof(RuntimeDictStorage), true,
                           key.requires_finalization() || mapped.requires_finalization(), true);
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<RuntimeDictStorage *>(destination));
    }

    void construct_from_value(void *, const void *, allocator &) const override { std::terminate(); }

    void do_construct_from_input(void *destination, const details::ScalarData &value,
                                 allocator &memory) const override {
        construct_initial_value(destination);
        auto copy = RuntimeDictCopy{this, destination, &memory};
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        Scalar<Dict<SCALAR, SCALAR>>::from(value.runtime_type(), value.data())
            .for_each([&](const Scalar<SCALAR> &key, const Scalar<SCALAR> &mapped) {
                copy.runtime_type->insert_or_assign(copy.storage, details::scalar_data(key),
                                                    details::scalar_data(mapped), *copy.memory);
            });
        rollback.release();
    }

    void copy_construct(void *destination, const void *source, allocator &memory) const override {
        construct_initial_value(destination);
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        for (const auto position : storage(source).positions) {
            insert_stored(destination, storage(source).keys.get(position, key_layout()),
                          storage(source).values.get(position, mapped_layout()), memory);
        }
        rollback.release();
    }

    void assign_from_value(void *, const void *) const override { std::terminate(); }

    void do_assign_from_input(void *destination, const details::ScalarData &value) const override {
        auto memory = details::current_scalar_allocator();
        auto replacement = RuntimeDictStorage{};
        const auto release_replacement = util::scope_exit{[&]() noexcept { clear(&replacement, memory); }};
        auto copy = RuntimeDictCopy{this, &replacement, &memory};
        Scalar<Dict<SCALAR, SCALAR>>::from(value.runtime_type(), value.data())
            .for_each([&](const Scalar<SCALAR> &key, const Scalar<SCALAR> &mapped) {
                copy.runtime_type->insert_or_assign(copy.storage, details::scalar_data(key),
                                                    details::scalar_data(mapped), *copy.memory);
            });

        storage(destination).swap(replacement);
    }

    bool assign_with(void *destination, ScalarConstruction construction, bool suppress_equal) const override {
        auto memory = details::current_scalar_allocator();
        alignas(RuntimeDictStorage) std::byte replacement_bytes[sizeof(RuntimeDictStorage)];
        construction.construct(construction.context, *this, replacement_bytes, memory);
        auto *replacement = std::launder(reinterpret_cast<RuntimeDictStorage *>(replacement_bytes));
        auto release_replacement = util::scope_exit{[&]() noexcept { destroy(replacement, memory); }};
        const auto source = borrow(replacement);

        if (suppress_equal && equals(destination, source)) {
            return false;
        }

        storage(destination).swap(*replacement);
        return true;
    }

    bool try_assign_from_owned(void *destination, void *source, allocator &source_memory,
                               allocator &destination_memory) const noexcept override {
        if (!source_memory.memory_resource().is_equal(destination_memory.memory_resource())) {
            return false;
        }

        storage(destination).swap(*static_cast<RuntimeDictStorage *>(source));
        return true;
    }

    std::size_t hash(const void *value) const override {
        auto result = std::size_t{};
        for (const auto position : storage(value).positions) {
            result ^= key_runtime_type().hash(storage(value).keys.get(position, key_layout())) ^
                      (mapped_runtime_type().hash(storage(value).values.get(position, mapped_layout())) << 1);
        }
        return result;
    }

    bool equals_same_type(const void *value, const details::ScalarData &other) const override {
        const auto source = Scalar<Dict<SCALAR, SCALAR>>::from(other.runtime_type(), other.data());
        if (item_count(value) != source.size()) {
            return false;
        }

        auto comparison = RuntimeDictComparison{this, value, true};
        source.for_each([&](const Scalar<SCALAR> &key, const Scalar<SCALAR> &mapped) {
            const auto position =
                comparison.runtime_type->find_position(storage(comparison.storage), details::scalar_data(key));
            comparison.equal &=
                position != util::occupancy_index::npos &&
                comparison.runtime_type->mapped_runtime_type().equals(
                    storage(comparison.storage).values.get(position, comparison.runtime_type->mapped_layout()),
                    details::scalar_data(mapped));
        });
        return comparison.equal;
    }

    void destroy(void *value, allocator &memory) const noexcept override {
        clear(value, memory);
        std::destroy_at(static_cast<RuntimeDictStorage *>(value));
    }

    std::size_t item_count(const void *value) const noexcept override { return storage(value).positions.size(); }

    bool contains(const void *value, const details::ScalarData &key) const override {
        return find(value, key).has_value();
    }

    std::optional<ScalarDictRuntimeType::ConstItem> find(const void *value,
                                                         const details::ScalarData &key) const override {
        const auto position = find_position(storage(value), key);
        if (position == util::occupancy_index::npos) {
            return std::nullopt;
        }

        return ScalarDictRuntimeType::ConstItem{mapped_runtime_type(),
                                                storage(value).values.get(position, mapped_layout())};
    }

    ScalarDictRuntimeType::ConstItem at(const void *value, const details::ScalarData &key) const override {
        const auto item = find(value, key);
        if (!item) {
            throw std::out_of_range{"dictionary key was not found"};
        }
        return *item;
    }

    ScalarDictRuntimeType::Item at(void *value, const details::ScalarData &key) const override {
        const auto position = find_position(storage(value), key);
        if (position == util::occupancy_index::npos) {
            throw std::out_of_range{"dictionary key was not found"};
        }
        return {mapped_runtime_type(), storage(value).values.get(position, mapped_layout())};
    }

    void for_each(const void *value, void *context, ScalarDictRuntimeType::EntryFunction function) const override {
        for (const auto position : storage(value).positions) {
            function(context, {{key_runtime_type(), storage(value).keys.get(position, key_layout())},
                               {mapped_runtime_type(), storage(value).values.get(position, mapped_layout())}});
        }
    }

    std::unique_ptr<ScalarDictRuntimeType::Cursor> make_cursor(const void *value) const override {
        return std::make_unique<DictionaryCursor>(*this, storage(value));
    }

    void insert_or_assign(void *value, const details::ScalarData &key, const details::ScalarData &mapped,
                          allocator &memory) const override {
        auto &target = storage(value);
        target.insert_or_assign(
            key.hash(), key_layout(), mapped_layout(), memory.memory_resource(),
            [&](const void *stored) { return key_runtime_type().equals(stored, key); },
            [&](void *stored) { key.copy_construct(stored, key_runtime_type(), memory); },
            [&](void *stored) noexcept { key_runtime_type().destroy(stored, memory); },
            [&](void *stored) { mapped.copy_construct(stored, mapped_runtime_type(), memory); },
            [&](void *stored) noexcept { mapped_runtime_type().destroy(stored, memory); },
            [&](void *stored) { mapped.assign(stored, mapped_runtime_type()); });
    }

    [[nodiscard]] bool try_emplace_with(void *value, allocator &memory, ScalarConstruction key,
                                        ScalarConstruction mapped) const override {
        auto &target = storage(value);
        return target.try_emplace_constructed(
            key_layout(), mapped_layout(), memory.memory_resource(),
            [&](void *destination) { key.construct(key.context, key_runtime_type(), destination, memory); },
            [&](void *stored) noexcept { key_runtime_type().destroy(stored, memory); },
            [&](void *destination) { mapped.construct(mapped.context, mapped_runtime_type(), destination, memory); },
            [&](void *stored) noexcept { mapped_runtime_type().destroy(stored, memory); },
            [&](const void *candidate) { return key_runtime_type().hash(candidate); },
            [&](const void *stored, const void *candidate) {
                return key_runtime_type().equals(stored, key_runtime_type().borrow(candidate));
            });
    }

    [[nodiscard]] bool erase(void *value, const details::ScalarData &key, allocator &memory) const override {
        return storage(value).erase(
            key.hash(), key_layout(), mapped_layout(), memory.memory_resource(),
            [&](void *stored) noexcept { key_runtime_type().destroy(stored, memory); },
            [&](void *stored) noexcept { mapped_runtime_type().destroy(stored, memory); },
            [&](const void *stored) { return key_runtime_type().equals(stored, key); });
    }

    void clear(void *value, allocator &memory) const noexcept override {
        auto &items = storage(value);
        items.lookup.release(memory.memory_resource());
        if (key_runtime_type().requires_destruction()) {
            items.keys.release_with(items.positions, key_layout(), memory.memory_resource(),
                                    [&](void *item) noexcept { key_runtime_type().destroy(item, memory); });
        } else {
            items.keys.release_without_destruction(key_layout(), memory.memory_resource());
        }
        if (mapped_runtime_type().requires_destruction()) {
            items.values.release_with(items.positions, mapped_layout(), memory.memory_resource(),
                                      [&](void *item) noexcept { mapped_runtime_type().destroy(item, memory); });
        } else {
            items.values.release_without_destruction(mapped_layout(), memory.memory_resource());
        }
        items.positions.release(memory.memory_resource());
    }

  private:
    class DictionaryCursor final : public ScalarDictRuntimeType::Cursor {
      public:
        DictionaryCursor(const ComposedDictRuntimeType &runtime_type, const RuntimeDictStorage &storage)
            : runtime_type_{&runtime_type}, storage_{&storage}, position_{storage.positions.begin()},
              end_{storage.positions.end()} {}

        std::size_t next_batch(std::span<ScalarDictRuntimeType::BatchEntry> buffer) override {
            auto count = std::size_t{};
            while (count < buffer.size() && position_ != end_) {
                const auto position = *position_++;
                buffer[count++] = {storage_->keys.get(position, runtime_type_->key_layout()),
                                   storage_->values.get(position, runtime_type_->mapped_layout())};
            }

            return count;
        }

      private:
        const ComposedDictRuntimeType *runtime_type_;
        const RuntimeDictStorage *storage_;
        util::occupancy_index::iterator position_;
        util::occupancy_index::iterator end_;
    };

    struct RuntimeDictCopy {
        const ComposedDictRuntimeType *runtime_type;
        void *storage;
        allocator *memory;
    };

    struct RuntimeDictComparison {
        const ComposedDictRuntimeType *runtime_type;
        const void *storage;
        bool equal;
    };

    static RuntimeDictStorage &storage(void *value) noexcept { return *static_cast<RuntimeDictStorage *>(value); }
    static const RuntimeDictStorage &storage(const void *value) noexcept {
        return *static_cast<const RuntimeDictStorage *>(value);
    }

    std::uint32_t find_position(const RuntimeDictStorage &source, const details::ScalarData &key) const {
        const auto result = source.find(key.hash(), key_layout(), [&](const void *stored) {
            return key_runtime_type().equals(stored, key);
        });
        return result.value_or(util::occupancy_index::npos);
    }

    void insert_stored(void *value, const void *key, const void *mapped, allocator &memory) const {
        auto &target = storage(value);
        const auto hash = key_runtime_type().hash(key);
        target.emplace(hash, key_layout(), mapped_layout(), memory.memory_resource(),
                       [&](void *stored) { key_runtime_type().copy_construct(stored, key, memory); },
                       [&](void *stored) noexcept { key_runtime_type().destroy(stored, memory); },
                       [&](void *stored) { mapped_runtime_type().copy_construct(stored, mapped, memory); },
                       [&](void *stored) noexcept { mapped_runtime_type().destroy(stored, memory); });
    }

    const util::runtime_item_layout &key_layout() const noexcept {
        assert(key_layout_.has_value());
        return *key_layout_;
    }
    const util::runtime_item_layout &mapped_layout() const noexcept {
        assert(mapped_layout_.has_value());
        return *mapped_layout_;
    }

    std::optional<util::runtime_item_layout> key_layout_;
    std::optional<util::runtime_item_layout> mapped_layout_;
    const ScalarRuntimeType *copy_runtime_type_;
};

struct ScalarRuntimeTypes {
    struct CppKey {
        std::type_index declaration;
        std::type_index descriptor;

        bool operator==(const CppKey &) const = default;
    };

    struct CppKeyHash {
        std::size_t operator()(const CppKey &key) const noexcept {
            return key.declaration.hash_code() ^ (key.descriptor.hash_code() << 1);
        }
    };

    struct Override {
        const ScalarType *type;
        const ScalarRuntimeType *runtime_type;

        bool operator==(const Override &) const = default;
    };

    struct ComposedRuntimeType {
        const ScalarType *type;
        const ScalarRuntimeType *runtime_type;
        bool initialized{};
    };

    struct ComposedKey {
        const ScalarType *type;
        const ScalarRuntimeType *runtime_type;

        bool operator==(const ComposedKey &) const = default;
    };

    struct ComposedKeyHash {
        std::size_t operator()(const ComposedKey &key) const noexcept {
            return std::hash<const ScalarType *>{}(key.type);
        }
    };

    struct DefaultRuntimeKey {
        const ScalarType *type;

        bool operator==(const DefaultRuntimeKey &) const = default;
    };

    struct DefaultRuntimeKeyHash {
        std::size_t operator()(const DefaultRuntimeKey &key) const noexcept {
            return std::hash<const ScalarType *>{}(key.type);
        }
    };

    struct MutableDictKey {
        const ScalarType *type;
        const ScalarRuntimeType *owner;
        const ScalarRuntimeType *key;
        const ScalarRuntimeType *mapped;

        bool operator==(const MutableDictKey &) const = default;
    };

    struct MutableDictKeyHash {
        std::size_t operator()(const MutableDictKey &key) const noexcept {
            auto result = std::hash<const ScalarType *>{}(key.type);
            result ^= std::hash<const ScalarRuntimeType *>{}(key.owner) + 0x9e3779b9 + (result << 6) + (result >> 2);
            result ^= std::hash<const ScalarRuntimeType *>{}(key.key) + 0x9e3779b9 + (result << 6) + (result >> 2);
            result ^= std::hash<const ScalarRuntimeType *>{}(key.mapped) + 0x9e3779b9 + (result << 6) + (result >> 2);
            return result;
        }
    };

    struct MutableSetKey {
        const ScalarType *type;
        const ScalarRuntimeType *owner;
        const ScalarRuntimeType *item;

        bool operator==(const MutableSetKey &) const = default;
    };

    struct MutableSetKeyHash {
        std::size_t operator()(const MutableSetKey &key) const noexcept {
            auto result = std::hash<const ScalarType *>{}(key.type);
            result ^= std::hash<const ScalarRuntimeType *>{}(key.owner) + 0x9e3779b9 + (result << 6) + (result >> 2);
            result ^= std::hash<const ScalarRuntimeType *>{}(key.item) + 0x9e3779b9 + (result << 6) + (result >> 2);
            return result;
        }
    };

    std::vector<const ScalarRuntimeType *> native;
    std::vector<ComposedRuntimeType> composed;
};

ScalarRuntimeTypes &scalar_runtime_types() {
    static auto value = util::static_storage<ScalarRuntimeTypes>{};
    return value.get();
}

void validate_runtime_interface(const ScalarRuntimeType &runtime_type) {
    auto valid = true;
    runtime_type.type().visit(
        [&](const HierarchicalScalarType *) {
            valid = dynamic_cast<const HierarchicalScalarRuntimeType *>(&runtime_type) != nullptr;
        },
        [&](const StructScalarType *) {
            valid = dynamic_cast<const StructScalarRuntimeType *>(&runtime_type) != nullptr;
        },
        [&](const TupleScalarType *) {
            valid = dynamic_cast<const ScalarTupleRuntimeType *>(&runtime_type) != nullptr;
        },
        [&](const ListScalarType *) { valid = dynamic_cast<const ScalarListRuntimeType *>(&runtime_type) != nullptr; },
        [&](const SetScalarType *) { valid = dynamic_cast<const ScalarSetRuntimeType *>(&runtime_type) != nullptr; },
        [&](const DictScalarType *) { valid = dynamic_cast<const ScalarDictRuntimeType *>(&runtime_type) != nullptr; },
        ddv::noop);
    if (!valid) {
        throw std::invalid_argument{"scalar runtime type does not implement its semantic type interface"};
    }
}

const ScalarRuntimeType *registered_native_runtime_type(ScalarRuntimeTypes &runtime_types, const ScalarType &type) {
    const auto found =
        std::ranges::find_if(runtime_types.native, [&](const auto *item) { return &item->type() == &type; });
    return found == runtime_types.native.end() ? nullptr : *found;
}

} // namespace

namespace details {

const ScalarRuntimeType &get_or_create_cpp_scalar_runtime_type(
    const std::type_info &declaration, const std::type_info &descriptor, ScalarRuntimeType &(*create)(),
    void (*initialize)(ScalarRuntimeType &)) {
    const auto key = ScalarRuntimeTypes::CppKey{declaration, descriptor};
    return RuntimeTypeRegistry::instance()
        .get_or_create_static<ScalarRuntimeType, ScalarRuntimeTypes::CppKey, ScalarRuntimeTypes::CppKeyHash>(
            key, [&]() -> ScalarRuntimeType & { return create(); },
            [&](ScalarRuntimeType &runtime_type) {
                register_scalar_runtime_type(runtime_type);
                initialize(runtime_type);
            });
}

class ScalarRuntimeTypeResolver {
  private:
    static ScalarRuntimeTypeResolver *&current_resolver() noexcept {
        static thread_local auto *current = static_cast<ScalarRuntimeTypeResolver *>(nullptr);
        return current;
    }

  public:
    enum class Mode : std::uint8_t { ordinary, default_runtime };

    ScalarRuntimeTypeResolver(ScalarRuntimeTypes &runtime_types, std::span<const ScalarRuntimeType *const> available,
                              Mode mode)
        : runtime_types_{runtime_types}, mode_{mode} {
        for (const auto *runtime_type : available) {
            if (runtime_type == nullptr) {
                continue;
            }

            const auto &type = runtime_type->type();
            const auto already_supplied = std::ranges::any_of(
                overrides_, [&](const auto &entry) { return entry.type == &type; });
            if (!already_supplied) {
                overrides_.push_back({&type, runtime_type});
            }
        }

        std::ranges::sort(overrides_, [](const auto &left, const auto &right) {
            return std::less<const ScalarType *>{}(left.type, right.type);
        });
    }

    const ScalarRuntimeType &resolve(const ScalarType &type) {
        auto *previous = current_resolver();
        current_resolver() = this;
        const auto restore_current = util::scope_exit{[&]() noexcept { current_resolver() = previous; }};

        const auto supplied = std::ranges::find_if(overrides_, [&](const auto &item) { return item.type == &type; });
        if (supplied != overrides_.end()) {
            validate_runtime_interface(*supplied->runtime_type);
            return *supplied->runtime_type;
        }

        if (const auto active = std::ranges::find_if(active_, [&](const auto &entry) { return entry.type == &type; });
            active != active_.end()) {
            return *active->runtime_type;
        }

        if (mode_ == Mode::default_runtime && !uses_generic_default_factory(type)) {
            return resolve_default_scalar_runtime_type(type);
        }

        if (!has_supplied_runtime_component(type)) {
            if (mode_ == Mode::ordinary) {
                if (const auto *native = registered_native_runtime_type(runtime_types_, type)) {
                    return *native;
                }
            }

            if (type.ScalarType::default_runtime_type_factory() != nullptr &&
                !uses_generic_default_factory(type)) {
                return resolve_default_scalar_runtime_type(type);
            }
        }

        const ScalarRuntimeType *result = nullptr;
        type.visit(
            [&](const HierarchicalScalarType *hierarchical) {
                result = &resolve_composed(*hierarchical);
            },
            [&](const TupleScalarType *tuple) { result = &resolve_composed(*tuple); },
            [&](const ListScalarType *list) { result = &resolve_composed(*list); },
            [&](const SetScalarType *set) { result = &resolve_composed(*set); },
            [&](const DictScalarType *dict) { result = &resolve_composed(*dict); },
            ddv::noop);
        if (result == nullptr) {
            throw std::logic_error{"resolved scalar type has no runtime type"};
        }
        return *result;
    }

    const ScalarListRuntimeType &resolve_composed(const ListScalarType &type, bool force_composed_root = false) {
        if (!type.is_resolved()) {
            throw std::invalid_argument{"an unresolved list scalar has no runtime type"};
        }
        return static_cast<const ScalarListRuntimeType &>(get_or_create_composed(
            type, [&] { return std::make_unique<details::SharedListRuntimeType>(type); },
            [&](ScalarRuntimeType &runtime_type) {
                auto &published = static_cast<details::SharedListRuntimeType &>(runtime_type);
                published.initialize_item_runtime_type(resolve(type.item_type()));
            },
            force_composed_root));
    }

    const ScalarSetRuntimeType &resolve_composed(const SetScalarType &type) {
        if (!type.is_resolved()) {
            throw std::invalid_argument{"an unresolved set scalar has no runtime type"};
        }
        return static_cast<const ScalarSetRuntimeType &>(get_or_create_composed(
            type, [&] { return std::make_unique<details::SharedSetRuntimeType>(type); },
            [&](ScalarRuntimeType &runtime_type) {
                auto &published = static_cast<details::SharedSetRuntimeType &>(runtime_type);
                published.initialize_item_runtime_type(resolve(type.item_type()));
            }));
    }

    const ScalarDictRuntimeType &resolve_composed(const DictScalarType &type) {
        if (!type.is_resolved()) {
            throw std::invalid_argument{"an unresolved dictionary scalar has no runtime type"};
        }
        return static_cast<const ScalarDictRuntimeType &>(get_or_create_composed(
            type, [&] { return std::make_unique<details::SharedDictRuntimeType>(type); },
            [&](ScalarRuntimeType &runtime_type) {
                auto &published = static_cast<details::SharedDictRuntimeType &>(runtime_type);
                const auto &key_runtime_type = resolve(type.key_type());
                const auto &mapped_runtime_type = resolve(type.mapped_type());
                published.initialize_runtime_types(key_runtime_type, mapped_runtime_type);
            }));
    }

    const HierarchicalScalarRuntimeType &resolve_composed(const HierarchicalScalarType &type,
                                                          bool force_composed_root = false) {
        if (!type.is_resolved()) {
            throw std::invalid_argument{"an unresolved hierarchical scalar has no runtime type"};
        }
        const auto &resolved = static_cast<const ResolvedHierarchicalScalarType &>(type);
        return static_cast<const HierarchicalScalarRuntimeType &>(get_or_create_composed(
            resolved, [&] { return make_composed_hierarchical_scalar_runtime_type(resolved); },
            [&](ScalarRuntimeType &runtime_type) {
                auto &published = static_cast<HierarchicalScalarRuntimeType &>(runtime_type);
                auto fields = std::vector<const ScalarRuntimeType *>{};
                fields.reserve(resolved.field_count());
                for (const auto &field : resolved.fields()) {
                    fields.push_back(&resolve(static_cast<const ScalarType &>(*field.type)));
                }
                initialize_composed_hierarchical_scalar_runtime_type(published, fields);
            },
            force_composed_root));
    }

    const ScalarTupleRuntimeType &resolve_composed(const TupleScalarType &type) {
        if (!type.is_resolved()) {
            throw std::invalid_argument{"an unresolved tuple scalar has no runtime type"};
        }
        return static_cast<const ScalarTupleRuntimeType &>(get_or_create_composed(
            type, [&] { return make_fixed_tuple_runtime_type(type); },
            [&](ScalarRuntimeType &runtime_type) {
                auto &published = static_cast<ScalarTupleRuntimeType &>(runtime_type);
                auto items = std::vector<const ScalarRuntimeType *>{};
                items.reserve(type.size());
                for (const auto *item_type : type.item_types()) {
                    items.push_back(&resolve(*item_type));
                }
                initialize_fixed_tuple_runtime_type(published, items);
            }));
    }

    template <typename Family>
    static const ScalarRuntimeType &resolve_default_composed(const ScalarType &type) {
        if (auto *current = current_resolver(); current != nullptr) {
            if (current->mode_ == Mode::default_runtime) {
                return current->resolve(type);
            }

            auto resolver = ScalarRuntimeTypeResolver{current->runtime_types_, {}, Mode::default_runtime};
            auto *previous = current_resolver();
            current_resolver() = &resolver;
            const auto restore_current = util::scope_exit{[&]() noexcept { current_resolver() = previous; }};
            if (const auto *active = current->active_runtime_type(type); active != nullptr) {
                auto visited = std::vector<const ScalarType *>{};
                if (current->same_default_selection(type, visited)) {
                    return *active;
                }
            }
            return resolver.resolve(type);
        }

        return RuntimeTypeRegistry::instance()
            .get_or_create_static<ScalarRuntimeType, ScalarRuntimeTypes::DefaultRuntimeKey,
                                  ScalarRuntimeTypes::DefaultRuntimeKeyHash>(
                ScalarRuntimeTypes::DefaultRuntimeKey{&type}, [&]() -> const ScalarRuntimeType & {
                    auto &runtime_types = scalar_runtime_types();
                    auto resolver = ScalarRuntimeTypeResolver{runtime_types, {}, Mode::default_runtime};
                    return resolver.resolve(type);
                });
    }

    template <typename Family>
    static const ScalarRuntimeType &resolve_composed_default_root(const ScalarType &type) {
        if (uses_generic_default_factory(type)) {
            return resolve_default_scalar_runtime_type(type);
        }

        if (auto *current = current_resolver(); current != nullptr) {
            if (current->mode_ == Mode::default_runtime) {
                if (const auto *active = current->active_runtime_type(type);
                    active != nullptr && current->is_composed_runtime(type, *active)) {
                    return *active;
                }
                return current->resolve_composed(static_cast<const Family &>(type), true);
            }

            auto resolver = ScalarRuntimeTypeResolver{current->runtime_types_, {}, Mode::default_runtime};
            auto *previous = current_resolver();
            current_resolver() = &resolver;
            const auto restore_current = util::scope_exit{[&]() noexcept { current_resolver() = previous; }};
            if (const auto *active = current->active_runtime_type(type);
                active != nullptr && current->is_composed_runtime(type, *active)) {
                auto visited = std::vector<const ScalarType *>{};
                if (current->same_default_selection(type, visited)) {
                    return *active;
                }
            }
            return resolver.resolve_composed(static_cast<const Family &>(type), true);
        }

        auto &runtime_types = scalar_runtime_types();
        auto resolver = ScalarRuntimeTypeResolver{runtime_types, {}, Mode::default_runtime};
        return resolver.resolve_composed(static_cast<const Family &>(type), true);
    }

  private:
    struct ActiveRuntimeType {
        const ScalarType *type;
        const ScalarRuntimeType *runtime_type;
    };

    const ScalarRuntimeType *active_runtime_type(const ScalarType &type) const noexcept {
        const auto found = std::ranges::find_if(active_, [&](const auto &entry) { return entry.type == &type; });
        return found == active_.end() ? nullptr : found->runtime_type;
    }

    bool same_default_selection(const ScalarType &type, std::vector<const ScalarType *> &visited) const {
        if (std::ranges::find(visited, &type) != visited.end()) {
            return true;
        }
        visited.push_back(&type);
        const auto remove_visited = util::scope_exit{[&]() noexcept { visited.pop_back(); }};

        const auto supplied = std::ranges::find_if(overrides_, [&](const auto &entry) { return entry.type == &type; });
        if (supplied != overrides_.end()) {
            auto *default_resolver = current_resolver();
            return default_resolver != nullptr && supplied->runtime_type == &default_resolver->resolve(type);
        }

        const ScalarRuntimeType *ordinary_runtime_type = nullptr;
        auto ordinary_composed = has_supplied_runtime_component(type);
        if (!ordinary_composed) {
            ordinary_runtime_type = registered_native_runtime_type(runtime_types_, type);
            if (ordinary_runtime_type == nullptr) {
                const auto factory = type.ScalarType::default_runtime_type_factory();
                if (factory != nullptr && !uses_generic_default_factory(type)) {
                    ordinary_runtime_type = &factory(type);
                } else {
                    ordinary_composed = true;
                }
            }
        }

        const ScalarRuntimeType *default_runtime_type = nullptr;
        auto default_composed = uses_generic_default_factory(type);
        if (!default_composed) {
            const auto factory = type.default_runtime_type_factory();
            if (factory != nullptr) {
                default_runtime_type = &factory(type);
            } else {
                return false;
            }
        }

        if (ordinary_runtime_type != nullptr && default_composed &&
            is_initialized_composed_runtime(type, *ordinary_runtime_type)) {
            auto visited_pairs = std::vector<std::pair<const ScalarType *, const ScalarRuntimeType *>>{};
            auto *default_resolver = current_resolver();
            return default_resolver != nullptr &&
                   default_resolver->matches_requested(type, *ordinary_runtime_type, visited_pairs);
        }

        if (ordinary_runtime_type != nullptr || default_runtime_type != nullptr) {
            return ordinary_runtime_type != nullptr && ordinary_runtime_type == default_runtime_type;
        }
        if (!ordinary_composed || !default_composed) {
            return false;
        }

        auto matches = false;
        type.visit(
            [&](const HierarchicalScalarType *hierarchical) {
                if (!hierarchical->is_resolved()) {
                    return;
                }
                const auto &resolved = static_cast<const ResolvedHierarchicalScalarType &>(*hierarchical);
                matches = std::ranges::all_of(resolved.fields(), [&](const auto &field) {
                    return same_default_selection(static_cast<const ScalarType &>(*field.type), visited);
                });
            },
            [&](const TupleScalarType *tuple) {
                matches = std::ranges::all_of(tuple->item_types(), [&](const auto *item) {
                    return same_default_selection(*item, visited);
                });
            },
            [&](const ListScalarType *list) { matches = same_default_selection(list->item_type(), visited); },
            [&](const SetScalarType *set) { matches = same_default_selection(set->item_type(), visited); },
            [&](const DictScalarType *dict) {
                matches = same_default_selection(dict->key_type(), visited) &&
                          same_default_selection(dict->mapped_type(), visited);
            },
            ddv::noop);
        return matches;
    }

    static bool uses_generic_default_factory(const ScalarType &type) noexcept {
        const auto factory = type.default_runtime_type_factory();
        auto generic = false;
        type.visit(
            [&](const HierarchicalScalarType *) {
                generic = factory == &resolve_default_composed<HierarchicalScalarType>;
            },
            [&](const TupleScalarType *) { generic = factory == &resolve_default_composed<TupleScalarType>; },
            [&](const ListScalarType *) { generic = factory == &resolve_default_composed<ListScalarType>; },
            [&](const SetScalarType *) { generic = factory == &resolve_default_composed<SetScalarType>; },
            [&](const DictScalarType *) { generic = factory == &resolve_default_composed<DictScalarType>; }, ddv::noop);
        return generic;
    }

    bool has_supplied_runtime_component(const ScalarType &type) const {
        if (overrides_.empty()) {
            return false;
        }
        auto visited = std::vector<const ScalarType *>{};
        return has_supplied_runtime_component(type, visited);
    }

    bool has_supplied_runtime_component(const ScalarType &type, std::vector<const ScalarType *> &visited) const {
        if (std::ranges::any_of(overrides_, [&](const auto &item) { return item.type == &type; })) {
            return true;
        }
        if (std::ranges::find(visited, &type) != visited.end()) {
            return false;
        }
        visited.push_back(&type);

        auto result = false;
        type.visit(
            [&](const HierarchicalScalarType *hierarchical) {
                if (hierarchical->is_resolved()) {
                    const auto &resolved = static_cast<const ResolvedHierarchicalScalarType &>(*hierarchical);
                    result = std::ranges::any_of(resolved.fields(), [&](const auto &field) {
                        return has_supplied_runtime_component(static_cast<const ScalarType &>(*field.type), visited);
                    });
                }
            },
            [&](const TupleScalarType *tuple) {
                result = std::ranges::any_of(tuple->item_types(), [&](const auto *item) {
                    return has_supplied_runtime_component(*item, visited);
                });
            },
            [&](const ListScalarType *list) { result = has_supplied_runtime_component(list->item_type(), visited); },
            [&](const SetScalarType *set) { result = has_supplied_runtime_component(set->item_type(), visited); },
            [&](const DictScalarType *dict) {
                result = has_supplied_runtime_component(dict->key_type(), visited) ||
                         has_supplied_runtime_component(dict->mapped_type(), visited);
            },
            ddv::noop);

        visited.pop_back();
        return result;
    }

    template <typename Factory, typename Initialize>
    const ScalarRuntimeType &get_or_create_composed(const ScalarType &type, Factory &&factory,
                                                    Initialize &&initialize, bool force_composed_root = false) {
        const auto hash = std::hash<const ScalarType *>{}(&type);
        return RuntimeTypeRegistry::instance()
            .get_or_create_with<ScalarRuntimeType, ScalarRuntimeTypes::ComposedKey,
                                ScalarRuntimeTypes::ComposedKeyHash>(
                hash,
                [&](const ScalarRuntimeTypes::ComposedKey &key) {
                    if (key.type != &type || !is_initialized_composed_runtime(type, *key.runtime_type)) {
                        return false;
                    }

                    auto visited = std::vector<std::pair<const ScalarType *, const ScalarRuntimeType *>>{};
                    return matches_requested(type, *key.runtime_type, visited, force_composed_root);
                },
                [&](const ScalarRuntimeType &runtime_type) {
                    return ScalarRuntimeTypes::ComposedKey{&type, &runtime_type};
                },
                std::forward<Factory>(factory),
                [&](ScalarRuntimeType &runtime_type) {
                    runtime_types_.composed.push_back({&type, &runtime_type, false});
                    active_.push_back({&type, &runtime_type});
                    const auto remove_active = util::scope_exit{[&]() noexcept { active_.pop_back(); }};
                    std::invoke(std::forward<Initialize>(initialize), runtime_type);
                    mark_initialized(runtime_type);
                });
    }

    bool matches_requested(const ScalarType &type, const ScalarRuntimeType &runtime_type,
                           std::vector<std::pair<const ScalarType *, const ScalarRuntimeType *>> &visited,
                           bool force_composed_root = false) const {
        const auto supplied = std::ranges::find_if(overrides_, [&](const auto &entry) { return entry.type == &type; });
        if (supplied != overrides_.end()) {
            validate_runtime_interface(runtime_type);
            return supplied->runtime_type == &runtime_type;
        }
        if (&runtime_type.type() != &type) {
            return false;
        }

        const auto pair = std::pair{&type, &runtime_type};
        if (std::ranges::find(visited, pair) != visited.end()) {
            return true;
        }
        visited.push_back(pair);
        const auto remove_visited = util::scope_exit{[&]() noexcept { visited.pop_back(); }};

        const auto has_supplied_component = has_supplied_runtime_component(type);

        if (!has_supplied_component) {
            if (mode_ == Mode::ordinary) {
                if (const auto *native = registered_native_runtime_type(runtime_types_, type)) {
                    return native == &runtime_type;
                }
            }

            const auto factory = type.ScalarType::default_runtime_type_factory();
            if (factory != nullptr && !uses_generic_default_factory(type) && !force_composed_root) {
                return &factory(type) == &runtime_type;
            }
        }

        if (!is_composed_runtime(type, runtime_type)) {
            return false;
        }

        auto matches = false;
        type.visit(
            [&](const HierarchicalScalarType *hierarchical) {
                if (!hierarchical->is_resolved()) {
                    return;
                }
                const auto &candidate = static_cast<const HierarchicalScalarRuntimeType &>(runtime_type);
                const auto &resolved = static_cast<const ResolvedHierarchicalScalarType &>(*hierarchical);
                matches = true;
                for (auto index = std::size_t{}; index < resolved.field_count(); ++index) {
                    matches &= matches_requested(static_cast<const ScalarType &>(*resolved.field(index).type),
                                                 candidate.field_runtime_type(index), visited);
                }
            },
            [&](const TupleScalarType *tuple) {
                const auto &candidate = static_cast<const ScalarTupleRuntimeType &>(runtime_type);
                matches = tuple->size() == candidate.type().size();
                for (auto index = std::size_t{}; matches && index < tuple->size(); ++index) {
                    matches &= matches_requested(*tuple->item_types()[index], candidate.item_runtime_type(index),
                                                 visited);
                }
            },
            [&](const ListScalarType *list) {
                const auto &candidate = static_cast<const ScalarListRuntimeType &>(runtime_type);
                matches = matches_requested(list->item_type(), candidate.item_runtime_type(), visited);
            },
            [&](const SetScalarType *set) {
                const auto &candidate = static_cast<const ScalarSetRuntimeType &>(runtime_type);
                matches = matches_requested(set->item_type(), candidate.item_runtime_type(), visited);
            },
            [&](const DictScalarType *dict) {
                const auto &candidate = static_cast<const ScalarDictRuntimeType &>(runtime_type);
                matches = matches_requested(dict->key_type(), candidate.key_runtime_type(), visited) &&
                          matches_requested(dict->mapped_type(), candidate.mapped_runtime_type(), visited);
            },
            ddv::noop);
        return matches;
    }

    bool is_composed_runtime(const ScalarType &type, const ScalarRuntimeType &runtime_type) const noexcept {
        return std::ranges::any_of(runtime_types_.composed, [&](const auto &entry) {
            return entry.type == &type && entry.runtime_type == &runtime_type;
        });
    }

    bool is_initialized_composed_runtime(const ScalarType &type,
                                         const ScalarRuntimeType &runtime_type) const noexcept {
        return std::ranges::any_of(runtime_types_.composed, [&](const auto &entry) {
            return entry.initialized && entry.type == &type && entry.runtime_type == &runtime_type;
        });
    }

    void mark_initialized(const ScalarRuntimeType &runtime_type) {
        const auto found = std::ranges::find_if(runtime_types_.composed, [&](const auto &entry) {
            return entry.runtime_type == &runtime_type;
        });
        assert(found != runtime_types_.composed.end());
        found->initialized = true;
    }

    ScalarRuntimeTypes &runtime_types_;
    Mode mode_;
    std::vector<ScalarRuntimeTypes::Override> overrides_;
    std::vector<ActiveRuntimeType> active_;
};

} // namespace details

ScalarType::RuntimeTypeFactory ListScalarType::default_runtime_type_factory() const noexcept {
    if (const auto factory = ScalarType::default_runtime_type_factory()) {
        return factory;
    }
    return &details::ScalarRuntimeTypeResolver::resolve_default_composed<ListScalarType>;
}

ScalarType::RuntimeTypeFactory SetScalarType::default_runtime_type_factory() const noexcept {
    if (const auto factory = ScalarType::default_runtime_type_factory()) {
        return factory;
    }
    return &details::ScalarRuntimeTypeResolver::resolve_default_composed<SetScalarType>;
}

ScalarType::RuntimeTypeFactory DictScalarType::default_runtime_type_factory() const noexcept {
    if (const auto factory = ScalarType::default_runtime_type_factory()) {
        return factory;
    }
    return &details::ScalarRuntimeTypeResolver::resolve_default_composed<DictScalarType>;
}

ScalarType::RuntimeTypeFactory TupleScalarType::default_runtime_type_factory() const noexcept {
    if (const auto factory = ScalarType::default_runtime_type_factory()) {
        return factory;
    }
    return &details::ScalarRuntimeTypeResolver::resolve_default_composed<TupleScalarType>;
}

ScalarType::RuntimeTypeFactory HierarchicalScalarType::default_runtime_type_factory() const noexcept {
    if (const auto factory = ScalarType::default_runtime_type_factory()) {
        return factory;
    }
    return &details::ScalarRuntimeTypeResolver::resolve_default_composed<HierarchicalScalarType>;
}

bool ScalarRuntimeType::equals(const void *value, const details::ScalarData &other) const {
    return &type() == &other.type() && equals_same_type(value, other);
}

namespace details {

void release_scalar_value(const ScalarData &value) noexcept {
    if (value.empty()) {
        return;
    }

    const auto mode = value.mode();
    if (mode == ScalarDataMode::stored_view || mode == ScalarDataMode::source_view ||
        mode == ScalarDataMode::inline_value || mode == ScalarDataMode::shared_view) {
        return;
    }

    if (mode == ScalarDataMode::shared_value) {
        value.runtime_type().release_shared(value.data_word());
        return;
    }

    const auto &runtime_type = value.runtime_type();
    const auto value_offset = allocation_value_offset(runtime_type, mode);
    auto *allocation = reinterpret_cast<std::byte *>(value.data_word()) - value_offset;
    auto memory = allocator{};
    if (mode == ScalarDataMode::owned_explicit_allocator) {
        memory = reinterpret_cast<const ScalarValueAllocator *>(allocation)->memory;
    } else if (mode == ScalarDataMode::owned_context_allocator) {
#ifndef NDEBUG
        check_context_scalar_deallocation(reinterpret_cast<const void *>(value.data_word()));
#endif
        const auto *owner = current_scalar_allocation_owner();
        assert(owner != nullptr);
        memory = owner->memory;
    }

    runtime_type.destroy(reinterpret_cast<void *>(value.data_word()), memory);
    memory.deallocate_bytes(allocation, value_offset + runtime_type.size(), allocation_alignment(runtime_type, mode));
}

const HierarchicalScalarRuntimeType &
resolve_composed_hierarchical_scalar_runtime_type(const ResolvedHierarchicalScalarType &type) {
    return static_cast<const HierarchicalScalarRuntimeType &>(
        ScalarRuntimeTypeResolver::resolve_composed_default_root<HierarchicalScalarType>(type));
}

const ScalarListRuntimeType &resolve_composed_list_scalar_runtime_type(const ScalarType &scalar_type) {
    return static_cast<const ScalarListRuntimeType &>(
        ScalarRuntimeTypeResolver::resolve_composed_default_root<ListScalarType>(scalar_type));
}

const ScalarDictRuntimeType &resolve_mutable_dict_runtime_type(const ScalarType &scalar_type,
                                                               const ScalarRuntimeType &owner,
                                                               const ScalarRuntimeType &key,
                                                               const ScalarRuntimeType &mapped) {
    const auto cache_key = ScalarRuntimeTypes::MutableDictKey{&scalar_type, &owner, &key, &mapped};
    return RuntimeTypeRegistry::instance()
        .get_or_create<ComposedDictRuntimeType, ScalarRuntimeTypes::MutableDictKey,
                       ScalarRuntimeTypes::MutableDictKeyHash>(
            cache_key,
            [&] {
                return std::make_unique<ComposedDictRuntimeType>(static_cast<const DictScalarType &>(scalar_type),
                                                                &owner);
            },
            [&](ComposedDictRuntimeType &runtime_type) { runtime_type.initialize_runtime_types(key, mapped); });
}

const ScalarSetRuntimeType &resolve_mutable_set_runtime_type(const ScalarType &scalar_type,
                                                             const ScalarRuntimeType &owner,
                                                             const ScalarRuntimeType &item) {
    const auto cache_key = ScalarRuntimeTypes::MutableSetKey{&scalar_type, &owner, &item};
    return RuntimeTypeRegistry::instance()
        .get_or_create<ComposedSetRuntimeType, ScalarRuntimeTypes::MutableSetKey,
                       ScalarRuntimeTypes::MutableSetKeyHash>(
            cache_key,
            [&] {
                return std::make_unique<ComposedSetRuntimeType>(static_cast<const SetScalarType &>(scalar_type),
                                                               &owner);
            },
            [&](ComposedSetRuntimeType &runtime_type) { runtime_type.initialize_item_runtime_type(item); });
}

} // namespace details

void register_scalar_runtime_type(const ScalarRuntimeType &runtime_type) {
    validate_runtime_interface(runtime_type);

    auto &runtime_types = scalar_runtime_types();
    if (std::ranges::find(runtime_types.native, &runtime_type) == runtime_types.native.end()) {
        runtime_types.native.push_back(&runtime_type);
    }
}

const ScalarRuntimeType &resolve_scalar_runtime_type(const ScalarType &type,
                                                     std::span<const ScalarRuntimeType *const> available) {
    auto &runtime_types = scalar_runtime_types();
    auto resolver = details::ScalarRuntimeTypeResolver{
        runtime_types, available, details::ScalarRuntimeTypeResolver::Mode::ordinary};
    return resolver.resolve(type);
}

const ScalarRuntimeType &resolve_default_scalar_runtime_type(const ScalarType &type) {
    const auto factory = type.default_runtime_type_factory();
    if (factory == nullptr) {
        throw std::invalid_argument{"scalar type has no default runtime type"};
    }

    const auto &runtime_type = factory(type);
    if (&runtime_type.type() != &type) {
        throw std::invalid_argument{"default scalar runtime type does not match its semantic type"};
    }
    validate_runtime_interface(runtime_type);
    return runtime_type;
}

} // namespace hg
