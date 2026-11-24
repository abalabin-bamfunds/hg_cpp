#pragma once

#include "join_matcher.hpp"

#include <hg/util/runtime_bunch.hpp>
#include <hg/util/scope_exit.hpp>

#include <array>
#include <optional>

namespace hg::frame::details {

// Borrowed for one reconcile invocation. The owner maps valid cache positions to current source row IDs.
struct JoinSourceRows {
    const void *context{};
    row_id_t (*source_id)(const void *, row_id_t) noexcept{};
    row_id_t (*position)(const void *, row_id_t) noexcept{};
};

// Owned results use the output's keyed index; preserved results use their domain cache positions.
class JoinResults {
  public:
    // Both immutable configurations must outlive this state.
    JoinResults(const ResolvedJoinDefinition &definition, const JoinMatchPlan &matching, allocator memory);
    JoinResults(const JoinResults &) = delete;
    JoinResults &operator=(const JoinResults &) = delete;
    ~JoinResults();

    std::span<const row_id_t> contributors(row_id_t result) const noexcept;

    template <typename Visitor> void for_each_result(JoinMatchRow row, Visitor &&visitor) const {
        const auto &input = inputs_[row.input];
        if (!input.positions.contains(row.position))
            return;
        if (input.links_offset == implicit_offset) {
            std::invoke(visitor, row.position);
            return;
        }
        auto result = input.heads[row.position];
        while (result != no_row) {
            const auto next = input.links_offset == no_offset ? no_row : links(result, row.input).next;
            std::invoke(visitor, result);
            result = next;
        }
    }

