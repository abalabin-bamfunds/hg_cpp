#include <hg/graph/details/normalized_wiring_arguments.hpp>
#include <hg/graph/graph_wiring.hpp>

#include <hg/graph/context.hpp>
#include <hg/graph/details/variadic_wiring_record.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/details/wiring_record_overlay.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/literal/matching.hpp>
#include <hg/literal/value.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/operators.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/scalar/literal.hpp>
#include <hg/scalar/inference.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/type_variable.hpp>

#include <algorithm>
#include <vector>

namespace hg::details {

void append_wiring_arguments(std::vector<WiringArgument> &result, WiringArgumentExpansion expansion) {
    const auto *type = type_cast<TimeSeriesBundleType>(&expansion.bundle.type().target_type());
    if (type == nullptr) {
        throw WiringError{"wiring argument expansion requires a TSB"};
    }

    const auto *record = variadic_wiring_record(expansion.bundle);
    result.reserve(result.size() + type->item_count());
    for (auto index = std::size_t{}; index < type->item_count(); ++index) {
        auto field = time_series_bundle_argument(expansion.bundle, index);
        if ((expansion.annotations.passive || expansion.bundle.is_passive()) && field.is_scalar()) {
            field = WiringArgument{time_series_bundle_field(expansion.bundle, index).with_passive_activity()};
        }
        field.clear_variadic_capture_mode();
        if (expansion.mode == VariadicMode::named) {
            field.set_name(type->item_name(index));
            result.push_back(std::move(field));
            result.back().match_fixed_parameter_by_name();
        } else {
            field.clear_name();
            result.push_back(std::move(field));
        }
        if (record == nullptr && expansion.annotations.optional && result.back().is_time_series()) {
            result.back().require_optional();
        }
        if (record == nullptr && expansion.annotations.valid_items && result.back().is_time_series()) {
            result.back().require_valid_items();
        }
        if ((expansion.annotations.passive || expansion.bundle.is_passive()) &&
            (result.back().is_time_series() || result.back().is_scalar())) {
            result.back().require_passive();
        }
    }
}

std::vector<WiringArgument> bind_wiring_arguments(const Signature &signature,
                                                 std::span<const WiringArgument> arguments) {
    const auto fixed_count = signature.first_variadic_parameter().value_or(signature.parameter_count());
    auto fixed = std::vector<const WiringArgument *>(fixed_count);
    auto positional = std::vector<const WiringArgument *>{};
    auto named = std::vector<const WiringArgument *>{};
    positional.reserve(arguments.size());
    named.reserve(arguments.size());

    for (const auto &argument : arguments) {
        if (!argument.name()) {
            positional.push_back(&argument);
            continue;
        }

        auto parameter_index = std::size_t{};
        while (parameter_index < fixed_count &&
               (signature.parameter(parameter_index).name != *argument.name() ||
                signature.parameter(parameter_index).positional_only)) {
            ++parameter_index;
        }
        if (parameter_index == fixed_count) {
            if (!signature.variadic_parameter(VariadicMode::named)) {
                const auto positional_only_parameter = std::ranges::find_if(
                    signature.parameters().first(fixed_count), [&](const auto &parameter) {
                        return parameter.name == *argument.name() && parameter.positional_only;
                    });
                if (positional_only_parameter != signature.parameters().begin() + fixed_count) {
                    throw WiringError{"positional-only parameter '" + std::string{argument.name()->text()} +
                                      "' cannot be passed by name"};
                }
                throw WiringError{"a call has an unknown named argument"};
            }
            named.push_back(&argument);
            continue;
        }
        if (fixed[parameter_index] != nullptr) {
            throw WiringError{"fixed parameter '" + std::string{argument.name()->text()} +
                              "' received more than one argument"};
        }
        fixed[parameter_index] = &argument;
    }

    auto extra_positional = std::vector<const WiringArgument *>{};
    auto next_fixed = std::size_t{};
    for (const auto *argument : positional) {
        while (next_fixed < fixed_count &&
               (fixed[next_fixed] != nullptr || signature.parameter(next_fixed).context)) {
            ++next_fixed;
        }
        if (next_fixed == fixed_count) {
            if (!signature.variadic_parameter(VariadicMode::positional)) {
                throw WiringError{"a call has too many positional arguments"};
            }
            extra_positional.push_back(argument);
            continue;
        }
        fixed[next_fixed++] = argument;
    }

    auto bound = std::vector<WiringArgument>{};
    bound.reserve(arguments.size());
    for (auto index = std::size_t{}; index < fixed_count; ++index) {
        const auto *argument = fixed[index];
        if (argument == nullptr) {
            if (signature.parameter(index).context) {
                continue;
            }
            if (signature.default_argument(index) != nullptr) {
                continue;
            }
            throw WiringError{"a call is missing a fixed argument"};
        }
        bound.push_back(WiringArgument::borrow(*argument));
        if (signature.parameter(index).context) {
            continue;
        }
        if (signature.parameter(index).positional_only) {
            bound.back().clear_name();
        } else {
            bound.back().set_name(signature.parameter(index).name);
            bound.back().match_fixed_parameter_by_name();
        }
    }
    for (const auto *argument : extra_positional) {
        bound.push_back(WiringArgument::borrow(*argument));
    }
    for (const auto *argument : named) {
        bound.push_back(WiringArgument::borrow(*argument));
    }
    return bound;
}

namespace {

struct VariadicCaptureArguments {
    std::size_t parameter_index;
    std::vector<const WiringArgument *> arguments;
};

struct PreparedWiringArguments {
    std::vector<WiringArgument> arguments;
    std::vector<std::optional<std::size_t>> supplied_argument_indices;
};

class ScalarTimeSeriesWiringRecord final : public WiringRecord {
  public:
    explicit ScalarTimeSeriesWiringRecord(WiringArgument value)
        : WiringRecord{time_series_value_type(static_cast<const ScalarType &>(value.type()),
                                              TimeSeriesGuarantee::const_)},
          value_{std::move(value)} {}

