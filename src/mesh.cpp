#include <hg/mesh.hpp>

#include <hg/graph/details/mesh_node.hpp>
#include <hg/graph/details/variadic_wiring_operations.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/mesh/details/default_mesh_wiring.hpp>
#include <hg/node/node_template.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_variable.hpp>

#include "thread_local_pointer.hpp"

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hg::details {
namespace {

util::thread_local_pointer &active_mesh_selection_wiring() {
    static auto active = util::thread_local_pointer{};
    return active;
}

class MeshSelectionWiringScope {
  public:
    MeshSelectionWiringScope(std::string_view name, const TimeSeriesType *item_type)
        : previous_{static_cast<MeshSelectionWiringScope *>(active_mesh_selection_wiring().get())}, name_{name},
          item_type_{item_type} {
        if (!name_.empty()) {
            for (auto *scope = previous_; scope != nullptr; scope = scope->previous_) {
                if (scope->name_ == name_) {
                    throw WiringError{"an enclosing mesh already has the name '" + name_ + "'"};
                }
            }
        }
        active_mesh_selection_wiring().set(this);
    }

    ~MeshSelectionWiringScope() { active_mesh_selection_wiring().set(previous_); }

    MeshSelectionWiringScope(const MeshSelectionWiringScope &) = delete;
    MeshSelectionWiringScope &operator=(const MeshSelectionWiringScope &) = delete;

    const MeshSelectionWiringScope *find(std::string_view name, std::size_t &depth) const noexcept {
        auto *scope = this;
        depth = 0;
        while (scope != nullptr && !name.empty() && scope->name_ != name) {
            scope = scope->previous_;
            ++depth;
        }
        return scope;
    }

    const TimeSeriesType &item_type() const {
        if (item_type_ == nullptr) {
            throw WiringError{"mesh()[key] requires the mesh branch output type to be resolved before dependency "
                              "selection"};
        }
        return *item_type_;
    }

  private:
    MeshSelectionWiringScope *previous_;
    std::string name_;
    const TimeSeriesType *item_type_;
};

class MeshBranchWiringDefinition final : public WiringDefinition {
  public:
    MeshBranchWiringDefinition(const WiringTemplate &branch, std::string name)
        : branch_{branch}, signature_{branch.signature()}, name_{std::move(name)} {}

    const Signature &signature() const final { return signature_; }
    bool preserves_input_point(std::size_t index) const noexcept final {
        return branch_.preserves_input_point(index);
    }
    bool allows_output_inference() const noexcept final { return branch_.allows_output_inference(); }
    bool same_binding_type_map(const TypeMap &left, const TypeMap &right) const final {
        return branch_.same_binding_type_map(left, right);
    }
    PreparedWiringTemplateCalls prepare(const WiringTemplate &, GraphWiring &wiring,
                                       std::span<const WiringArgument> arguments, const TypeMap *seed_type_map,
                                       const Signature *parameter_aliases) const final {
        auto prepared = branch_.prepare_calls(wiring, arguments, seed_type_map, parameter_aliases);
        for (auto &call : prepared.calls) {
            const auto *output = type_cast<TimeSeriesType>(call.match.resolution.signature.output);
            const auto *item_type = output == nullptr ? nullptr : &output->target_type();
            auto commit = std::move(call.commit);
            call.commit = [commit = std::move(commit), name = name_, item_type](
                              GraphWiring &target_wiring, std::span<const WiringArgument> supplied,
                              util::symbol path_name) mutable {
                auto scope = MeshSelectionWiringScope{name, item_type};
                return commit(target_wiring, supplied, path_name);
            };
        }
        return prepared;
    }
    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &wiring, ResolvedSignature signature,
                                    const WiringArguments &arguments,
                                    std::span<const WiringArgument> supplied) const final {
        const auto *output = type_cast<TimeSeriesType>(signature.output);
        auto scope = MeshSelectionWiringScope{name_, output == nullptr ? nullptr : &output->target_type()};
        return branch_.wire(wiring, std::move(signature), arguments, supplied);
    }

  private:
    WiringTemplate branch_;
    Signature signature_;
    std::string name_;
};

Signature default_mesh_signature(bool output) {
    auto parameters = std::vector<Parameter>{
        {util::symbol{"function"}, &GraphArgument::type()},
        {util::symbol{"args"}, &TSB<MESH_POSITIONAL>::type(), active, optional, false, VariadicMode::positional,
         variadic_wiring_operations<TSB<MESH_POSITIONAL>>()},
        {util::symbol{"kwargs"}, &TSB<MESH_NAMED>::type(), active, optional, false, VariadicMode::named,
         variadic_wiring_operations<TSB<MESH_NAMED>>()},
    };
    if (!output) {
        return {util::symbol{"default_mesh"}, std::move(parameters)};
    }

    const auto &result = TimeSeriesVariableInstance<TS_T>::get();
    auto resolvers = std::vector<VariableResolver>{VariableResolver{
        &result, [](const TypeMap &, const WiringArguments &arguments) -> TypeMapValue {
            const auto *function = arguments.graph(0);
            if (function == nullptr) {
                return static_cast<const Type *>(nullptr);
            }
            return static_cast<const Type *>(DefaultMeshWiring::from(*function).outer_signature.output);
        }}};
    return {util::symbol{"default_mesh"}, std::move(parameters), result, std::move(resolvers)};
}

class DefaultValueMeshDefinition final : public WiringDefinition {
  public:
    DefaultValueMeshDefinition() : signature_{default_mesh_signature(true)} {}
    const Signature &signature() const noexcept final { return signature_; }

    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &, ResolvedSignature,
                                    const WiringArguments &,
                                    std::span<const WiringArgument> arguments) const final {
        return DefaultMeshWiring::from(arguments.front().graph()).wire();
    }

  private:
    Signature signature_;
};