    // Collect dirty results and structural anchors before calling this operation. The matcher and source-ID
    // mappings must already describe final live rows. Payload-only changes need no anchors or dirty results.
    // Payload positions identify current-cycle modified source rows; descriptors may retain older change bitmaps.
    template <typename Output>
    void reconcile(const JoinMatcher &matcher, std::span<const FrameReadStorage> sources,
                   std::span<const JoinSourceRows> source_rows, const util::index<> &dirty,
                   std::span<const util::index<> *const> anchors,
                   std::span<const util::index<> *const> payload_positions, const Output &output,
                   std::pmr::memory_resource &scratch, std::span<const TimeSeriesInputData> input_handles = {},
                   std::span<const row_id_t> domain_remapped = {}) {
        assert(view_output<Output> == definition_->view.has_value());
        assert(sources.size() == inputs_.size() && source_rows.size() == inputs_.size());
        assert(anchors.size() == inputs_.size() && payload_positions.size() == inputs_.size());
        const auto structural = !dirty.empty() || std::ranges::any_of(anchors, [](const auto *rows) {
            return !rows->empty();
        });
        if constexpr (!view_output<Output>) {
            if (!structural && std::ranges::all_of(payload_positions, [](const auto *rows) { return rows->empty(); })) {
                if (!output.valid())
                    output.clear();
                return;
            }
        }
        auto work = Publication{*this, sources, source_rows, payload_positions, structural, scratch};
        auto claimed = util::index<>{};
        auto release_claimed = util::scope_exit{[&]() noexcept { claimed.release(scratch); }};
        auto prune_heads = util::scope_exit{[&]() noexcept {
            for (const auto row : work.empty_heads)
                clear_empty_head(row);
        }};
        for (const auto result : dirty) {
            if constexpr (view_output<Output>)
                work.predicate.set(result, scratch);
            unlink(result, work.empty_heads);
        }

        const auto flush = [&] {
            if (work.count == 0)
                return;
            const auto ids = std::span{work.ids}.first(work.count);
            if constexpr (!view_output<Output>) {
                if (work.adding) {
                    if (!work.add_copy)
                        work.add_copy.emplace(output.prepare_copy(sources, work.add_columns));
                    output.add_batch(*work.add_copy, {work.row_spans, {}}, ids);
                    for (auto position = std::size_t{}; position != work.count; ++position) {
                        work.read_tuple(position);
                        insert(ids[position], work.tuple);
                        claimed.set(ids[position], scratch);
                    }
                    work.reset();
                    return;
                }
            }
            if (!work.set_copy)
                work.set_copy.emplace(output.prepare_copy(sources, work.payload_columns));
            output.set_batch(*work.set_copy, {work.row_spans, work.selections}, ids);
            work.reset();
        };
        const auto append = [&](std::span<const row_id_t> tuple, std::optional<row_id_t> existing) {
            if constexpr (view_output<Output>) {
                const auto result = tuple[definition_->view->domain_input];
                if (existing) {
                    const auto previous = contributors(result);
                    for (auto input = std::size_t{}; input != inputs_.size(); ++input)
                        if (previous[input] != tuple[input])
                            work.replaced[input].set(result, scratch);
                    replace(result, tuple, !dirty.contains(result), work.empty_heads);
                } else {
                    insert(result, tuple);
                    work.refill.set(result, scratch);
                }
                return;
            } else {
                const auto adding = !existing;
                if (work.count != 0 && (work.adding != adding || work.count == Publication::capacity))
                    flush();
                work.adding = adding;
                if (existing) {
                    const auto selected = work.select_payload(contributors(*existing), tuple, work.count);
                    replace(*existing, tuple, !dirty.contains(*existing), work.empty_heads);
                    if (!selected)
                        return;
                    work.ids[work.count] = *existing;
                }
                work.append(tuple);
            }
        };
        auto workspace = JoinMatchWorkspace{scratch};
        for (auto input = std::size_t{}; input != inputs_.size(); ++input)
            for (const auto anchor : *anchors[input])
                matcher.enumerate_from({input, anchor}, workspace, [&](std::span<const row_id_t> tuple) {
                    for (auto earlier = std::size_t{}; earlier != input; ++earlier)
                        if (tuple[earlier] != no_row && anchors[earlier]->contains(tuple[earlier]))
                            return;
                    if (work.count == Publication::capacity)
                        flush();
                    auto existing = std::optional<row_id_t>{};
                    if constexpr (view_output<Output>) {
                        const auto domain = definition_->view->domain_input;
                        const auto result = tuple[domain];
                        work.predicate.set(result, scratch);
                        if (dirty.contains(result) || inputs_[domain].positions.contains(result))
                            existing = result;
                    } else {
                        work.key.clear();
                        for (const auto column : definition_->key_columns) {
                            const auto component = *definition_->columns[column].matching_component;
                            work.key.push_back(matcher.component_key(tuple, component));
                        }
                        existing = output.find_key(work.key);
                    }
                    if (existing && claimed.contains(*existing)) {
                        if constexpr (!view_output<Output>)
                            if (!std::ranges::equal(contributors(*existing), tuple))
                                throw std::invalid_argument{"frame::join has duplicate output keys"};
                        return;
                    }
                    if (existing)
                        claimed.set(*existing, scratch);
                    append(tuple, existing);
                    if constexpr (view_output<Output>)
                        claimed.set(tuple[definition_->view->domain_input], scratch);
                });
        flush();

        for (const auto result : dirty) {
            if (claimed.contains(result))
                continue;
            erase_record(result);
            if constexpr (!view_output<Output>) {
                work.ids[work.count++] = result;
                if (work.count == Publication::capacity) {
                    output.erase_batch(std::span{work.ids}.first(work.count));
                    work.count = 0;
                }
            }
        }
        if constexpr (!view_output<Output>) {
            if (work.count != 0) {
                output.erase_batch(std::span{work.ids}.first(work.count));
                work.count = 0;
            }
            if (!output.valid())
                output.clear();
        } else {
            for (const auto position : domain_remapped) {
                work.predicate.set(position, scratch);
                work.refill.set(position, scratch);
            }
            bind_view(input_handles, source_rows, work.predicate, output, scratch);
            const auto &mapping = source_rows[definition_->view->domain_input];
            output.for_each_added([&](row_id_t id) {
                const auto position = mapping.position(mapping.context, id);
                if (position != no_row)
                    work.refill.set(position, scratch);
            });
            if (definition_->view->computed_columns.empty() ||
                (claimed.empty() && work.refill.empty() && std::ranges::all_of(payload_positions, [](const auto *rows) {
                    return rows->empty();
                })))
                return;
            work.prepare(*this, structural || !work.refill.empty());
            if (work.payload_columns.empty())
                return;
        }

        work.adding = false;
        const auto publish_payload = [&](row_id_t result, std::span<const row_id_t> tuple, bool all = false) {
            if (!work.select_payload({}, tuple, work.count, result, all))
                return;
            if constexpr (view_output<Output>) {
                const auto &mapping = source_rows[definition_->view->domain_input];
                work.ids[work.count] = mapping.source_id(mapping.context, result);
            } else {
                work.ids[work.count] = result;
            }
            work.append(tuple);
            if (work.count == Publication::capacity)
                flush();
        };
        if constexpr (view_output<Output>) {
            const auto pending = std::array{&claimed, &work.refill};
            util::index<>::for_each_set_union(pending, [&](row_id_t result) {
                if (inputs_[definition_->view->domain_input].positions.contains(result))
                    publish_payload(result, contributors(result), work.refill.contains(result));
            });
        }

        // Structural candidates already include their payload changes. Publish each remaining result from
        // its first changed payload input, selecting all of its changed cells in that visit.
        for (auto index = std::size_t{}; index != work.payload_inputs.size(); ++index) {
            const auto input = work.payload_inputs[index];
            for (const auto position : *payload_positions[input])
                for_each_result({input, position}, [&](row_id_t result) {
                    if (claimed.contains(result) || work.refill.contains(result))
                        return;
                    const auto tuple = contributors(result);
                    for (const auto earlier_input : std::span{work.payload_inputs}.first(index))
                        if (payload_positions[earlier_input]->contains(tuple[earlier_input]))
                            return;
                    publish_payload(result, tuple);
                });
        }
        flush();
    }