    const WiringArgument *scalar_argument_source() const noexcept override { return &value_; }

    WiringPoint materialize(const TimeSeriesType &) const override { return operators::const_(value_.scalar()); }

  private:
    WiringArgument value_;
};

class LiteralStartSource {
  public:
    struct CompiledData {
        Literal value;
    };

    using compiled_data_type = CompiledData;
    using Invocation = NodeInvocation<CompiledData>;

    LiteralStartSource(Literal value, const TimeSeriesType &type)
        : value_{std::move(value)}, runtime_type_{&resolve_default_time_series_runtime_type(type)},
          signature_{util::symbol{"literal_source"}, {}, type} {}

    const Signature &signature() const noexcept { return signature_; }
    CompiledData compile(const ResolvedSignature &, allocator &) const noexcept { return {value_}; }
    const TimeSeriesRuntimeType &output_runtime_type(const WiringArguments &) const noexcept { return *runtime_type_; }
    bool deduplicate_wiring() const noexcept { return false; }

    static void start(Invocation invocation) { invocation.output().apply(invocation.compiled_data().value.value()); }

  private:
    Literal value_;
    const TimeSeriesRuntimeType *runtime_type_;
    Signature signature_;
};

class LiteralTimeSeriesWiringRecord final : public WiringRecord {
  public:
    LiteralTimeSeriesWiringRecord(const TimeSeriesType &type, const TimeSeriesType &source_type, Literal value)
        : WiringRecord{type}, source_type_{&source_type}, value_{std::move(value)} {}

    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        auto definition = LiteralStartSource{value_, *source_type_};
        auto &wiring = this->wiring();
        const auto node_template = RuntimeSignatureNodeTemplate<LiteralStartSource>{std::move(definition)};
        const auto source = *node_template();
        return wiring.materialize(source, requested_type);
    }

  private:
    const TimeSeriesType *source_type_;
    Literal value_;
};

class LiteralConstantTimeSeriesWiringRecord final : public WiringRecord {
  public:
    LiteralConstantTimeSeriesWiringRecord(const ScalarType &value_type, Literal value)
        : WiringRecord{time_series_value_type(value_type, TimeSeriesGuarantee::const_)}, value_type_{&value_type},
          value_{std::move(value)} {}

    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        const auto &runtime_type = resolve_scalar_runtime_type(*value_type_, {});
        auto value = ScalarValue<>::from_literal(runtime_type, value_.value(),
                                                 wiring().variable_allocator(runtime_type));
        const auto source = operators::const_(Scalar<>::from(value));
        return wiring().materialize(source, requested_type);
    }

  private:
    const ScalarType *value_type_;
    Literal value_;
};

void append_literal_targets(const Type &type, std::vector<const Type *> &targets, const TypeMap *seed_type_map,
                           bool root_sentinel) {
    if (type.is_resolved()) {
        if (std::ranges::find(targets, &type) == targets.end()) {
            targets.push_back(&type);
        }
        return;
    }

    auto type_map = seed_type_map == nullptr ? TypeMap{} : seed_type_map->copy();
    if (const auto *time_series_type = type_cast<TimeSeriesType>(&type)) {
        if (const auto *variable = time_series_type->guarantee().variable()) {
            if (type_map.find(*variable) == nullptr) {
                const auto guarantee = !root_sentinel && type_cast<TimeSeriesValueType>(time_series_type) != nullptr
                                           ? TimeSeriesGuarantee::const_
                                           : TimeSeriesGuarantee::ordinary;
                if (!variable->match(guarantee, type_map)) {
                    return;
                }
            }
        }
    }
    try {
        append_literal_targets(type.resolve(type_map), targets, nullptr, root_sentinel);
        return;
    } catch (const TypeResolutionError &) {
    }

    const auto append_alternatives = [&](auto *variable) {
        if (variable == nullptr) {
            return false;
        }
        for (const auto *alternative : variable->alternatives()) {
            append_literal_targets(*alternative, targets, seed_type_map, root_sentinel);
        }
        return true;
    };

    if (append_alternatives(dynamic_cast<const TypeVariableType<Type> *>(&type)) ||
        append_alternatives(dynamic_cast<const TypeVariableType<ScalarType> *>(&type)) ||
        append_alternatives(dynamic_cast<const TypeVariableType<TimeSeriesType> *>(&type))) {
        return;
    }

    throw WiringError{"a literal requires a concrete scalar or time-series parameter type"};
}

bool literal_matches_target(const literal::ScalarLiteral &value, const Type &target) {
    if (const auto *scalar = type_cast<ScalarType>(&target)) {
        return literal_matches_scalar(value, *scalar);
    }
    if (const auto *time_series = type_cast<TimeSeriesType>(&target)) {
        return literal_matches_time_series(value, *time_series);
    }
    return false;
}

