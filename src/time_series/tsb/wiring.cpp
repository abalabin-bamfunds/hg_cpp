#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/time_series/tsb/tsb.hpp>

#include "../../materialized_collection_wiring_record.hpp"

#include <hg/evaluation_context.hpp>
#include <hg/graph/compiled_node.hpp>
#include <hg/graph/details/variadic_wiring_operations.hpp>
#include <hg/graph/details/variadic_wiring_record.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/node/node_template.hpp>
#include <hg/operators.hpp>
#include <hg/time_series/tsb/tsb_free_runtime_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_reference_type.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace hg::details {
namespace {

class FreeTimeSeriesBundleNodeDefinition final : public NodeWiringDefinition {
  public:
    FreeTimeSeriesBundleNodeDefinition(const TimeSeriesBundleType &type, std::span<const WiringArgument> fields)
        : signature_{make_signature(type, fields)} {}

    const Signature &signature() const override { return signature_; }
    EvaluationFunction evaluation_function(const ResolvedSignature &) const noexcept override { return &evaluate; }
    NodeFunction start_function(const ResolvedSignature &) const noexcept override { return &start; }
    const TimeSeriesRuntimeType *output_runtime_type(const WiringArguments &arguments) const override {
        return &free_time_series_bundle_runtime_type(
            static_cast<const TimeSeriesBundleType &>(*arguments.resolved_output_type()));
    }
    bool uses_time_series_input_runtime_type(const ResolvedSignature &, std::size_t) const noexcept override {
        return true;
    }
    InputNotification input_notification(std::size_t input_index) const noexcept override {
        return {&input_changed, input_index};
    }

  private:
    static Signature make_signature(const TimeSeriesBundleType &type, std::span<const WiringArgument> fields) {
        auto parameters = std::vector<Parameter>{};
        parameters.reserve(type.item_count());
        for (auto index = std::size_t{}; index < type.item_count(); ++index) {
            parameters.push_back({type.item_name(index), &type.item_type(index), active, optional});
            parameters.back().valid_items = fields[index].annotations().valid_items;
        }
        return {util::symbol{"bundle"}, std::move(parameters), type};
    }

    static free_time_series_bundle_storage &storage(OutputChangeContext &context,
                                                   const CompiledNode &compiled_node) noexcept {
        return *static_cast<free_time_series_bundle_storage *>(
            context.runtime_graph().node(compiled_node).output_value());
    }

    static void input_changed(OutputChangeContext &context, const CompiledNode *compiled_node, std::size_t,
                              std::size_t input_index, OutputChange) {
        auto &value = storage(context, *compiled_node);
        if (value.change_time != context.evaluation_time()) {
            value.modified.clear();
            value.change_time = context.evaluation_time();
        }
        value.modified.set(static_cast<std::uint32_t>(input_index), context.runtime_graph().allocation());
    }

    static void start(const CompiledNode &node, void *runtime_storage, EvaluationContext *context) noexcept {
        const auto runtime_node = Node{node, runtime_storage};
        static_cast<free_time_series_bundle_storage *>(runtime_node.output_value())->node = &node;
        if (runtime_node.input_count() == 0) {
            runtime_node.output_last_updated().publish(context->evaluation_time());
        }
    }

    static bool evaluate(const CompiledNode &node, void *runtime_storage, EvaluationContext *context) noexcept {
        const auto runtime_node = Node{node, runtime_storage};
        const auto &value = *static_cast<const free_time_series_bundle_storage *>(runtime_node.output_value());
        auto &state = runtime_node.output_last_updated();
        if (free_bundle_valid(value)) {
            state.publish(context->evaluation_time());
        } else if (state.valid()) {
            state.invalidate(context->evaluation_time());
        }
        return true;
    }

