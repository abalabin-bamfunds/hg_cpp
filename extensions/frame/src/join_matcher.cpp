#include "join_matcher.hpp"

#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <numeric>
#include <ranges>

namespace hg::frame::details {

JoinMatchPlan::JoinMatchPlan(const ResolvedJoinDefinition &definition, std::span<const JoinInputMode> modes)
    : component_routes(definition.matching.size()) {
    assert(modes.size() == definition.inputs.size());
    inputs.reserve(definition.inputs.size());
    for (auto index = std::size_t{}; index != definition.inputs.size(); ++index) {
        const auto &source = definition.inputs[index];
        inputs.push_back({source.schema, modes[index], source.matching, {}});
        std::ranges::sort(inputs.back().matching, {}, &JoinMatchingColumn::component);
        for (auto column = std::size_t{}; column != inputs.back().matching.size(); ++column)
            component_routes[inputs.back().matching[column].component].push_back({index, column});
    }
    for (auto index = std::size_t{}; index != inputs.size(); ++index) {
        auto &input = inputs[index];
        if (input.matching.empty())
            continue;
        auto full = std::vector<std::size_t>(input.matching.size());
        std::iota(full.begin(), full.end(), std::size_t{});
        input.projections.push_back({std::move(full), {}, definition.inputs[index].matching_unique});
        for (const auto &other : inputs) {
            auto columns = std::vector<std::size_t>{};
            for (auto column = std::size_t{}; column != input.matching.size(); ++column)
                if (std::ranges::find(other.matching, input.matching[column].component,
                                      &JoinMatchingColumn::component) != other.matching.end())
                    columns.push_back(column);
            if (columns.empty() || std::ranges::any_of(input.projections, [&](const JoinMatchProjection &projection) {
                    return projection.columns == columns;
                }))
                continue;
            input.projections.push_back({std::move(columns), {}, false});
        }
        for (auto &projection : input.projections)
            for (auto column = std::size_t{}; column != input.matching.size(); ++column)
                if (std::ranges::find(projection.columns, column) == projection.columns.end())
                    projection.residual_columns.push_back(column);
        if (const auto keys = declared_frame_key(*input.schema))
            for (auto &projection : input.projections)
                projection.unique = std::ranges::all_of(*keys, [&](const std::string &key) {
                    return std::ranges::any_of(projection.columns, [&](std::size_t column) {
                        return input.schema->field(input.matching[column].column).name == util::symbol{key};
                    });
                });
        std::ranges::stable_sort(input.projections, [](const JoinMatchProjection &left,
                                                       const JoinMatchProjection &right) {
            if (left.unique != right.unique)
                return left.unique;
            return left.columns.size() > right.columns.size();
        });
    }
}

JoinMatcher::JoinMatcher(const JoinMatchPlan &plan, allocator memory)
    : plan_{&plan}, memory_{memory} {
    auto rollback = util::scope_exit{[&]() noexcept { clear(); }};
    if (!plan.inputs.empty()) {
        auto *inputs = static_cast<InputState *>(
            memory_.allocate_bytes(sizeof(InputState) * plan.inputs.size(), alignof(InputState)));
        std::uninitialized_value_construct_n(inputs, plan.inputs.size());
        inputs_ = {inputs, plan.inputs.size()};
    }
    for (auto index = std::size_t{}; index != inputs_.size(); ++index) {
        const auto &definition = plan.inputs[index];
        auto &input = inputs_[index];
        if (!definition.matching.empty()) {
            auto *columns = static_cast<JoinKeyColumnStorage *>(memory_.allocate_bytes(
                sizeof(JoinKeyColumnStorage) * definition.matching.size(), alignof(JoinKeyColumnStorage)));
            std::uninitialized_value_construct_n(columns, definition.matching.size());
            input.columns = {columns, definition.matching.size()};
        }
        if (!definition.projections.empty()) {
            auto *projections = static_cast<ProjectionState *>(memory_.allocate_bytes(
                sizeof(ProjectionState) * definition.projections.size(), alignof(ProjectionState)));
            std::uninitialized_value_construct_n(projections, definition.projections.size());
            input.projections = {projections, definition.projections.size()};
        }
        for (auto column = std::size_t{}; column != definition.matching.size(); ++column) {
            const auto source_column = definition.matching[column].column;
            visit_cell_type(*definition.schema->field(source_column).type, [&](auto cell) {
                using Cell = typename decltype(cell)::type;
                if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, date_t> ||
                              std::same_as<Cell, date_time_t> || std::same_as<Cell, string> ||
                              std::same_as<Cell, symbol>)
                    configure_join_key_column<Cell>(input.columns[column], source_column, memory_);
            });
            assert(input.columns[column].values != nullptr);
        }
    }
    rollback.release();
}

