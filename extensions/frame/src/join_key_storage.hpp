#pragma once

#include <hg/frame/frame.hpp>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>

namespace hg::frame::details {

struct JoinKeyColumnStorage {
    void *values{};
    util::index<> valid;
    std::size_t column{};
    std::size_t (*hash_value)(const JoinKeyColumnStorage &, row_id_t){};
    KeyValue (*key_value)(const JoinKeyColumnStorage &, row_id_t){};
    bool (*equals)(const JoinKeyColumnStorage &, row_id_t, const JoinKeyColumnStorage &, row_id_t){};
    void (*compare_native_batch)(const JoinKeyColumnStorage &, std::span<const row_id_t>,
                                 std::span<const row_id_t>, const void *, std::span<std::uint8_t>){};
    void (*set_native_batch)(JoinKeyColumnStorage &, std::span<const row_id_t>, std::span<const row_id_t>,
                             const void *, allocator &){};
    void (*hash_batch)(const JoinKeyColumnStorage &, std::span<const row_id_t>, std::span<std::size_t>){};
    void (*clear_value)(JoinKeyColumnStorage &, row_id_t, allocator &) noexcept{};
    void (*release_values)(JoinKeyColumnStorage &, allocator &) noexcept{};
    void (*destroy_values)(JoinKeyColumnStorage &, allocator &) noexcept{};

    bool contains(row_id_t position) const noexcept { return valid.contains(position); }

    void compare_native(std::span<const row_id_t> positions, std::span<const row_id_t> slots,
                        const void *native, std::span<std::uint8_t> equal) const {
        assert(positions.size() == slots.size() && positions.size() == equal.size());
        compare_native_batch(*this, positions, slots, native, equal);
    }

    void set_native(std::span<const row_id_t> positions, std::span<const row_id_t> slots,
                    const void *native, allocator &memory) {
        assert(positions.size() == slots.size());
        set_native_batch(*this, positions, slots, native, memory);
    }

    void accumulate_hashes(std::span<const row_id_t> positions, std::span<std::size_t> hashes) const {
        assert(positions.size() == hashes.size());
        hash_batch(*this, positions, hashes);
    }

    std::size_t value_hash(row_id_t position) const {
        return contains(position) ? hash_value(*this, position) : std::size_t{0x9e3779b9};
    }

    bool value_equals(row_id_t position, const JoinKeyColumnStorage &other, row_id_t other_position) const {
        const auto left_valid = contains(position);
        if (left_valid != other.contains(other_position))
            return false;
        return !left_valid || equals(*this, position, other, other_position);
    }

    void erase(row_id_t position, allocator &memory) noexcept {
        if (!valid.reset(position))
            return;
        clear_value(*this, position, memory);
    }

    void release(allocator &memory) noexcept {
        release_values(*this, memory);
        valid.release(memory.memory_resource());
        destroy_values(*this, memory);
        values = nullptr;
    }
};

template <cell_type Cell> void configure_join_key_column(JoinKeyColumnStorage &column, std::size_t source_column,
                                                          allocator &memory) {
    using Traits = scalar_storage_traits<Cell>;
    using Stored = cell_stored_t<Cell>;
    using Storage = ColumnValueStorage<Cell>;
    column.column = source_column;
    auto *values = memory.new_object<Storage>();
    column.values = values;
    column.hash_value = [](const JoinKeyColumnStorage &self, row_id_t position) {
        return Traits::hash(static_cast<const Storage *>(self.values)->value(position));
    };
    column.key_value = [](const JoinKeyColumnStorage &self, row_id_t position) -> KeyValue {
        if (!self.contains(position))
            return {};
        const auto &stored = *static_cast<const Storage *>(self.values);
        if constexpr (std::same_as<Cell, string>)
            return ScalarValue<string>{Scalar<string>::from(stored.stored(position))};
        else
            return stored.value(position);
    };
    column.equals = [](const JoinKeyColumnStorage &left, row_id_t left_position,
                       const JoinKeyColumnStorage &right, row_id_t right_position) {
        return Traits::equals(static_cast<const Storage *>(left.values)->value(left_position),
                              static_cast<const Storage *>(right.values)->value(right_position));
    };
    column.hash_batch = [](const JoinKeyColumnStorage &self, std::span<const row_id_t> positions,
                           std::span<std::size_t> hashes) {
        assert(positions.size() == hashes.size());
        const auto &stored_values = *static_cast<const Storage *>(self.values);
        for (auto index = std::size_t{}; index != positions.size(); ++index) {
            const auto position = positions[index];
            const auto value_hash = self.contains(position) ? Traits::hash(stored_values.value(position))
                                                            : std::size_t{0x9e3779b9};
            hashes[index] ^= value_hash + std::size_t{0x9e3779b9} + (hashes[index] << 6) + (hashes[index] >> 2);
        }
    };
    column.compare_native_batch = [](const JoinKeyColumnStorage &self, std::span<const row_id_t> positions,
                                     std::span<const row_id_t> slots, const void *native,
                                     std::span<std::uint8_t> equal) {
        assert(positions.size() == slots.size() && positions.size() == equal.size());
        const auto values = static_cast<const NativeColumnData<Cell> *>(native)->accessor();
        const auto &stored_values = *static_cast<const Storage *>(self.values);
        for (auto index = std::size_t{}; index != positions.size(); ++index) {
            const auto valid = values.is_valid(slots[index]);
            if (valid != self.contains(positions[index]) ||
                (valid && !Traits::equals(stored_values.value(positions[index]), values.value(slots[index]))))
                equal[index] = 0;
        }
    };
    column.set_native_batch = [](JoinKeyColumnStorage &self, std::span<const row_id_t> positions,
                                 std::span<const row_id_t> slots, const void *native, allocator &owner) {
        assert(positions.size() == slots.size());
        const auto values = static_cast<const NativeColumnData<Cell> *>(native)->accessor();
        auto &stored_values = *static_cast<Storage *>(self.values);
        for (auto index = std::size_t{}; index != positions.size(); ++index) {
            if (!values.is_valid(slots[index]))
                continue;

            struct Source {
                typename NativeColumnData<Cell>::const_accessor values;
                row_id_t slot;

                void construct_at(Stored *destination, std::size_t, allocator &memory) const {
                    values.construct_at(destination, slot, memory);
                }
            } source_value{values, slots[index]};

            stored_values.set_from(positions[index], source_value, 0, owner);
            try {
                const auto inserted = self.valid.set(positions[index], owner.memory_resource());
                assert(inserted);
            } catch (...) {
                stored_values.clear(positions[index], owner);
                throw;
            }
        }
    };
    column.clear_value = [](JoinKeyColumnStorage &self, row_id_t position, allocator &owner) noexcept {
        static_cast<Storage *>(self.values)->clear(position, owner);
    };
    column.release_values = [](JoinKeyColumnStorage &self, allocator &owner) noexcept {
        static_cast<Storage *>(self.values)->release(self.valid, owner);
    };
    column.destroy_values = [](JoinKeyColumnStorage &self, allocator &owner) noexcept {
        owner.delete_object(static_cast<Storage *>(self.values));
    };
}

} // namespace hg::frame::details