    Signature signature_;
};

const NodeTemplate &free_time_series_bundle_node_template(const TimeSeriesBundleType &type,
                                                          std::span<const WiringArgument> fields) {
    static auto templates = std::vector<NodeTemplate>{};

    const auto existing = std::ranges::find_if(templates, [&](const auto &node_template) {
        const auto &signature = node_template.signature();
        if (signature.output() != &type || signature.parameter_count() != fields.size()) {
            return false;
        }
        for (auto index = std::size_t{}; index < fields.size(); ++index) {
            if (signature.parameter(index).valid_items != fields[index].annotations().valid_items) {
                return false;
            }
        }
        return true;
    });
    if (existing != templates.end()) {
        return *existing;
    }

    return templates.emplace_back(std::make_shared<FreeTimeSeriesBundleNodeDefinition>(type, fields));
}

WiringPoint reference_bundle_field(WiringPoint bundle, util::symbol name) {
    const auto &type = type_cast<TimeSeriesBundleType>(bundle.type().target_type());
    auto reference = bundle;
    if (type_cast<TimeSeriesReferenceType>(&bundle.type()) == nullptr) {
        const auto &reference_type = time_series_reference_type(type, TimeSeriesGuarantee::const_);
        reference = bundle.record()->wiring().materialize(bundle, reference_type);
    }
    return static_cast<WiringPoint>(operators::getattr(reference, name));
}

class FreeTimeSeriesBundleWiringRecord final : public WiringRecord {
  public:
    FreeTimeSeriesBundleWiringRecord(const TimeSeriesBundleType &type, std::vector<WiringArgument> fields)
        : WiringRecord{type}, fields_{std::move(fields)} {}

    std::optional<WiringArgument> collection_argument(std::size_t index) const override {
        return WiringArgument::borrow(fields_.at(index));
    }
    std::optional<std::span<const WiringArgument>> collection_original_arguments() const noexcept override {
        return std::span<const WiringArgument>{fields_};
    }

    bool materialisation_ready_impl() const noexcept override {
        return std::ranges::all_of(fields_, [](const auto &field) {
            return !field.is_time_series() || field.time_series().record()->materialisation_ready();
        });
    }

  private:
    MaterialisationPreparation prepare_materialisation(const TimeSeriesType &target_type) const override {
        const auto *bundle = type_cast<TimeSeriesBundleType>(&target_type.target_type());
        if (bundle == nullptr) {
            throw WiringError{"a free TSB requires a TSB parameter"};
        }

        auto preparation = MaterialisationPreparation{};
        preparation.dependencies.reserve(bundle->item_count());
        for (auto index = std::size_t{}; index < bundle->item_count(); ++index) {
            const auto name = bundle->item_name(index);
            const auto field = std::ranges::find(fields_, name, [](const auto &argument) { return *argument.name(); });
            if (field == fields_.end()) {
                throw WiringError{"a free TSB does not provide a required field"};
            }
            if (field->is_time_series()) {
                preparation.dependencies.push_back(
                    {field->time_series(), &bundle->item_type(index), {}, {}, name, bundle->item_id(index)});
            }
        }
        return preparation;
    }

    WiringPoint materialize(const TimeSeriesType &target_type) const override {
        const auto *bundle = type_cast<TimeSeriesBundleType>(&target_type.target_type());
        if (bundle == nullptr) {
            throw WiringError{"a free TSB requires a TSB parameter"};
        }

        const auto result = materialize_time_series_bundle(fields_, *bundle);
        return wiring().materialize(result, target_type);
    }

    std::vector<WiringArgument> fields_;
};

class TimeSeriesBundleFieldWiringRecord final : public WiringRecord {
  public:
    TimeSeriesBundleFieldWiringRecord(WiringPoint bundle, const TimeSeriesBundleType &type,
                                      std::size_t index)
        : WiringRecord{type.item_type(index)}, bundle_{bundle}, field_{type.item_id(index)},
          name_{type.item_name(index)}, index_{index} {}

    bool materialisation_ready_impl() const noexcept override { return bundle_.record()->materialisation_ready(); }