JoinMatcher::~JoinMatcher() { clear(); }

KeyValue JoinMatcher::component_key(std::span<const row_id_t> contributors, std::size_t component) const {
    assert(contributors.size() == inputs_.size());
    for (const auto route : plan_->component_routes[component]) {
        const auto position = contributors[route.input];
        if (position == no_row)
            continue;
        const auto &storage = inputs_[route.input].columns[route.column];
        return storage.key_value(storage, position);
    }
    return {};
}

void JoinMatcher::clear() noexcept {
    auto &resource = memory_.memory_resource();
    for (auto index = std::size_t{}; index != inputs_.size(); ++index) {
        auto &input = inputs_[index];
        for (auto projection = std::size_t{}; projection != input.projections.size(); ++projection) {
            if (!plan_->inputs[index].projections[projection].unique)
                input.projections[projection].links.release(input.live, resource);
            input.projections[projection].index.release(resource);
        }
        for (auto &column : input.columns)
            if (column.values != nullptr)
                column.release(memory_);
        input.live.release(resource);
        input.cached.release(resource);
        if (!input.columns.empty()) {
            std::destroy_n(input.columns.data(), input.columns.size());
            memory_.deallocate_bytes(input.columns.data(), input.columns.size_bytes(), alignof(JoinKeyColumnStorage));
        }
        if (!input.projections.empty()) {
            std::destroy_n(input.projections.data(), input.projections.size());
            memory_.deallocate_bytes(input.projections.data(), input.projections.size_bytes(),
                                     alignof(ProjectionState));
        }
    }
    if (!inputs_.empty()) {
        std::destroy_n(inputs_.data(), inputs_.size());
        memory_.deallocate_bytes(inputs_.data(), inputs_.size_bytes(), alignof(InputState));
    }
}

std::size_t JoinMatcher::projection_hash(std::size_t input, std::size_t projection, row_id_t position) const {
    auto hash = std::size_t{};
    for (const auto column : plan_->inputs[input].projections[projection].columns)
        hash ^= inputs_[input].columns[column].value_hash(position) + std::size_t{0x9e3779b9} +
                (hash << 6) + (hash >> 2);
    return hash;
}

bool JoinMatcher::projection_equals(std::size_t input, std::size_t projection, row_id_t left, row_id_t right) const {
    for (const auto column : plan_->inputs[input].projections[projection].columns)
        if (!inputs_[input].columns[column].value_equals(left, inputs_[input].columns[column], right))
            return false;
    return true;
}

void JoinMatcher::insert_projection(std::size_t input_index, std::size_t projection_index, row_id_t position) {
    auto &projection = inputs_[input_index].projections[projection_index];
    const auto &definition = plan_->inputs[input_index].projections[projection_index];
    auto &resource = memory_.memory_resource();
    const auto hash = static_cast<util::linear_hash_table::hash_type>(
        projection_hash(input_index, projection_index, position));
    if (definition.unique) {
        projection.index.insert(hash, position, resource);
        return;
    }
    const auto existing = projection.index.find(hash, [&](row_id_t candidate) {
        return projection_equals(input_index, projection_index, candidate, position);
    });
    auto &links = projection.links.emplace_at(position, resource);
    auto rollback = util::scope_exit{[&]() noexcept { projection.links.erase_at(position, resource); }};
    if (!existing) {
        projection.index.insert(hash, position, resource);
    } else {
        auto &head = projection.links[*existing];
        links = {*existing, head.next};
        if (head.next != no_row)
            projection.links[head.next].previous = position;
        head.next = position;
    }
    rollback.release();
}

void JoinMatcher::withdraw_projection(std::size_t input_index, std::size_t projection_index, row_id_t position) {
    auto &projection = inputs_[input_index].projections[projection_index];
    const auto &definition = plan_->inputs[input_index].projections[projection_index];
    auto &resource = memory_.memory_resource();
    const auto hash = static_cast<util::linear_hash_table::hash_type>(
        projection_hash(input_index, projection_index, position));
    if (definition.unique) {
        const auto erased = projection.index.erase(hash, position, resource);
        assert(erased);
        return;
    }
    const auto links = projection.links[position];
    if (links.previous == no_row) {
        const auto erased = projection.index.erase(hash, position, resource);
        assert(erased);
        if (links.next != no_row)
            projection.index.insert(hash, links.next, resource);
    } else {
        projection.links[links.previous].next = links.next;
    }
    if (links.next != no_row)
        projection.links[links.next].previous = links.previous;
    projection.links.erase_at(position, resource);
}

