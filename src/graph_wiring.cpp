#include <hg/graph/graph_wiring.hpp>
#include <hg/service_catalogue.hpp>

#include <hg/graph/details/service_instance_registry.hpp>
#include <hg/graph/details/normalized_wiring_arguments.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/details/variadic_wiring_record.hpp>
#include <hg/graph/context.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/node/node_template.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/util/scope_exit.hpp>

#include "wiring_storage.hpp"
#include "time_series/ref/ref_node.hpp"
#include <hg/time_series/tsb/details/wiring.hpp>
#include "operator_resolution_cache.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <string_view>

namespace hg {

struct GraphWiring::PendingNodeCall {
    enum class State : std::uint8_t { pending, resolving, resolved };

    PendingNodeCall(const NodeTemplate &node_template, ResolvedSignature signature, const TypeMap &type_map,
                    std::span<const WiringArgument> arguments, const TimeSeriesRuntimeType *output_runtime_type,
                    const WiringPath *path,
                    details::MultiservicePorts *multiservice_ports, bool generated_label)
        : node_template{node_template}, signature{std::move(signature)}, type_map{type_map.copy()},
          arguments{arguments.begin(), arguments.end()}, output_runtime_type{output_runtime_type},
          context{details::ContextSnapshot::capture()}, path{path}, multiservice_ports{multiservice_ports},
          generated_label{generated_label} {
        const auto diagnostic_contexts = details::WiringDiagnosticContext::current(WiringContext::current().wiring());
        this->diagnostic_contexts.assign(diagnostic_contexts.begin(), diagnostic_contexts.end());
    }

    NodeTemplate node_template;
    ResolvedSignature signature;
    TypeMap type_map;
    std::vector<WiringArgument> arguments;
    const TimeSeriesRuntimeType *output_runtime_type;
    std::optional<NodeExceptionCapture> exception_capture;
    details::ContextSnapshot context;
    const WiringPath *path;
    details::MultiservicePorts *multiservice_ports;
    bool generated_label;
    std::vector<WiringErrorContext> diagnostic_contexts;
    State state{State::pending};
    std::optional<WiringPoint> pending_output;
    details::WiringRecord *pending_output_record{};
    std::optional<WiringPoint> output;
    std::optional<std::size_t> concrete_node_index;
};

const TimeSeriesType &GraphWiring::InheritedTimeSeriesRequirement::boundary_input_type() const {
    if (identity.is_object()) {
        const auto *existing_reference = type_cast<TimeSeriesReferenceType>(type);
        const auto &reference = existing_reference == nullptr
                                    ? time_series_reference_type(*type, *type->guarantee().value())
                                    : *existing_reference;
        return details::inherited_reference_transport_type(reference);
    }
    if (const auto *reference = type_cast<TimeSeriesReferenceType>(type)) {
        return reference->guarantee().value() == TimeSeriesGuarantee::const_
                   ? *type
                   : details::inherited_reference_transport_type(*reference);
    }
    return time_series_reference_type(*type, TimeSeriesGuarantee::const_);
}

namespace details {

class CollectionWiringViewRecord final : public WiringRecord {
  public:
    explicit CollectionWiringViewRecord(WiringPoint source) : WiringRecord{source.type()}, source_{source} {}

    const WiringRecord *source_identity() const noexcept override {
        return source_.record()->source_identity();
    }
    std::optional<WiringArgument> collection_argument(std::size_t index) const override {
        return source_.record()->collection_argument(index);
    }
    std::optional<std::span<const WiringArgument>> collection_original_arguments() const noexcept override {
        return source_.record()->collection_original_arguments();
    }

  private:
    bool materialisation_ready_impl() const noexcept override {
        return source_.record()->materialisation_ready();
    }

    MaterialisationPreparation prepare_materialisation(const TimeSeriesType &requested_type) const override {
        return source_.record()->prepare_materialisation(requested_type);
    }

    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        return wiring().materialize(source_, requested_type);
    }

    WiringPoint source_;
};

class InheritedTimeSeriesWiringRecord final : public WiringRecord {
  public:
    InheritedTimeSeriesWiringRecord(const TimeSeriesType &type, std::size_t requirement)
        : WiringRecord{type}, requirement_{requirement} {}

    std::optional<WiredInput> input_binding(const TimeSeriesType &requested_type) const noexcept override {
        return WiredInput::inherited(requirement_, type_cast<TimeSeriesReferenceType>(&requested_type) == nullptr);
    }

  private:
    WiringPoint materialize(const TimeSeriesType &) const override { return point(*this); }

    std::size_t requirement_;
};

class InheritedReferenceInputWiringRecord final : public WiringRecord {
  public:
    InheritedReferenceInputWiringRecord(const TimeSeriesReferenceType &type, std::size_t requirement)
        : WiringRecord{type}, requirement_{requirement} {}

    std::optional<WiredInput> input_binding(const TimeSeriesType &) const noexcept override {
        return WiredInput::inherited(requirement_, true);
    }

  private:
    WiringPoint materialize(const TimeSeriesType &) const override { return point(*this); }

    std::size_t requirement_;
};

class ContextUseWiringRecord final : public WiringRecord {
  public:
    ContextUseWiringRecord(const TimeSeriesType &type, WiringPoint transport, std::size_t requirement)
        : WiringRecord{type}, transport_{transport}, requirement_{requirement} {}

    std::optional<WiredInput> input_binding(const TimeSeriesType &requested_type) const noexcept override {
        const auto *reference = type_cast<TimeSeriesReferenceType>(&type());
        if (reference != nullptr && reference->guarantee().value() != TimeSeriesGuarantee::const_) {
            return std::nullopt;
        }
        return WiredInput::inherited(requirement_, type_cast<TimeSeriesReferenceType>(&requested_type) == nullptr);
    }

  private:
    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        const auto *reference = type_cast<TimeSeriesReferenceType>(&type());
        if (reference != nullptr && reference->guarantee().value() != TimeSeriesGuarantee::const_) {
            if (!forwarded_) {
                const auto input = wiring().register_record(
                    std::make_unique<InheritedReferenceInputWiringRecord>(*reference, requirement_));
                forwarded_ = forward_inherited_reference(input, *reference);
            }
            return *forwarded_;
        }
        if (reference == nullptr && type_cast<TimeSeriesReferenceType>(&requested_type) != nullptr) {
            return transport_;
        }
        return point(*this);
    }

    WiringPoint transport_;
    std::size_t requirement_;
    mutable std::optional<WiringPoint> forwarded_;
};

class LateInheritedUseWiringRecord final : public WiringRecord {
  public:
    LateInheritedUseWiringRecord(const TimeSeriesType &type, WiringPoint transport, std::size_t requirement)
        : WiringRecord{type}, transport_{transport}, requirement_{requirement} {}

  private:
    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        if (&requested_type == &transport_.type()) {
            return transport_;
        }
        if (!forwarded_) {
            const auto &reference = type_cast<TimeSeriesReferenceType>(transport_.type()).target_type();
            const auto input = wiring().register_record(
                std::make_unique<InheritedReferenceInputWiringRecord>(
                    type_cast<TimeSeriesReferenceType>(reference), requirement_));
            forwarded_ = forward_inherited_reference(input, type_cast<TimeSeriesReferenceType>(reference));
        }
        return *forwarded_;
    }

    WiringPoint transport_;
    std::size_t requirement_;
    mutable std::optional<WiringPoint> forwarded_;
};