class DefaultSinkMeshDefinition final : public WiringDefinition {
  public:
    DefaultSinkMeshDefinition() : signature_{default_mesh_signature(false)} {}
    const Signature &signature() const noexcept final { return signature_; }

    RequirementResult check_requirements(const WiringArguments &arguments) const final {
        const auto *function = arguments.graph(0);
        return function != nullptr && DefaultMeshWiring::from(*function).outer_signature.output == nullptr
                   ? accept
                   : reject("the mesh branch graph produces an output");
    }

    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &, ResolvedSignature,
                                    const WiringArguments &,
                                    std::span<const WiringArgument> arguments) const final {
        return DefaultMeshWiring::from(arguments.front().graph()).wire();
    }

  private:
    Signature signature_;
};

} // namespace

WiringPoint mesh_dependency_selection(WiringArgument key, std::string_view name) {
    auto *scope = static_cast<MeshSelectionWiringScope *>(active_mesh_selection_wiring().get());
    if (scope == nullptr) {
        throw WiringError{"mesh()[key] is available only while wiring a mesh branch graph"};
    }

    auto depth = std::size_t{};
    const auto *target = scope->find(name, depth);
    if (target == nullptr) {
        throw WiringError{"no enclosing mesh is named '" + std::string{name} + "'"};
    }

    return wire_mesh_dependency(key, depth, target->item_type());
}

bool mesh_selection_exists(std::string_view name) {
    auto *scope = static_cast<MeshSelectionWiringScope *>(active_mesh_selection_wiring().get());
    auto depth = std::size_t{};
    return scope != nullptr && scope->find(name, depth) != nullptr;
}

GraphArgument build_mesh_graph_argument(const WiringTemplate &function, ResolvedMapCall call,
                                        bool preserve_named_arguments, std::string name, const TypeMap &type_map) {
    auto branch = WiringTemplate{std::make_shared<MeshBranchWiringDefinition>(function, std::move(name))};
    branch.configure_type_map(function.effective_type_map());
    auto built = build_map_graph_argument_wiring(util::symbol{"mesh"}, branch, std::move(call),
                                                 preserve_named_arguments, type_map);

    auto structure = built.structure;
    auto default_wiring = std::make_shared<DefaultMeshWiring>(DefaultMeshWiring{
        .graph = std::move(built.graph),
        .outer_signature = std::move(built.outer_signature),
        .outer_arguments = std::move(built.outer_arguments),
        .dictionary_key_set_parameter = built.dictionary_key_set_parameter,
    });
    return GraphArgument{std::move(structure), std::move(default_wiring)};
}

const DefaultMeshWiring &DefaultMeshWiring::from(const GraphArgument &argument) {
    const auto wiring = argument.payload<DefaultMeshWiring>();
    if (!wiring) {
        throw WiringError{"the default mesh overload requires a mesh graph argument"};
    }
    return *wiring;
}

std::optional<WiringPoint> DefaultMeshWiring::wire() const {
    auto node_template = make_mesh_node(graph, outer_signature);
    auto &outer = WiringContext::current().wiring();

    auto arguments = outer_arguments;
    if (dictionary_key_set_parameter) {
        auto &key_set = arguments[*dictionary_key_set_parameter];
        const auto &key_set_type =
            static_cast<const TimeSeriesType &>(*outer_signature.parameters[*dictionary_key_set_parameter].type);
        key_set = WiringArgument{outer.output_item(key_set.time_series(), key_set_item_id, key_set_type)};
    }

    auto call = outer.invoke_node(node_template, arguments);
    outer.register_nested_service_consumers(*graph.wiring, call.identity);
    return call.output;
}

} // namespace hg::details

namespace hg {

operator_<auto(GRAPH_T, TSB<details::MESH_POSITIONAL>, TSB<details::MESH_NAMED>)->TS_T,
          details::mesh_operator_implementation>
    mesh{"mesh", {"graph", "args", "kwargs"}};

namespace {

const auto register_default_mesh_overloads = [] {
    mesh.overload(WiringTemplate{std::make_shared<details::DefaultValueMeshDefinition>()});
    mesh.overload(WiringTemplate{std::make_shared<details::DefaultSinkMeshDefinition>()});
    return true;
}();

} // namespace
} // namespace hg
