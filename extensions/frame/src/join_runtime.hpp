#pragma once

#include "join_results.hpp"

namespace hg::frame::details {

// Input state and publication for a resolved multi-input join. The definition and plan must outlive it.
// The aggregate node calls evaluate only when all inputs are valid and calls clear on invalidation.
class JoinRuntime {
  public:
    JoinRuntime(const ResolvedJoinDefinition &definition, const JoinMatchPlan &matching, allocator memory);
    JoinRuntime(const JoinRuntime &) = delete;
    JoinRuntime &operator=(const JoinRuntime &) = delete;
    ~JoinRuntime();

    void clear() noexcept;

    template <typename Output>
    void evaluate(std::span<const TimeSeriesInputData> inputs, const Output &output,
                  std::pmr::memory_resource &scratch) {
        auto work = Changes{inputs.size(), scratch};
        collect(inputs, work);
        auto release_retired = util::scope_exit{[&]() noexcept { retire(work); }};
        const auto remapped = definition_->view
                                  ? std::span<const row_id_t>{work.inputs[definition_->view->domain_input].remapped}
                                  : std::span<const row_id_t>{};
        results_->reconcile(*matcher_, work.sources, work.source_rows, work.dirty, work.anchors,
                            work.payload, output, scratch, inputs, remapped);
    }

  private:
    struct Column {
        RowChanges (*changes)(const TimeSeriesInputData &){};
        bool matching{};
        bool payload{};
    };
    struct Input {
        std::span<Column> columns;
        util::occupancy_index positions;
        util::sparse_bunch<row_id_t> source_ids;
        util::index<> source_rows;
        util::sparse_bunch<row_id_t> source_positions;

        row_id_t position(row_id_t source) const noexcept;
        row_id_t source_id(row_id_t position) const noexcept;
        row_id_t add(row_id_t source, std::pmr::memory_resource &memory);
        void remove(row_id_t position, std::pmr::memory_resource &memory) noexcept;
        void remap(std::span<const RowIdRemapping> remappings, std::pmr::vector<row_id_t> &remapped,
                   std::pmr::memory_resource &memory);
        void release_removed(std::span<const row_id_t> removed, std::pmr::memory_resource &memory) noexcept;
        void clear(std::pmr::memory_resource &memory) noexcept;
    };
    struct InputChanges {
        std::pmr::vector<row_id_t> removed;
        std::pmr::vector<row_id_t> changed;
        std::pmr::vector<row_id_t> added;
        std::pmr::vector<row_id_t> remapped;
        util::index<> anchors;
        util::index<> payload;

        explicit InputChanges(std::pmr::memory_resource &memory)
            : removed{&memory}, changed{&memory}, added{&memory}, remapped{&memory} {}
    };
    struct Changes {
        std::pmr::memory_resource &memory;
        std::span<InputChanges> inputs;
        std::pmr::vector<FrameReadStorage> sources;
        std::pmr::vector<JoinSourceRows> source_rows;
        std::pmr::vector<const util::index<> *> anchors;
        std::pmr::vector<const util::index<> *> payload;
        util::index<> dirty;
        JoinMatchWorkspace matching;

        Changes(std::size_t count, std::pmr::memory_resource &memory);
        ~Changes();
    };

    void collect(std::span<const TimeSeriesInputData> inputs, Changes &work);
    void collect_associations(JoinMatchRow row, Changes &work);
    void retire(const Changes &work) noexcept;

    const ResolvedJoinDefinition *definition_;
    const JoinMatchPlan *matching_;
    allocator memory_;
    std::span<Input> inputs_;
    std::optional<JoinMatcher> matcher_;
    std::optional<JoinResults> results_;
};

} // namespace hg::frame::details