struct JoinMatcher::NativeRows {
    struct Column {
        std::size_t column;
        FrameColumnReadBinding binding;
    };
    std::pmr::vector<Column> columns;

    NativeRows(std::span<const JoinKeyColumnStorage> cached, const FrameReadStorage &source,
               std::pmr::memory_resource &scratch) : columns{&scratch} {
        columns.reserve(cached.size());
        for (auto column = std::size_t{}; column != cached.size(); ++column)
            columns.push_back({column, source.column(cached[column].column)});
        std::ranges::sort(columns, [](const Column &left, const Column &right) {
            if (left.binding.physical_rows != right.binding.physical_rows)
                return std::less<const NativeRowSlots *>{}(left.binding.physical_rows, right.binding.physical_rows);
            return std::less<const void *>{}(left.binding.visible_rows.identity, right.binding.visible_rows.identity);
        });
    }

    template <typename Visitor>
    void for_each_column(std::span<const row_id_t> rows, Visitor &&visitor) const {
        auto owner_slots = std::array<row_id_t, 256>{};
        for (auto begin = std::size_t{}; begin != rows.size();) {
            const auto count = std::min(owner_slots.size(), rows.size() - begin);
            for (auto first = std::size_t{}; first != columns.size();) {
                auto end = first + 1;
                const auto *owner = columns[first].binding.physical_rows;
                const auto domain = columns[first].binding.visible_rows.identity;
                assert(owner != nullptr);
                while (end != columns.size() && columns[end].binding.physical_rows == owner &&
                       columns[end].binding.visible_rows.identity == domain)
                    ++end;
                auto slots = std::span{owner_slots}.first(count);
                for (auto row = std::size_t{}; row != count; ++row)
                    slots[row] = owner->slot_of(rows[begin + row]);
                for (auto column = first; column != end; ++column) {
                    const auto &binding = columns[column];
                    assert(binding.binding.native != nullptr);
                    visitor(binding.column, begin, slots, binding.binding.native);
                }
                first = end;
            }
            begin += count;
        }
    }
};

void JoinMatcher::compare_rows(std::size_t input_index, std::span<const row_id_t> positions,
                               std::span<const row_id_t> source_rows, const FrameReadStorage &source,
                               std::span<std::uint8_t> equal, std::pmr::memory_resource &scratch) const {
    assert(positions.size() == source_rows.size() && equal.size() == positions.size());
    std::ranges::fill(equal, std::uint8_t{1});
    const auto &input = inputs_[input_index];
    const auto native = NativeRows{input.columns, source, scratch};
    native.for_each_column(source_rows, [&](std::size_t column, std::size_t begin, auto slots, const void *values) {
        input.columns[column].compare_native(positions.subspan(begin, slots.size()), slots, values,
                                             equal.subspan(begin, slots.size()));
    });
}

void JoinMatcher::insert_rows(std::size_t input_index, std::span<const row_id_t> positions,
                              std::span<const row_id_t> source_rows, const FrameReadStorage &source,
                              std::pmr::memory_resource &scratch) {
    assert(positions.size() == source_rows.size());
    auto &input = inputs_[input_index];
    auto &resource = memory_.memory_resource();
    auto cached = std::size_t{};
    auto rollback = util::scope_exit{[&]() noexcept {
        for (const auto position : positions.first(cached) | std::views::reverse) {
            if (input.live.reset(position))
                for (auto projection = std::size_t{}; projection != input.projections.size(); ++projection)
                    withdraw_projection(input_index, projection, position);
            for (auto &column : input.columns)
                column.erase(position, memory_);
            input.cached.reset(position);
        }
    }};
    for (const auto position : positions) {
        const auto inserted = input.cached.set(position, resource);
        assert(inserted);
        ++cached;
    }
    const auto native = NativeRows{input.columns, source, scratch};
    native.for_each_column(source_rows, [&](std::size_t column, std::size_t begin, auto slots, const void *values) {
        input.columns[column].set_native(positions.subspan(begin, slots.size()), slots, values, memory_);
    });
    for (const auto position : positions) {
        auto inserted = std::size_t{};
        auto unlink = util::scope_exit{[&]() noexcept {
            for (auto projection = std::size_t{}; projection != inserted; ++projection)
                withdraw_projection(input_index, projection, position);
        }};
        for (; inserted != input.projections.size(); ++inserted)
            insert_projection(input_index, inserted, position);
        const auto added = input.live.set(position, resource);
        assert(added);
        unlink.release();
    }
    rollback.release();
}

