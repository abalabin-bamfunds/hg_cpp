#include <hg/scalar/set/details/shared_runtime_type.hpp>
#include <hg/scalar/data.hpp>
#include <hg/util/scope_exit.hpp>

#include <cassert>
#include <stdexcept>
#include <type_traits>

namespace hg::details {

SharedSetStorage::SharedSetStorage(ScalarAllocationPool &allocation_pool) noexcept
    : allocation_owner{&allocation_pool} {
    allocation_pool.retain();
}

SharedSetStorage::SharedSetStorage(std::pmr::memory_resource &memory) noexcept
    : allocation_owner{&memory} {}

static_assert(std::is_standard_layout_v<SharedSetStorage>);
static_assert(offsetof(SharedSetStorage, items) == 0);

SharedSetRuntimeType::SharedSetRuntimeType(const ScalarType &type)
    : ScalarSetRuntimeType{type, sizeof(SharedSetStorage *), alignof(SharedSetStorage *), true, true, true,
                           shared_handle_flag} {}

SharedSetRuntimeType::~SharedSetRuntimeType() = default;

void SharedSetRuntimeType::initialize_item_runtime_type(const ScalarRuntimeType &item) noexcept {
    ScalarSetRuntimeType::initialize_item_runtime_type(item);
    mutable_runtime_type_ = &resolve_mutable_set_runtime_type(type(), *this, item);
    set_storage_layout(sizeof(SharedSetStorage *), alignof(SharedSetStorage *), true, true, true);
}

const ScalarRuntimeType &SharedSetRuntimeType::runtime_type_for_copy(const ScalarData &) const {
    return *this;
}

const ScalarRuntimeType &SharedSetRuntimeType::runtime_type_for_mutation() const {
    assert(mutable_runtime_type_ != nullptr);
    return *mutable_runtime_type_;
}

void SharedSetRuntimeType::construct_initial_value(void *destination) const noexcept { store(destination, nullptr); }

void SharedSetRuntimeType::construct_from_value(void *, const void *, allocator &) const { std::terminate(); }

void SharedSetRuntimeType::do_construct_from_input(void *destination, const ScalarData &value,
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
    const auto &source_type = static_cast<const ScalarSetRuntimeType &>(value.runtime_type());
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
        const ScalarSetRuntimeType *runtime_type;
        scalar_set_storage *destination;
        allocator *memory;
    } copy{mutable_runtime_type_, &replacement->items, &stored_memory};
    source_type.for_each(value.data(), &copy, [](void *context, ScalarSetRuntimeType::Item item) {
        auto &copy = *static_cast<Copy *>(context);
        const ScalarData source{item.runtime_type, item.data};
        (void)copy.runtime_type->insert(copy.destination, source, *copy.memory);
    });
    store(destination, replacement);
    release_replacement.release();
}

void SharedSetRuntimeType::copy_construct(void *destination, const void *source, allocator &) const {
    auto *stored = storage(source);
    if (stored != nullptr) {
        stored->lifetime.retain();
    }
    store(destination, stored);
}

void SharedSetRuntimeType::do_assign_from_input(void *destination, const ScalarData &value) const {
    auto source = value;
    (void)assign_with(destination, {&source, &construct_scalar}, false);
}