const Type &select_literal_target(const Literal &value, const Type &parameter_type, const TypeMap *seed_type_map) {
    const auto root_sentinel = literal::Sentinel::from(value.value()) != nullptr;
    auto targets = std::vector<const Type *>{};
    append_literal_targets(parameter_type, targets, seed_type_map, root_sentinel);

    auto matches = std::vector<const Type *>{};
    for (const auto *target : targets) {
        if (root_sentinel) {
            const auto *time_series_type = type_cast<TimeSeriesType>(target);
            if (time_series_type != nullptr &&
                !target->accepts(time_series_type->with_guarantee(TimeSeriesGuarantee::ordinary))) {
                continue;
            }
        }
        if (literal_matches_target(value.value(), *target)) {
            matches.push_back(target);
        }
    }
    if (matches.empty()) {
        auto declared_types = std::string{};
        for (const auto *target : targets) {
            if (!declared_types.empty()) {
                declared_types += ", ";
            }
            declared_types += target->format_name();
        }
        throw WiringError{"a literal does not match the parameter's declared type: " + declared_types};
    }

    std::erase_if(matches, [&](const auto *target) {
        const auto *time_series = type_cast<TimeSeriesValueType>(target);
        if (time_series == nullptr) {
            return false;
        }
        return std::ranges::contains(matches, &time_series->value_type());
    });
    if (matches.size() != 1) {
        throw WiringError{"a literal matches more than one structural parameter type"};
    }
    return *matches.front();
}

const ScalarType *optional_scalar_type(const Type &type) {
    if (type.is_scalar() && type.is_resolved()) {
        return static_cast<const ScalarType *>(&type);
    }

    const auto find_unique_scalar = [](auto alternatives) {
        auto *result = static_cast<const ScalarType *>(nullptr);
        for (const auto *alternative : alternatives) {
            if (alternative->is_time_series()) {
                continue;
            }
            const auto *scalar = type_cast<ScalarType>(alternative);
            if (scalar == nullptr || !scalar->is_resolved() || result != nullptr) {
                return static_cast<const ScalarType *>(nullptr);
            }
            result = scalar;
        }
        return result;
    };

    if (const auto *variable = dynamic_cast<const TypeVariableType<Type> *>(&type)) {
        return find_unique_scalar(variable->alternatives());
    }
    if (const auto *variable = dynamic_cast<const TypeVariableType<ScalarType> *>(&type)) {
        return find_unique_scalar(variable->alternatives());
    }
    return nullptr;
}

WiringArgument absent_scalar_argument(const Parameter &parameter) {
    const auto *type = optional_scalar_type(*parameter.type);
    if (type == nullptr) {
        throw WiringError{"an omitted optional scalar argument requires a unique concrete scalar type"};
    }

    return WiringArgument::absent_scalar(*type, resolve_scalar_runtime_type(*type, {}));
}

PreparedWiringArguments prepare_arguments(const Signature &signature, std::span<const WiringArgument> arguments,
                                          bool import_contexts, const Signature *parameter_aliases) {
    const auto fixed_count = signature.first_variadic_parameter().value_or(signature.parameter_count());
    auto fixed = std::vector<const WiringArgument *>(fixed_count);
    auto fixed_supplied_indices = std::vector<std::optional<std::size_t>>(fixed_count);
    auto variadic = std::vector<std::pair<const WiringArgument *, std::size_t>>{};
    variadic.reserve(arguments.size());

    auto next_positional = std::size_t{};
    const auto positional_only_parameter = [&](std::size_t index) {
        return signature.parameter(index).positional_only ||
               (parameter_aliases != nullptr && index < parameter_aliases->parameter_count() &&
                parameter_aliases->parameter(index).positional_only);
    };
    for (auto supplied_index = std::size_t{}; supplied_index < arguments.size(); ++supplied_index) {
        const auto &argument = arguments[supplied_index];
        const auto capture_mode = argument.variadic_capture_mode();
        if (capture_mode != VariadicMode::none && fixed_count != signature.parameter_count()) {
            variadic.emplace_back(&argument, supplied_index);
            continue;
        }

        if (const auto name = argument.name(); name && capture_mode == VariadicMode::none) {
            auto names_positional_only_parameter = false;
            const auto fixed_parameter = [&]() -> std::optional<std::size_t> {
                for (auto index = std::size_t{}; index < fixed_count; ++index) {
                    const auto &parameter = signature.parameter(index);
                    if (parameter.name == *name &&
                        (parameter.context || parameter_aliases != nullptr ||
                         argument.matches_fixed_parameter_by_name() || !signature.has_variadic_parameters() ||
                         fixed[index] == nullptr)) {
                        if (positional_only_parameter(index)) {
                            names_positional_only_parameter = true;
                            continue;
                        }
                        return index;
                    }
                }

                if (parameter_aliases != nullptr) {
                    const auto alias_count = std::min(fixed_count, parameter_aliases->parameter_count());
                    for (auto index = std::size_t{}; index < alias_count; ++index) {
                        if (parameter_aliases->parameter(index).name == *name) {
                            if (positional_only_parameter(index)) {
                                names_positional_only_parameter = true;
                                continue;
                            }
                            return index;
                        }
                    }
                }
                return std::nullopt;
            }();
            if (fixed_parameter) {
                if (fixed[*fixed_parameter] != nullptr) {
                    throw WiringError{"fixed parameter '" + std::string{name->text()} +
                                      "' received more than one argument"};
                }
                fixed[*fixed_parameter] = &argument;
                fixed_supplied_indices[*fixed_parameter] = supplied_index;
                continue;
            }

            if (fixed_count == signature.parameter_count()) {
                if (names_positional_only_parameter) {
                    throw WiringError{"positional-only parameter '" + std::string{name->text()} +
                                      "' cannot be passed by name"};
                }
                throw WiringError{"a call has an unknown named argument"};
            }
            if (names_positional_only_parameter &&
                !signature.variadic_parameter(VariadicMode::named).has_value()) {
                throw WiringError{"positional-only parameter '" + std::string{name->text()} +
                                  "' cannot be passed by name"};
            }
            variadic.emplace_back(&argument, supplied_index);
            continue;
        }

        while (next_positional < fixed_count &&
               (fixed[next_positional] != nullptr || signature.parameter(next_positional).context)) {
            ++next_positional;
        }
        if (next_positional < fixed_count) {
            fixed[next_positional] = &argument;
            fixed_supplied_indices[next_positional] = supplied_index;
            ++next_positional;
        } else {
            variadic.emplace_back(&argument, supplied_index);
        }
    }

    auto prepared = PreparedWiringArguments{};
    prepared.arguments.reserve(fixed_count + variadic.size());
    prepared.supplied_argument_indices.reserve(fixed_count + variadic.size());
    for (auto index = std::size_t{}; index < fixed_count; ++index) {
        const auto &parameter = signature.parameter(index);
        const auto *argument = fixed[index];
        auto context_argument = std::optional<WiringArgument>{};
        if (argument == nullptr && parameter.context) {
            context_argument =
                import_contexts ? ContextScope::import(parameter.name) : ContextScope::find(parameter.name);
            if (!context_argument) {
                if (parameter.accepts_absent_scalar) {
                    prepared.arguments.emplace_back(std::nullopt);
                    prepared.supplied_argument_indices.emplace_back(std::nullopt);
                    continue;
                }
                throw WiringError{"required context '" + std::string{parameter.name.text()} + "' is not available"};
            }
            argument = &*context_argument;
        }
        if (argument == nullptr && parameter_aliases != nullptr && index < parameter_aliases->parameter_count()) {
            argument = parameter_aliases->default_argument(index);
        }
        if (argument == nullptr) {
            argument = signature.default_argument(index);
        }
        if (argument == nullptr) {
            if (!parameter.accepts_absent_scalar) {
                throw WiringError{"a call is missing a fixed argument"};
            }
            prepared.arguments.push_back(absent_scalar_argument(parameter));
            prepared.supplied_argument_indices.emplace_back(std::nullopt);
            continue;
        }

        auto value = WiringArgument::borrow(*argument);
        if (value.is_opaque_candidate()) {
            value.bind_opaque_candidate(*parameter.type);
        }
        value.clear_name();
        prepared.arguments.push_back(std::move(value));
        prepared.supplied_argument_indices.push_back(fixed_supplied_indices[index]);
    }

    for (const auto &[argument, supplied_index] : variadic) {
        if (argument->is_opaque_candidate()) {
            throw WiringError{"a raw C++ value cannot bind to a variadic parameter"};
        }
        prepared.arguments.push_back(WiringArgument::borrow(*argument));
        prepared.supplied_argument_indices.push_back(supplied_index);
    }
    return prepared;
}