  private:
    template <template <typename, auto...> typename Field>
    using DOMAIN_SCHEMA = SchemaVariableDeclaration<"MULTI_JOIN_RESULT_DOMAIN">;
    template <typename Output>
    static constexpr bool view_output = requires(const Output &output) {
        output.bind_projection(std::declval<const In<TSF<DOMAIN_SCHEMA>> &>(), std::span<const std::size_t>{});
    };
    static constexpr auto no_offset = std::numeric_limits<std::size_t>::max();
    // The domain cache position is its result ID; positions supplies membership and heads stays empty.
    static constexpr auto implicit_offset = no_offset - 1;
    struct Links {
        row_id_t previous{no_row};
        row_id_t next{no_row};
    };
    struct InputState {
        std::size_t links_offset{no_offset};
        util::sparse_bunch<row_id_t> heads;
        util::index<> positions;
    };
    struct Publication {
        static constexpr auto capacity = std::size_t{256};
        std::span<const FrameReadStorage> sources;
        std::span<const JoinSourceRows> source_rows;
        std::span<const util::index<> *const> payload_positions;
        std::pmr::vector<FrameColumnSource> routes;
        std::pmr::vector<FrameColumnCopy> add_columns;
        std::pmr::vector<FrameColumnCopy> payload_columns;
        std::pmr::vector<std::size_t> add_inputs;
        std::pmr::vector<std::size_t> payload_inputs;
        std::pmr::vector<row_id_t> tuples;
        std::pmr::vector<row_id_t> rows;
        std::pmr::vector<std::span<const row_id_t>> row_spans;
        std::pmr::vector<row_id_t> tuple;
        std::pmr::vector<KeyValue> key;
        std::pmr::vector<JoinMatchRow> empty_heads;
        std::pmr::vector<std::array<std::uint64_t, 4>> selection_words;
        std::pmr::vector<BatchSelection> selections;
        std::array<row_id_t, capacity> ids;
        std::optional<FrameCopy> add_copy;
        std::optional<FrameCopy> set_copy;
        std::pmr::vector<util::index<>> replaced;
        util::index<> refill;
        util::index<> predicate;
        std::pmr::memory_resource &memory;
        std::size_t count{};
        bool adding{};