class LateBoundWiringRecord final : public WiringRecord {
  public:
    explicit LateBoundWiringRecord(const TimeSeriesType &type) : WiringRecord{type} {}

    bool has_provider() const noexcept { return provider_.has_output(); }
    WiringPoint provider() const noexcept { return provider_; }

    void provide(WiringPoint provider) { provider_ = provider; }

    bool materialisation_ready_impl() const noexcept override {
        return has_provider() && provider_.record()->materialisation_ready();
    }

  private:
    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        if (!has_provider()) {
            throw WiringError{"a late-bound wiring point has no provider"};
        }
        return wiring().materialize(provider_, requested_type);
    }

    WiringPoint provider_;
};

class BorrowedInputWiringRecord final : public WiringRecord {
  public:
    BorrowedInputWiringRecord(const TimeSeriesType &type, std::size_t index)
        : WiringRecord{type}, input_{WiredInput::borrowed(index)} {}

    std::optional<WiredInput> input_binding(const TimeSeriesType &requested_type) const noexcept override {
        return type().accepts(requested_type) ? std::optional<WiredInput>{input_} : std::nullopt;
    }

  private:
    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        if (!type().accepts(requested_type)) {
            throw WiringError{"a borrowed input is incompatible with the requested time series type"};
        }
        return point(*this);
    }

    WiredInput input_;
};

class PendingNodeOutputWiringRecord final : public WiringRecord {
  public:
    PendingNodeOutputWiringRecord(const TimeSeriesType &type, std::size_t identity)
        : WiringRecord{type}, identity_{identity} {}

    std::optional<NodeCallIdentity> node_call_identity() const noexcept override {
        return NodeCallIdentity{identity_};
    }

    bool materialisation_ready_impl() const noexcept override { return wiring().pending_node_call_ready(identity_); }

  private:
    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        const auto output = wiring().resolve_pending_node_call(identity_);
        return wiring().materialize(output, requested_type);
    }

    std::size_t identity_;
};

} // namespace details

namespace {

util::linear_hash_table::hash_type output_item_hash(std::size_t parent, item_id_t item) noexcept {
    constexpr auto constant = std::size_t{0x9e3779b9};
    auto result = parent;
    result ^= static_cast<std::size_t>(item) + constant + (result << 6) + (result >> 2);
    return util::linear_hash_table::hash_code(result);
}

std::optional<Scalar<>> scalar_value(const WiringArgument &argument) {
    if (!argument.present()) {
        return std::nullopt;
    }
    return argument.scalar();
}

bool same_scalar_arguments(std::span<const WiredScalar> stored, std::span<const WiringArgument> arguments) {
    auto scalar_index = std::size_t{};
    for (const auto &argument : arguments) {
        if (!argument.is_scalar()) {
            continue;
        }

        const auto &candidate = stored[scalar_index++];
        if (candidate.has_value() != argument.present()) {
            return false;
        }
        if (!candidate.has_value()) {
            continue;
        }

        const auto current = scalar_value(argument);
        const auto stored_value = Scalar<>::from(candidate.runtime_type(), candidate.data());
        if (!stored_value.equals(*current)) {
            return false;
        }
    }

    return scalar_index == stored.size();
}

} // namespace

const GraphWiring &WiringPoint::graph() const {
    if (!has_output()) {
        throw WiringError{"a wiring point has no output"};
    }
    return record()->wiring();
}

const TimeSeriesType &WiringPoint::type() const {
    if (!has_output()) {
        throw WiringError{"a wiring point has no output"};
    }
    return record()->type();
}

WiringPoint WiringPoint::as(const Type &type) const {
    if (!has_output()) {
        throw WiringError{"a wiring point has no output"};
    }
    const auto *reference = type_cast<TimeSeriesReferenceType>(&type);
    if (reference != nullptr && type_cast<TimeSeriesReferenceType>(&this->type()) == nullptr) {
        if (const auto input = record()->input_binding(this->type()); input && input->is_borrowed()) {
            throw WiringError{"a borrowed input cannot be materialized as a reference"};
        }
        auto result = record()->wiring().materialisation_form(*this, *reference);
        return is_passive() ? result.with_passive_activity() : result;
    }
    if (type.accepts(this->type())) {
        const auto *target_type = type_cast<TimeSeriesType>(&type);
        const auto *source_bundle = type_cast<TimeSeriesBundleType>(&this->type());
        const auto *target_bundle = type_cast<TimeSeriesBundleType>(&type);
        if (source_bundle != nullptr && target_bundle != nullptr &&
            !details::has_matching_time_series_bundle_order(*source_bundle, *target_bundle)) {
            const auto source = without_passive_activity();
            auto result = details::make_free_time_series_bundle(source, *target_bundle);
            return is_passive() ? result.with_passive_activity() : result;
        }
        if (target_type != nullptr && details::variadic_wiring_record(*this) != nullptr) {
            const auto source = without_passive_activity();
            auto result = source.record()->wiring().register_record(
                std::make_unique<details::CollectionWiringViewRecord>(source));
            return is_passive() ? result.with_passive_activity() : result;
        }
        return *this;
    }

    const auto options = materialisation_options();
    if (std::ranges::any_of(options, [&](const auto &option) { return type.accepts(*option.target_type); })) {
        return *this;
    }

    throw WiringError{"a WiringPoint is incompatible with the requested type"};
}

GraphWiring::GraphWiring() : GraphWiring(allocator{}) {}

GraphWiring::GraphWiring(allocator memory)
    : allocator_{memory}, fixed_memory_{&allocator_.memory_resource()},
      variable_allocator_{*std::pmr::null_memory_resource()}, paths_{&fixed_memory_} {}

GraphWiring::GraphWiring(GraphWiring &parent) : GraphWiring(parent, allocator{}) {}

GraphWiring::GraphWiring(GraphWiring &parent, allocator memory)
    : allocator_{memory}, parent_{&parent}, fixed_memory_{&allocator_.memory_resource()},
      variable_allocator_{*std::pmr::null_memory_resource()}, paths_{&fixed_memory_} {}

void GraphWiring::ensure_open() const {
    if (finalization_state_ == FinalizationState::finalized || finalization_state_ == FinalizationState::failed) {
        throw WiringError{"a closed GraphWiring cannot accept more construction"};
    }
}

allocator &GraphWiring::variable_allocator() noexcept {
    return variable_allocator_;
}

allocator &GraphWiring::variable_allocator(const ScalarRuntimeType &runtime_type) {
    if (runtime_type.uses_variable_memory() && !variable_memory_) {
        variable_memory_.emplace(&allocator_.memory_resource());
        variable_allocator_ = allocator{*variable_memory_};
    }

    return variable_allocator();
}

GraphWiring::~GraphWiring() {
    operator_caches_.release(fixed_memory_);

    for (const auto &node : nodes_) {
        for (const auto &scalar : node.scalar_values()) {
            if (scalar.has_value() && scalar.runtime_type_->requires_destruction()) {
                auto memory = variable_allocator();
                scalar.runtime_type_->destroy(scalar.data_, memory);
            }
        }
    }

    wired_nodes_.release(fixed_memory_);
    output_items_.release(fixed_memory_);
    materialized_wiring_points_index_.release(fixed_memory_);
    materialisation_requirements_index_.release(fixed_memory_);
    prepared_materialisations_index_.release(fixed_memory_);
}