  private:
    MaterialisationPreparation prepare_materialisation(const TimeSeriesType &target_type) const override {
        auto preparation = WiringRecord::prepare_materialisation(target_type);
        preparation.dependencies.push_back({bundle_, &bundle_.type(), {}, {}, std::nullopt, field_});
        return preparation;
    }

    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        auto &graph_wiring = wiring();
        const auto bundle = graph_wiring.materialize(bundle_, bundle_.type());
        if (const auto argument = bundle.record()->collection_argument(index_)) {
            return graph_wiring.materialize(argument->time_series().as(requested_type), requested_type);
        }
        const auto &runtime_type = graph_wiring.output_runtime_type(bundle);
        if (!bundle.record()->has_wired_output() || !runtime_type.try_item_layout(field_)) {
            const auto field = reference_bundle_field(bundle, name_);
            return graph_wiring.materialize(field.as(requested_type), requested_type);
        }
        const auto field = graph_wiring.output_item(bundle, field_, type());
        return graph_wiring.materialize(field.as(requested_type), requested_type);
    }

    WiringPoint bundle_;
    item_id_t field_;
    util::symbol name_;
    std::size_t index_;
};

class TimeSeriesBundleVariadicWiringOperations final : public VariadicWiringOperations {
  public:
    void validate_parameter(const TimeSeriesType &type, VariadicMode) const override {
        if (type_cast<TimeSeriesBundleType>(&type.target_type()) == nullptr) {
            throw std::invalid_argument{"a variadic TSB parameter requires a TSB"};
        }
    }

    VariadicCapture capture(const TimeSeriesType &parameter_type, VariadicMode mode,
                            std::vector<WiringArgument> arguments, allocator *memory) const override {
        const auto *target_type = type_cast<TimeSeriesBundleType>(&parameter_type.target_type());
        if (target_type != nullptr && target_type->schema_type().is_resolved()) {
            const auto &capture_type = static_cast<const TimeSeriesBundleType &>(
                target_type->with_guarantee(TimeSeriesGuarantee::ordinary));
            if (arguments.size() != capture_type.item_count()) {
                throw WiringError{"variadic TSB fields do not match their inferred schema"};
            }

            auto captured = std::vector<WiringArgument>{};
            captured.reserve(capture_type.item_count());
            for (auto index = std::size_t{}; index < capture_type.item_count(); ++index) {
                const auto name = capture_type.item_name(index);
                const auto argument = mode == VariadicMode::positional
                                          ? arguments.begin() + static_cast<std::ptrdiff_t>(index)
                                          : std::ranges::find_if(arguments, [&](const auto &candidate) {
                                                return candidate.name() == name;
                                            });
                if (argument == arguments.end()) {
                    throw WiringError{"a variadic TSB field is absent from its inferred schema"};
                }

                auto field = WiringArgument::borrow(*argument);
                field.set_variadic_name(name, mode);
                captured.push_back(memory == nullptr ? std::move(field) : field.clone(*memory));
            }
            return {&capture_type, std::move(captured)};
        }

        auto fields = std::vector<SchemaField>{};
        auto captured = std::vector<WiringArgument>{};
        fields.reserve(arguments.size());
        captured.reserve(arguments.size());

        for (auto &argument : arguments) {
            if (mode == VariadicMode::named && !argument.name()) {
                throw WiringError{"a variadic TSB field requires a name"};
            }

            const auto name = mode == VariadicMode::positional
                                  ? util::symbol{std::to_string(fields.size())}
                                  : *argument.name();
            fields.push_back({name, &time_series_bundle_field_type(argument)});
            argument.set_variadic_name(name, mode);
            captured.push_back(memory == nullptr ? WiringArgument::borrow(argument) : argument.clone(*memory));
        }

        try {
            return {&TimeSeriesBundleType::from_fields(fields), std::move(captured)};
        } catch (const std::invalid_argument &error) {
            throw WiringError{error.what()};
        }
    }

    bool accepts_direct(const TimeSeriesType &type) const noexcept override {
        return type_cast<TimeSeriesBundleType>(&type.target_type()) != nullptr;
    }

