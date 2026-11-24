#include "join_runtime.hpp"

namespace hg::frame::details {
namespace {

template <template <typename, auto...> typename Field>
using JOIN_INPUT = SchemaVariableDeclaration<"MULTI_JOIN_INPUT">;

} // namespace

JoinRuntime::JoinRuntime(const ResolvedJoinDefinition &definition, const JoinMatchPlan &matching, allocator memory)
    : definition_{&definition}, matching_{&matching}, memory_{memory} {
    auto *storage = static_cast<Input *>(
        memory_.allocate_bytes(sizeof(Input) * definition.inputs.size(), alignof(Input)));
    std::uninitialized_value_construct_n(storage, definition.inputs.size());
    inputs_ = {storage, definition.inputs.size()};
    auto rollback = util::scope_exit{[&]() noexcept {
        for (auto &input : inputs_)
            if (!input.columns.empty()) {
                std::destroy_n(input.columns.data(), input.columns.size());
                memory_.deallocate_bytes(input.columns.data(), input.columns.size_bytes(), alignof(Column));
            }
        std::destroy_n(inputs_.data(), inputs_.size());
        memory_.deallocate_bytes(inputs_.data(), inputs_.size_bytes(), alignof(Input));
    }};
    for (auto index = std::size_t{}; index != inputs_.size(); ++index) {
        auto &input = inputs_[index];
        const auto &schema = *definition.inputs[index].schema;
        if (schema.field_count() != 0) {
            auto *columns = static_cast<Column *>(memory_.allocate_bytes(sizeof(Column) * schema.field_count(),
                                                                       alignof(Column)));
            std::uninitialized_value_construct_n(columns, schema.field_count());
            input.columns = {columns, schema.field_count()};
        }
        for (const auto column : definition.inputs[index].matching)
            input.columns[column.column].matching = true;
        for (const auto &column : definition.columns)
            if (!column.matching_component)
                for (const auto source : column.sources)
                    if (source.input == index && (!definition.view || definition.view->domain_input != index))
                        input.columns[source.column].payload = true;
        for (auto column = std::size_t{}; column != input.columns.size(); ++column) {
            auto &field = input.columns[column];
            if (!field.matching && !field.payload)
                continue;
            field.changes = visit_cell_type(*schema.field(column).type, []<typename Cell>(std::type_identity<Cell>) {
                return +[](const TimeSeriesInputData &data) { return In<TSC<Cell>>{data}.changes(); };
            });
        }
    }
    rollback.release();
}

JoinRuntime::~JoinRuntime() {
    clear();
    for (auto &input : inputs_) {
        if (!input.columns.empty()) {
            std::destroy_n(input.columns.data(), input.columns.size());
            memory_.deallocate_bytes(input.columns.data(), input.columns.size_bytes(), alignof(Column));
        }
    }
    std::destroy_n(inputs_.data(), inputs_.size());
    memory_.deallocate_bytes(inputs_.data(), inputs_.size_bytes(), alignof(Input));
}

void JoinRuntime::clear() noexcept {
    results_.reset();
    matcher_.reset();
    for (auto &input : inputs_)
        input.clear(memory_.memory_resource());
}

row_id_t JoinRuntime::Input::position(row_id_t source) const noexcept {
    return source_rows.contains(source) ? source_positions[source] : no_row;
}

row_id_t JoinRuntime::Input::source_id(row_id_t position) const noexcept {
    return positions.contains(position) ? source_ids[position] : no_row;
}

row_id_t JoinRuntime::Input::add(row_id_t source, std::pmr::memory_resource &memory) {
    const auto position = positions.acquire(memory);
    auto release_position = util::scope_exit{[&]() noexcept { positions.reset(position); }};
    source_rows.set(source, memory);
    auto release_row = util::scope_exit{[&]() noexcept { source_rows.reset(source); }};
    source_positions.emplace_at(source, memory, position);
    auto release_mapping = util::scope_exit{[&]() noexcept { source_positions.erase_at(source, memory); }};
    source_ids.emplace_at(position, memory, source);
    release_mapping.release();
    release_row.release();
    release_position.release();
    return position;
}

void JoinRuntime::Input::remove(row_id_t position, std::pmr::memory_resource &memory) noexcept {
    const auto source = source_ids[position];
    source_positions.erase_at(source, memory);
    source_rows.reset(source);
    source_ids[position] = no_row;
}

void JoinRuntime::Input::remap(std::span<const RowIdRemapping> remappings, std::pmr::vector<row_id_t> &remapped,
                              std::pmr::memory_resource &memory) {
    // Remove all old mapping slots before assigning destinations, including swaps and removed destinations.
    for (const auto [old_id, new_id] : remappings) {
        if (old_id == new_id)
            continue;
        const auto cached = position(old_id);
        if (cached == no_row)
            continue;
        remapped.push_back(cached);
        source_rows.reset(old_id);
        source_positions.erase_at(old_id, memory);
        source_ids[cached] = new_id;
    }
    for (const auto cached : remapped) {
        const auto id = source_ids[cached];
        source_rows.set(id, memory);
        auto rollback = util::scope_exit{[&]() noexcept { source_rows.reset(id); }};
        source_positions.emplace_at(id, memory, cached);
        rollback.release();
    }
}

void JoinRuntime::Input::release_removed(std::span<const row_id_t> removed,
                                         std::pmr::memory_resource &memory) noexcept {
    for (const auto position : removed) {
        source_ids.erase_at(position, memory);
        positions.reset(position);
    }
}

void JoinRuntime::Input::clear(std::pmr::memory_resource &memory) noexcept {
    source_positions.release(source_rows, memory);
    source_rows.release(memory);
    source_ids.release(positions, memory);
    positions.release(memory);
}

JoinRuntime::Changes::Changes(std::size_t count, std::pmr::memory_resource &resource)
    : memory{resource}, sources{&resource}, source_rows{&resource}, anchors{&resource}, payload{&resource},
      matching{resource} {
    auto *storage = static_cast<InputChanges *>(memory.allocate(sizeof(InputChanges) * count, alignof(InputChanges)));
    for (auto index = std::size_t{}; index != count; ++index)
        std::construct_at(storage + index, memory);
    inputs = {storage, count};
}

JoinRuntime::Changes::~Changes() {
    dirty.release(memory);
    for (auto &input : inputs) {
        input.anchors.release(memory);
        input.payload.release(memory);
    }
    std::destroy_n(inputs.data(), inputs.size());
    memory.deallocate(inputs.data(), inputs.size_bytes(), alignof(InputChanges));
}

void JoinRuntime::collect_associations(JoinMatchRow row, Changes &work) {
    const auto mark = [&](row_id_t result) {
        if (!work.dirty.set(result, work.memory))
            return;
        const auto contributors = results_->contributors(result);
        for (auto input = std::size_t{}; input != contributors.size(); ++input)
            if (contributors[input] != no_row)
                work.inputs[input].anchors.set(contributors[input], work.memory);
    };
    results_->for_each_result(row, mark);
    for (auto input = std::size_t{}; input != inputs_.size(); ++input)
        matcher_->for_each_compatible(row, input, work.matching, [&](row_id_t position) {
            results_->for_each_result({input, position}, mark);
            return true;
        });
}

void JoinRuntime::collect(std::span<const TimeSeriesInputData> sources, Changes &work) {
    assert(sources.size() == inputs_.size());
    const auto initial = !matcher_;
    if (initial) {
        matcher_.emplace(*matching_, memory_);
        results_.emplace(*definition_, *matching_, memory_);
    }
    auto &resource = memory_.memory_resource();
    for (auto index = std::size_t{}; index != inputs_.size(); ++index) {
        const auto input = In<TSF<JOIN_INPUT>>{sources[index]};
        assert(input.valid());
        auto &state = inputs_[index];
        auto &changes = work.inputs[index];
        work.sources.push_back(input.extension_descriptor());
        work.source_rows.push_back({&state, [](const void *context, row_id_t position) noexcept {
            return static_cast<const Input *>(context)->source_id(position);
        }, [](const void *context, row_id_t id) noexcept {
            return static_cast<const Input *>(context)->position(id);
        }});
        work.anchors.push_back(&changes.anchors);
        work.payload.push_back(&changes.payload);
        if (initial) {
            input.for_each_row([&](row_id_t id, std::size_t) { changes.added.push_back(state.add(id, resource)); });
            continue;
        }
        if (!input.modified())
            continue;
        if (const auto *removed = input.changes().removed)
            for (const auto id : *removed) {
                const auto position = state.position(id);
                assert(position != no_row);
                changes.removed.push_back(position);
                state.remove(position, resource);
            }

        state.remap(input.row_id_remappings(), changes.remapped, resource);
        auto matching_columns = std::pmr::vector<const util::index<> *>{&work.memory};
        auto payload_columns = std::pmr::vector<const util::index<> *>{&work.memory};
        input.for_each_updated([&](item_id_t column) {
            const auto &field = state.columns[column];
            if (field.changes == nullptr)
                return;
            const auto changed = field.changes(input.input_data().item(column));
            if (changed.modified == nullptr)
                return;
            if (field.matching)
                matching_columns.push_back(changed.modified);
            if (field.payload)
                payload_columns.push_back(changed.modified);
        });
        auto positions = std::array<row_id_t, 256>{};
        auto rows = std::array<row_id_t, 256>{};
        auto equal = std::array<std::uint8_t, 256>{};
        auto count = std::size_t{};
        const auto compare = [&] {
            if (count == 0)
                return;
            matcher_->compare_rows(index, std::span{positions}.first(count), std::span{rows}.first(count),
                                    work.sources[index], std::span{equal}.first(count), work.memory);
            for (auto row = std::size_t{}; row != count; ++row)
                if (equal[row] == 0)
                    changes.changed.push_back(positions[row]);
            count = 0;
        };
        util::index<>::for_each_set_union(matching_columns, [&](row_id_t id) {
            const auto position = state.position(id);
            if (position == no_row)
                return;
            positions[count] = position;
            rows[count++] = id;
            if (count == positions.size())
                compare();
        });
        compare();
        util::index<>::for_each_set_union(payload_columns, [&](row_id_t id) {
            const auto position = state.position(id);
            if (position != no_row)
                changes.payload.set(position, work.memory);
        });
        if (const auto *added = input.changes().added)
            for (const auto id : *added)
                changes.added.push_back(state.add(id, resource));
    }

    // Every old association is collected against the old indexes before any input is withdrawn.
    for (auto input = std::size_t{}; input != inputs_.size(); ++input) {
        for (const auto position : work.inputs[input].removed)
            collect_associations({input, position}, work);
        for (const auto position : work.inputs[input].changed)
            collect_associations({input, position}, work);
    }
    for (auto input = std::size_t{}; input != inputs_.size(); ++input) {
        for (const auto positions : {std::span{work.inputs[input].removed}, std::span{work.inputs[input].changed}}) {
            matcher_->withdraw_rows(input, positions);
            matcher_->release_rows(input, positions);
        }
    }
    for (auto input = std::size_t{}; input != inputs_.size(); ++input) {
        auto rows = std::array<row_id_t, 256>{};
        for (const auto positions : {std::span{work.inputs[input].changed}, std::span{work.inputs[input].added}}) {
            for (auto begin = std::size_t{}; begin != positions.size();) {
                const auto count = std::min(rows.size(), positions.size() - begin);
                const auto batch = positions.subspan(begin, count);
                for (auto row = std::size_t{}; row != count; ++row)
                    rows[row] = inputs_[input].source_id(batch[row]);
                matcher_->insert_rows(input, batch, std::span{rows}.first(count), work.sources[input], work.memory);
                begin += count;
            }
        }
    }
    for (auto input = std::size_t{}; input != inputs_.size(); ++input) {
        auto &changes = work.inputs[input];
        for (const auto positions : {std::span{changes.changed}, std::span{changes.added}})
            for (const auto position : positions) {
                if (!initial)
                    collect_associations({input, position}, work);
                changes.anchors.set(position, work.memory);
            }
    }
    for (auto &changes : work.inputs)
        for (const auto position : changes.removed)
            changes.anchors.reset(position);
}

void JoinRuntime::retire(const Changes &work) noexcept {
    auto &resource = memory_.memory_resource();
    for (auto input = std::size_t{}; input != inputs_.size(); ++input)
        inputs_[input].release_removed(work.inputs[input].removed, resource);
}

} // namespace hg::frame::details