bool SharedSetRuntimeType::assign_with(void *destination, ScalarConstruction construction, bool suppress_equal) const {
    auto memory = current_scalar_allocator();
    auto replacement = static_cast<SharedSetStorage *>(nullptr);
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

bool SharedSetRuntimeType::try_assign_from_owned(void *destination, void *source, allocator &,
                                                 allocator &) const noexcept {
    auto *previous = storage(destination);
    store(destination, storage(source));
    store(source, previous);
    return true;
}

std::size_t SharedSetRuntimeType::hash(ScalarDataMode mode, std::uintptr_t data) const {
    const auto *stored = storage(mode, data);
    return stored == nullptr ? 0 : mutable_runtime_type_->hash(&stored->items);
}

bool SharedSetRuntimeType::equals(ScalarDataMode mode, std::uintptr_t data, const ScalarData &other) const {
    if (&type() != &other.type()) {
        return false;
    }
    const auto *stored = storage(mode, data);
    if (stored == nullptr) {
        return static_cast<const ScalarSetRuntimeType &>(other.runtime_type()).item_count(other.data()) == 0;
    }
    return mutable_runtime_type_->equals(&stored->items, other);
}

std::size_t SharedSetRuntimeType::hash(const void *value) const {
    const auto *stored = storage(value);
    return stored == nullptr ? 0 : mutable_runtime_type_->hash(&stored->items);
}

bool SharedSetRuntimeType::equals(const void *value, const ScalarData &other) const {
    return equals(ScalarDataMode::stored_view, reinterpret_cast<std::uintptr_t>(value), other);
}

bool SharedSetRuntimeType::equals_same_type(const void *value, const ScalarData &other) const {
    return equals(value, other);
}

void SharedSetRuntimeType::destroy(void *value, allocator &) const noexcept {
    auto *stored = storage(value);
    store(value, nullptr);
    release(stored);
}

std::size_t SharedSetRuntimeType::item_count(const void *value) const noexcept {
    const auto *stored = storage(value);
    return stored == nullptr ? 0 : mutable_runtime_type_->item_count(&stored->items);
}

const void *SharedSetRuntimeType::view_storage(const ScalarData &value) const noexcept {
    if (value.mode() == ScalarDataMode::source_view) {
        const auto *storage = *static_cast<const scalar_set_storage *const *>(value.data());
        if (storage != nullptr) {
            return storage;
        }
        static const auto empty = scalar_set_storage{};
        return std::addressof(empty);
    }
    if (const auto *stored = storage(value)) {
        return std::addressof(stored->items);
    }
    static const auto empty = scalar_set_storage{};
    return std::addressof(empty);
}

ScalarData SharedSetRuntimeType::borrow_view(const void *value) const noexcept {
    const auto &items = *static_cast<const scalar_set_storage *>(value);
    if (items.empty()) {
        return ScalarData{*this, std::uintptr_t{}, ScalarDataMode::shared_view};
    }
    const auto *stored = reinterpret_cast<const SharedSetStorage *>(value);
    return ScalarData{*this, reinterpret_cast<std::uintptr_t>(stored), ScalarDataMode::shared_view};
}

SharedStorageView SharedSetRuntimeType::shared_storage(const ScalarData &value) const noexcept {
    auto *stored = storage(value);
    if (stored == nullptr) {
        return {};
    }
    return {stored, &stored->lifetime, this, reinterpret_cast<std::uintptr_t>(stored)};
}

bool SharedSetRuntimeType::contains(const void *value, const ScalarData &item) const {
    const auto *stored = storage(value);
    return stored != nullptr && mutable_runtime_type_->contains(&stored->items, item);
}

void SharedSetRuntimeType::for_each(const void *value, void *context, ItemFunction function) const {
    const auto *stored = storage(value);
    if (stored != nullptr) {
        mutable_runtime_type_->for_each(&stored->items, context, function);
    }
}

bool SharedSetRuntimeType::insert(void *value, const ScalarData &item, allocator &memory) const {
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
    return mutable_runtime_type_->insert(&stored->items, item, stored_memory);
}

bool SharedSetRuntimeType::insert_with(void *value, allocator &memory, ScalarConstruction construction) const {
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
    return mutable_runtime_type_->insert_with(&stored->items, stored_memory, construction);
}

bool SharedSetRuntimeType::erase(void *value, const ScalarData &item, allocator &memory) const {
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
    return mutable_runtime_type_->erase(&stored->items, item, stored_memory);
}

void SharedSetRuntimeType::clear(void *value, allocator &) const noexcept {
    auto *stored = storage(value);
    if (stored == nullptr) {
        return;
    }
    if (!stored->lifetime.is_unique()) {
        store(value, nullptr);
        release(stored);
        return;
    }
    auto stored_memory = stored->memory();
    const auto *owner = current_scalar_allocation_owner();
    const auto allocation_context = ScalarAllocationContext{
        stored_memory, stored->pool(), owner == nullptr ? nullptr : owner->graph,
        owner == nullptr ? std::size_t{} : owner->node_index};
    mutable_runtime_type_->clear(&stored->items, stored_memory);
}

const ScalarRuntimeType *SharedSetRuntimeType::retain_shared(const ScalarData &value,
                                                            std::uintptr_t &data) const noexcept {
    auto *stored = storage(value);
    if (stored != nullptr) {
        stored->lifetime.retain();
    }
    data = reinterpret_cast<std::uintptr_t>(stored);
    return this;
}

void SharedSetRuntimeType::release_shared(std::uintptr_t data) const noexcept {
    release(reinterpret_cast<SharedSetStorage *>(data));
}

ScalarData SharedSetRuntimeType::borrow_shared(const void *value) const noexcept {
    auto *stored = storage(value);
    return ScalarData{*this, reinterpret_cast<std::uintptr_t>(stored), ScalarDataMode::shared_view};
}

SharedSetStorage *SharedSetRuntimeType::storage(const void *value) noexcept {
    return *static_cast<SharedSetStorage *const *>(value);
}

SharedSetStorage *SharedSetRuntimeType::storage(const ScalarData &value) noexcept {
    if (value.mode() == ScalarDataMode::source_view) {
        const auto *items = *static_cast<const scalar_set_storage *const *>(value.data());
        return items == nullptr || items->empty()
                   ? nullptr
                   : const_cast<SharedSetStorage *>(reinterpret_cast<const SharedSetStorage *>(items));
    }
    if (value.mode() == ScalarDataMode::shared_view || value.mode() == ScalarDataMode::shared_value) {
        return reinterpret_cast<SharedSetStorage *>(value.data_word());
    }
    return storage(value.data());
}

const SharedSetStorage *SharedSetRuntimeType::storage(ScalarDataMode mode, std::uintptr_t data) noexcept {
    if (mode == ScalarDataMode::shared_view || mode == ScalarDataMode::shared_value) {
        return reinterpret_cast<const SharedSetStorage *>(data);
    }
    if (mode == ScalarDataMode::source_view) {
        const auto *items = *static_cast<const scalar_set_storage *const *>(reinterpret_cast<const void *>(data));
        return items == nullptr || items->empty() ? nullptr : reinterpret_cast<const SharedSetStorage *>(items);
    }
    return storage(reinterpret_cast<const void *>(data));
}

void SharedSetRuntimeType::store(void *value, SharedSetStorage *stored) noexcept {
    *static_cast<SharedSetStorage **>(value) = stored;
}

SharedSetStorage *SharedSetRuntimeType::make_storage(allocator &memory) const {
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
    auto *bytes = static_cast<std::byte *>(storage_memory.allocate_bytes(sizeof(SharedSetStorage),
                                                                         alignof(SharedSetStorage)));
    return pool == nullptr
               ? std::construct_at(reinterpret_cast<SharedSetStorage *>(bytes), storage_memory.memory_resource())
               : std::construct_at(reinterpret_cast<SharedSetStorage *>(bytes), *pool);
}

SharedSetStorage *SharedSetRuntimeType::make_unique(void *value, allocator &memory) const {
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
        const SharedSetRuntimeType *runtime_type;
        SharedSetStorage *destination;
    } copy{this, replacement};
    mutable_runtime_type_->for_each(&stored->items, &copy, [](void *context, ScalarSetRuntimeType::Item item) {
        auto &copy = *static_cast<Copy *>(context);
        const ScalarData source{item.runtime_type, item.data};
        auto memory = copy.destination->memory();
        (void)copy.runtime_type->mutable_runtime_type_->insert(
            &copy.destination->items, source, memory);
    });
    replace(value, replacement);
    release_replacement.release();
    return replacement;
}

void SharedSetRuntimeType::replace(void *value, SharedSetStorage *replacement) const noexcept {
    auto *previous = storage(value);
    store(value, replacement);
    release(previous);
}

void SharedSetRuntimeType::release(SharedSetStorage *stored) const noexcept {
    if (stored == nullptr || !stored->lifetime.release(stored)) {
        return;
    }
    auto memory = stored->memory();
    mutable_runtime_type_->destroy(&stored->items, memory);
    auto *pool = stored->pool();
    std::destroy_at(stored);
    memory.deallocate_bytes(stored, sizeof(SharedSetStorage), alignof(SharedSetStorage));
    if (pool != nullptr) {
        pool->release();
    }
}

void SharedSetRuntimeType::construct_scalar(void *context, const ScalarRuntimeType &runtime_type,
                                            void *destination, allocator &memory) {
    static_cast<const ScalarData *>(context)->copy_construct(destination, runtime_type, memory);
}

} // namespace hg::details