    std::size_t item_count(const TimeSeriesType &type) const noexcept override {
        return type_cast<TimeSeriesBundleType>(type.target_type()).item_count();
    }

    util::symbol item_name(const TimeSeriesType &type, std::size_t index) const override {
        return type_cast<TimeSeriesBundleType>(type.target_type()).item_name(index);
    }

    const TimeSeriesType &item_type(const TimeSeriesType &type, std::size_t index) const override {
        return type_cast<TimeSeriesBundleType>(type.target_type()).item_type(index);
    }

    WiringPoint item(WiringPoint collection, std::size_t index) const override {
        return time_series_bundle_field(collection, index);
    }

    std::optional<std::span<const WiringArgument>>
    original_arguments(WiringPoint collection) const noexcept override {
        return collection.record()->collection_original_arguments();
    }

    std::vector<MaterialisationDependency>
    materialisation_dependencies(std::span<const WiringArgument> arguments,
                                 const TimeSeriesType &target_type) const override {
        const auto *bundle = type_cast<TimeSeriesBundleType>(&target_type.target_type());
        if (bundle == nullptr) {
            throw WiringError{"variadic TSB wiring requires a TSB"};
        }

        auto dependencies = std::vector<MaterialisationDependency>{};
        dependencies.reserve(bundle->item_count());
        for (auto index = std::size_t{}; index < bundle->item_count(); ++index) {
            const auto name = bundle->item_name(index);
            const auto argument = std::ranges::find_if(arguments, [&](const auto &candidate) {
                return candidate.name() == name;
            });
            if (argument == arguments.end()) {
                throw WiringError{"a variadic TSB does not provide a required field"};
            }
            if (argument->is_time_series()) {
                dependencies.push_back({argument->time_series(), &bundle->item_type(index), {}, {}, name,
                                        bundle->item_id(index)});
            }
        }
        return dependencies;
    }

    WiringPoint materialize(std::span<const WiringArgument> arguments,
                            const TimeSeriesType &target_type) const override {
        const auto *bundle = type_cast<TimeSeriesBundleType>(&target_type.target_type());
        if (bundle == nullptr) {
            throw WiringError{"variadic TSB wiring requires a TSB"};
        }

        const auto result = materialize_time_series_bundle(arguments, *bundle);
        return result.record()->wiring().materialize(result, target_type);
    }
};

} // namespace

const TimeSeriesType &time_series_bundle_field_type(const WiringArgument &argument) {
    if (argument.is_time_series()) {
        const auto *type = type_cast<TimeSeriesType>(&argument.type());
        if (type == nullptr) {
            throw WiringError{"a free TSB field requires a time series or scalar"};
        }
        return *type;
    }
    if (!argument.is_scalar()) {
        throw WiringError{"a free TSB field requires a time series or scalar"};
    }

    const auto *scalar = type_cast<ScalarType>(&argument.type());
    if (scalar == nullptr) {
        throw WiringError{"a free TSB scalar field requires a scalar type"};
    }

    const auto guarantee = argument.present() ? TimeSeriesGuarantee::const_ : TimeSeriesGuarantee::final;
    const auto &type = time_series_value_type(*scalar, guarantee);
    if (!argument.is_untyped_absent_scalar()) {
        (void)resolve_time_series_runtime_type(type);
    }
    return type;
}

bool has_matching_time_series_bundle_order(const TimeSeriesType &source, const TimeSeriesType &target) noexcept {
    const auto *source_bundle = type_cast<TimeSeriesBundleType>(&source);
    const auto *target_bundle = type_cast<TimeSeriesBundleType>(&target);
    if (source_bundle == nullptr || target_bundle == nullptr || !source_bundle->is_resolved() ||
        !target_bundle->is_resolved()) {
        return true;
    }
    if (target_bundle->item_count() > source_bundle->item_count()) {
        return false;
    }

    for (auto index = std::size_t{}; index < target_bundle->item_count(); ++index) {
        if (source_bundle->item_name(index) != target_bundle->item_name(index) ||
            !has_matching_time_series_bundle_order(source_bundle->item_type(index), target_bundle->item_type(index))) {
            return false;
        }
    }
    return true;
}

