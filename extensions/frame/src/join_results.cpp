#include "join_results.hpp"

#include <algorithm>
#include <cassert>
#include <memory>
#include <ranges>

namespace hg::frame::details {

bool JoinResults::complete_key(const ResolvedJoinDefinition &definition, const JoinMatchInputPlan &input) {
    return std::ranges::all_of(definition.key_columns, [&](std::size_t column) {
        const auto component = *definition.columns[column].matching_component;
        return std::ranges::find(input.matching, component, &JoinMatchingColumn::component) != input.matching.end();
    });
}

std::size_t JoinResults::record_size(const ResolvedJoinDefinition &definition, const JoinMatchPlan &matching) {
    auto size = matching.inputs.size() * sizeof(row_id_t);
    for (const auto &input : matching.inputs)
        if (!complete_key(definition, input))
            size += sizeof(Links);
    return size;
}

JoinResults::JoinResults(const ResolvedJoinDefinition &definition, const JoinMatchPlan &matching,
                         allocator memory)
    : definition_{&definition}, matching_{&matching}, memory_{memory},
      layout_{record_size(definition, matching), alignof(row_id_t)} {
    assert(!matching.inputs.empty() && !definition.key_columns.empty());
    auto *inputs = static_cast<InputState *>(memory_.allocate_bytes(
        matching.inputs.size() * sizeof(InputState), alignof(InputState)));
    std::uninitialized_value_construct_n(inputs, matching.inputs.size());
    inputs_ = {inputs, matching.inputs.size()};
    auto offset = inputs_.size() * sizeof(row_id_t);
    for (auto input = std::size_t{}; input != inputs_.size(); ++input)
        if (definition.view && definition.view->domain_input == input) {
            inputs_[input].links_offset = implicit_offset;
        } else if (!complete_key(definition, matching.inputs[input])) {
            inputs_[input].links_offset = offset;
            offset += sizeof(Links);
        }
}

JoinResults::~JoinResults() { clear(); }

void JoinResults::clear() noexcept {
    auto &resource = memory_.memory_resource();
    records_.release_without_destruction(layout_, resource);
    for (auto &input : inputs_) {
        if (input.links_offset != implicit_offset)
            input.heads.release(input.positions, resource);
        input.positions.release(resource);
    }
    std::destroy_n(inputs_.data(), inputs_.size());
    memory_.deallocate_bytes(inputs_.data(), inputs_.size_bytes(), alignof(InputState));
}

std::span<const row_id_t> JoinResults::contributors(row_id_t result) const noexcept {
    return {static_cast<const row_id_t *>(records_.get(result, layout_)), inputs_.size()};
}

const JoinResults::Links &JoinResults::links(row_id_t result, std::size_t input) const noexcept {
    const auto *record = static_cast<const std::byte *>(records_.get(result, layout_));
    return *reinterpret_cast<const Links *>(record + inputs_[input].links_offset);
}

JoinResults::Links &JoinResults::links(row_id_t result, std::size_t input) noexcept {
    auto *record = static_cast<std::byte *>(records_.get(result, layout_));
    return *reinterpret_cast<Links *>(record + inputs_[input].links_offset);
}

void JoinResults::prepare_heads(std::span<const row_id_t> tuple) {
    auto &resource = memory_.memory_resource();
    auto rollback = util::scope_exit{[&]() noexcept { clear_empty_heads(tuple); }};
    for (auto input = std::size_t{}; input != inputs_.size(); ++input) {
        const auto position = tuple[input];
        auto &state = inputs_[input];
        if (position == no_row || state.positions.contains(position))
            continue;
        if (state.links_offset == implicit_offset) {
            state.positions.set(position, resource);
            continue;
        }
        state.heads.emplace_at(position, resource, no_row);
        auto rollback_head = util::scope_exit{[&]() noexcept { state.heads.erase_at(position, resource); }};
        state.positions.set(position, resource);
        rollback_head.release();
    }
    rollback.release();
}

void JoinResults::clear_empty_heads(std::span<const row_id_t> tuple) noexcept {
    for (auto input = std::size_t{}; input != inputs_.size(); ++input)
        clear_empty_head({input, tuple[input]});
}

void JoinResults::clear_empty_head(JoinMatchRow row) noexcept {
    auto &state = inputs_[row.input];
    if (row.position == no_row || !state.positions.contains(row.position))
        return;
    if (state.links_offset == implicit_offset) {
        state.positions.reset(row.position);
        return;
    }
    if (state.heads[row.position] != no_row)
        return;
    state.positions.reset(row.position);
    state.heads.erase_at(row.position, memory_.memory_resource());
}

void JoinResults::link(row_id_t result) noexcept {
    const auto tuple = contributors(result);
    for (auto input = std::size_t{}; input != inputs_.size(); ++input) {
        const auto position = tuple[input];
        if (position == no_row)
            continue;
        auto &state = inputs_[input];
        if (state.links_offset == implicit_offset)
            continue;
        auto &head = state.heads[position];
        if (state.links_offset != no_offset) {
            links(result, input) = {no_row, head};
            if (head != no_row)
                links(head, input).previous = result;
        } else {
            assert(head == no_row);
        }
        head = result;
    }
}

void JoinResults::unlink(row_id_t result, std::pmr::vector<JoinMatchRow> &empty_heads) {
    const auto tuple = contributors(result);
    for (auto input = std::size_t{}; input != inputs_.size(); ++input) {
        const auto position = tuple[input];
        if (position == no_row)
            continue;
        auto &state = inputs_[input];
        if (state.links_offset == implicit_offset) {
            state.positions.reset(position);
            continue;
        }
        auto &head = state.heads[position];
        if (state.links_offset == no_offset) {
            assert(head == result);
            head = no_row;
        } else {
            auto &current = links(result, input);
            if (current.previous == no_row)
                head = current.next;
            else
                links(current.previous, input).next = current.next;
            if (current.next != no_row)
                links(current.next, input).previous = current.previous;
            current = {};
        }
        if (head == no_row)
            empty_heads.push_back({input, position});
    }
}

void JoinResults::insert(row_id_t result, std::span<const row_id_t> tuple) {
    prepare_heads(tuple);
    auto rollback = util::scope_exit{[&]() noexcept { clear_empty_heads(tuple); }};
    records_.emplace_at_with(result, layout_, memory_.memory_resource(), [&](void *record) noexcept {
        std::uninitialized_copy(tuple.begin(), tuple.end(), static_cast<row_id_t *>(record));
        for (auto input = std::size_t{}; input != inputs_.size(); ++input)
            if (inputs_[input].links_offset != no_offset && inputs_[input].links_offset != implicit_offset)
                std::construct_at(reinterpret_cast<Links *>(static_cast<std::byte *>(record) +
                                                           inputs_[input].links_offset));
    });
    link(result);
    rollback.release();
}

void JoinResults::replace(row_id_t result, std::span<const row_id_t> tuple, bool linked,
                          std::pmr::vector<JoinMatchRow> &empty_heads) {
    // Unchanged payload candidates already have valid associations.
    if (linked && std::ranges::equal(contributors(result), tuple))
        return;
    if (linked)
        unlink(result, empty_heads);
    prepare_heads(tuple);
    auto *record = static_cast<row_id_t *>(records_.get(result, layout_));
    std::ranges::copy(tuple, record);
    link(result);
}

void JoinResults::erase_record(row_id_t result) noexcept {
    records_.erase_at_with(result, layout_, memory_.memory_resource(), [](void *) noexcept {});
}

JoinResults::Publication::Publication(const JoinResults &owner, std::span<const FrameReadStorage> inputs,
                                     std::span<const JoinSourceRows> mappings,
                                     std::span<const util::index<> *const> modified_positions, bool structural,
                                     std::pmr::memory_resource &scratch)
    : sources{inputs}, source_rows{mappings}, payload_positions{modified_positions}, routes{&scratch},
      add_columns{&scratch}, payload_columns{&scratch}, add_inputs{&scratch}, payload_inputs{&scratch},
      tuples{&scratch}, rows{&scratch}, row_spans{&scratch},
      tuple{&scratch}, key{&scratch}, empty_heads{&scratch}, selection_words{&scratch}, selections{&scratch},
      replaced(owner.definition_->view && structural ? inputs.size() : 0, &scratch), memory{scratch} {
    if (!owner.definition_->view)
        prepare(owner, structural);
}

void JoinResults::Publication::prepare(const JoinResults &owner, bool all_columns) {
    if (const auto &view = owner.definition_->view) {
        routes.reserve(view->computed_columns.size());
        payload_columns.reserve(view->computed_columns.size());
        for (const auto column : view->computed_columns) {
            const auto &definition = owner.definition_->columns[column];
            assert(definition.sources.size() == 1);
            const auto route = definition.sources.front();
            const auto *modified = sources[route.input].modified_at(route.column);
            if (!all_columns && (payload_positions[route.input]->empty() || modified == nullptr || modified->empty()))
                continue;
            const auto first = routes.size();
            routes.push_back(route);
            payload_columns.push_back({static_cast<std::uint32_t>(column), std::span{routes}.subspan(first)});
        }
    } else {
        auto route_count = std::size_t{};
        if (all_columns) {
            for (const auto &column : owner.definition_->columns)
                route_count += column.matching_component
                                   ? owner.matching_->component_routes[*column.matching_component].size()
                                   : column.sources.size();
            add_columns.reserve(owner.definition_->columns.size());
        } else {
            route_count = owner.definition_->columns.size() - owner.definition_->key_columns.size();
        }
        routes.reserve(route_count);
        payload_columns.reserve(owner.definition_->columns.size() - owner.definition_->key_columns.size());
        for (auto column = std::size_t{}; column != owner.definition_->columns.size(); ++column) {
            const auto &definition = owner.definition_->columns[column];
            const auto first = routes.size();
            if (definition.matching_component) {
                if (!all_columns)
                    continue;
                for (const auto route : owner.matching_->component_routes[*definition.matching_component])
                    routes.push_back({static_cast<std::uint32_t>(route.input), static_cast<std::uint32_t>(
                        owner.matching_->inputs[route.input].matching[route.column].column)});
            } else {
                assert(definition.sources.size() == 1);
                const auto route = definition.sources.front();
                const auto *modified = sources[route.input].modified_at(route.column);
                if (!all_columns && (payload_positions[route.input]->empty() || modified == nullptr || modified->empty()))
                    continue;
                routes.push_back(route);
            }
            const auto copy = FrameColumnCopy{static_cast<std::uint32_t>(column), std::span{routes}.subspan(first)};
            if (all_columns)
                add_columns.push_back(copy);
            if (!definition.matching_component)
                payload_columns.push_back(copy);
        }
    }
    if (!owner.definition_->view && all_columns) {
        tuples.resize(sources.size() * capacity);
        tuple.resize(sources.size());
        key.reserve(owner.definition_->key_columns.size());
        for (const auto &column : add_columns)
            for (const auto source : column.sources)
                if (std::ranges::find(add_inputs, source.input) == add_inputs.end())
                    add_inputs.push_back(source.input);
    }
    for (const auto &column : payload_columns)
        for (const auto source : column.sources)
            if (std::ranges::find(payload_inputs, source.input) == payload_inputs.end())
                payload_inputs.push_back(source.input);
    rows.resize(std::max(add_inputs.size(), payload_inputs.size()) * capacity);
    row_spans.resize(sources.size());
    selection_words.resize(payload_columns.size());
    selections.reserve(payload_columns.size());
    for (const auto &words : selection_words)
        selections.push_back({words.data(), 0});
    reset();
}

JoinResults::Publication::~Publication() {
    for (auto &rows : replaced)
        rows.release(memory);
    refill.release(memory);
    predicate.release(memory);
}

void JoinResults::Publication::append(std::span<const row_id_t> contributors) {
    if (adding)
        for (auto input = std::size_t{}; input != contributors.size(); ++input)
            tuples[input * capacity + count] = contributors[input];
    const auto &inputs = adding ? add_inputs : payload_inputs;
    for (auto index = std::size_t{}; index != inputs.size(); ++index) {
        const auto input = inputs[index];
        const auto position = contributors[input];
        const auto &mapping = source_rows[input];
        rows[index * capacity + count] = position == no_row ? no_row : mapping.source_id(mapping.context, position);
        row_spans[input] = std::span{rows}.subspan(index * capacity, count + 1);
    }
    ++count;
}

void JoinResults::Publication::read_tuple(std::size_t position) {
    for (auto input = std::size_t{}; input != sources.size(); ++input)
        tuple[input] = tuples[input * capacity + position];
}

bool JoinResults::Publication::select_payload(std::span<const row_id_t> previous,
                                            std::span<const row_id_t> current, std::size_t position,
                                            row_id_t result, bool all) {
    auto any = false;
    for (auto column = std::size_t{}; column != payload_columns.size(); ++column) {
        const auto route = payload_columns[column].sources.front();
        const auto input = route.input;
        const auto row = current[input];
        auto selected = all || (previous.empty() ? !replaced.empty() && replaced[input].contains(result)
                                                 : previous[input] != row);
        if (row != no_row && payload_positions[input]->contains(row)) {
            const auto *modified = sources[input].modified_at(route.column);
            const auto &mapping = source_rows[input];
            selected = selected || (modified != nullptr && modified->contains(mapping.source_id(mapping.context, row)));
        }
        if (selected) {
            selection_words[column][position / 64] |= std::uint64_t{1} << (position % 64);
            any = true;
        }
    }
    return any;
}

void JoinResults::Publication::reset() {
    count = 0;
    std::ranges::fill(selection_words, std::array<std::uint64_t, 4>{});
}

} // namespace hg::frame::details