details::OperatorResolutionCache &
GraphWiring::operator_resolution_cache(std::shared_ptr<const WiringDefinition> definition) {
    if (parent_ != nullptr) {
        return parent_->operator_resolution_cache(std::move(definition));
    }

    auto *cache = operator_caches_.try_emplace(definition.get(), fixed_memory_).first;
    if (!*cache) {
        *cache = std::make_unique<details::OperatorResolutionCache>();
        (*cache)->definition = std::move(definition);
    }
    return **cache;
}

void GraphWiring::retain_wiring_owner(std::shared_ptr<const void> owner) {
    ensure_open();

    for (const auto &retained_owner : wiring_owners_) {
        if (retained_owner.get() == owner.get()) {
            return;
        }
    }

    wiring_owners_.push_back(std::move(owner));
}

void GraphWiring::destroy_scalars(std::span<const WiredScalar> scalars) noexcept {
    for (const auto &scalar : scalars) {
        if (!scalar.has_value()) {
            continue;
        }

        auto memory = variable_allocator();
        scalar.runtime_type_->destroy(scalar.data_, memory);
        fixed_memory_.deallocate(scalar.data_, scalar.runtime_type_->size(), scalar.runtime_type_->alignment());
    }
}

util::symbol GraphWiring::default_label() const {
    std::array<char, std::numeric_limits<std::size_t>::digits10 + 2> buffer;
    const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), paths_.size());
    if (error != std::errc{}) {
        throw WiringError{"failed to create a default wiring label"};
    }

    return util::symbol{std::string_view{buffer.data(), static_cast<std::size_t>(end - buffer.data())}};
}

const WiringPath &GraphWiring::make_path(util::symbol name, util::symbol label) {
    paths_.push_back({WiringContext::current().path(), name, label});

    return paths_.back();
}

std::optional<WiringPoint> GraphWiring::invoke(const WiringTemplate &wiring_template,
                                               std::span<const WiringArgument> arguments,
                                               const TypeMap *seed_type_map) {
    for (const auto &argument : arguments) {
        if (argument.is_time_series()) {
            const auto source = argument.time_series();
            if (&source.graph() != this) {
                throw WiringError{"a WiringPoint belongs to another GraphWiring"};
            }
        }
    }

    return wiring_template.invoke(*this, arguments, seed_type_map);
}

GraphWiring::NodeCallResult GraphWiring::invoke_node(const NodeTemplate &node_template,
                                                     std::span<const WiringArgument> arguments,
                                                     NodeExceptionCaptureBuilder exception_capture_builder) {
    auto capture = NodeCallCapture{node_template, std::move(exception_capture_builder), std::nullopt};
    node_call_captures_.push_back(&capture);
    auto remove_capture = util::scope_exit{[&]() noexcept { node_call_captures_.pop_back(); }};

    auto output = invoke(node_template, arguments);
    if (!capture.identity) {
        throw WiringError{"a node invocation did not collect a node call"};
    }
    const auto identity = NodeCallIdentity{*capture.identity};
    const auto &call = *pending_node_calls_[identity.value];
    return {identity, std::move(output), call.exception_capture ? call.pending_output : std::nullopt};
}

std::optional<WiringPoint> GraphWiring::invoke_resolved(const WiringTemplate &wiring_template,
                                                        SignatureResolution resolution,
                                                        std::span<const WiringArgument> arguments,
                                                        std::span<const details::WiringArgumentDescriptor> descriptors,
                                                        util::symbol path_name) {
    if (finalization_state_ == FinalizationState::finalized || finalization_state_ == FinalizationState::failed) {
        throw WiringError{"a finalized GraphWiring cannot accept more calls"};
    }

    auto signature = resolution.signature;
    auto resolved_arguments = std::optional<details::NormalizedWiringArguments>{};
    if (std::ranges::any_of(arguments, &WiringArgument::is_untyped_absent_scalar)) {
        resolved_arguments.emplace();
        resolved_arguments->arguments.reserve(arguments.size());
        for (const auto &argument : arguments) {
            resolved_arguments->arguments.emplace_back(argument);
        }
        resolved_arguments->descriptors.assign(descriptors.begin(), descriptors.end());
        resolved_arguments->resolve_untyped_absent_scalars(wiring_template.signature(), signature);
        arguments = resolved_arguments->arguments;
        descriptors = resolved_arguments->descriptors;
    }

    const auto label = wiring_template.definition()->label(signature, arguments);
    const auto generated_label = !label.has_value();
    const auto &path = make_path(path_name, label.value_or(default_label()));
    auto context = WiringContext{*this, path, generated_label};
    auto call_context = WiringErrorContext{.stage = WiringFailureStage::callback,
                                           .path = path.text(),
                                           .operation = signature.name};
    auto diagnostics = details::WiringDiagnosticContext{*this, std::span{&call_context, std::size_t{1}}};
    auto output = std::optional<WiringPoint>{};
    auto argument_view = WiringArguments{wiring_template.signature(), resolution.type_map, descriptors};
    try {
        output = wiring_template.wire(*this, std::move(signature), argument_view, arguments);
    } catch (...) {
        throw WiringError::from_exception("wiring callback failed", call_context, std::current_exception());
    }

    return validate_resolved_result(wiring_template, std::move(resolution), descriptors, std::move(output));
}

std::optional<WiringPoint> GraphWiring::validate_resolved_result(
    const WiringTemplate &wiring_template, SignatureResolution resolution,
    std::span<const details::WiringArgumentDescriptor> descriptors, std::optional<WiringPoint> output) {
    auto signature = std::move(resolution.signature);
    const auto *expected_output = signature.output;
    const auto *declared_output = wiring_template.signature().output();
    const auto infer_output = resolution.infer_output;
    const auto *path = WiringContext::current().path();
    auto call_context = WiringErrorContext{.stage = WiringFailureStage::callback,
                                           .path = path == nullptr ? std::string{} : path->text(),
                                           .operation = signature.name};
    auto diagnostics = details::WiringDiagnosticContext{*this, std::span{&call_context, std::size_t{1}}};
    auto argument_view = WiringArguments{wiring_template.signature(), resolution.type_map, descriptors};
    try {
        const auto has_result = output.has_value() && output->has_output();
        const auto expects_result = infer_output ? declared_output != nullptr : expected_output != nullptr;
        if (expects_result != has_result) {
            auto mismatch = call_context;
            const auto *output_contract = infer_output ? declared_output : expected_output;
            mismatch.expected_type = output_contract == nullptr ? "no output" : std::string{};
            mismatch.actual_type = has_result ? std::string{} : "no output";
            if (output_contract != nullptr) {
                mismatch.expected_type = output_contract->format_name();
            }
            if (has_result) {
                mismatch.actual_type = output->type().format_name();
            }
            throw WiringError{"a wiring-template result does not match its output declaration"}
                .with_context(std::move(mismatch));
        }

        if (!has_result) {
            return std::nullopt;
        }

        if (&output->graph() != this) {
            throw WiringError{"a wiring-template returned a WiringPoint from another GraphWiring"};
        }

        if (infer_output) {
            signature = wiring_template.signature().complete_inferred_output(
                resolution.type_map, output->type(), &argument_view);
            expected_output = signature.output;
        }

        if (expected_output != nullptr) {
            if (!expected_output->accepts(output->type())) {
                auto mismatch = call_context;
                mismatch.expected_type = expected_output->format_name();
                mismatch.actual_type = output->type().format_name();
                throw WiringError{"a wiring-template result does not satisfy its resolved output type"}
                    .with_context(std::move(mismatch));
            }

            const auto *expected_bundle = type_cast<TimeSeriesBundleType>(expected_output);
            const auto *actual_bundle = type_cast<TimeSeriesBundleType>(&output->type());
            if (expected_bundle != nullptr && actual_bundle != nullptr &&
                !details::has_matching_time_series_bundle_order(*actual_bundle, *expected_bundle)) {
                output = output->as(*expected_output);
            }
        }

        return output;
    } catch (...) {
        throw WiringError::from_exception("invalid wiring-template result", call_context,
                                          std::current_exception());
    }
}