WiringPoint make_free_time_series_bundle(std::span<const WiringArgument> fields) {
    auto &wiring = WiringContext::current().wiring();
    auto field_types = std::vector<SchemaField>{};
    field_types.reserve(fields.size());
    auto owned_fields = std::vector<WiringArgument>{};
    owned_fields.reserve(fields.size());
    for (const auto &argument : fields) {
        if (argument.is_scalar() && !argument.present() && !argument.is_untyped_absent_scalar()) {
            continue;
        }
        if (!argument.name()) {
            throw WiringError{"a free TSB field requires a name"};
        }

        field_types.push_back({*argument.name(), &time_series_bundle_field_type(argument)});
        owned_fields.push_back(argument.clone(wiring.allocation()));
    }

    const TimeSeriesBundleType *type;
    try {
        type = &TimeSeriesBundleType::from_fields(field_types);
    } catch (const std::invalid_argument &error) {
        throw WiringError{error.what()};
    }

    return add_wiring_record(std::make_unique<FreeTimeSeriesBundleWiringRecord>(*type, std::move(owned_fields)));
}

WiringPoint make_free_time_series_bundle(std::span<const WiringArgument> fields, const TimeSeriesBundleType &type) {
    auto &wiring = WiringContext::current().wiring();
    auto ordered = std::vector<WiringArgument>{};
    ordered.reserve(type.item_count());
    for (auto index = std::size_t{}; index < type.item_count(); ++index) {
        const auto name = type.item_name(index);
        const auto field = std::ranges::find_if(fields, [&](const auto &argument) {
            return argument.name() == name;
        });
        if (field == fields.end()) {
            throw WiringError{"a typed free TSB requires every declared field"};
        }
        auto argument = field->clone(wiring.allocation());
        argument.set_name(name);
        argument.clear_variadic_capture_mode();
        if (argument.is_time_series()) {
            const auto *source_bundle = type_cast<TimeSeriesBundleType>(&argument.time_series().type());
            const auto *target_bundle = type_cast<TimeSeriesBundleType>(&type.item_type(index));
            if (source_bundle != nullptr && target_bundle != nullptr) {
                argument.replace_time_series(argument.time_series().as(type.item_type(index)));
                argument.set_resolution_type(type.item_type(index));
            }
        }
        ordered.push_back(std::move(argument));
    }
    return add_wiring_record(std::make_unique<FreeTimeSeriesBundleWiringRecord>(type, std::move(ordered)));
}

WiringPoint make_free_time_series_bundle(WiringPoint source, const TimeSeriesBundleType &type) {
    const auto *source_type = type_cast<TimeSeriesBundleType>(&source.type());
    if (source_type == nullptr) {
        throw WiringError{"a typed free TSB requires a TSB source"};
    }

    auto fields = std::vector<WiringArgument>{};
    fields.reserve(type.item_count());
    for (auto index = std::size_t{}; index < type.item_count(); ++index) {
        const auto name = type.item_name(index);
        const auto source_index = source_type->find_item_index(name);
        if (!source_index) {
            throw WiringError{"a TSB source does not provide a required field"};
        }
        auto argument = time_series_bundle_argument(source, *source_index);
        argument.set_name(name);
        argument.clear_variadic_capture_mode();
        fields.push_back(std::move(argument));
    }
    return make_free_time_series_bundle(fields, type);
}

