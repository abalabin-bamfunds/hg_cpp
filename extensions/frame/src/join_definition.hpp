#pragma once

#include <hg/frame/frame.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hg::frame::details {

struct JoinSourceColumn {
    std::size_t input{};
    util::symbol name;
};

struct JoinColumnMapping {
    util::symbol name;
    std::vector<JoinSourceColumn> sources;
};

struct JoinMatchingColumn {
    std::size_t component{};
    std::size_t column{};
};

struct ResolvedJoinInput {
    const Schema *schema{};
    std::vector<JoinMatchingColumn> matching;
    bool matching_unique{};
};

struct JoinMatchingComponent {
    util::symbol name;
    const Type *type{};
};

struct ResolvedJoinColumn {
    util::symbol name;
    const Type *type{};
    std::vector<FrameColumnSource> sources;
    std::optional<std::size_t> matching_component;
};

enum class JoinInputMode { inner, outer };

struct JoinViewPlan {
    std::size_t domain_input{};
    std::vector<std::size_t> projection;
    std::vector<std::size_t> computed_columns;
    bool filtering{};
};

// Column mappings resolved during wiring.
struct ResolvedJoinDefinition {
    std::vector<ResolvedJoinInput> inputs;
    std::vector<JoinMatchingComponent> matching;
    std::vector<ResolvedJoinColumn> columns;
    std::vector<std::size_t> key_columns;
    std::optional<JoinViewPlan> view;

    // Select a source domain only when declared keys prove one result per domain row.
    void resolve_view(std::span<const JoinInputMode> modes);
    const Schema &resolve_schema(const SchemaMetadata &metadata, const Schema *requested = nullptr) const;
};

const Schema *requested_join_output_schema(const TypeMap &type_map);
const Schema &resolved_frame_schema(WiringPoint source, std::string_view context = "frame::join");
std::optional<std::vector<std::string>> declared_frame_key(const Schema &schema);
std::vector<WiringArgument> join_bundle_arguments(WiringPoint bundle, std::string_view context);

ResolvedJoinDefinition resolve_join_columns(std::span<const Schema *const> schemas,
                                           std::span<const JoinColumnMapping> matching,
                                           std::span<const JoinColumnMapping> output_columns,
                                           std::span<const util::symbol> output_keys);

struct NamedJoinInput {
    util::symbol name;
    WiringPoint source;
    JoinInputMode mode;
};

// Sources and modes retained only while wiring the join.
struct NamedJoinWiring {
    std::vector<NamedJoinInput> inputs;
    ResolvedJoinDefinition definition;
    const Schema *result_schema{};
};

NamedJoinWiring resolve_named_join(WiringPoint inputs, std::span<const util::symbol> output_keys,
                                  const Schema *requested = nullptr);

} // namespace hg::frame::details