WiringPoint GraphWiring::defer_node_call(const NodeTemplate &node_template, ResolvedSignature signature,
                                        const TypeMap &type_map,
                                        std::span<const WiringArgument> arguments,
                                        const TimeSeriesRuntimeType *output_runtime_type) {
    if (finalization_state_ == FinalizationState::finalized || finalization_state_ == FinalizationState::failed) {
        throw WiringError{"a finalized GraphWiring cannot accept more node calls"};
    }
    auto pending = std::make_unique<PendingNodeCall>(node_template, std::move(signature), type_map, arguments,
                                                     output_runtime_type, WiringContext::current().path(),
                                                     WiringContext::current().multiservice_ports_if_available(),
                                                     WiringContext::current().generated_label());
    for (auto index = std::size_t{}; index < pending->arguments.size(); ++index) {
        const auto &argument = pending->arguments[index];
        if (!argument.is_time_series()) {
            continue;
        }

        const auto *target = type_cast<TimeSeriesType>(pending->signature.parameters[index].type);
        if (target == nullptr) {
            throw WiringError{"a time series node input has no resolved time series parameter type"};
        }
        require_materialisation(argument.time_series(), *target,
                               {.path = pending->path == nullptr ? std::string{} : pending->path->text(),
                                .consumer = pending->signature.name,
                                .parameter = pending->signature.parameters[index].name});
    }

    const auto identity = pending_node_calls_.size();
    if (!node_call_captures_.empty() &&
        node_call_captures_.back()->node_template.definition() == node_template.definition() &&
        node_call_captures_.back()->exception_capture_builder) {
        pending->exception_capture = node_call_captures_.back()->exception_capture_builder(
            pending->signature, pending->output_runtime_type);
    }

    const auto *pending_output_type = pending->signature.output;
    if (pending->exception_capture) {
        pending_output_type = pending->exception_capture->published_type;
    }

    auto result = WiringPoint{};
    if (pending_output_type != nullptr) {
        auto output_record =
            std::make_unique<details::PendingNodeOutputWiringRecord>(*pending_output_type, identity);
        pending->pending_output_record = output_record.get();
        pending->pending_output = register_record(std::move(output_record));
        if (pending->signature.output != nullptr) {
            result = *pending->pending_output;
            if (pending->exception_capture) {
                result = output_item(result, pending->exception_capture->implementation_output_item,
                                     *pending->signature.output);
            }
        }
    }
    pending_node_calls_.push_back(std::move(pending));
    if (!node_call_captures_.empty() &&
        node_call_captures_.back()->node_template.definition() == node_template.definition()) {
        auto &captured_identity = node_call_captures_.back()->identity;
        if (captured_identity) {
            throw WiringError{"a node invocation collected more than one node call"};
        }
        captured_identity = identity;
    }
    return result;
}

WiringPoint GraphWiring::resolve_pending_node_call(std::size_t identity) {
    if (identity >= pending_node_calls_.size()) {
        throw WiringError{"a pending node identity is not in this GraphWiring"};
    }

    auto &call = *pending_node_calls_[identity];
    if (call.state == PendingNodeCall::State::resolved) {
        return call.output.value_or(WiringPoint{});
    }
    if (call.state == PendingNodeCall::State::resolving) {
        throw WiringError{"pending node calls contain a dependency cycle"};
    }
    if (finalization_state_ != FinalizationState::finalizing) {
        throw WiringError{"a pending node call can only be bound during GraphWiring construction completion"};
    }

    call.state = PendingNodeCall::State::resolving;
    active_pending_node_calls_.push_back(identity);
    auto restore_dispatch = util::scope_exit{[&]() noexcept {
        active_pending_node_calls_.pop_back();
    }};

    auto context = call.context.activate();
    auto diagnostics = details::WiringDiagnosticContext{*this, call.diagnostic_contexts};
    auto wiring_context = call.multiservice_ports == nullptr
                              ? WiringContext{*this, *call.path, call.generated_label}
                              : WiringContext{*this, *call.path, *call.multiservice_ports, call.generated_label};
    const auto expected_output = call.signature.output;
    auto output = call.node_template.bind(*this, call.signature, call.type_map, call.arguments,
                                          call.output_runtime_type, call.exception_capture);
    if ((expected_output == nullptr) != !output.has_value()) {
        throw WiringError{"a pending node result does not match its output declaration"};
    }

    if (output) {
        if (&output->graph() != this || !expected_output->accepts(output->type())) {
            throw WiringError{"a pending node result has an incompatible wiring point"};
        }
        if (!output->record()->has_wired_output()) {
            throw WiringError{"a pending node result has no concrete wired output"};
        }
        call.concrete_node_index = output_node_index(*output);
    } else if (!call.concrete_node_index) {
        throw WiringError{"an outputless pending node did not register a concrete node"};
    }

    auto completed_output = output;
    if (call.exception_capture) {
        completed_output = details::WiringRecord::point(*node_output_records_[*call.concrete_node_index]);
    }
    if (completed_output && call.pending_output_record != nullptr) {
        call.pending_output_record->set_wired_output_index(output_index(*completed_output));
    }
    call.output = completed_output;

    call.state = PendingNodeCall::State::resolved;
    return call.output.value_or(WiringPoint{});
}

bool GraphWiring::pending_node_call_ready(std::size_t identity) const noexcept {
    if (identity >= pending_node_calls_.size()) {
        return false;
    }

    auto &call = *pending_node_calls_[identity];
    if (call.state == PendingNodeCall::State::resolved || call.state == PendingNodeCall::State::resolving) {
        return true;
    }

    for (const auto &argument : call.arguments) {
        if (argument.is_time_series() && !argument.time_series().record()->materialisation_ready()) {
            return false;
        }
    }
    return true;
}

