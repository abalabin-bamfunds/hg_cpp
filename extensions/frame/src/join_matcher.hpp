#pragma once

#include "join_definition.hpp"
#include "join_key_storage.hpp"

#include <hg/util/linear_hash_table.hpp>
#include <hg/util/sparse_bunch.hpp>

#include <functional>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

namespace hg::frame::details {

struct JoinMatchProjection {
    std::vector<std::size_t> columns;
    std::vector<std::size_t> residual_columns;
    bool unique{};
};

struct JoinMatchInputPlan {
    const Schema *schema{};
    JoinInputMode mode;
    std::vector<JoinMatchingColumn> matching;
    std::vector<JoinMatchProjection> projections;
};

struct JoinMatchRoute {
    std::size_t input{};
    std::size_t column{};
};

// Immutable configuration shared by runtime instances.
struct JoinMatchPlan {
    std::vector<JoinMatchInputPlan> inputs;
    std::vector<std::vector<JoinMatchRoute>> component_routes;

    JoinMatchPlan(const ResolvedJoinDefinition &definition, std::span<const JoinInputMode> modes);
};

struct JoinMatchRow {
    std::size_t input{};
    row_id_t position{no_row};
};

struct JoinMatchCell {
    const JoinKeyColumnStorage *column{};
    row_id_t position{no_row};
};

enum class JoinMatchSelection { pending, present, absent, deferred };

// Search storage is reused across calls. Contributor spans are valid only during their visitor call.
struct JoinMatchWorkspace {
    std::pmr::vector<row_id_t> contributors;
    std::pmr::vector<JoinMatchSelection> selections;
    std::pmr::vector<JoinMatchCell> components;
    std::pmr::vector<std::size_t> bound_components;

    explicit JoinMatchWorkspace(std::pmr::memory_resource &memory)
        : contributors{&memory}, selections{&memory}, components{&memory}, bound_components{&memory} {}
};

class JoinMatcher {
  public:
    // The plan must outlive this matcher. Positions identify row lifetimes in one input.
    JoinMatcher(const JoinMatchPlan &plan, allocator memory);
    JoinMatcher(const JoinMatcher &) = delete;
    JoinMatcher &operator=(const JoinMatcher &) = delete;
    ~JoinMatcher();

    void insert_rows(std::size_t input, std::span<const row_id_t> positions, std::span<const row_id_t> source_rows,
                     const FrameReadStorage &source, std::pmr::memory_resource &scratch);
    // Compare cached constraints with current native cells without changing index membership.
    void compare_rows(std::size_t input, std::span<const row_id_t> positions, std::span<const row_id_t> source_rows,
                      const FrameReadStorage &source, std::span<std::uint8_t> equal,
                      std::pmr::memory_resource &scratch) const;
    // Withdrawn rows retain readable constraints but cannot be selected by enumeration or returned by probes.
    void withdraw_rows(std::size_t input, std::span<const row_id_t> positions);
    void release_rows(std::size_t input, std::span<const row_id_t> positions);

    // Published keys use the first present route. Missing routes and mapped nulls both publish null.
    KeyValue component_key(std::span<const row_id_t> contributors, std::size_t component) const;

    // Return false from the visitor to stop the probe.
    template <typename Visitor>
    void for_each_compatible(JoinMatchRow constraints, std::size_t input, JoinMatchWorkspace &workspace,
                             Visitor &&visitor) const {
        probe(constraints, input, workspace,
              const_cast<void *>(static_cast<const void *>(std::addressof(visitor))),
              [](void *context, row_id_t position) {
                  return std::invoke(*static_cast<std::remove_reference_t<Visitor> *>(context), position);
              });
    }

    template <typename Visitor> void enumerate_all(JoinMatchWorkspace &workspace, Visitor &&visitor) const {
        enumerate(std::nullopt, workspace,
                  const_cast<void *>(static_cast<const void *>(std::addressof(visitor))),
                  [](void *context, std::span<const row_id_t> contributors) {
                      std::invoke(*static_cast<std::remove_reference_t<Visitor> *>(context), contributors);
                  });
    }

    template <typename Visitor>
    void enumerate_from(JoinMatchRow anchor, JoinMatchWorkspace &workspace, Visitor &&visitor) const {
        enumerate(anchor, workspace, const_cast<void *>(static_cast<const void *>(std::addressof(visitor))),
                  [](void *context, std::span<const row_id_t> contributors) {
                      std::invoke(*static_cast<std::remove_reference_t<Visitor> *>(context), contributors);
                  });
    }

  private:
    struct NativeRows;

    struct Links {
        row_id_t previous{no_row};
        row_id_t next{no_row};
    };

    struct ProjectionState {
        util::linear_hash_table index;
        util::sparse_bunch<Links> links;
    };

    struct InputState {
        std::span<JoinKeyColumnStorage> columns;
        std::span<ProjectionState> projections;
        util::index<> cached;
        util::index<> live;
    };

    using RowVisitor = bool (*)(void *, row_id_t);
    using TupleVisitor = void (*)(void *, std::span<const row_id_t>);

    void clear() noexcept;
    std::size_t projection_hash(std::size_t input, std::size_t projection, row_id_t position) const;
    bool projection_equals(std::size_t input, std::size_t projection, row_id_t left, row_id_t right) const;
    void insert_projection(std::size_t input, std::size_t projection, row_id_t position);
    void withdraw_projection(std::size_t input, std::size_t projection, row_id_t position);
    void prepare(JoinMatchWorkspace &workspace) const;
    void bind(JoinMatchRow row, JoinMatchWorkspace &workspace) const;
    void unbind(std::size_t first, JoinMatchWorkspace &workspace) const;
    bool compatible(std::size_t input, row_id_t position, std::span<const std::size_t> columns,
                    const JoinMatchWorkspace &workspace) const;
    bool visit_rows(std::size_t input, const JoinMatchWorkspace &workspace, void *context, RowVisitor visitor) const;
    bool has_compatible(std::size_t input, const JoinMatchWorkspace &workspace) const;
    bool can_constrain_later(std::size_t input, const JoinMatchWorkspace &workspace) const;
    std::optional<std::size_t> next_input(const JoinMatchWorkspace &workspace) const;
    void search(JoinMatchWorkspace &workspace, void *context, TupleVisitor visitor) const;
    void probe(JoinMatchRow constraints, std::size_t input, JoinMatchWorkspace &workspace,
               void *context, RowVisitor visitor) const;
    void enumerate(std::optional<JoinMatchRow> anchor, JoinMatchWorkspace &workspace,
                   void *context, TupleVisitor visitor) const;

    const JoinMatchPlan *plan_;
    allocator memory_;
    std::span<InputState> inputs_;
};

} // namespace hg::frame::details
