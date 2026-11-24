#include <hg/scalar/dict/details/shared_runtime_type.hpp>
#include <hg/scalar/data.hpp>
#include <hg/util/scope_exit.hpp>

#include <cassert>
#include <stdexcept>
#include <type_traits>

namespace hg::details {

SharedDictStorage::SharedDictStorage(ScalarAllocationPool &allocation_pool) noexcept
    : allocation_owner{&allocation_pool} {
    allocation_pool.retain();
}

SharedDictStorage::SharedDictStorage(std::pmr::memory_resource &memory) noexcept
    : allocation_owner{&memory} {}

static_assert(std::is_standard_layout_v<SharedDictStorage>);
static_assert(offsetof(SharedDictStorage, items) == 0);

SharedDictRuntimeType::SharedDictRuntimeType(const ScalarType &type)
    : ScalarDictRuntimeType{type, sizeof(SharedDictStorage *), alignof(SharedDictStorage *), true, true, true,
                            shared_handle_flag} {}

SharedDictRuntimeType::~SharedDictRuntimeType() = default;

void SharedDictRuntimeType::initialize_runtime_types(const ScalarRuntimeType &key,
                                                     const ScalarRuntimeType &mapped) noexcept {
    ScalarDictRuntimeType::initialize_runtime_types(key, mapped);
    storage_runtime_type_ = &resolve_mutable_dict_runtime_type(type(), *this, key, mapped);
    const auto &mutable_mapped = mapped.runtime_type_for_mutation();
    mutable_runtime_type_ = &mutable_mapped == &mapped
                                ? storage_runtime_type_
                                : &resolve_mutable_dict_runtime_type(type(), *this, key, mutable_mapped);
    set_storage_layout(sizeof(SharedDictStorage *), alignof(SharedDictStorage *), true, true, true);
}

const ScalarRuntimeType &SharedDictRuntimeType::runtime_type_for_copy(const ScalarData &) const { return *this; }

const ScalarRuntimeType &SharedDictRuntimeType::runtime_type_for_mutation() const {
    assert(mutable_runtime_type_ != nullptr);
    return *mutable_runtime_type_;
}

void SharedDictRuntimeType::construct_initial_value(void *destination) const noexcept { store(destination, nullptr); }

void SharedDictRuntimeType::construct_from_value(void *, const void *, allocator &) const { std::terminate(); }

void SharedDictRuntimeType::do_construct_from_input(void *destination, const ScalarData &value,
                                                    allocator &memory) const {
    if (&value.runtime_type() == this) {
        auto *stored = storage(value);
        if (stored != nullptr) {
            stored->lifetime.retain();
        }
        store(destination, stored);
        return;
    }

    construct_initial_value(destination);
    const auto &source_type = static_cast<const ScalarDictRuntimeType &>(value.runtime_type());
    if (source_type.item_count(value.data()) == 0) {
        return;
    }

    auto *replacement = make_storage(memory);
    auto release_replacement = util::scope_exit{[&]() noexcept { release(replacement); }};
    auto stored_memory = replacement->memory();
    const auto *owner = current_scalar_allocation_owner();
    const auto allocation_context = ScalarAllocationContext{
        stored_memory, replacement->pool(), owner == nullptr ? nullptr : owner->graph,
        owner == nullptr ? std::size_t{} : owner->node_index};
    struct Copy {
        const ScalarDictRuntimeType *runtime_type;
        scalar_dict_storage *destination;
        allocator *memory;
    } copy{storage_runtime_type_, &replacement->items, &stored_memory};
    source_type.for_each(value.data(), &copy, [](void *context, ScalarDictRuntimeType::Entry entry) {
        auto &copy = *static_cast<Copy *>(context);
        const ScalarData key{entry.key.runtime_type, entry.key.data};
        const ScalarData mapped{entry.value.runtime_type, entry.value.data};
        copy.runtime_type->insert_or_assign(copy.destination, key, mapped, *copy.memory);
    });
    store(destination, replacement);
    release_replacement.release();
}

void SharedDictRuntimeType::copy_construct(void *destination, const void *source, allocator &) const {
    auto *stored = storage(source);
    if (stored != nullptr) {
        stored->lifetime.retain();
    }
    store(destination, stored);
}

void SharedDictRuntimeType::do_assign_from_input(void *destination, const ScalarData &value) const {
    auto source = value;
    (void)assign_with(destination, {&source, &construct_scalar}, false);
}

bool SharedDictRuntimeType::assign_with(void *destination, ScalarConstruction construction, bool suppress_equal) const {
    auto memory = current_scalar_allocator();
    auto replacement = static_cast<SharedDictStorage *>(nullptr);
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

bool SharedDictRuntimeType::try_assign_from_owned(void *destination, void *source, allocator &,
                                                  allocator &) const noexcept {
    auto *previous = storage(destination);
    store(destination, storage(source));
    store(source, previous);
    return true;
}

std::size_t SharedDictRuntimeType::hash(ScalarDataMode mode, std::uintptr_t data) const {
    const auto *stored = storage(mode, data);
    return stored == nullptr ? 0 : storage_runtime_type_->hash(&stored->items);
}

bool SharedDictRuntimeType::equals(ScalarDataMode mode, std::uintptr_t data, const ScalarData &other) const {
    if (&type() != &other.type()) {
        return false;
    }
    const auto *stored = storage(mode, data);
    if (stored == nullptr) {
        return static_cast<const ScalarDictRuntimeType &>(other.runtime_type()).item_count(other.data()) == 0;
    }
    return storage_runtime_type_->equals(&stored->items, other);
}

std::size_t SharedDictRuntimeType::hash(const void *value) const {
    const auto *stored = storage(value);
    return stored == nullptr ? 0 : storage_runtime_type_->hash(&stored->items);
}

bool SharedDictRuntimeType::equals(const void *value, const ScalarData &other) const {
    return equals(ScalarDataMode::stored_view, reinterpret_cast<std::uintptr_t>(value), other);
}

bool SharedDictRuntimeType::equals_same_type(const void *value, const ScalarData &other) const {
    return equals(value, other);
}

void SharedDictRuntimeType::destroy(void *value, allocator &) const noexcept {
    auto *stored = storage(value);
    store(value, nullptr);
    release(stored);
}

std::size_t SharedDictRuntimeType::item_count(const void *value) const noexcept {
    const auto *stored = storage(value);
    return stored == nullptr ? 0 : storage_runtime_type_->item_count(&stored->items);
}

const void *SharedDictRuntimeType::view_storage(const ScalarData &value) const noexcept {
    if (value.mode() == ScalarDataMode::source_view) {
        const auto *items = *static_cast<const scalar_dict_storage *const *>(value.data());
        if (items != nullptr) {
            return items;
        }
        static const auto empty = scalar_dict_storage{};
        return std::addressof(empty);
    }
    if (const auto *stored = storage(value)) {
        return std::addressof(stored->items);
    }
    static const auto empty = scalar_dict_storage{};
    return std::addressof(empty);
}

ScalarData SharedDictRuntimeType::borrow_view(const void *value) const noexcept {
    const auto &items = *static_cast<const scalar_dict_storage *>(value);
    if (items.empty()) {
        return ScalarData{*this, std::uintptr_t{}, ScalarDataMode::shared_view};
    }
    const auto *stored = reinterpret_cast<const SharedDictStorage *>(value);
    return ScalarData{*this, reinterpret_cast<std::uintptr_t>(stored), ScalarDataMode::shared_view};
}

SharedStorageView SharedDictRuntimeType::shared_storage(const ScalarData &value) const noexcept {
    auto *stored = storage(value);
    if (stored == nullptr) {
        return {};
    }
    return {stored, &stored->lifetime, this, reinterpret_cast<std::uintptr_t>(stored)};
}

bool SharedDictRuntimeType::contains(const void *value, const ScalarData &key) const {
    const auto *stored = storage(value);
    return stored != nullptr && storage_runtime_type_->contains(&stored->items, key);
}

ScalarDictRuntimeType::ConstItem SharedDictRuntimeType::at(const void *value, const ScalarData &key) const {
    const auto *stored = storage(value);
    if (stored == nullptr) {
        throw std::out_of_range{"dictionary key was not found"};
    }
    return storage_runtime_type_->at(&stored->items, key);
}

ScalarDictRuntimeType::Item SharedDictRuntimeType::at(void *value, const ScalarData &key) const {
    auto *stored = storage(value);
    if (stored == nullptr) {
        throw std::out_of_range{"dictionary key was not found"};
    }
    return storage_runtime_type_->at(&stored->items, key);
}

void SharedDictRuntimeType::for_each(const void *value, void *context, EntryFunction function) const {
    const auto *stored = storage(value);
    if (stored != nullptr) {
        storage_runtime_type_->for_each(&stored->items, context, function);
    }
}

std::optional<ScalarDictRuntimeType::ConstItem> SharedDictRuntimeType::find(const void *value,
                                                                            const ScalarData &key) const {
    const auto *stored = storage(value);
    return stored == nullptr ? std::nullopt : storage_runtime_type_->find(&stored->items, key);
}

std::unique_ptr<ScalarDictRuntimeType::Cursor> SharedDictRuntimeType::make_cursor(const void *value) const {
    static const auto empty = scalar_dict_storage{};
    const auto *stored = storage(value);
    return storage_runtime_type_->make_cursor(stored == nullptr ? &empty : &stored->items);
}

void SharedDictRuntimeType::insert_or_assign(void *value, const ScalarData &key, const ScalarData &mapped,
                                             allocator &memory) const {
    auto *previous = storage(value);
    if (previous != nullptr && !previous->lifetime.is_unique()) {
        previous->lifetime.retain();
    } else {
        previous = nullptr;
    }
    auto release_previous = util::scope_exit{[&]() noexcept { release(previous); }};

    auto *stored = make_unique(value, memory);
    auto stored_memory = stored->memory();
    const auto *owner = current_scalar_allocation_owner();
    const auto allocation_context = ScalarAllocationContext{
        stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
        owner == nullptr ? std::size_t{} : owner->node_index};
    storage_runtime_type_->insert_or_assign(&stored->items, key, mapped, stored_memory);
}

bool SharedDictRuntimeType::try_emplace_with(void *value, allocator &memory, ScalarConstruction key,
                                             ScalarConstruction mapped) const {
    auto *previous = storage(value);
    if (previous != nullptr && !previous->lifetime.is_unique()) {
        previous->lifetime.retain();
    } else {
        previous = nullptr;
    }
    auto release_previous = util::scope_exit{[&]() noexcept { release(previous); }};

    auto *stored = make_unique(value, memory);
    auto stored_memory = stored->memory();
    const auto *owner = current_scalar_allocation_owner();
    const auto allocation_context = ScalarAllocationContext{
        stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
        owner == nullptr ? std::size_t{} : owner->node_index};
    return storage_runtime_type_->try_emplace_with(&stored->items, stored_memory, key, mapped);
}

bool SharedDictRuntimeType::erase(void *value, const ScalarData &key, allocator &memory) const {
    auto *previous = storage(value);
    if (previous == nullptr) {
        return false;
    }
    if (!previous->lifetime.is_unique()) {
        previous->lifetime.retain();
    } else {
        previous = nullptr;
    }
    auto release_previous = util::scope_exit{[&]() noexcept { release(previous); }};

    auto *stored = make_unique(value, memory);
    auto stored_memory = stored->memory();
    const auto *owner = current_scalar_allocation_owner();
    const auto allocation_context = ScalarAllocationContext{
        stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
        owner == nullptr ? std::size_t{} : owner->node_index};
    return storage_runtime_type_->erase(&stored->items, key, stored_memory);
}

void SharedDictRuntimeType::clear(void *value, allocator &) const noexcept {
    auto *stored = storage(value);
    if (stored == nullptr) {
        return;
    }
    if (!stored->lifetime.is_unique()) {
        store(value, nullptr);
        release(stored);
        return;
    }
    auto memory = stored->memory();
    const auto *owner = current_scalar_allocation_owner();
    const auto allocation_context = ScalarAllocationContext{
        memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
        owner == nullptr ? std::size_t{} : owner->node_index};
    storage_runtime_type_->clear(&stored->items, memory);
}

const ScalarRuntimeType *SharedDictRuntimeType::retain_shared(const ScalarData &value,
                                                             std::uintptr_t &data) const noexcept {
    auto *stored = storage(value);
    if (stored != nullptr) {
        stored->lifetime.retain();
    }
    data = reinterpret_cast<std::uintptr_t>(stored);
    return this;
}

void SharedDictRuntimeType::release_shared(std::uintptr_t data) const noexcept {
    release(reinterpret_cast<SharedDictStorage *>(data));
}

ScalarData SharedDictRuntimeType::borrow_shared(const void *value) const noexcept {
    auto *stored = storage(value);
    return ScalarData{*this, reinterpret_cast<std::uintptr_t>(stored), ScalarDataMode::shared_view};
}

SharedDictStorage *SharedDictRuntimeType::storage(const void *value) noexcept {
    return *static_cast<SharedDictStorage *const *>(value);
}

SharedDictStorage *SharedDictRuntimeType::storage(const ScalarData &value) noexcept {
    if (value.mode() == ScalarDataMode::source_view) {
        const auto *items = *static_cast<const scalar_dict_storage *const *>(value.data());
        return items == nullptr || items->empty()
                   ? nullptr
                   : const_cast<SharedDictStorage *>(reinterpret_cast<const SharedDictStorage *>(items));
    }
    if (value.mode() == ScalarDataMode::shared_view || value.mode() == ScalarDataMode::shared_value) {
        return reinterpret_cast<SharedDictStorage *>(value.data_word());
    }
    return storage(value.data());
}

const SharedDictStorage *SharedDictRuntimeType::storage(ScalarDataMode mode, std::uintptr_t data) noexcept {
    if (mode == ScalarDataMode::shared_view || mode == ScalarDataMode::shared_value) {
        return reinterpret_cast<const SharedDictStorage *>(data);
    }
    if (mode == ScalarDataMode::source_view) {
        const auto *items = *static_cast<const scalar_dict_storage *const *>(reinterpret_cast<const void *>(data));
        return items == nullptr || items->empty() ? nullptr : reinterpret_cast<const SharedDictStorage *>(items);
    }
    return storage(reinterpret_cast<const void *>(data));
}

void SharedDictRuntimeType::store(void *value, SharedDictStorage *stored) noexcept {
    *static_cast<SharedDictStorage **>(value) = stored;
}

void SharedDictRuntimeType::construct_scalar(void *context, const ScalarRuntimeType &runtime_type,
                                             void *destination, allocator &memory) {
    static_cast<const ScalarData *>(context)->copy_construct(destination, runtime_type, memory);
}

SharedDictStorage *SharedDictRuntimeType::make_storage(allocator &memory) const {
    auto *pool = static_cast<ScalarAllocationPool *>(nullptr);
    auto storage_memory = memory;
    const auto *current = current_scalar_allocation_owner();
    if (current != nullptr && current->scalar_allocation_pool != nullptr) {
        const auto pool_memory = current->scalar_allocation_pool->memory();
        if (&memory.memory_resource() == &current->memory.memory_resource() ||
            &memory.memory_resource() == &pool_memory.memory_resource()) {
            pool = current->scalar_allocation_pool;
            storage_memory = pool_memory;
        }
    }
    auto *bytes = static_cast<std::byte *>(storage_memory.allocate_bytes(sizeof(SharedDictStorage),
                                                                         alignof(SharedDictStorage)));
    return pool == nullptr
               ? std::construct_at(reinterpret_cast<SharedDictStorage *>(bytes), storage_memory.memory_resource())
               : std::construct_at(reinterpret_cast<SharedDictStorage *>(bytes), *pool);
}

SharedDictStorage *SharedDictRuntimeType::make_unique(void *value, allocator &memory) const {
    auto *stored = storage(value);
    if (stored == nullptr) {
        stored = make_storage(memory);
        store(value, stored);
        return stored;
    }
    if (stored->lifetime.is_unique()) {
        return stored;
    }

    auto stored_memory = stored->memory();
    const auto *owner = current_scalar_allocation_owner();
    const auto allocation_context = ScalarAllocationContext{
        stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
        owner == nullptr ? std::size_t{} : owner->node_index};
    auto *replacement = make_storage(stored_memory);
    auto release_replacement = util::scope_exit{[&]() noexcept { release(replacement); }};
    struct Copy {
        const SharedDictRuntimeType *runtime_type;
        SharedDictStorage *destination;
    } copy{this, replacement};
    storage_runtime_type_->for_each(&stored->items, &copy, [](void *context, ScalarDictRuntimeType::Entry entry) {
        auto &copy = *static_cast<Copy *>(context);
        const ScalarData key{entry.key.runtime_type, entry.key.data};
        const ScalarData mapped{entry.value.runtime_type, entry.value.data};
        auto memory = copy.destination->memory();
        copy.runtime_type->storage_runtime_type_->insert_or_assign(&copy.destination->items, key, mapped, memory);
    });
    replace(value, replacement);
    release_replacement.release();
    return replacement;
}

void SharedDictRuntimeType::replace(void *value, SharedDictStorage *replacement) const noexcept {
    auto *previous = storage(value);
    store(value, replacement);
    release(previous);
}

void SharedDictRuntimeType::release(SharedDictStorage *stored) const noexcept {
    if (stored == nullptr || !stored->lifetime.release(stored)) {
        return;
    }
    auto memory = stored->memory();
    storage_runtime_type_->destroy(&stored->items, memory);
    auto *pool = stored->pool();
    std::destroy_at(stored);
    memory.deallocate_bytes(stored, sizeof(SharedDictStorage), alignof(SharedDictStorage));
    if (pool != nullptr) {
        pool->release();
    }
}

} // namespace hg::details