void GraphWiring::finalize() {
    if (finalization_state_ == FinalizationState::finalized) {
        return;
    }
    if (finalization_state_ == FinalizationState::failed) {
        throw WiringError{"a failed GraphWiring cannot be finalized"};
    }
    if (finalization_state_ == FinalizationState::finalizing) {
        throw WiringError{"GraphWiring finalization is already active"};
    }

    finalization_state_ = FinalizationState::finalizing;
    try {
        auto context = WiringContext{*this};
        auto changed = true;
        while (changed) {
            changed = drain_pending_wiring();
            changed = run_service_build_session() || changed;
            changed = drain_pending_wiring() || changed;
        }

        if (service_build_validate_) {
            service_build_validate_();
        }

        for (const auto *requirement : late_bound_wiring_records_) {
            if (!requirement->has_provider()) {
                throw WiringError{"a late-bound wiring point has no provider"};
            }
        }

        finalization_state_ = FinalizationState::finalized;
    } catch (...) {
        finalization_state_ = FinalizationState::failed;
        throw;
    }
}

bool GraphWiring::complete_pending_wiring() {
    if (finalization_state_ == FinalizationState::finalized) {
        throw WiringError{"a finalized GraphWiring cannot complete more construction"};
    }
    if (finalization_state_ == FinalizationState::failed) {
        throw WiringError{"a failed GraphWiring cannot complete construction"};
    }
    if (finalization_state_ == FinalizationState::finalizing) {
        throw WiringError{"GraphWiring construction completion is already active"};
    }

    finalization_state_ = FinalizationState::finalizing;
    try {
        auto context = WiringContext{*this};
        const auto changed = drain_pending_wiring();
        finalization_state_ = FinalizationState::open;
        return changed;
    } catch (...) {
        finalization_state_ = FinalizationState::failed;
        throw;
    }
}

WiringPoint GraphWiring::complete_pending_wiring(WiringPoint result) {
    if (finalization_state_ == FinalizationState::finalized) {
        throw WiringError{"a finalized GraphWiring cannot complete more construction"};
    }
    if (finalization_state_ == FinalizationState::failed) {
        throw WiringError{"a failed GraphWiring cannot complete construction"};
    }
    if (finalization_state_ == FinalizationState::finalizing) {
        throw WiringError{"GraphWiring construction completion is already active"};
    }
    if (!result.has_output() || &result.graph() != this) {
        throw WiringError{"a body result must belong to the GraphWiring being completed"};
    }

    finalization_state_ = FinalizationState::finalizing;
    try {
        auto context = WiringContext{*this};
        require_materialisation(result, result.type());
        auto concrete_result = WiringPoint{};
        auto changed = true;
        while (changed) {
            changed = drain_pending_wiring();
            if (!result.record()->materialisation_ready()) {
                throw WiringError{"a wiring result depends on an unprovided late-bound wiring point"};
            }
            concrete_result = materialize(result, result.type());
            changed = drain_pending_wiring() || changed;
        }
        finalization_state_ = FinalizationState::open;
        return concrete_result;
    } catch (...) {
        finalization_state_ = FinalizationState::failed;
        throw;
    }
}

bool GraphWiring::drain_pending_wiring() {
    const auto initial_node_count = nodes_.size();
    const auto initial_output_count = outputs_.size();
    const auto initial_materialized_count = materialized_wiring_points_.size();
    const auto initial_expanded_count = expanded_wiring_points_.size();
    const auto initial_pending_count = std::ranges::count_if(pending_node_calls_, [](const auto &call) {
        return call->state != PendingNodeCall::State::resolved;
    });

    auto requirement_index = std::size_t{};
    auto call_index = std::size_t{};
    while (requirement_index < materialisation_requirements_.size() || call_index < pending_node_calls_.size()) {
        while (requirement_index < materialisation_requirements_.size()) {
            const auto requirement = materialisation_requirements_[requirement_index++];
            if (!requirement.record->materialisation_ready()) {
                continue;
            }
            const auto point = details::WiringRecord::point(*requirement.record);
            const auto &contexts = requirement.origins;
            auto diagnostics = details::WiringDiagnosticContext{*this, contexts};
            try {
                if (requirement.record->has_default_materialisation()) {
                    (void)wire_input(point, *requirement.type);
                } else {
                    (void)expand_materialisation(point, *requirement.type);
                }
            } catch (...) {
                throw WiringError::from_exception("materialisation failed", contexts, std::current_exception());
            }
        }
        if (call_index < pending_node_calls_.size()) {
            const auto identity = call_index++;
            if (!pending_node_call_ready(identity)) {
                continue;
            }
            try {
                (void)resolve_pending_node_call(identity);
            } catch (...) {
                const auto &call = *pending_node_calls_[identity];
                auto contexts = call.diagnostic_contexts;
                contexts.push_back({.stage = WiringFailureStage::callback,
                                    .path = call.path == nullptr ? std::string{} : call.path->text(),
                                    .operation = call.signature.name});
                throw WiringError::from_exception("pending node wiring failed", contexts, std::current_exception());
            }
        }
    }

    const auto remaining_pending_count = std::ranges::count_if(pending_node_calls_, [](const auto &call) {
        return call->state != PendingNodeCall::State::resolved;
    });
    return nodes_.size() != initial_node_count || outputs_.size() != initial_output_count ||
           materialized_wiring_points_.size() != initial_materialized_count ||
           expanded_wiring_points_.size() != initial_expanded_count || remaining_pending_count != initial_pending_count;
}

bool GraphWiring::run_service_build_session() {
    return service_build_ ? service_build_() : false;
}

bool GraphWiring::build_known_services() {
    if (finalization_state_ == FinalizationState::finalized || finalization_state_ == FinalizationState::failed) {
        throw WiringError{"a closed GraphWiring cannot build services"};
    }
    return run_service_build_session();
}

void GraphWiring::finalize(const ServiceCatalogue &catalogue) {
    if (finalization_state_ == FinalizationState::finalized) {
        return;
    }
    if (finalization_state_ == FinalizationState::failed) {
        throw WiringError{"a failed GraphWiring cannot be finalized"};
    }
    if (finalization_state_ == FinalizationState::finalizing) {
        throw WiringError{"GraphWiring finalization is already active"};
    }

    try {
        catalogue.build(*this);
        finalize();
    } catch (...) {
        if (finalization_state_ != FinalizationState::finalized) {
            finalization_state_ = FinalizationState::failed;
        }
        throw;
    }
}

std::shared_ptr<void> GraphWiring::service_build_session(const void *catalogue_identity) const {
    if (service_catalogue_identity_ != nullptr && service_catalogue_identity_ != catalogue_identity) {
        throw WiringError{"a GraphWiring cannot use more than one ServiceCatalogue"};
    }
    return service_build_session_;
}

void GraphWiring::attach_service_build_session(const void *catalogue_identity, std::shared_ptr<void> session,
                                              std::function<bool()> build, std::function<void()> validate) {
    if (finalization_state_ == FinalizationState::finalized || finalization_state_ == FinalizationState::failed) {
        throw WiringError{"a closed GraphWiring cannot attach a service build session"};
    }
    if (service_catalogue_identity_ != nullptr && service_catalogue_identity_ != catalogue_identity) {
        throw WiringError{"a GraphWiring cannot use more than one ServiceCatalogue"};
    }
    if (service_catalogue_identity_ == nullptr) {
        service_catalogue_identity_ = catalogue_identity;
        service_build_session_ = std::move(session);
        service_build_ = std::move(build);
        service_build_validate_ = std::move(validate);
        return;
    }
    if (service_build_session_ != session) {
        throw WiringError{"a GraphWiring already has a different service build session"};
    }
}

