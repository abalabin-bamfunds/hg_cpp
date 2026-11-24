#include <catch2/catch_test_macros.hpp>

#include <hg/frame/frame.hpp>

#include <array>
#include <chrono>
#include <memory_resource>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
using namespace hg;
using namespace hg::frame;

std::string_view read_string_view(const void *context, std::size_t position) noexcept {
    return (*static_cast<const std::array<std::string_view, 3> *>(context))[position];
}

class OneShotFailureResource final : public std::pmr::memory_resource {
  public:
    void fail_after(std::size_t successful_allocations) noexcept {
        remaining_ = successful_allocations;
        failed_ = false;
    }
    void allow_allocations() noexcept { remaining_.reset(); }
    bool failed() const noexcept { return failed_; }

  private:
    void *do_allocate(std::size_t size, std::size_t alignment) override {
        if (remaining_) {
            if (*remaining_ == 0) {
                remaining_.reset();
                failed_ = true;
                throw std::bad_alloc{};
            }
            --*remaining_;
        }
        return std::pmr::new_delete_resource()->allocate(size, alignment);
    }
    void do_deallocate(void *pointer, std::size_t size, std::size_t alignment) override {
        std::pmr::new_delete_resource()->deallocate(pointer, size, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }

    std::optional<std::size_t> remaining_;
    bool failed_{};
};

class CountingResource final : public std::pmr::memory_resource {
  public:
    std::size_t allocations() const noexcept { return allocations_; }

  private:
    void *do_allocate(std::size_t size, std::size_t alignment) override {
        ++allocations_;
        return std::pmr::new_delete_resource()->allocate(size, alignment);
    }
    void do_deallocate(void *pointer, std::size_t size, std::size_t alignment) override {
        std::pmr::new_delete_resource()->deallocate(pointer, size, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }

    std::size_t allocations_{};
};

struct FailingI64Reader {
    std::array<i64, 3> values;
    std::size_t failure_position;