void JoinMatcher::withdraw_rows(std::size_t input_index, std::span<const row_id_t> positions) {
    auto &input = inputs_[input_index];
    for (const auto position : positions) {
        assert(input.live.contains(position));
        for (auto projection = std::size_t{}; projection != input.projections.size(); ++projection)
            withdraw_projection(input_index, projection, position);
        input.live.reset(position);
    }
}

void JoinMatcher::release_rows(std::size_t input_index, std::span<const row_id_t> positions) {
    auto &input = inputs_[input_index];
    for (const auto position : positions) {
        assert(input.cached.contains(position) && !input.live.contains(position));
        for (auto &column : input.columns)
            column.erase(position, memory_);
        input.cached.reset(position);
    }
}

void JoinMatcher::prepare(JoinMatchWorkspace &workspace) const {
    workspace.contributors.assign(inputs_.size(), no_row);
    workspace.selections.assign(inputs_.size(), JoinMatchSelection::pending);
    workspace.components.assign(plan_->component_routes.size(), {});
    workspace.bound_components.clear();
    workspace.bound_components.reserve(plan_->component_routes.size());
}

void JoinMatcher::bind(JoinMatchRow row, JoinMatchWorkspace &workspace) const {
    const auto &input = plan_->inputs[row.input];
    assert(inputs_[row.input].cached.contains(row.position));
    for (auto column = std::size_t{}; column != input.matching.size(); ++column) {
        const auto component = input.matching[column].component;
        if (workspace.components[component].column != nullptr)
            continue;
        workspace.components[component] = {&inputs_[row.input].columns[column], row.position};
        workspace.bound_components.push_back(component);
    }
}

void JoinMatcher::unbind(std::size_t first, JoinMatchWorkspace &workspace) const {
    for (const auto component : std::span{workspace.bound_components}.subspan(first))
        workspace.components[component] = {};
    workspace.bound_components.resize(first);
}

bool JoinMatcher::compatible(std::size_t input_index, row_id_t position, std::span<const std::size_t> columns,
                             const JoinMatchWorkspace &workspace) const {
    const auto &definition = plan_->inputs[input_index];
    for (const auto column : columns) {
        const auto &bound = workspace.components[definition.matching[column].component];
        if (bound.column != nullptr &&
            !inputs_[input_index].columns[column].value_equals(position, *bound.column, bound.position))
            return false;
    }
    return true;
}

bool JoinMatcher::visit_rows(std::size_t input_index, const JoinMatchWorkspace &workspace,
                              void *context, RowVisitor visitor) const {
    const auto &definition = plan_->inputs[input_index];
    const auto &input = inputs_[input_index];
    auto selected = std::optional<std::size_t>{};
    for (auto projection = std::size_t{}; projection != definition.projections.size(); ++projection) {
        const auto &columns = definition.projections[projection].columns;
        if (std::ranges::all_of(columns, [&](std::size_t column) {
                return workspace.components[definition.matching[column].component].column != nullptr;
            })) {
            selected = projection;
            break;
        }
    }
    if (!selected) {
        // Every bound target component would provide a usable pairwise intersection.
        for (const auto position : input.live)
            if (!visitor(context, position))
                return false;
        return true;
    }
    const auto &projection = definition.projections[*selected];
    auto hash = std::size_t{};
    for (const auto column : projection.columns) {
        const auto &bound = workspace.components[definition.matching[column].component];
        hash ^= bound.column->value_hash(bound.position) + std::size_t{0x9e3779b9} + (hash << 6) + (hash >> 2);
    }
    const auto found = input.projections[*selected].index.find(
        static_cast<util::linear_hash_table::hash_type>(hash), [&](row_id_t candidate) {
            return std::ranges::all_of(projection.columns, [&](std::size_t column) {
                const auto &bound = workspace.components[definition.matching[column].component];
                return input.columns[column].value_equals(candidate, *bound.column, bound.position);
            });
        });
    if (!found)
        return true;
    auto position = *found;
    do {
        if (compatible(input_index, position, projection.residual_columns, workspace) && !visitor(context, position))
            return false;
        position = projection.unique ? no_row : input.projections[*selected].links[position].next;
    } while (position != no_row);
    return true;
}