std::optional<WiringPoint> GraphWiring::find_wired_node(std::size_t hash, const NodeTemplate &node_template,
                                                        const ResolvedSignature &signature,
                                                        std::span<const WiredInput> inputs,
                                                        std::span<const ScalarType *const> state_types,
                                                        std::span<const TimeSeriesType *const> dynamic_input_types,
                                                        std::span<const WiringArgument> arguments,
                                                        std::optional<NodeExceptionCapture> exception_capture) {
    const auto found = wired_nodes_.find(util::linear_hash_table::hash_code(hash), [&](auto position) {
        const auto &node = nodes_[position];
        return node.node_template().definition() == node_template.definition() &&
               same_resolved_signature(node.signature(), signature) &&
               std::ranges::equal(node.inputs(), inputs) && std::ranges::equal(node.state_types(), state_types) &&
               std::ranges::equal(node.dynamic_input_types(), dynamic_input_types) &&
               same_scalar_arguments(node.scalar_values(), arguments) &&
               node.exception_capture() == exception_capture;
    });
    if (!found) {
        return std::nullopt;
    }

    return details::WiringRecord::point(*node_output_records_[*found]);
}

WiringPoint GraphWiring::add_inherited_requirement(details::NestedBindingIdentity identity, util::symbol name,
                                                   const TimeSeriesType &type, WiringPoint provider) {
    const auto requirement_index = inherited_requirements_.size();
    const auto requirement = InheritedTimeSeriesRequirement{std::move(identity), name, &type, provider};
    auto point = register_record(std::make_unique<details::InheritedTimeSeriesWiringRecord>(
        requirement.boundary_input_type(), requirement_index));
    inherited_requirements_.push_back(requirement);
    inherited_records_.push_back({point.record(), requirement_index});
    return point;
}

WiringPoint GraphWiring::inherited_requirement_point(std::size_t index) const {
    return details::WiringRecord::point(*inherited_records_.at(index).record);
}

WiringPoint GraphWiring::import_context(util::symbol name, WiringPoint provider) {
    return import_context_binding(name, provider, true);
}

WiringPoint GraphWiring::import_context_binding(util::symbol name, WiringPoint provider, bool consume) {
    if (&provider.graph() == this) {
        return provider;
    }
    if (parent_ == nullptr) {
        throw WiringError{"a context time series does not belong to an enclosing graph wiring"};
    }

    if (&provider.graph() != parent_) {
        provider = parent_->import_context_binding(name, provider, false);
    }

    const auto source_provider = provider;
    const auto inherited = std::ranges::find(parent_->inherited_records_, provider.record(), &InheritedRecord::record);
    const auto *source_type = &provider.type();
    if (inherited != parent_->inherited_records_.end()) {
        source_type = parent_->inherited_requirements_[inherited->requirement].type;
    }

    const auto existing = std::ranges::find_if(context_bindings_, [&](const auto &requirement) {
        return requirement.name == name && requirement.type == source_type &&
               requirement.source_provider.record() == source_provider.record();
    });
    if (existing != context_bindings_.end()) {
        return consume ? existing->point : existing->transport;
    }

    if (inherited == parent_->inherited_records_.end()) {
        auto context = WiringContext{*parent_};
        provider = details::materialize_inherited_reference(source_provider);
    }

    const auto transport =
        add_inherited_requirement(details::NestedBindingIdentity::named(name), name, *source_type, provider);
    const auto requirement_index = inherited_requirements_.size() - 1;
    const auto point = register_record(
        std::make_unique<details::ContextUseWiringRecord>(*source_type, transport, requirement_index));
    context_bindings_.push_back({name, source_type, source_provider, provider, transport, point});
    return consume ? point : transport;
}

WiredInput GraphWiring::wire_input(WiringPoint point, const TimeSeriesType &type) {
    if (&point.graph() != this) {
        throw WiringError{"a WiringPoint belongs to another GraphWiring"};
    }

    if (const auto input = point.record()->input_binding(point.type()); input && input->is_borrowed()) {
        if (type_cast<TimeSeriesReferenceType>(&type) != nullptr) {
            throw WiringError{"a borrowed input cannot be wired as a reference"};
        }
        if (!point.type().accepts(type)) {
            throw WiringError{"a borrowed input is incompatible with the requested time series type"};
        }
        return *input;
    }

    const auto materialized = materialize(point, type);
    if (const auto binding = materialized.record()->input_binding(type)) {
        return *binding;
    }
    const auto dereference = type_cast<TimeSeriesReferenceType>(&materialized.type()) != nullptr &&
                             type_cast<TimeSeriesReferenceType>(&type) == nullptr;
    return WiredInput::output(output_index(materialized), dereference);
}

WiringPoint GraphWiring::borrowed_input(const TimeSeriesType &type) {
    ensure_open();
    if (type_cast<TimeSeriesReferenceType>(&type) != nullptr) {
        throw WiringError{"a borrowed input cannot have a reference type"};
    }
    if (borrowed_input_types_.size() >= (std::size_t{1} << 30)) {
        throw WiringError{"a graph cannot contain more than 2^30 borrowed inputs"};
    }
    const auto index = borrowed_input_types_.size();
    auto result = register_record(std::make_unique<details::BorrowedInputWiringRecord>(type, index));
    borrowed_input_types_.push_back(&type);
    return result;
}

WiringPoint GraphWiring::late_bound_wiring(const TimeSeriesType &type) {
    ensure_open();
    if (!type.is_resolved()) {
        throw WiringError{"a late-bound wiring point requires a resolved semantic type"};
    }
    auto record = std::make_unique<details::LateBoundWiringRecord>(type);
    auto *late_bound = record.get();
    const auto point = register_record(std::move(record));
    late_bound_wiring_records_.push_back(late_bound);
    return point;
}

void GraphWiring::provide_late_bound_wiring(WiringPoint requirement, WiringPoint provider) {
    ensure_open();
    if (!requirement.has_output() || &requirement.graph() != this) {
        throw WiringError{"a late-bound wiring point must belong to this GraphWiring"};
    }
    if (!provider.has_output() || &provider.graph() != this) {
        throw WiringError{"a late-bound wiring provider must belong to the same GraphWiring"};
    }

    const auto found = std::ranges::find(late_bound_wiring_records_, requirement.record());
    if (found == late_bound_wiring_records_.end()) {
        throw WiringError{"the WiringPoint is not a late-bound wiring point"};
    }
    auto &late_bound = **found;
    if (late_bound.has_provider()) {
        throw WiringError{"a late-bound wiring point already has a provider"};
    }
    auto provider_record = provider.record();
    for (;;) {
        const auto upstream = std::ranges::find(late_bound_wiring_records_, provider_record);
        if (upstream == late_bound_wiring_records_.end()) {
            break;
        }
        if (*upstream == &late_bound) {
            throw WiringError{"late-bound wiring providers contain an alias cycle"};
        }
        const auto &upstream_requirement = **upstream;
        if (!upstream_requirement.has_provider()) {
            break;
        }
        provider_record = upstream_requirement.provider().record();
    }
    if (!late_bound.type().accepts(provider.type())) {
        throw WiringError{"the late-bound wiring provider has an incompatible type"};
    }

    late_bound.provide(provider);
}