    bool is_valid(std::size_t) const noexcept { return true; }
    void construct_at(i64 *destination, std::size_t position, allocator &) const {
        if (position == failure_position)
            throw std::runtime_error{"test reader failure"};
        std::construct_at(destination, values[position]);
    }
    void assign_at(i64 &destination, std::size_t position, allocator &) const {
        if (position == failure_position)
            throw std::runtime_error{"test reader failure"};
        destination = values[position];
    }
};

TEST_CASE("native rows acquire and erase batches while preserving ID and slot lifetimes",
          "[feature:frame][storage:rows][operation:batch]") {
    auto resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{resource};
    auto rows = NativeRows{};

    auto ids = std::array<row_id_t, 3>{};
    auto slots = std::array<row_id_t, 3>{};
    rows.add_batch(ids, slots, EvaluationTime{}, memory);

    CHECK(ids == std::array<row_id_t, 3>{0, 1, 2});
    CHECK(slots == std::array<row_id_t, 3>{0, 1, 2});
    CHECK(rows.added().contains(0));
    CHECK(rows.added().contains(1));
    CHECK(rows.added().contains(2));
    for (auto position = std::size_t{}; position != ids.size(); ++position) {
        CHECK(rows.slot_of(ids[position]) == slots[position]);
        CHECK(rows.id_at_slot(slots[position]) == ids[position]);
    }

    const auto update_time = EvaluationTime{} + std::chrono::microseconds{1};
    rows.reset_changes(update_time);
    const auto removed_ids = std::array{ids[1]};
    const auto removed_slots = std::array{slots[1]};
    CHECK(rows.erase_batch(removed_ids, removed_slots, update_time, memory));
    CHECK_FALSE(rows.contains(ids[1]));
    CHECK(rows.removed().contains(ids[1]));

    auto next_ids = std::array<row_id_t, 2>{};
    auto next_slots = std::array<row_id_t, 2>{};
    rows.add_batch(next_ids, next_slots, update_time, memory);
    CHECK(next_ids == std::array<row_id_t, 2>{3, 4});
    CHECK(next_slots == std::array<row_id_t, 2>{1, 3});

    const auto following_time = update_time + std::chrono::microseconds{1};
    rows.reset_changes(following_time);
    auto recycled_id = std::array<row_id_t, 1>{};
    auto recycled_slot = std::array<row_id_t, 1>{};
    rows.add_batch(recycled_id, recycled_slot, following_time, memory);
    CHECK(recycled_id[0] == ids[1]);
    CHECK(recycled_slot[0] == 4);
    CHECK(rows.slot_of(recycled_id[0]) == recycled_slot[0]);

    rows.release(memory);
}

TEST_CASE("native row batch removal cancels rows added in the same cycle",
          "[feature:frame][storage:rows][operation:delta]") {
    auto resource = OneShotFailureResource{};
    auto memory = allocator{resource};
    auto rows = NativeRows{};

    auto ids = std::vector<row_id_t>(100);
    auto slots = std::vector<row_id_t>(100);
    rows.add_batch(ids, slots, EvaluationTime{}, memory);
    resource.fail_after(1);
    CHECK(rows.erase_batch(ids, slots, EvaluationTime{}, memory));
    CHECK(rows.size() == 0);
    CHECK(rows.added().empty());
    CHECK(rows.removed().empty());
    CHECK_FALSE(resource.failed());

    rows.release(memory);
}

TEST_CASE("native row batch keeps mixed old and same-cycle removals in input order",
          "[feature:frame][storage:rows][operation:delta]") {
    auto resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{resource};
    auto rows = NativeRows{};

    auto original_ids = std::array<row_id_t, 4>{};
    auto original_slots = std::array<row_id_t, 4>{};
    rows.add_batch(original_ids, original_slots, EvaluationTime{}, memory);

    const auto update_time = EvaluationTime{} + std::chrono::microseconds{1};
    rows.reset_changes(update_time);
    auto added_ids = std::array<row_id_t, 2>{};
    auto added_slots = std::array<row_id_t, 2>{};
    rows.add_batch(added_ids, added_slots, update_time, memory);

    const auto erase_ids = std::array{added_ids[1], original_ids[2], added_ids[0], original_ids[0]};
    const auto erase_slots = std::array{added_slots[1], original_slots[2], added_slots[0], original_slots[0]};
    CHECK(rows.erase_batch(erase_ids, erase_slots, update_time, memory));

    CHECK(rows.size() == 2);
    CHECK(rows.contains(original_ids[1]));
    CHECK(rows.contains(original_ids[3]));
    CHECK(rows.removed().contains(original_ids[0]));
    CHECK(rows.removed().contains(original_ids[2]));
    CHECK_FALSE(rows.removed().contains(added_ids[0]));
    CHECK_FALSE(rows.removed().contains(added_ids[1]));
    CHECK(rows.added().empty());

    rows.release(memory);
}

TEST_CASE("native row batch rolls back every allocation failure across mapping blocks",
          "[feature:frame][storage:rows][operation:rollback]") {
    auto reached_success = false;
    for (auto fail_after = std::size_t{}; fail_after != 32 && !reached_success; ++fail_after) {
        auto resource = OneShotFailureResource{};
        auto memory = allocator{resource};
        auto rows = NativeRows{};
        auto ids = std::vector<row_id_t>(100);
        auto slots = std::vector<row_id_t>(100);

        resource.fail_after(fail_after);
        try {
            rows.add_batch(ids, slots, EvaluationTime{}, memory);
            reached_success = true;
            for (auto position = std::size_t{}; position != ids.size(); ++position) {
                CHECK(ids[position] == position);
                CHECK(slots[position] == position);
            }
        } catch (const std::bad_alloc &) {
            CHECK(resource.failed());
            CHECK(rows.size() == 0);
            CHECK(rows.added().empty());
            CHECK(rows.removed().empty());
            resource.allow_allocations();
            rows.add_batch(ids, slots, EvaluationTime{}, memory);
            for (auto position = std::size_t{}; position != ids.size(); ++position) {
                CHECK(ids[position] == position);
                CHECK(slots[position] == position);
            }
        }
        rows.release(memory);
    }
    CHECK(reached_success);
}

TEST_CASE("native row batch rollback preserves live mappings and existing deltas",
          "[feature:frame][storage:rows][operation:rollback]") {
    auto reached_success = false;
    for (auto fail_after = std::size_t{}; fail_after != 32 && !reached_success; ++fail_after) {
        auto resource = OneShotFailureResource{};
        auto memory = allocator{resource};
        auto rows = NativeRows{};
        auto original_ids = std::array<row_id_t, 10>{};
        auto original_slots = std::array<row_id_t, 10>{};
        rows.add_batch(original_ids, original_slots, EvaluationTime{}, memory);

        const auto update_time = EvaluationTime{} + std::chrono::microseconds{1};
        rows.reset_changes(update_time);
        auto existing_added_id = std::array<row_id_t, 1>{};
        auto existing_added_slot = std::array<row_id_t, 1>{};
        rows.add_batch(existing_added_id, existing_added_slot, update_time, memory);
        CHECK(rows.erase_batch(std::span<const row_id_t>{original_ids}.subspan(2, 1),
                               std::span<const row_id_t>{original_slots}.subspan(2, 1), update_time, memory));

        auto attempted_ids = std::vector<row_id_t>(100);
        auto attempted_slots = std::vector<row_id_t>(100);
        resource.fail_after(fail_after);
        try {
            rows.add_batch(attempted_ids, attempted_slots, update_time, memory);
            reached_success = true;
            CHECK(rows.size() == 110);
            CHECK(rows.added().contains(existing_added_id[0]));
            CHECK(rows.removed().contains(original_ids[2]));
            CHECK(std::ranges::all_of(attempted_ids, [&](row_id_t id) { return rows.contains(id); }));
        } catch (const std::bad_alloc &) {
            CHECK(resource.failed());
            CHECK(rows.size() == 10);
            CHECK(rows.added().count() == 1);
            CHECK(rows.added().contains(existing_added_id[0]));
            CHECK(rows.removed().count() == 1);
            CHECK(rows.removed().contains(original_ids[2]));
            CHECK_FALSE(rows.contains(original_ids[2]));
            for (auto position = std::size_t{}; position != original_ids.size(); ++position) {
                if (position == 2)
                    continue;
                CHECK(rows.contains(original_ids[position]));
                CHECK(rows.slot_of(original_ids[position]) == original_slots[position]);
            }
            CHECK(rows.contains(existing_added_id[0]));
            CHECK(rows.slot_of(existing_added_id[0]) == existing_added_slot[0]);

            resource.allow_allocations();
            rows.add_batch(attempted_ids, attempted_slots, update_time, memory);
            CHECK(rows.size() == 110);
            CHECK(rows.added().count() == 101);
            CHECK(rows.added().contains(existing_added_id[0]));
            CHECK(rows.removed().count() == 1);
            CHECK(rows.removed().contains(original_ids[2]));
            CHECK(std::ranges::all_of(attempted_ids, [&](row_id_t id) { return rows.contains(id); }));
        }
        rows.release(memory);
    }
    CHECK(reached_success);
}

TEST_CASE("native row batch leaves rows intact when removal bitmap growth fails",
          "[feature:frame][storage:rows][operation:rollback]") {
    auto reached_success = false;
    for (auto fail_after = std::size_t{}; fail_after != 4 && !reached_success; ++fail_after) {
        auto resource = OneShotFailureResource{};
        auto memory = allocator{resource};
        auto rows = NativeRows{};
        auto ids = std::vector<row_id_t>(100);
        auto slots = std::vector<row_id_t>(100);
        rows.add_batch(ids, slots, EvaluationTime{}, memory);

        const auto update_time = EvaluationTime{} + std::chrono::microseconds{1};
        resource.fail_after(fail_after);
        try {
            rows.erase_batch(ids, slots, update_time, memory);
            reached_success = true;
            CHECK(rows.size() == 0);
            CHECK(std::ranges::all_of(ids, [&](row_id_t id) { return rows.removed().contains(id); }));
        } catch (const std::bad_alloc &) {
            CHECK(resource.failed());
            CHECK(rows.size() == ids.size());
            CHECK(rows.added().empty());
            CHECK(rows.removed().empty());
            for (auto position = std::size_t{}; position != ids.size(); ++position) {
                CHECK(rows.contains(ids[position]));
                CHECK(rows.slot_of(ids[position]) == slots[position]);
            }
            resource.allow_allocations();
            CHECK(rows.erase_batch(ids, slots, update_time, memory));
            CHECK(rows.size() == 0);
            CHECK(std::ranges::all_of(ids, [&](row_id_t id) { return rows.removed().contains(id); }));
        }
        rows.release(memory);
    }
    CHECK(reached_success);
}

TEST_CASE("native row batch rollback releases IDs and physical slots immediately",
          "[feature:frame][storage:rows][operation:rollback]") {
    auto resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{resource};
    auto rows = NativeRows{};

    auto ids = std::array<row_id_t, 2>{};
    auto slots = std::array<row_id_t, 2>{};
    rows.add_batch(ids, slots, EvaluationTime{}, memory);
    rows.rollback_add_batch(ids);

    auto replacement_ids = std::array<row_id_t, 2>{};
    auto replacement_slots = std::array<row_id_t, 2>{};
    rows.add_batch(replacement_ids, replacement_slots, EvaluationTime{}, memory);
    CHECK(replacement_ids == ids);
    CHECK(replacement_slots == slots);
    CHECK(rows.size() == 2);

    rows.release(memory);
}

TEST_CASE("native column batches write packed booleans and owned strings",
          "[feature:frame][storage:columns][operation:batch]") {
    auto resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{resource};
    auto rows = NativeRows{};
    auto ids = std::array<row_id_t, 3>{};
    auto slots = std::array<row_id_t, 3>{};
    rows.add_batch(ids, slots, EvaluationTime{}, memory);

    auto booleans = NativeColumnData<bool>{};
    const auto packed_values = std::array<std::uint8_t, 1>{0b00010100};
    const auto packed_batch = ColumnBatch<bool>{0, 3, packed_values.data(), 2,
                                                ColumnBatchValidity::all_valid()};
    booleans.add_batch(slots, packed_batch, memory);
    CHECK(booleans.cell(rows.slots(), ids[0]) == std::optional<bool>{true});
    CHECK(booleans.cell(rows.slots(), ids[1]) == std::optional<bool>{false});
    CHECK(booleans.cell(rows.slots(), ids[2]) == std::optional<bool>{true});

    const auto string_values = std::array<std::string_view, 3>{"first", "second", "third"};
    const auto source = ColumnBatchSource<string>{std::addressof(string_values), &read_string_view, 0};
    const auto strings_batch = ColumnBatch<string>{0, 3, source, ColumnBatchValidity::all_valid()};
    auto strings = NativeColumnData<string>{};
    strings.add_batch(slots, strings_batch, memory);
    CHECK(strings.cell(rows.slots(), ids[0]) == std::optional<std::string_view>{"first"});
    CHECK(strings.cell(rows.slots(), ids[1]) == std::optional<std::string_view>{"second"});
    CHECK(strings.cell(rows.slots(), ids[2]) == std::optional<std::string_view>{"third"});

    booleans.release(memory);
    strings.release(memory);
    rows.release(memory);
}

TEST_CASE("native boolean batch updates cross a destination byte boundary",
          "[feature:frame][storage:columns][operation:batch]") {
    auto resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{resource};
    auto rows = NativeRows{};
    auto ids = std::array<row_id_t, 10>{};
    auto slots = std::array<row_id_t, 10>{};
    rows.add_batch(ids, slots, EvaluationTime{}, memory);

    auto cells = NativeColumnData<bool>{};
    const auto initial_values = std::array<std::uint8_t, 2>{0x00, 0x00};
    cells.add_batch(slots,
                    ColumnBatch<bool>{0, ids.size(), initial_values.data(), 0,
                                      ColumnBatchValidity::all_valid()},
                    memory);

    rows.reset_changes(EvaluationTime{} + std::chrono::microseconds{1});
    const auto changed_values = std::array<std::uint8_t, 2>{0x80, 0x01};
    auto completed = std::size_t{};
    CHECK(cells.set_batch(rows.added(), ids, slots,
                          ColumnBatch<bool>{0, ids.size(), changed_values.data(), 0,
                                            ColumnBatchValidity::all_valid()},
                          completed, memory));
    CHECK(completed == ids.size());
    CHECK(cells.cell(rows.slots(), ids[6]) == std::optional<bool>{false});
    CHECK(cells.cell(rows.slots(), ids[7]) == std::optional<bool>{true});
    CHECK(cells.cell(rows.slots(), ids[8]) == std::optional<bool>{true});
    CHECK(cells.cell(rows.slots(), ids[9]) == std::optional<bool>{false});

    const auto cleared_values = std::array<std::uint8_t, 2>{0x00, 0x00};
    CHECK(cells.set_batch(rows.added(), ids, slots,
                          ColumnBatch<bool>{0, ids.size(), cleared_values.data(), 0,
                                            ColumnBatchValidity::all_valid()},
                          completed, memory));
    CHECK(completed == ids.size());
    CHECK(cells.cell(rows.slots(), ids[7]) == std::optional<bool>{false});
    CHECK(cells.cell(rows.slots(), ids[8]) == std::optional<bool>{false});

    cells.release(memory);
    rows.release(memory);
}

TEST_CASE("native string batch construction rolls back owned values after allocation failure",
          "[feature:frame][storage:columns][operation:rollback]") {
    auto reached_success = false;
    for (auto fail_after = std::size_t{}; fail_after != 16 && !reached_success; ++fail_after) {
        auto resource = OneShotFailureResource{};
        auto memory = allocator{resource};
        auto rows = NativeRows{};
        auto ids = std::array<row_id_t, 3>{};
        auto slots = std::array<row_id_t, 3>{};
        rows.add_batch(ids, slots, EvaluationTime{}, memory);

        const auto string_values = std::array<std::string_view, 3>{"first-owned", "second-owned", "third-owned"};
        const auto source = ColumnBatchSource<string>{std::addressof(string_values), &read_string_view, 0};
        const auto batch = ColumnBatch<string>{0, 3, source, ColumnBatchValidity::all_valid()};
        auto strings = NativeColumnData<string>{};

        resource.fail_after(fail_after);
        try {
            strings.add_batch(slots, batch, memory);
            reached_success = true;
            CHECK(strings.valid_cells().count() == 3);
            for (auto position = std::size_t{}; position != ids.size(); ++position)
                CHECK(strings.cell(rows.slots(), ids[position]) ==
                      std::optional<std::string_view>{string_values[position]});
        } catch (const std::bad_alloc &) {
            CHECK(resource.failed());
            CHECK(strings.valid_cells().empty());
            CHECK(std::ranges::all_of(ids, [&](row_id_t id) { return !strings.cell(rows.slots(), id); }));
            resource.allow_allocations();
            strings.add_batch(slots, batch, memory);
            CHECK(strings.valid_cells().count() == 3);
            for (auto position = std::size_t{}; position != ids.size(); ++position)
                CHECK(strings.cell(rows.slots(), ids[position]) ==
                      std::optional<std::string_view>{string_values[position]});
        }

        strings.release(memory);
        rows.release(memory);
    }
    CHECK(reached_success);
}

TEST_CASE("native string batch updates retain handles without allocating string storage",
          "[feature:frame][storage:columns][operation:copy]") {
    const auto write_allocations = [&](bool use_native_batch) {
        auto resource = CountingResource{};
        auto memory = allocator{resource};
        auto source_rows = NativeRows{};
        auto destination_rows = NativeRows{};
        auto source_ids = std::array<row_id_t, 3>{};
        auto source_slots = std::array<row_id_t, 3>{};
        auto destination_ids = std::array<row_id_t, 3>{};
        auto destination_slots = std::array<row_id_t, 3>{};
        source_rows.add_batch(source_ids, source_slots, EvaluationTime{}, memory);
        destination_rows.add_batch(destination_ids, destination_slots, EvaluationTime{}, memory);

        const auto source_values = std::array<std::string_view, 3>{"first source value", "second source value",
                                                                   "third source value"};
        const auto source_reader = ColumnBatchSource<string>{std::addressof(source_values), &read_string_view};
        const auto source_batch = ColumnBatch<string>{0, source_values.size(), source_reader,
                                                      ColumnBatchValidity::all_valid()};
        auto source = NativeColumnData<string>{};
        source.add_batch(source_slots, source_batch, memory);

        auto native_batch = ColumnBatch<string>{};
        source.for_each_batch(source_rows, [&](const auto &batch) { native_batch = batch.cells; });
        auto destination = NativeColumnData<string>{};
        const auto empty_values = std::array<std::string_view, 3>{};
        const auto empty_reader = ColumnBatchSource<string>{std::addressof(empty_values), &read_string_view};
        destination.add_batch(destination_slots,
                              ColumnBatch<string>{0, empty_values.size(), empty_reader,
                                                  ColumnBatchValidity::all_valid()},
                              memory);
        destination_rows.reset_changes(EvaluationTime{} + std::chrono::microseconds{1});
        for (const auto id : destination_ids) {
            CHECK(destination.set(destination_rows.slots(), destination_rows.added(), id,
                                  std::string_view{"warm allocation"}, memory));
            CHECK(destination.set(destination_rows.slots(), destination_rows.added(), id, std::string_view{}, memory));
        }
        destination.reset_changes();

        const auto before_write = resource.allocations();
        auto completed = std::size_t{};
        if (use_native_batch) {
            CHECK(destination.set_batch(destination_rows.added(), destination_ids, destination_slots, native_batch,
                                        completed, memory));
        } else {
            CHECK(destination.set_batch(destination_rows.added(), destination_ids, destination_slots, source_batch,
                                        completed, memory));
        }
        CHECK(completed == destination_ids.size());
        const auto write_allocations = resource.allocations() - before_write;

        source.release(memory);
        const auto replacement_values = std::array<std::string_view, 3>{"replacement one", "replacement two",
                                                                        "replacement three"};
        const auto replacement_reader =
            ColumnBatchSource<string>{std::addressof(replacement_values), &read_string_view};
        source.add_batch(source_slots,
                         ColumnBatch<string>{0, replacement_values.size(), replacement_reader,
                                             ColumnBatchValidity::all_valid()},
                         memory);
        for (auto position = std::size_t{}; position != destination_ids.size(); ++position)
            CHECK(destination.cell(destination_rows.slots(), destination_ids[position]) ==
                  std::optional<std::string_view>{source_values[position]});

        destination.release(memory);
        source.release(memory);
        destination_rows.release(memory);
        source_rows.release(memory);
        return write_allocations;
    };

    const auto native_copy_allocations = write_allocations(true);
    const auto value_copy_allocations = write_allocations(false);
    CHECK(native_copy_allocations == 0);
    CHECK(value_copy_allocations != 0);
}

TEST_CASE("native string batch updates retain handles after releasing and changing the source",
          "[feature:frame][storage:columns][operation:batch]") {
    auto resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{resource};
    auto source_rows = NativeRows{};
    auto destination_rows = NativeRows{};
    auto source_ids = std::array<row_id_t, 3>{};
    auto source_slots = std::array<row_id_t, 3>{};
    auto destination_ids = std::array<row_id_t, 3>{};
    auto destination_slots = std::array<row_id_t, 3>{};
    source_rows.add_batch(source_ids, source_slots, EvaluationTime{}, memory);
    destination_rows.add_batch(destination_ids, destination_slots, EvaluationTime{}, memory);

    const auto source_values = std::array<std::string_view, 3>{"new first", "new second", "new third"};
    const auto other_values = std::array<std::string_view, 3>{"other first", "other second", "other third"};
    const auto old_values = std::array<std::string_view, 3>{"old first", "old second", "old third"};
    const auto source_reader = ColumnBatchSource<string>{std::addressof(source_values), &read_string_view};
    const auto other_reader = ColumnBatchSource<string>{std::addressof(other_values), &read_string_view};
    const auto old_reader = ColumnBatchSource<string>{std::addressof(old_values), &read_string_view};
    auto source = NativeColumnData<string>{};
    auto other = NativeColumnData<string>{};
    auto destination = NativeColumnData<string>{};
    source.add_batch(source_slots,
                     ColumnBatch<string>{0, source_values.size(), source_reader, ColumnBatchValidity::all_valid()},
                     memory);
    other.add_batch(source_slots,
                    ColumnBatch<string>{0, other_values.size(), other_reader, ColumnBatchValidity::all_valid()},
                    memory);
    destination.add_batch(destination_slots,
                          ColumnBatch<string>{0, old_values.size(), old_reader, ColumnBatchValidity::all_valid()},
                          memory);

    auto owners = std::array<hg::frame::details::FrameCopyOwner, 2>{};
    owners[0].slots = {source_slots[0], no_row, source_slots[2]};
    owners[1].slots = {no_row, source_slots[1], no_row};
    const auto sources = std::array{
        hg::frame::details::FrameCopyReader<string>::Source{source.accessor(), owners[0].slots.data()},
        hg::frame::details::FrameCopyReader<string>::Source{other.accessor(), owners[1].slots.data()},
    };
    const auto copy_reader = hg::frame::details::FrameCopyReader<string>{sources};
    destination_rows.reset_changes(EvaluationTime{} + std::chrono::microseconds{1});
    auto completed = std::size_t{};
    CHECK(destination.set_batch(destination_rows.added(), destination_ids, destination_slots, copy_reader,
                                completed, memory));
    CHECK(completed == destination_ids.size());
    CHECK(destination.modified().count() == destination_ids.size());

    source.release(memory);
    other.release(memory);
    const auto replacement_values = std::array<std::string_view, 3>{"changed first", "changed second", "changed third"};
    const auto replacement_reader = ColumnBatchSource<string>{std::addressof(replacement_values), &read_string_view};
    source.add_batch(source_slots,
                     ColumnBatch<string>{0, replacement_values.size(), replacement_reader,
                                         ColumnBatchValidity::all_valid()},
                     memory);
    other.add_batch(source_slots,
                    ColumnBatch<string>{0, replacement_values.size(), replacement_reader,
                                        ColumnBatchValidity::all_valid()},
                    memory);
    for (auto position = std::size_t{}; position != destination_ids.size(); ++position)
        CHECK(destination.cell(destination_rows.slots(), destination_ids[position]) ==
              std::optional<std::string_view>{position == 1 ? other_values[position] : source_values[position]});

    destination.release(memory);
    source.release(memory);
    other.release(memory);
    destination_rows.release(memory);
    source_rows.release(memory);
}

TEST_CASE("native column batch records completed writes and does not mark added rows modified",
          "[feature:frame][storage:columns][operation:rollback]") {
    auto resource = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{resource};
    auto rows = NativeRows{};
    auto old_ids = std::array<row_id_t, 2>{};
    auto old_slots = std::array<row_id_t, 2>{};
    rows.add_batch(old_ids, old_slots, EvaluationTime{}, memory);
    auto cells = NativeColumnData<i64>{};
    cells.add(rows.slots(), old_ids[0], i64{10}, memory);
    cells.add(rows.slots(), old_ids[1], i64{11}, memory);

    rows.reset_changes(EvaluationTime{} + std::chrono::microseconds{1});
    auto new_id = std::array<row_id_t, 1>{};
    auto new_slot = std::array<row_id_t, 1>{};
    rows.add_batch(new_id, new_slot, EvaluationTime{} + std::chrono::microseconds{1}, memory);
    const auto ids = std::array{old_ids[0], new_id[0], old_ids[1]};
    const auto slots = std::array{old_slots[0], new_slot[0], old_slots[1]};
    const auto reader = FailingI64Reader{std::array<i64, 3>{20, 21, 22}, 2};
    auto completed = std::size_t{};

    try {
        static_cast<void>(cells.set_batch(rows.added(), ids, slots, reader, completed, memory));
        FAIL("column batch did not report the injected reader failure");
    } catch (const std::runtime_error &error) {
        CHECK(std::string_view{error.what()} == "test reader failure");
    }

    CHECK(completed == 2);
    CHECK(cells.cell(rows.slots(), old_ids[0]) == i64{20});
    CHECK(cells.cell(rows.slots(), new_id[0]) == i64{21});
    CHECK(cells.cell(rows.slots(), old_ids[1]) == i64{11});
    CHECK(cells.modified().count() == 1);
    CHECK(cells.modified().contains(old_ids[0]));
    CHECK_FALSE(cells.modified().contains(new_id[0]));
    CHECK_FALSE(cells.modified().contains(old_ids[1]));
    CHECK(rows.added().contains(new_id[0]));

    cells.release(memory);
    rows.release(memory);
}
} // namespace