bool JoinMatcher::has_compatible(std::size_t input, const JoinMatchWorkspace &workspace) const {
    return !visit_rows(input, workspace, nullptr, [](void *, row_id_t) { return false; });
}

bool JoinMatcher::can_constrain_later(std::size_t input_index, const JoinMatchWorkspace &workspace) const {
    for (const auto &column : plan_->inputs[input_index].matching) {
        if (workspace.components[column.component].column != nullptr)
            continue;
        for (const auto other : plan_->component_routes[column.component])
            if (other.input != input_index && workspace.selections[other.input] == JoinMatchSelection::pending)
                return true;
    }
    return false;
}

std::optional<std::size_t> JoinMatcher::next_input(const JoinMatchWorkspace &workspace) const {
    auto selected = std::optional<std::size_t>{};
    auto selected_shared = std::size_t{};
    for (auto input = std::size_t{}; input != inputs_.size(); ++input) {
        if (workspace.selections[input] != JoinMatchSelection::pending)
            continue;
        if (plan_->inputs[input].mode == JoinInputMode::inner)
            return input;
        auto shared = std::size_t{};
        for (const auto &column : plan_->inputs[input].matching) {
            if (workspace.components[column.component].column != nullptr)
                continue;
            for (const auto other : plan_->component_routes[column.component])
                if (other.input != input && workspace.selections[other.input] == JoinMatchSelection::pending) {
                    ++shared;
                    break;
                }
        }
        if (!selected || shared > selected_shared) {
            selected = input;
            selected_shared = shared;
        }
    }
    return selected;
}

void JoinMatcher::search(JoinMatchWorkspace &workspace, void *context, TupleVisitor visitor) const {
    // A deferred absence requires later bindings to eliminate all of its earlier candidates.
    for (auto input = std::size_t{}; input != inputs_.size(); ++input)
        if (workspace.selections[input] == JoinMatchSelection::deferred &&
            !can_constrain_later(input, workspace) && has_compatible(input, workspace))
            return;
    const auto next = next_input(workspace);
    if (!next) {
        if (std::ranges::any_of(workspace.contributors, [](row_id_t position) { return position != no_row; }))
            visitor(context, workspace.contributors);
        return;
    }
    struct Branch {
        const JoinMatcher *matcher;
        JoinMatchWorkspace *workspace;
        std::size_t input;
        void *context;
        TupleVisitor visitor;
        bool matched{};
    } branch{this, &workspace, *next, context, visitor};
    visit_rows(*next, workspace, &branch, [](void *state, row_id_t position) {
        auto &branch = *static_cast<Branch *>(state);
        auto &workspace = *branch.workspace;
        branch.matched = true;
        const auto first = workspace.bound_components.size();
        branch.matcher->bind({branch.input, position}, workspace);
        workspace.contributors[branch.input] = position;
        workspace.selections[branch.input] = JoinMatchSelection::present;
        auto restore = util::scope_exit{[&]() noexcept {
            branch.matcher->unbind(first, workspace);
            workspace.contributors[branch.input] = no_row;
            workspace.selections[branch.input] = JoinMatchSelection::pending;
        }};
        branch.matcher->search(workspace, branch.context, branch.visitor);
        return true;
    });
    if (plan_->inputs[*next].mode == JoinInputMode::inner)
        return;
    if (branch.matched && !can_constrain_later(*next, workspace))
        return;
    workspace.selections[*next] = branch.matched ? JoinMatchSelection::deferred : JoinMatchSelection::absent;
    auto restore = util::scope_exit{[&]() noexcept { workspace.selections[*next] = JoinMatchSelection::pending; }};
    search(workspace, context, visitor);
}

void JoinMatcher::probe(JoinMatchRow constraints, std::size_t input, JoinMatchWorkspace &workspace,
                        void *context, RowVisitor visitor) const {
    prepare(workspace);
    bind(constraints, workspace);
    visit_rows(input, workspace, context, visitor);
}

void JoinMatcher::enumerate(std::optional<JoinMatchRow> anchor, JoinMatchWorkspace &workspace,
                            void *context, TupleVisitor visitor) const {
    prepare(workspace);
    if (anchor) {
        assert(inputs_[anchor->input].live.contains(anchor->position));
        workspace.contributors[anchor->input] = anchor->position;
        workspace.selections[anchor->input] = JoinMatchSelection::present;
        bind(*anchor, workspace);
    }
    search(workspace, context, visitor);
}

} // namespace hg::frame::details