WiredInput GraphWiring::resolve_inherited_input(WiredInput input) const {
    const auto &requirement = inherited_requirements_.at(input.index());
    if (!requirement.provider.has_output() || &requirement.provider.graph() != this) {
        return input;
    }

    return WiredInput::output(output_index(requirement.provider), input.dereferences_reference());
}

void GraphWiring::order_after_consumers(WiringPoint consumed, WiringPoint ordered_output) {
    ensure_open();
    if (!consumed.has_output() || &consumed.graph() != this || !ordered_output.has_output() ||
        &ordered_output.graph() != this) {
        throw WiringError{"an ordering constraint requires wiring points from the same GraphWiring"};
    }

    const auto existing = std::ranges::find_if(ordering_constraints_, [&](const auto &constraint) {
        return constraint.consumed.record() == consumed.record() &&
               constraint.ordered_output.record() == ordered_output.record();
    });
    if (existing != ordering_constraints_.end()) {
        return;
    }

    ordering_constraints_.push_back({consumed, ordered_output});
}

bool GraphWiring::input_consumes(WiredInput input, WiringPoint point) const {
    if (!point.has_output() || &point.record()->wiring() != this) {
        return false;
    }

    if (input.is_inherited()) {
        if (input.index() >= inherited_requirements_.size()) {
            return false;
        }
        const auto &requirement = inherited_requirements_[input.index()];
        return inherited_records_[input.index()].record == point.record() ||
               (!input.dereferences_reference() && requirement.consumer_point.has_output() &&
                requirement.consumer_point.record() == point.record());
    }

    if (input.index() >= output_records_.size()) {
        return false;
    }

    auto pending_records = std::vector<const details::WiringRecord *>{output_records_[input.index()]};
    auto visited_records = std::vector<const details::WiringRecord *>{};
    while (!pending_records.empty()) {
        const auto *input_record = pending_records.back();
        pending_records.pop_back();
        if (input_record == nullptr || std::ranges::find(visited_records, input_record) != visited_records.end()) {
            continue;
        }
        if (input_record == point.record()) {
            return true;
        }
        visited_records.push_back(input_record);
        for (const auto &materialization : materialized_wiring_points_) {
            if (materialization.result == input_record) {
                pending_records.push_back(materialization.record);
            }
        }
    }

    return false;
}

void GraphWiring::cache_wired_node(std::size_t hash, std::size_t node_index) {
    wired_nodes_.insert(util::linear_hash_table::hash_code(hash), static_cast<std::uint32_t>(node_index),
                        fixed_memory_);
}

std::size_t GraphWiring::register_node(WiredNode node) {
    ensure_open();
    const auto index = nodes_.size();
    details::reserve_wiring_capacity(nodes_, index + 1);
    details::reserve_wiring_capacity(node_output_records_, index + 1);

    nodes_.push_back(std::move(node));
    node_output_records_.push_back(nullptr);
    if (!active_pending_node_calls_.empty()) {
        auto &call = *pending_node_calls_[active_pending_node_calls_.back()];
        call.concrete_node_index = index;
    }
    return index;
}

void GraphWiring::register_node_output(std::size_t node_index, WiringPoint output, std::optional<std::size_t> hash) {
    ensure_open();
    node_output_records_[node_index] = output.record();
    if (hash) {
        cache_wired_node(*hash, node_index);
    }
}

WiringPoint GraphWiring::register_record(std::unique_ptr<details::WiringRecord> record) {
    ensure_open();
    auto &result = *record;
    result.initialize(*this);
    wiring_records_.push_back(std::move(record));
    return details::WiringRecord::point(result);
}

WiringPoint GraphWiring::register_item_record(WiringPoint parent, item_id_t item,
                                              std::unique_ptr<details::WiringRecord> record) {
    ensure_open();
    if (&parent.graph() != this) {
        throw WiringError{"a WiringPoint belongs to another GraphWiring"};
    }

    const auto existing = std::ranges::find_if(
        item_records_, [&](const auto &entry) { return entry.parent == parent.record() && entry.item == item; });
    if (existing != item_records_.end()) {
        return details::WiringRecord::point(*existing->result);
    }

    details::reserve_wiring_capacity(item_records_, item_records_.size() + 1);
    auto result = register_record(std::move(record));
    item_records_.push_back({parent.record(), item, result.record()});
    return result;
}

WiringPoint GraphWiring::register_output(WiredOutput output, std::unique_ptr<details::WiringRecord> record) {
    ensure_open();
    details::reserve_wiring_capacity(wiring_records_, wiring_records_.size() + 1);
    details::reserve_wiring_capacity(outputs_, outputs_.size() + 1);
    details::reserve_wiring_capacity(output_records_, output_records_.size() + 1);

    auto &result = *record;
    const auto output_index = outputs_.size();
    if (output.parent != WiredOutput::npos) {
        output_items_.insert(output_item_hash(output.parent, output.item), static_cast<std::uint32_t>(output_index),
                             fixed_memory_);
    }

    result.initialize(*this, output_index);

    outputs_.push_back(output);
    output_records_.push_back(&result);
    wiring_records_.push_back(std::move(record));
    return details::WiringRecord::point(result);
}

std::optional<WiringPoint> GraphWiring::find_output_item(std::size_t parent, item_id_t item) const {
    const auto found = output_items_.find(output_item_hash(parent, item), [&](auto position) {
        const auto &output = outputs_[position];
        return output.parent == parent && output.item == item;
    });
    if (!found) {
        return std::nullopt;
    }

    return details::WiringRecord::point(*output_records_[*found]);
}

std::size_t GraphWiring::output_index(WiringPoint point) const {
    if (&point.graph() != this) {
        throw WiringError{"a WiringPoint belongs to another GraphWiring"};
    }

    if (!point.record()->has_wired_output()) {
        throw WiringError{"a WiringPoint has no wired output until it is consumed"};
    }

    return point.record()->wired_output_index();
}

} // namespace hg