WiringPoint materialize_time_series_bundle(std::span<const WiringArgument> fields,
                                           const TimeSeriesBundleType &type) {
    auto ordered = std::vector<WiringArgument>{};
    ordered.reserve(type.item_count());
    for (auto index = std::size_t{}; index < type.item_count(); ++index) {
        const auto name = type.item_name(index);
        const auto field = std::ranges::find(fields, name, [](const auto &argument) { return *argument.name(); });
        if (field == fields.end()) {
            throw WiringError{"a free TSB does not provide a required field"};
        }

        auto argument = WiringArgument::borrow(*field);
        argument.clear_name();
        argument.clear_variadic_capture_mode();
        if (argument.is_scalar()) {
            if (!argument.present()) {
                argument = WiringArgument{operators::nothing[hg::type<TS_T> = type.item_type(index)]()};
            } else {
                argument = WiringArgument{static_cast<WiringPoint>(operators::const_(argument))};
            }
        } else if (!argument.is_time_series()) {
            throw WiringError{"a free TSB field requires a time series or scalar"};
        }

        if (argument.is_time_series()) {
            const auto point = argument.time_series();
            const auto input = point.record()->input_binding(point.type());
            if (input && input->is_borrowed()) {
                throw WiringError{"a free TSB cannot retain borrowed input bindings"};
            }
        }
        ordered.push_back(std::move(argument));
    }

    auto &wiring = WiringContext::current().wiring();
    for (auto index = std::size_t{}; index < ordered.size(); ++index) {
        auto &argument = ordered[index];
        auto field = argument.time_series().as(type.item_type(index));
        const auto item = wiring.materialize(field, type.item_type(index));
        argument.replace_time_series(item);
        argument.set_resolution_type(type.item_type(index));
    }

    const auto output = wiring.materialize(
        *free_time_series_bundle_node_template(type, ordered)(std::span<const WiringArgument>{ordered}), type);
    for (auto index = std::size_t{}; index < ordered.size(); ++index) {
        ordered[index].set_name(type.item_name(index));
    }
    return retain_materialized_collection(output, std::move(ordered));
}

WiringPoint time_series_bundle_field(WiringPoint bundle, std::size_t index) {
    auto argument = time_series_bundle_argument(bundle, index);
    if (argument.is_time_series()) {
        return argument.time_series();
    }
    argument.clear_name();
    argument.clear_variadic_capture_mode();
    if (!argument.present()) {
        const auto &type = type_cast<TimeSeriesBundleType>(bundle.type().target_type());
        return operators::nothing[hg::type<TS_T> = type.item_type(index)]();
    }
    return operators::const_(argument);
}

WiringPoint time_series_bundle_field(WiringPoint bundle, util::symbol name) {
    const auto *type = type_cast<TimeSeriesBundleType>(&bundle.type().target_type());
    if (type == nullptr) {
        throw WiringError{"TSB field selection requires a TSB"};
    }

    for (auto index = std::size_t{}; index < type->item_count(); ++index) {
        if (type->item_name(index) == name) {
            return time_series_bundle_field(bundle, index);
        }
    }

    throw WiringError{"a TSB has no field with the requested name"};
}

WiringArgument time_series_bundle_argument(WiringPoint bundle, std::size_t index) {
    const auto *type = type_cast<TimeSeriesBundleType>(&bundle.type().target_type());
    if (type == nullptr) {
        throw WiringError{"TSB field selection requires a TSB"};
    }
    if (index >= type->item_count()) {
        throw WiringError{"time series bundle field index is out of range"};
    }

    const auto &record = *bundle.record();
    if (auto argument = record.collection_argument(index)) {
        return std::move(*argument);
    }

    if (record.input_binding(*type)) {
        return WiringArgument{reference_bundle_field(bundle, type->item_name(index))};
    }

    const auto field = type->item_id(index);
    auto selected = std::make_unique<TimeSeriesBundleFieldWiringRecord>(bundle, *type, index);
    return WiringArgument{add_item_wiring_record(bundle, field, std::move(selected))};
}

const VariadicWiringOperations &time_series_bundle_variadic_wiring_operations() noexcept {
    static const auto operations = TimeSeriesBundleVariadicWiringOperations{};
    return operations;
}

} // namespace hg::details

namespace hg {

wp<> bundle(std::span<const WiringArgument> fields) {
    return wp<>{details::make_free_time_series_bundle(fields)};
}

} // namespace hg