        Publication(const JoinResults &state, std::span<const FrameReadStorage> sources,
                    std::span<const JoinSourceRows> source_rows,
                    std::span<const util::index<> *const> payload_positions, bool structural,
                    std::pmr::memory_resource &scratch);
        ~Publication();
        void prepare(const JoinResults &state, bool all_columns);
        void append(std::span<const row_id_t> contributors);
        void read_tuple(std::size_t position);
        bool select_payload(std::span<const row_id_t> previous, std::span<const row_id_t> current,
                            std::size_t position, row_id_t result = no_row, bool all = false);
        void reset();
    };

    template <typename Output>
    void bind_view(std::span<const TimeSeriesInputData> inputs, std::span<const JoinSourceRows> source_rows,
                   const util::index<> &predicate, const Output &output, std::pmr::memory_resource &scratch) const {
        const auto &plan = *definition_->view;
        assert(inputs.size() == inputs_.size());
        const auto source = In<TSF<DOMAIN_SCHEMA>>{inputs[plan.domain_input]};
        if (!plan.filtering) {
            output.bind_projection(source, plan.projection);
            return;
        }
        const auto &mapping = source_rows[plan.domain_input];
        auto changed_rows = std::pmr::vector<row_id_t>{&scratch};
        changed_rows.reserve(predicate.count());
        for (const auto position : predicate) {
            const auto id = mapping.source_id(mapping.context, position);
            if (id != no_row)
                changed_rows.push_back(id);
        }
        const auto evaluator = [&](const RowSet &rows, auto &&consume) {
            auto ids = std::array<row_id_t, Publication::capacity>{};
            auto values = std::array<std::uint8_t, Publication::capacity / 8>{};
            auto count = std::size_t{};
            const auto flush = [&] {
                if (count == 0)
                    return;
                std::invoke(consume, std::span{ids}.first(count),
                            ColumnBatch<bool>{0, count, values.data(), ColumnBatch<bool>::Validity::all_valid()});
                values.fill(0);
                count = 0;
            };
            rows.each([&](row_id_t id) {
                ids[count] = id;
                const auto position = mapping.position(mapping.context, id);
                if (position != no_row && inputs_[plan.domain_input].positions.contains(position))
                    values[count / 8] |= static_cast<std::uint8_t>(std::uint8_t{1} << (count % 8));
                if (++count == Publication::capacity)
                    flush();
            });
            flush();
        };
        output.bind_filter(source, plan.projection, false, changed_rows, evaluator);
    }

    static bool complete_key(const ResolvedJoinDefinition &definition, const JoinMatchInputPlan &input);
    static std::size_t record_size(const ResolvedJoinDefinition &definition, const JoinMatchPlan &matching);
    void clear() noexcept;
    const Links &links(row_id_t result, std::size_t input) const noexcept;
    Links &links(row_id_t result, std::size_t input) noexcept;
    void prepare_heads(std::span<const row_id_t> tuple);
    void clear_empty_heads(std::span<const row_id_t> tuple) noexcept;
    void clear_empty_head(JoinMatchRow row) noexcept;
    void link(row_id_t result) noexcept;
    void unlink(row_id_t result, std::pmr::vector<JoinMatchRow> &empty_heads);
    void insert(row_id_t result, std::span<const row_id_t> tuple);
    void replace(row_id_t result, std::span<const row_id_t> tuple, bool linked,
                 std::pmr::vector<JoinMatchRow> &empty_heads);
    void erase_record(row_id_t result) noexcept;

    const ResolvedJoinDefinition *definition_;
    const JoinMatchPlan *matching_;
    allocator memory_;
    std::span<InputState> inputs_;
    const util::runtime_item_layout layout_;
    util::runtime_sparse_bunch records_;
};

} // namespace hg::frame::details