namespace hg {

WiringPoint GraphWiring::require_inherited_time_series(details::NestedBindingIdentity identity, util::symbol name,
                                                       const TimeSeriesType &type) {
    return require_inherited_binding(std::move(identity), name, type, true);
}

WiringPoint GraphWiring::require_inherited_binding(details::NestedBindingIdentity identity, util::symbol name,
                                                   const TimeSeriesType &type, bool consume) {
    ensure_open();
    const auto existing = std::ranges::find_if(inherited_requirements_, [&](const auto &requirement) {
        return requirement.identity == identity && requirement.type == &type;
    });
    if (existing != inherited_requirements_.end()) {
        const auto index = static_cast<std::size_t>(existing - inherited_requirements_.begin());
        if (consume && existing->consumer_point.has_output()) {
            return existing->consumer_point;
        }
        return inherited_requirement_point(index);
    }

    auto provider = WiringPoint{};
    if (parent_ != nullptr) {
        provider = parent_->require_inherited_binding(identity, name, type, false);
    }

    const auto late_bound = identity.is_object();
    const auto transport = add_inherited_requirement(std::move(identity), name, type, provider);
    if (!late_bound) {
        return transport;
    }

    const auto index = inherited_requirements_.size() - 1;
    const auto *reference = type_cast<TimeSeriesReferenceType>(&type);
    const auto &use_type = reference == nullptr ? time_series_reference_type(type, *type.guarantee().value())
                                                : *reference;
    const auto consumer_point =
        register_record(std::make_unique<details::LateInheritedUseWiringRecord>(use_type, transport, index));
    inherited_requirements_[index].consumer_point = consumer_point;
    return consume ? consumer_point : transport;
}

void GraphWiring::provide_inherited_time_series(const details::NestedBindingIdentity &identity,
                                                const TimeSeriesType &type, WiringPoint provider) {
    ensure_open();
    if (parent_ != nullptr) {
        throw WiringError{"an inherited time series can only be provided on the root GraphWiring"};
    }
    if (!provider.has_output() || &provider.graph() != this) {
        throw WiringError{"an inherited time series provider must belong to the root GraphWiring"};
    }
    if (!identity.is_object()) {
        throw WiringError{"only an object-identified inherited requirement can be provided later"};
    }

    const auto found = std::ranges::find_if(inherited_requirements_, [&](const auto &requirement) {
        return requirement.identity == identity && requirement.type == &type;
    });
    if (found == inherited_requirements_.end()) {
        throw WiringError{"the inherited time series requirement was not found"};
    }
    if (found->provider.has_output()) {
        throw WiringError{"the inherited time series requirement already has a provider"};
    }
    if (!type.accepts(provider.type())) {
        throw WiringError{"the inherited time series provider has an incompatible type"};
    }

    auto context = WiringContext{*this};
    const auto *provider_bundle = type_cast<TimeSeriesBundleType>(&provider.type());
    const auto *target_bundle = type_cast<TimeSeriesBundleType>(&type);
    if (provider_bundle != nullptr && target_bundle != nullptr &&
        !details::has_matching_time_series_bundle_order(*provider_bundle, *target_bundle)) {
        provider = provider.as(type);
    }
    auto reference = details::materialize_late_inherited_reference(provider, found->boundary_input_type());
    if (!found->boundary_input_type().accepts(reference.type())) {
        throw WiringError{"the inherited time series provider has an incompatible type"};
    }
    found->provider = reference;
}

std::size_t GraphWiring::require_service_binding(details::NestedBindingIdentity identity,
                                                 ServiceBindingOrdering ordering) {
    const auto existing =
        std::ranges::find(service_binding_requirements_, identity, &ServiceBindingRequirement::identity);
    if (existing != service_binding_requirements_.end()) {
        if (existing->ordering != ordering) {
            throw WiringError{"a service binding has conflicting ordering requirements"};
        }
        return static_cast<std::size_t>(existing - service_binding_requirements_.begin());
    }

    const auto parent_requirement =
        parent_ == nullptr ? std::optional<std::size_t>{} : parent_->require_service_binding(identity, ordering);
    service_binding_requirements_.push_back({std::move(identity), parent_requirement, {}, {}, ordering});
    return service_binding_requirements_.size() - 1;
}

void GraphWiring::provide_service_binding(const details::NestedBindingIdentity &identity, WiringPoint provider) {
    if (!provider.has_output() || &provider.graph() != this) {
        throw WiringError{"a service binding provider must belong to the root GraphWiring"};
    }
    const auto node_call = node_call_identity(provider);
    if (!node_call) {
        throw WiringError{"a service binding provider must be a node output"};
    }
    provide_service_binding(identity, *node_call);
}

void GraphWiring::provide_service_binding(const details::NestedBindingIdentity &identity, NodeCallIdentity provider) {
    if (parent_ != nullptr) {
        throw WiringError{"a service binding can only be provided on the root GraphWiring"};
    }
    if (provider.value >= pending_node_calls_.size()) {
        throw WiringError{"a service binding provider is not a node in this GraphWiring"};
    }

    const auto requirement =
        std::ranges::find(service_binding_requirements_, identity, &ServiceBindingRequirement::identity);
    if (requirement == service_binding_requirements_.end()) {
        throw WiringError{"the service binding requirement was not found"};
    }
    if (requirement->provider) {
        throw WiringError{"the service binding requirement already has a provider"};
    }

    requirement->provider = provider;
}

std::size_t GraphWiring::node_index(NodeCallIdentity identity) const {
    if (identity.value >= pending_node_calls_.size()) {
        throw WiringError{"a service binding consumer is not a node in this GraphWiring"};
    }
    const auto &call = *pending_node_calls_[identity.value];
    if (!call.concrete_node_index) {
        throw WiringError{"a node call has not been bound to a concrete node"};
    }
    return *call.concrete_node_index;
}

std::optional<NodeCallIdentity> GraphWiring::node_call_identity(WiringPoint point) const noexcept {
    if (!point.has_output() || &point.record()->wiring() != this) {
        return std::nullopt;
    }
    return point.record()->node_call_identity();
}

void GraphWiring::set_default_node_label(NodeCallIdentity identity, const WiringPath *parent, util::symbol label) {
    ensure_open();
    if (identity.value >= pending_node_calls_.size()) {
        throw WiringError{"a node label identity is not in this GraphWiring"};
    }

    auto &call = *pending_node_calls_[identity.value];
    if (call.path->parent != parent || !call.generated_label) {
        return;
    }

    const_cast<WiringPath *>(call.path)->label = std::move(label);
    call.generated_label = false;
}

void GraphWiring::register_service_binding_consumer(const details::NestedBindingIdentity &identity,
                                                    NodeCallIdentity consumer) {
    ensure_open();
    if (consumer.value >= pending_node_calls_.size()) {
        throw WiringError{"a service binding consumer is not a node in this GraphWiring"};
    }

    const auto requirement =
        std::ranges::find(service_binding_requirements_, identity, &ServiceBindingRequirement::identity);
    if (requirement == service_binding_requirements_.end()) {
        throw WiringError{"the service binding requirement was not found"};
    }
    if (!std::ranges::contains(requirement->consumers, consumer)) {
        requirement->consumers.push_back(consumer);
    }
}

void GraphWiring::register_nested_service_consumers(const GraphWiring &nested, NodeCallIdentity consumer) {
    ensure_open();
    if (nested.parent_ != this) {
        throw WiringError{"nested service consumers must belong to a child GraphWiring"};
    }
    if (consumer.value >= pending_node_calls_.size()) {
        throw WiringError{"a nested service consumer is not a node in this GraphWiring"};
    }

    for (const auto &nested_requirement : nested.service_binding_requirements_) {
        if (!nested_requirement.parent_requirement ||
            *nested_requirement.parent_requirement >= service_binding_requirements_.size()) {
            throw WiringError{"a nested service requirement has an invalid parent requirement"};
        }

        auto &requirement = service_binding_requirements_[*nested_requirement.parent_requirement];
        if (requirement.identity != nested_requirement.identity) {
            throw WiringError{"a nested service requirement does not match its parent requirement"};
        }
        if (!std::ranges::contains(requirement.consumers, consumer)) {
            requirement.consumers.push_back(consumer);
        }
    }
}

std::size_t GraphWiring::output_node_index(WiringPoint point) const {
    const auto node_index = outputs_[output_index(point)].node_index;
    if (node_index == WiredOutput::npos) {
        throw WiringError{"a wired output does not have an owning node"};
    }
    return node_index;
}

} // namespace hg