NormalizedWiringArguments normalize_prepared(const Signature &signature, PreparedWiringArguments prepared_arguments,
                                             allocator *memory, WiringRecordOverlay *temporary_records,
                                             const TypeMap *seed_type_map,
                                             const Signature *parameter_aliases,
                                             bool *scalar_inference_cacheable = nullptr) {
    const auto add_record = [&](std::unique_ptr<WiringRecord> record) {
        if (memory == nullptr && temporary_records != nullptr) {
            return temporary_records->add(std::move(record));
        }
        return add_wiring_record(std::move(record));
    };
    const auto add_capture = [&](std::unique_ptr<WiringRecord> record) {
        return temporary_records != nullptr ? temporary_records->add(std::move(record))
                                            : add_record(std::move(record));
    };
    auto *capture_memory = temporary_records == nullptr ? memory : nullptr;

    const auto fixed_count = signature.first_variadic_parameter().value_or(signature.parameter_count());
    const auto positional_only_parameter = [&](std::size_t index) {
        return signature.parameter(index).positional_only ||
               (parameter_aliases != nullptr && index < parameter_aliases->parameter_count() &&
                parameter_aliases->parameter(index).positional_only);
    };
    auto literal_type_map = seed_type_map == nullptr ? TypeMap{} : seed_type_map->copy();
    const auto has_scalar_inference = [](const WiringArgument &argument) {
        if (!argument.is_scalar() || !argument.present()) {
            return false;
        }
        return ScalarInferenceDispatch::instance().has_source(argument.scalar_runtime_type());
    };
    const auto has_scalar_inference_arguments = std::ranges::any_of(
        std::span<const WiringArgument>{prepared_arguments.arguments}.first(fixed_count), has_scalar_inference);
    struct ScalarInferenceResult {
        const ScalarType *target{};
        const ScalarInferenceOperations *operations{};
    };
    auto scalar_inference_results = std::vector<ScalarInferenceResult>{};
    auto directly_matched_arguments = std::vector<unsigned char>{};
    if (has_scalar_inference_arguments) {
        scalar_inference_results.resize(fixed_count);
        directly_matched_arguments.resize(fixed_count);
    }
    if (has_scalar_inference_arguments ||
        std::ranges::any_of(prepared_arguments.arguments, &WiringArgument::is_literal)) {
        const auto directly_match_argument = [&](std::size_t index) {
            const auto &argument = prepared_arguments.arguments[index];
            if (argument.is_literal() || !argument.present()) {
                return;
            }

            auto candidate_type_map = literal_type_map.copy();
            auto matched = false;
            try {
                matched = signature.parameter(index).type->match(argument.type(), candidate_type_map);
            } catch (const TypeResolutionError &) {
            }

            if (!matched && argument.is_scalar()) {
                const auto &scalar_type = static_cast<const ScalarType &>(argument.type());
                candidate_type_map = literal_type_map.copy();
                try {
                    matched = signature.parameter(index).type->match(
                        time_series_value_type(scalar_type, TimeSeriesGuarantee::const_), candidate_type_map);
                } catch (const TypeResolutionError &) {
                }
            }

            if (matched) {
                literal_type_map = std::move(candidate_type_map);
                if (has_scalar_inference(argument)) {
                    directly_matched_arguments[index] = 1;
                }
            }
        };

        for (auto index = std::size_t{}; index < fixed_count; ++index) {
            if (has_scalar_inference(prepared_arguments.arguments[index])) {
                continue;
            }
            directly_match_argument(index);
        }

        if (has_scalar_inference_arguments) {
            for (auto index = std::size_t{}; index < fixed_count; ++index) {
                if (!has_scalar_inference(prepared_arguments.arguments[index])) {
                    continue;
                }
                directly_match_argument(index);
            }

            for (auto index = std::size_t{}; index < fixed_count; ++index) {
                const auto &argument = prepared_arguments.arguments[index];
                if (!argument.is_scalar() || !argument.present() || directly_matched_arguments[index] != 0) {
                    continue;
                }
                if (!has_scalar_inference(argument)) {
                    continue;
                }

                auto targets = std::vector<const ScalarType *>{};
                ScalarInferenceDispatch::append_scalar_destinations(*signature.parameter(index).type,
                                                                    literal_type_map, targets);

                auto matched = std::optional<TypeMap>{};
                auto matched_shape = static_cast<const ScalarType *>(nullptr);
                auto selected_target = static_cast<const ScalarType *>(nullptr);
                auto selected_operations = static_cast<const ScalarInferenceOperations *>(nullptr);
                for (const auto *target : targets) {
                    const auto *operations = ScalarInferenceDispatch::instance().find(
                        argument.scalar_runtime_type(), *target);
                    if (operations == nullptr) {
                        continue;
                    }

                    auto inferred_type_map = literal_type_map.copy();
                    auto inferred = operations->infer_type == nullptr
                                        ? std::optional<bool>{}
                                        : operations->infer_type(argument.concrete_type(), *target, inferred_type_map);
                    if (!inferred) {
                        if (scalar_inference_cacheable != nullptr) {
                            *scalar_inference_cacheable = false;
                        }
                        inferred_type_map = literal_type_map.copy();
                        inferred = operations->infer(argument.scalar(), *target, inferred_type_map);
                    }
                    if (!*inferred) {
                        continue;
                    }

                    auto *resolved_target = target;
                    try {
                        resolved_target = type_cast<ScalarType>(&target->resolve(inferred_type_map));
                    } catch (const TypeResolutionError &) {
                    }

                    if (matched_shape != nullptr && matched_shape != resolved_target) {
                        throw WiringError{"a scalar argument matches more than one destination type"};
                    }
                    selected_target = target;
                    selected_operations = operations;
                    matched_shape = resolved_target;
                    if (matched) {
                        if (!matched->apply_compatible(std::move(inferred_type_map))) {
                            throw WiringError{"a scalar argument matches conflicting type mappings"};
                        }
                    } else {
                        matched.emplace(std::move(inferred_type_map));
                    }
                }

                if (matched) {
                    literal_type_map.apply(std::move(*matched));
                    scalar_inference_results[index] = {selected_target, selected_operations};
                }
            }
        }
    }

    for (auto index = std::size_t{}; index < fixed_count; ++index) {
        auto &argument = prepared_arguments.arguments[index];
        if (argument.is_literal()) {
            if (signature.parameter(index).type == &argument.type()) {
                continue;
            }
            const auto literal = argument.literal();
            const auto &target = select_literal_target(literal, *signature.parameter(index).type, &literal_type_map);
            if (const auto *scalar_type = type_cast<ScalarType>(&target)) {
                const auto &runtime_type = resolve_scalar_runtime_type(*scalar_type, {});
                auto value = [&] {
                    if (memory != nullptr) {
                        return ScalarValue<>::from_literal(runtime_type, literal.value(), *memory);
                    }
                    auto temporary_memory = allocator{};
                    return ScalarValue<>::from_literal(runtime_type, literal.value(), temporary_memory);
                }();
                argument = WiringArgument{std::move(value)};
                continue;
            }

            const auto &time_series_type = static_cast<const TimeSeriesType &>(target);
            const auto *reference_type = type_cast<TimeSeriesReferenceType>(&time_series_type);
            const auto &source_type = reference_type != nullptr ? reference_type->target_type() : time_series_type;
            const auto *value_type = type_cast<TimeSeriesValueType>(&source_type);
            auto record = std::unique_ptr<WiringRecord>{};
            if (value_type != nullptr && literal::Sentinel::from(literal.value()) == nullptr) {
                record = std::make_unique<LiteralConstantTimeSeriesWiringRecord>(value_type->value_type(), literal);
            } else {
                record = std::make_unique<LiteralTimeSeriesWiringRecord>(time_series_type, source_type, literal);
            }
            argument = WiringArgument::from_time_series(add_record(std::move(record)), argument.annotations());
            continue;
        }

        if (has_scalar_inference_arguments) {
            const auto [target, operations] = scalar_inference_results[index];
            if (target != nullptr && operations != nullptr) {
                const auto *resolved_target = type_cast<ScalarType>(&target->resolve(literal_type_map));
                if (resolved_target == nullptr) {
                    throw WiringError{"a contextual scalar conversion requires a resolved destination type"};
                }
                auto value = [&] {
                    try {
                        if (memory != nullptr) {
                            return operations->convert(argument.scalar(), *resolved_target, *memory);
                        }
                        auto temporary_memory = allocator{};
                        return operations->convert(argument.scalar(), *resolved_target, temporary_memory);
                    } catch (...) {
                        if (scalar_inference_cacheable != nullptr) {
                            *scalar_inference_cacheable = false;
                        }
                        throw;
                    }
                }();
                argument.replace_scalar(std::move(value));
            }
        }

        if (!argument.is_scalar() || !argument.present()) {
            continue;
        }

        const auto &parameter_type = *signature.parameter(index).type;
        const auto matches = [&](const Type &source_type) {
            auto type_map = seed_type_map == nullptr ? TypeMap{} : seed_type_map->copy();
            try {
                return parameter_type.match(source_type, type_map);
            } catch (const TypeResolutionError &) {
                return false;
            }
        };
        if (matches(argument.type())) {
            continue;
        }

        const auto &scalar_type = static_cast<const ScalarType &>(argument.type());
        const auto &constant_type = time_series_value_type(scalar_type, TimeSeriesGuarantee::const_);
        if (!matches(constant_type)) {
            continue;
        }

        const auto annotations = argument.annotations();
        const auto point = add_record(std::make_unique<ScalarTimeSeriesWiringRecord>(WiringArgument{argument}));
        argument = WiringArgument::from_time_series(point, annotations);
    }

    const auto arguments = std::span<const WiringArgument>{prepared_arguments.arguments};
    const auto supplied_argument_indices =
        std::span<const std::optional<std::size_t>>{prepared_arguments.supplied_argument_indices};
    const auto first_variadic = signature.first_variadic_parameter();
    if (!first_variadic) {
        auto normalized = std::vector<WiringArgument>{};
        auto descriptors = std::vector<WiringArgumentDescriptor>{};
        auto normalized_supplied_indices = std::vector<std::optional<std::size_t>>{};
        normalized.reserve(arguments.size());
        descriptors.reserve(arguments.size());
        normalized_supplied_indices.reserve(arguments.size());
        for (auto index = std::size_t{}; index < arguments.size(); ++index) {
            auto &argument = prepared_arguments.arguments[index];
            if (argument.name().has_value() &&
                argument.variadic_capture_mode() == VariadicMode::none) {
                throw WiringError{"a non-variadic parameter does not accept named arguments"};
            }
            auto value = std::move(argument);
            value.clear_name();
            normalized.push_back(std::move(value));
            descriptors.emplace_back(normalized.back());
            normalized_supplied_indices.push_back(supplied_argument_indices[index]);
        }
        return {std::move(normalized), std::move(descriptors), std::move(normalized_supplied_indices)};
    }

    if (arguments.size() < *first_variadic) {
        throw WiringError{"a variadic call is missing a fixed argument"};
    }

    auto normalized = std::vector<WiringArgument>{};
    auto descriptors = std::vector<WiringArgumentDescriptor>{};
    auto normalized_supplied_indices = std::vector<std::optional<std::size_t>>{};
    normalized.reserve(signature.parameter_count());
    descriptors.reserve(arguments.size());
    normalized_supplied_indices.reserve(signature.parameter_count());

    for (auto index = std::size_t{}; index < *first_variadic; ++index) {
        normalized.push_back(std::move(prepared_arguments.arguments[index]));
        descriptors.emplace_back(normalized.back());
        normalized_supplied_indices.push_back(supplied_argument_indices[index]);
    }
    if (std::ranges::any_of(normalized, [](const auto &argument) { return argument.name().has_value(); })) {
        throw WiringError{"a fixed parameter does not accept a named argument"};
    }

    auto positional = std::optional<VariadicCaptureArguments>{};
    auto named = std::optional<VariadicCaptureArguments>{};
    if (const auto index = signature.variadic_parameter(VariadicMode::positional)) {
        positional.emplace(*index);
    }
    if (const auto index = signature.variadic_parameter(VariadicMode::named)) {
        named.emplace(*index);
    }

    const auto capture_for = [&](VariadicMode mode) -> VariadicCaptureArguments & {
        if (mode == VariadicMode::positional && positional) {
            return *positional;
        }
        if (mode == VariadicMode::named && named) {
            return *named;
        }
        if (positional) {
            return *positional;
        }
        return *named;
    };

    auto named_arguments_started = false;
    for (const auto &argument : arguments.subspan(*first_variadic)) {
        auto mode = argument.variadic_capture_mode();
        const auto *forwarded = argument.is_time_series() ? variadic_wiring_record(argument.time_series()) : nullptr;
        if (forwarded != nullptr) {
            if (argument.name()) {
                throw WiringError{"a forwarded variadic wiring record cannot be named"};
            }
            mode = forwarded->mode();
        } else if (mode == VariadicMode::none) {
            if (argument.name() && positional &&
                *argument.name() == signature.parameter(positional->parameter_index).name) {
                mode = VariadicMode::positional;
            } else {
                mode = argument.name() ? VariadicMode::named : VariadicMode::positional;
            }
        }

        auto &capture = capture_for(mode);
        const auto capture_mode = signature.parameter(capture.parameter_index).variadic_mode;
        if (capture_mode == VariadicMode::positional && named_arguments_started) {
            throw WiringError{"a positional argument cannot follow a named argument"};
        }
        named_arguments_started |= capture_mode == VariadicMode::named;
        capture.arguments.push_back(&argument);
    }

    const auto name_conflicts_with_fixed = [&](util::symbol name) {
        for (auto index = std::size_t{}; index < *first_variadic; ++index) {
            if (positional_only_parameter(index)) {
                continue;
            }
            if (signature.parameter(index).name == name ||
                (parameter_aliases != nullptr && index < parameter_aliases->parameter_count() &&
                 parameter_aliases->parameter(index).name == name)) {
                return true;
            }
        }
        return false;
    };

    const auto append_record_descriptors = [&](const VariadicWiringRecord &record) {
        auto record_arguments = record.argument_descriptors();
        auto contains_optional_argument = false;
        for (const auto &argument : record_arguments) {
            if (record.mode() == VariadicMode::named && argument.name() &&
                name_conflicts_with_fixed(*argument.name())) {
                throw WiringError{"a variadic argument name conflicts with a fixed parameter"};
            }
            contains_optional_argument |= argument.annotations().optional;
            descriptors.push_back(argument);
        }
        return contains_optional_argument;
    };

    const auto append_capture = [&](VariadicCaptureArguments &capture) {
        const auto &parameter = signature.parameter(capture.parameter_index);
        const auto mode = parameter.variadic_mode;
        const auto &operations = *parameter.variadic_operations;
        auto capture_type = static_cast<const TimeSeriesType *>(parameter.type);
        if (seed_type_map != nullptr) {
            const auto *bundle_type = type_cast<TimeSeriesBundleType>(&capture_type->target_type());
            if (bundle_type != nullptr) {
                try {
                    const auto &resolved_schema = bundle_type->schema_type().resolve(*seed_type_map);
                    const auto *schema_type = dynamic_cast<const SchemaType *>(&resolved_schema);
                    if (schema_type != nullptr && schema_type->is_resolved()) {
                        capture_type = &time_series_bundle_type(*schema_type, TimeSeriesGuarantee::ordinary);
                    }
                } catch (const TypeResolutionError &error) {
                    if (error.code() != TypeResolutionErrorCode::unmapped_variable) {
                        throw;
                    }
                }
            }
        }

        if (std::ranges::any_of(capture.arguments, [](const auto *argument) { return argument->is_graph(); })) {
            throw WiringError{"a variadic parameter cannot capture a graph argument"};
        }

        for (const auto *argument : capture.arguments) {
            if (!argument->is_time_series()) {
                continue;
            }
            if (variadic_wiring_record(argument->time_series()) != nullptr && capture.arguments.size() != 1) {
                throw WiringError{"a forwarded variadic wiring record cannot have additional arguments in its pack"};
            }
        }

        if (capture.arguments.size() == 1 && capture.arguments.front()->is_time_series()) {
            const auto &argument = *capture.arguments.front();
            if (const auto *record = variadic_wiring_record(argument.time_series())) {
                if (record->mode() != mode) {
                    throw WiringError{"a variadic wiring record has an incompatible capture mode"};
                }
                const auto contains_optional_argument = append_record_descriptors(*record);
                normalized.push_back(WiringArgument::borrow(argument));
                normalized_supplied_indices.emplace_back(std::nullopt);
                if (argument.requires_optional() || contains_optional_argument) {
                    normalized.back().require_optional();
                }
                return;
            }

            const auto argument_name = argument.name();
            const auto direct = argument_name && *argument_name == parameter.name &&
                                operations.accepts_direct(static_cast<const TimeSeriesType &>(argument.type()));
            if (direct) {
                const auto collection = argument.time_series();
                auto record = std::make_unique<VariadicWiringRecord>(collection, mode, operations, capture_memory);
                const auto contains_optional_argument = append_record_descriptors(*record);
                normalized.emplace_back(add_capture(std::move(record)));
                normalized_supplied_indices.emplace_back(std::nullopt);
                if (argument.requires_optional() || contains_optional_argument) {
                    normalized.back().require_optional();
                }
                return;
            }
        }

        auto captured_names = std::vector<util::symbol>{};
        captured_names.reserve(capture.arguments.size());
        for (const auto *argument : capture.arguments) {
            const auto name = argument->name();
            if (mode == VariadicMode::positional) {
                if (name && argument->variadic_capture_mode() == VariadicMode::none) {
                    throw WiringError{"var_args does not accept named arguments"};
                }
                continue;
            }
            if (!name) {
                throw WiringError{"var_kwargs requires named arguments"};
            }
            if (name_conflicts_with_fixed(*name)) {
                throw WiringError{"a variadic argument name conflicts with a fixed parameter"};
            }
            if (std::ranges::find(captured_names, *name) != captured_names.end()) {
                throw WiringError{"a variadic parameter has duplicate argument names"};
            }
            captured_names.push_back(*name);
        }

        auto requires_optional = false;
        const auto *bundle_type = type_cast<TimeSeriesBundleType>(&capture_type->target_type());
        const auto contextual_schema = bundle_type != nullptr && bundle_type->schema_type().is_resolved();
        if (contextual_schema) {
            auto source_arguments = std::vector<WiringArgument>{};
            source_arguments.reserve(capture.arguments.size());
            for (const auto *argument : capture.arguments) {
                source_arguments.push_back(WiringArgument::borrow(*argument));
            }

            auto contextual_capture = operations.capture(*capture_type, mode, std::move(source_arguments),
                                                         capture_memory);
            auto field_parameters = std::vector<Parameter>{};
            field_parameters.reserve(bundle_type->item_count());
            for (auto index = std::size_t{}; index < bundle_type->item_count(); ++index) {
                const auto &source = contextual_capture.arguments[index];
                const Type *field_type = &bundle_type->item_type(index);
                if (source.is_scalar()) {
                    if (const auto *value_type = type_cast<TimeSeriesValueType>(field_type)) {
                        if (!source.is_literal() || &value_type->value_type() == &source.type()) {
                            field_type = &value_type->value_type();
                        }
                    }
                }
                auto field_parameter = Parameter{bundle_type->item_name(index), field_type};
                field_parameter.validity = parameter.validity;
                field_parameter.accepts_absent_scalar = source.is_scalar() && !source.is_literal();
                field_parameter.valid_items = source.annotations().valid_items;
                field_parameters.push_back(std::move(field_parameter));
            }

            auto field_signature = Signature{util::symbol{"variadic_fields"}, std::move(field_parameters)};
            auto field_arguments = PreparedWiringArguments{std::move(contextual_capture.arguments), {}};
            field_arguments.supplied_argument_indices.resize(field_arguments.arguments.size());
            for (auto &argument : field_arguments.arguments) {
                argument.clear_name();
                argument.clear_variadic_capture_mode();
            }

            auto normalized_fields = normalize_prepared(field_signature, std::move(field_arguments), memory,
                                                        temporary_records, &literal_type_map, nullptr,
                                                        scalar_inference_cacheable);
            if (field_signature.match_wiring_arguments(normalized_fields.arguments, &literal_type_map).empty()) {
                try {
                    (void)field_signature.resolve_wiring_arguments(normalized_fields.arguments,
                                                                   normalized_fields.descriptors,
                                                                   &literal_type_map);
                } catch (const TypeResolutionError &error) {
                    throw WiringError{error.what(), std::current_exception()};
                }
                throw WiringError{"a variadic TSB field does not satisfy its inferred schema"};
            }
            auto captured_fields = std::vector<WiringArgument>{};
            captured_fields.reserve(normalized_fields.arguments.size());
            for (auto index = std::size_t{}; index < normalized_fields.arguments.size(); ++index) {
                const auto &field = normalized_fields.arguments[index];
                if (field_signature.parameter(index).accepts_absent_scalar) {
                    auto field_type_map = TypeMap{};
                    if (!bundle_type->item_type(index).match(time_series_bundle_field_type(field), field_type_map)) {
                        throw WiringError{"a variadic TSB scalar field does not satisfy its inferred type"};
                    }
                }
                auto value = field.is_scalar_lifted() ? WiringArgument{field.time_series()}
                                                      : std::move(normalized_fields.arguments[index]);
                if (field.requires_optional()) {
                    value.require_optional();
                }
                if (field.annotations().valid_items) {
                    value.require_valid_items();
                }
                value.set_variadic_name(bundle_type->item_name(index), mode);
                requires_optional |= value.requires_optional();
                captured_fields.push_back(std::move(value));
            }
            contextual_capture.arguments = std::move(captured_fields);

            auto record = std::make_unique<VariadicWiringRecord>(std::move(contextual_capture), mode, operations);
            append_record_descriptors(*record);
            normalized.emplace_back(add_capture(std::move(record)));
            normalized_supplied_indices.emplace_back(std::nullopt);
            if (requires_optional) {
                normalized.back().require_optional();
            }
            return;
        }

        auto captured = std::vector<WiringArgument>{};
        captured.reserve(capture.arguments.size());
        for (const auto *argument : capture.arguments) {
            captured.push_back(WiringArgument::borrow(*argument));
            requires_optional |= argument->requires_optional();
        }

        auto record = std::make_unique<VariadicWiringRecord>(*capture_type, mode,
                                                             operations, std::move(captured), capture_memory);
        append_record_descriptors(*record);
        normalized.emplace_back(add_capture(std::move(record)));
        normalized_supplied_indices.emplace_back(std::nullopt);
        if (requires_optional) {
            normalized.back().require_optional();
        }
    };

    if (positional) {
        append_capture(*positional);
    }
    if (named) {
        append_capture(*named);
    }

    return {std::move(normalized), std::move(descriptors), std::move(normalized_supplied_indices)};
}

NormalizedWiringArguments normalize(const Signature &signature, std::span<const WiringArgument> arguments,
                                    bool import_contexts, allocator *memory, WiringRecordOverlay *temporary_records,
                                    const Signature *parameter_aliases, const TypeMap *seed_type_map,
                                    bool *scalar_inference_cacheable = nullptr) {
    return normalize_prepared(signature, prepare_arguments(signature, arguments, import_contexts, parameter_aliases),
                              memory, temporary_records, seed_type_map, parameter_aliases,
                              scalar_inference_cacheable);
}

} // namespace

void NormalizedWiringArguments::resolve_untyped_absent_scalars(
    const Signature &signature, const ResolvedSignature &resolved_signature) {
    const auto fixed_count = signature.first_variadic_parameter().value_or(signature.parameter_count());
    for (auto index = std::size_t{}; index < fixed_count; ++index) {
        auto &argument = arguments[index];
        if (!argument.is_untyped_absent_scalar()) {
            continue;
        }

        const auto &parameter = resolved_signature.parameters[index];
        const auto *scalar_type = type_cast<ScalarType>(parameter.type);
        if (!parameter.accepts_absent_scalar || scalar_type == nullptr || !scalar_type->is_resolved()) {
            throw WiringError{"an untyped absent scalar requires an optional scalar parameter"};
        }
        argument.resolve_absent_scalar(*scalar_type, resolve_scalar_runtime_type(*scalar_type, {}));
        descriptors[index] = WiringArgumentDescriptor{argument};
    }
}

NormalizedWiringArguments normalize_wiring_arguments(const Signature &signature,
                                                     std::span<const WiringArgument> arguments, allocator &memory,
                                                     const Signature *parameter_aliases,
                                                     const TypeMap *seed_type_map) {
    return normalize(signature, arguments, true, &memory, nullptr, parameter_aliases, seed_type_map);
}

NormalizedWiringArguments normalize_wiring_arguments(const Signature &signature,
                                                     std::span<const WiringArgument> arguments, allocator &memory,
                                                     WiringRecordOverlay &temporary_captures,
                                                     const Signature *parameter_aliases,
                                                     const TypeMap *seed_type_map) {
    return normalize(signature, arguments, true, &memory, &temporary_captures, parameter_aliases, seed_type_map);
}

NormalizedWiringArguments probe_wiring_arguments(const Signature &signature, std::span<const WiringArgument> arguments,
                                                 WiringRecordOverlay &records,
                                                 const Signature *parameter_aliases,
                                                 const TypeMap *seed_type_map,
                                                 bool *scalar_inference_cacheable) {
    return normalize(signature, arguments, false, nullptr, &records, parameter_aliases, seed_type_map,
                     scalar_inference_cacheable);
}

} // namespace hg::details
