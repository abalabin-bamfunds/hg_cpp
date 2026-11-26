#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/graph/details/nested.hpp>
#include <hg/graph/details/nested_graph_execution.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/util/buffer.hpp>

#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

inline constexpr auto DEDUPED = guarantee_variable<"DEDUPED", TimeSeriesGuarantee::deduplicated>;
inline constexpr auto G = guarantee_variable<"G">;
using SIZE_DECLARATION = std::remove_cv_t<decltype(SIZE)>;

inline constexpr auto dedup_identity_graph = [](wp<TS_T::with<DEDUPED>> value) { return value; };

struct stream_overloads {
    // Validity queries.
    overload<valid> valid_impl{
        eval = [](In<TS_T, "value"_n, optional> value, Out<TS<bool, TimeSeriesGuarantee::deduplicated>> output) {
            output.set(value.valid());
        },
        schedule_on_start = true};

    overload<all_valid> all_valid_impl{
        eval = [](In<TS_T, "value"_n, optional> value, Out<TS<bool, TimeSeriesGuarantee::deduplicated>> output) {
            output.set(value.all_valid());
        },
        schedule_on_start = true};

    struct type_impl {
        In<TS<SCALAR>, optional> value;
        Out<TS<const Type *, TimeSeriesGuarantee::deduplicated>> output;

        void evaluate() const {
            if (!value.valid()) {
                output.invalidate();
                return;
            }

            output.set(std::addressof(value.value_view().concrete_type()));
        }
    };

    overload<type_, type_impl> type_impl;

    // Tick counting.
    struct count_impl {
        In<TS_T::with<G>> value;
        Out<TS<i64, G>> output;

        void evaluate() const {
            const auto next = output.valid()
                                  ? static_cast<i64>(static_cast<std::uint64_t>(output.value()) + std::uint64_t{1})
                                  : i64{1};
            output.set(next);
        }
    };

    overload<count, count_impl> count_impl;

    struct count_reset_impl {
        In<TS_T, optional> value;
        In<SIGNAL, optional> reset;
        Out<TS<i64>> output;

        void evaluate() const {
            if (reset.valid() && reset.modified()) {
                output.set(value.valid() && value.modified() ? i64{1} : i64{0});
                return;
            }

            if (value.modified() && !value.valid()) {
                output.invalidate();
                return;
            }

            if (!value.modified()) {
                return;
            }

            const auto next = output.valid()
                                  ? static_cast<i64>(static_cast<std::uint64_t>(output.value()) + std::uint64_t{1})
                                  : i64{1};
            output.set(next);
        }
    };

    overload<count, count_reset_impl> count_reset;

    // Conditional and indexed routing.
    struct if_true_impl {
        In<TS<bool>, dynamic_activity> condition;
        Scalar<bool> tick_once_only;
        Out<TS<bool>> output;

        void evaluate() const {
            if (!condition.value()) {
                return;
            }

            output.set(true);
            if (tick_once_only.value()) {
                condition.make_passive();
            }
        }

        static constexpr auto on_invalidation = preserve_output;
    };

    overload<if_true, if_true_impl> if_true_impl;

    struct if_impl {
        In<TS<bool>, optional> condition;
        In<REF<TS_T>, optional> value;
        Out<TSB<if_result>> output;

        void evaluate() const {
            if (!condition.valid()) {
                output->true_value.invalidate();
                output->false_value.invalidate();
                return;
            }
            if (condition.value()) {
                output->true_value.copy(value);
                output->false_value.invalidate();
            } else {
                output->true_value.invalidate();
                output->false_value.copy(value);
            }
        }
    };

    overload<if_, if_impl> if_impl;

    struct race_selection_impl {
        In<TSL<TS<bool>, SIZE>> validities;
        In<TSL<REF<TS_T>, SIZE>, optional> candidates;
        Out<REF<TS_T>> output;

        void evaluate() const {
            auto selected = std::numeric_limits<std::size_t>::max();
            auto earliest_validity = EvaluationTime::max();
            for (auto index = std::size_t{}; index < validities.size(); ++index) {
                if (!validities[index].valid() || !validities[index].value()) {
                    continue;
                }

                const auto validity_started = validities[index].last_updated();
                if (selected == std::numeric_limits<std::size_t>::max() || validity_started < earliest_validity) {
                    selected = index;
                    earliest_validity = validity_started;
                }
            }

            if (selected == std::numeric_limits<std::size_t>::max()) {
                output.invalidate();
                return;
            }

            const auto selected_reference = candidates[selected].value();
            if (!output.valid() || output.value() != selected_reference) {
                output.set_value(selected_reference);
            }
        }
    };

    struct race_sparse_selection_impl {
        In<TSL<TS_T, SIZE>, optional> values;
        In<REF<TSL<TS_T, SIZE>>, optional> references;
        State<Dict<i64, date_time_t>> ages;
        Out<REF<TS_T>> output;

        void evaluate(EvaluationContext *context) const {
            if (!values.valid() || !references.valid()) {
                ages->clear();
                output.invalidate();
                return;
            }

            values.for_each_removed([&](item_id_t id) { (void)ages->erase(static_cast<i64>(id)); });
            values.for_each_modified([&](item_id_t id) {
                const auto key = static_cast<i64>(id);
                if (!values[id].valid()) {
                    (void)ages->erase(key);
                } else if (!ages->contains(key)) {
                    ages->insert_or_assign(key, context->evaluation_time());
                }
            });

            auto selected = util::occupancy_index::npos;
            auto earliest = EvaluationTime::max();
            for (const auto [id, age] : *ages) {
                const auto item_id = static_cast<item_id_t>(id);
                if (selected == util::occupancy_index::npos || age < earliest ||
                    (age == earliest && item_id < selected)) {
                    selected = item_id;
                    earliest = age;
                }
            }

            if (selected == util::occupancy_index::npos) {
                output.invalidate();
                return;
            }

            const auto selected_reference = references[selected].value();
            if (!output.valid() || output.value() != selected_reference) {
                output.set_value(selected_reference);
            }
        }
    };

    struct race_graph_impl {
        wp<TSL<TS_T, SIZE>, "values"_n, var_args, optional> values;

        static RequirementResult require(const WiringArguments &arguments) {
            if (arguments.size() == 0) {
                return reject("race requires at least one input");
            }
            const auto &captured = type_cast<TimeSeriesType>(TSL<TS_T, SIZE>::type().resolve(arguments.type_map()));
            const auto &list = type_cast<TimeSeriesListType>(captured.target_type());
            if (list.item_count() == 0) {
                return reject("race requires at least one input");
            }
            return accept;
        }

        wp<REF<TS_T>> wire() const {
            if (values.size() == 1) {
                return wp<REF<TS_T>>{values[0].time_series()};
            }

            auto validities = std::vector<WiringPoint>{};
            auto candidates = std::vector<WiringPoint>{};
            validities.reserve(values.size());
            candidates.reserve(values.size());
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                auto candidate = values[index].time_series();
                validities.push_back(hg::operators::valid(candidate));
                candidates.push_back(candidate);
            }

            static const auto impl = node<race_selection_impl>();
            return wp<REF<TS_T>>::from_validated(impl(tsl(validities), tsl(candidates)));
        }
    };

    overload<race> race_impl{graph<race_graph_impl>()};

    struct race_list_graph_impl {
        wp<TSL<TS_T, SIZE>, "values"_n> values;

        wp<REF<TS_T>> wire() const {
            const auto &list_type = type_cast<TimeSeriesListType>(values.type().target_type());
            if (list_type.item_count() == 0) {
                return wp<REF<TS_T>>{nothing[type<TS_T> = list_type.item_type()]()};
            }
            if (list_type.item_count() == std::dynamic_extent) {
                static const auto sparse_impl = node<race_sparse_selection_impl>();
                const auto references = wp<REF<TSL<TS_T, SIZE>>, optional>{values};
                return wp<REF<TS_T>>::from_validated(sparse_impl(values, references));
            }

            static const auto fixed_graph = graph<race_graph_impl>();
            return fixed_graph("values"_n = values);
        }
    };

    overload<race> race_list_impl{graph<race_list_graph_impl>()};

    struct route_by_index_impl {
        In<TS<i64>, optional> index;
        In<REF<TS_T>, optional> value;
        Out<TSL<REF<TS_T>, SIZE>> output;
        State<i64> selected_index;
        State<bool> has_selection;

        static const TimeSeriesType *requested_result(const WiringArguments &arguments) {
            const auto *mapping = arguments.type_map().find(hg::details::type_parameter<OUT>());
            const auto *requested_mapping = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
            return requested_mapping == nullptr || *requested_mapping == nullptr
                       ? nullptr
                       : type_cast<TimeSeriesType>(*requested_mapping);
        }

        static std::size_t resolve(SIZE_DECLARATION, const WiringArguments &arguments) {
            const auto *result = requested_result(arguments);
            const auto *list = result == nullptr ? nullptr
                                                 : type_cast<TimeSeriesListType>(&result->target_type());
            return list == nullptr ? std::dynamic_extent : list->item_count();
        }

        static RequirementResult require(const WiringArguments &arguments) {
            const auto *result = requested_result(arguments);
            const auto *list = result == nullptr ? nullptr
                                                 : type_cast<TimeSeriesListType>(&result->target_type());
            if (list == nullptr || list->item_count() == std::dynamic_extent) {
                return reject("route_by_index requires a fixed TSL result type");
            }

            const auto *resolved = arguments.resolved_output_type();
            if (resolved == nullptr || !result->accepts(*resolved)) {
                return reject("route_by_index requires a compatible fixed TSL result type");
            }

            return accept;
        }

        void evaluate() const {
            const auto next_index = index.valid() ? index.value() : i64{-1};
            if (next_index < 0 || static_cast<std::size_t>(next_index) >= output.size()) {
                if (*has_selection) {
                    output[static_cast<std::size_t>(*selected_index)].invalidate();
                    *has_selection = false;
                }
                return;
            }

            if (*has_selection && *selected_index != next_index) {
                output[static_cast<std::size_t>(*selected_index)].invalidate();
            }
            output[static_cast<std::size_t>(next_index)].copy(value);
            *selected_index = next_index;
            *has_selection = true;
        }
    };

    overload<route_by_index, route_by_index_impl> route_by_index_impl;

    // Tick selection.
    struct sample_impl {
        In<SIGNAL> signal;
        In<TS_T, passive> value;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            return &value_type.with_guarantee_limit(TimeSeriesGuarantee::ordinary);
        }

        void evaluate() const { output.copy(value); }

        static constexpr auto on_invalidation = preserve_output;
    };

    overload<sample, sample_impl> sample_impl;

    overload<dedup> dedup_identity{graph(dedup_identity_graph)};

    struct dedup_impl {
        In<TS_T> value;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto guarantee = strongest(*value_type.guarantee().value(), TimeSeriesGuarantee::deduplicated);
            return &value_type.with_guarantee(guarantee);
        }

        void evaluate() const { output.copy_tick(value); }
    };

    overload<dedup, dedup_impl> dedup_impl;

    struct filter_impl {
        In<TS<bool>, optional> condition;
        In<TS_T, optional> value;
        Out<OUT> output;
        State<bool> was_open;
        State<EvaluationTime> last_forwarded;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto limit = weakest(*value_type.guarantee().value(), TimeSeriesGuarantee::final);
            return &value_type.with_guarantee_limit(limit);
        }

        void evaluate() const {
            if (!condition.valid() || !*condition) {
                *was_open = false;
                return;
            }

            if (!*was_open) {
                if (!output.valid() || value.last_updated() != *last_forwarded) {
                    output.copy(value);
                }
            } else {
                output.copy_tick(value);
            }

            *was_open = true;
            *last_forwarded = value.last_updated();
        }
    };

    overload<filter_, filter_impl> filter_impl;

    template <typename Execution> class UntilTrueNodeDefinition {
      public:
        using compiled_data_type = typename Execution::compiled_data_type;
        using state_type = Execution;
        using Invocation = NodeInvocation<compiled_data_type, state_type>;

        static constexpr bool uses_cycle_callbacks =
            std::same_as<Execution, ::hg::details::NestedGraphExecution>;
        static constexpr bool schedule_on_start = true;

        explicit UntilTrueNodeDefinition(const ::hg::details::NestedGraphPreparation &prepared)
            : wiring_{[&] {
                  if constexpr (std::same_as<Execution, ::hg::details::NestedGraphExecution>) {
                      return prepared.wiring;
                  } else {
                      return *prepared.compact;
                  }
              }()}, signature_{[&] {
                  if (prepared.signature.output == nullptr ||
                      !TS<bool>::type().accepts(prepared.signature.output->target_type())) {
                      throw WiringError{"until_true requires a Boolean graph result"};
                  }
                  auto parameters = std::vector<Parameter>{};
                  const auto inherited_start = prepared.signature.parameters.size() -
                                               prepared.wiring.wiring->inherited_requirements().size();
                  for (auto index = std::size_t{}; index < prepared.signature.parameters.size(); ++index) {
                      const auto &parameter = prepared.signature.parameters[index];
                      const auto *type = parameter.type;
                      if constexpr (std::same_as<Execution, ::hg::details::CompactGraphExecution>) {
                          if (type->is_time_series()) {
                              type = &static_cast<const TimeSeriesType &>(*type).target_type();
                          }
                      }
                      parameters.push_back({.name = parameter.name,
                                            .type = type,
                                            .activity = index >= inherited_start ? passive : active,
                                            .validity = optional,
                                            .accepts_absent_scalar = parameter.accepts_absent_scalar,
                                            .dynamic_activity = type->is_time_series(),
                                            .valid_items = parameter.valid_items});
                  }
                  return Signature{prepared.signature.name, std::move(parameters), TS<bool>::type()};
              }()}, identity_{NodeTemplateIdentity::from_value(Identity{*prepared.structure})} {}

        const Signature &signature() const noexcept { return signature_; }
        NodeTemplateIdentity definition_identity() const { return identity_; }

        compiled_data_type compile(const ResolvedSignature &, allocator &memory) const {
            if constexpr (std::same_as<Execution, ::hg::details::NestedGraphExecution>) {
                return wiring_.compile(memory);
            } else {
                return wiring_;
            }
        }

        static void start(Invocation invocation)
            requires requires(Execution &execution, const compiled_data_type &compiled, EvaluationContext &context) {
                execution.start(compiled, context);
            }
        {
            invocation.state().start(invocation.compiled_data(), invocation.context());
        }

        static bool evaluate(Invocation invocation) {
            auto output = invocation.template output<TS<bool>>();
            if (output.valid() && output.value()) {
                return true;
            }
            auto &execution = invocation.state();
            if (!execution.evaluate(invocation.compiled_data(), invocation)) {
                return false;
            }
            const auto result = execution.result(invocation.compiled_data(), invocation);
            if (!result || !result->valid()) {
                output.invalidate();
                return true;
            }
            if (!result->modified() && output.valid()) {
                return true;
            }

            const auto condition = In<TS<bool>>{*result};
            output.copy(condition);
            if (*condition) {
                execution.stop(invocation.context());
                for (const auto input : invocation.inputs()) {
                    invocation.template input<In<TS_T, dynamic_activity>>(input.parameter_index()).make_passive();
                }
            }
            return true;
        }

        static void cancel_evaluation(Invocation invocation) noexcept
            requires requires(Execution &execution, EvaluationContext &context) { execution.cancel_evaluation(context); }
        {
            invocation.state().cancel_evaluation(invocation.context());
        }

        static void stop(Invocation invocation) noexcept { invocation.state().stop(invocation.context()); }

        static void destroy_state(Invocation invocation) noexcept {
            invocation.state().destroy(invocation.compiled_data(), invocation.context());
        }

      private:
        struct Identity {
            ::hg::details::GraphWiringStructure graph;

            std::size_t hash() const { return graph.hash(); }
            bool cacheable() const { return graph.cacheable(); }
            bool operator==(const Identity &) const = default;
        };

        std::conditional_t<std::same_as<Execution, ::hg::details::NestedGraphExecution>,
                           ::hg::details::NestedGraphWiring, ::hg::details::CompactNestedGraphWiring> wiring_;
        Signature signature_;
        NodeTemplateIdentity identity_;
    };

    template <template <typename, auto...> typename Field>
    using PREDICATE_ARGS = BundleSchemaVariableDeclaration<"PREDICATE_ARGS", Field>;

    template <template <typename, auto...> typename Field>
    using PREDICATE_KWARGS = BundleSchemaVariableDeclaration<"PREDICATE_KWARGS", Field>;

    overload<until_true> until_true_graph{graph(
        {"condition"_n, "args"_n, "kwargs"_n},
        [](GRAPH_T condition, wp<TSB<PREDICATE_ARGS>, var_args, optional> positional,
           wp<TSB<PREDICATE_KWARGS>, var_kwargs, optional> named) -> wp<TS<bool>> {
            auto supplied = std::vector<WiringArgument>{};
            ::hg::details::append_wiring_arguments(supplied, args(positional));
            ::hg::details::append_wiring_arguments(supplied, kwargs(named));
            auto prepared = condition.graph_argument().prepare(supplied);
            const auto node_template = [&] {
                if (prepared.compact) {
                    using Definition = UntilTrueNodeDefinition<::hg::details::CompactGraphExecution>;
                    return NodeTemplate{node(Definition{prepared})};
                }
                using Definition = UntilTrueNodeDefinition<::hg::details::NestedGraphExecution>;
                return NodeTemplate{node(Definition{prepared})};
            }();
            auto &outer = WiringContext::current().wiring();
            const auto call = outer.invoke_node(node_template, prepared.arguments);
            outer.register_nested_service_consumers(*prepared.wiring.wiring, call.identity);
            return wp<TS<bool>>{*call.output};
        })};

    struct until_true_impl {
        In<TS<bool>, dynamic_activity> condition;
        Out<TS<bool>> output;

        void evaluate() const {
            const auto stop = condition.value();
            output.set(stop);
            if (stop) {
                condition.make_passive();
            }
        }

        void on_invalidation() const {
            if (!output.valid() || !output.value()) {
                output.invalidate();
            }
        }
    };

    overload<until_true, until_true_impl> until_true_impl;

    struct freeze_impl {
        In<TS<bool>, dynamic_activity> condition;
        In<TS_T, dynamic_activity> value;
        Out<OUT> output;
        State<bool> frozen;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &condition_type = type_cast<TimeSeriesType>(arguments.resolved_type("condition"));
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto limit = weakest(weakest(*condition_type.guarantee().value(), *value_type.guarantee().value()),
                                       TimeSeriesGuarantee::final);
            return &value_type.dereferenced_type().with_guarantee_limit(limit);
        }

        void evaluate() const {
            if (*frozen) {
                return;
            }

            if (condition.value()) {
                output.copy(value);
                *frozen = true;
                condition.make_passive();
                value.make_passive();
                return;
            }

            if (!output.valid() || condition.became_valid()) {
                output.copy(value);
                return;
            }

            output.copy_tick(value);
        }

        void on_invalidation() const {
            if (!*frozen) {
                output.invalidate();
            }
        }
    };

    overload<freeze, freeze_impl> freeze_impl;

    overload<freeze> freeze_graph{graph(
        {"condition"_n, "value"_n},
        [](GRAPH_T condition, wp<TS_T> value) -> wp<TS_T> {
            return freeze(until_true(condition, value), value);
        })};

    struct take_impl {
        In<TS_T, optional, dynamic_activity> value;
        Scalar<i64> n;
        State<i64> remaining;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto count = scalar_cast<i64>(*arguments.scalar("n")).value();
            return count == 0 ? &value_type.with_guarantee_limit(TimeSeriesGuarantee::final) : &value_type;
        }

        static RequirementResult require(const WiringArguments &arguments) {
            const auto count = scalar_cast<i64>(*arguments.scalar("n")).value();
            return count < 0 ? reject("n must be nonnegative") : accept;
        }

        void start() const {
            *remaining = n.value();
            if (*remaining == 0) {
                value.make_passive();
            }
        }

        void evaluate() const {
            if (*remaining == 0) {
                return;
            }

            if (!value.valid()) {
                output.copy(value);
                return;
            }

            output.copy_tick(value);

            if (--*remaining == 0) {
                value.make_passive();
            }
        }
    };

    overload<take, take_impl> take_impl;

    struct take_duration_impl {
        In<TS_T, optional, dynamic_activity> value;
        Scalar<timedelta_t> n;
        State<std::optional<EvaluationTime>> started_at;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto duration = scalar_cast<timedelta_t>(*arguments.scalar("n")).value();
            return duration == timedelta_t{} ? &value_type.with_guarantee_limit(TimeSeriesGuarantee::final)
                                             : &value_type;
        }

        static RequirementResult require(const WiringArguments &arguments) {
            const auto duration = scalar_cast<timedelta_t>(*arguments.scalar("n")).value();
            return duration < timedelta_t{} ? reject("duration must be nonnegative") : accept;
        }

        void start() const {
            if (n.value() == timedelta_t{}) {
                value.make_passive();
            }
        }

        void evaluate() const {
            const auto now = value.last_updated();
            if (value.valid() && !*started_at) {
                *started_at = now;
            }
            if (*started_at && now - **started_at >= n.value()) {
                value.make_passive();
                return;
            }

            output.copy_tick(value);
        }
    };

    overload<take, take_duration_impl> take_duration;

    struct drop_impl {
        In<TS_T, optional> value;
        Scalar<i64> n;
        State<i64> remaining;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto limit = weakest(*value_type.guarantee().value(), TimeSeriesGuarantee::final);
            return &value_type.with_guarantee_limit(limit);
        }

        static RequirementResult require(const WiringArguments &arguments) {
            const auto count = scalar_cast<i64>(*arguments.scalar("n")).value();
            return count < 0 ? reject("n must be nonnegative") : accept;
        }

        void start() const { *remaining = n.value(); }

        void evaluate() const {
            if (!value.valid()) {
                output.copy(value);
                return;
            }
            if (*remaining > 0) {
                --*remaining;
                return;
            }
            if (!output.valid()) {
                output.copy(value);
                return;
            }

            output.copy_tick(value);
        }
    };

    overload<drop, drop_impl> drop_impl;

    struct drop_duration_impl {
        In<TS_T, optional> value;
        Scalar<timedelta_t> n;
        State<std::optional<EvaluationTime>> started_at;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto limit = weakest(*value_type.guarantee().value(), TimeSeriesGuarantee::final);
            return &value_type.with_guarantee_limit(limit);
        }

        void evaluate() const {
            const auto now = value.last_updated();
            if (value.valid() && !*started_at) {
                *started_at = now;
            }
            if (!*started_at || now - **started_at < n.value()) {
                return;
            }

            if (!value.valid() || !output.valid()) {
                output.copy(value);
                return;
            }

            output.copy_tick(value);
        }
    };

    overload<drop> drop_duration{graph(
        {"value"_n, "n"_n},
        require = [](const WiringArguments &arguments) {
            const auto duration = scalar_cast<timedelta_t>(*arguments.scalar("n")).value();
            return duration < timedelta_t{} ? reject("duration must be nonnegative") : accept;
        },
        [](wp<TS_T> value, timedelta_t n) -> wp<OUT> {
            if (n == timedelta_t{}) {
                return wp<OUT>{value};
            }

            static const auto drop = node<drop_duration_impl>();
            return wp<OUT>{drop(value, n)};
        })};

    struct step_impl {
        In<TS_T, optional> value;
        Scalar<i64> n;
        State<i64> until_next;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto limit = weakest(*value_type.guarantee().value(), TimeSeriesGuarantee::final);
            return &value_type.with_guarantee_limit(limit);
        }

        static RequirementResult require(const WiringArguments &arguments) {
            const auto count = scalar_cast<i64>(*arguments.scalar("n")).value();
            return count < 1 ? reject("n must be positive") : accept;
        }

        void evaluate() const {
            if (!value.valid()) {
                output.copy(value);
                return;
            }

            if (*until_next > 0) {
                --*until_next;
                return;
            }

            output.copy(value);
            *until_next = n.value() - 1;
        }
    };

    overload<step, step_impl> step_impl;

    template <typename BOUND> struct slice_graph {
        wp<TS_T> value;
        BOUND start;
        BOUND stop;
        i64 step;

        wp<OUT> wire() const {
            if (step <= 0) {
                throw WiringError{"slice step must be positive"};
            }
            if (start < BOUND{} || stop < BOUND{}) {
                throw WiringError{"slice bounds must be nonnegative"};
            }
            if (stop < start) {
                throw WiringError{"slice stop must not be before start"};
            }

            auto selected = operators::take(value, stop);
            selected = operators::drop(selected, start);
            return operators::step(selected, step).template as<OUT>();
        }
    };

    overload<slice_> slice_count{graph<slice_graph<i64>>()};
    overload<slice_> slice_duration{graph<slice_graph<timedelta_t>>()};

    struct if_then_else_impl {
        In<TS<bool>> condition;
        In<REF<TRUE_TS>, optional> true_value;
        In<REF<FALSE_TS>, optional> false_value;
        Out<REF<OUT>> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &true_value = type_cast<TimeSeriesType>(arguments.resolved_type("true_value"));
            const auto &false_value = type_cast<TimeSeriesType>(arguments.resolved_type("false_value"));
            return true_value.target_type().common_type(false_value.target_type());
        }

        void evaluate() const {
            if (*condition) {
                output.copy(true_value);
            } else {
                output.copy(false_value);
            }
        }
    };

    overload<if_then_else, if_then_else_impl> if_then_else_impl;

    struct if_cmp_impl {
        In<TS<i64>> cmp;
        In<REF<LT_TS>, optional> lt;
        In<REF<EQ_TS>, optional> eq;
        In<REF<GT_TS>, optional> gt;
        Out<REF<OUT>> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &less_type = type_cast<TimeSeriesType>(arguments.resolved_type("lt"));
            const auto &equal_type = type_cast<TimeSeriesType>(arguments.resolved_type("eq"));
            const auto &greater_type = type_cast<TimeSeriesType>(arguments.resolved_type("gt"));
            const auto *common_type = less_type.target_type().common_type(equal_type.target_type());
            return common_type == nullptr ? nullptr : common_type->common_type(greater_type.target_type());
        }

        void evaluate() const {
            if (cmp.value() < operators::CmpResult::EQ) {
                output.copy(lt);
            } else if (cmp.value() == operators::CmpResult::EQ) {
                output.copy(eq);
            } else {
                output.copy(gt);
            }
        }
    };

    overload<if_cmp, if_cmp_impl> if_cmp_impl;

    // Stateful operators.
    struct lag_one_impl {
        In<TS<SCALAR>, optional> value;
        State<SCALAR> previous;
        State<bool> previous_valid;
        Out<TS<SCALAR>> output;

        void evaluate() const {
            if (*previous_valid) {
                output.set_value(previous.value());
            } else {
                output.invalidate();
            }

            if (!value.valid()) {
                previous.reset();
                *previous_valid = false;
                return;
            }

            // A failed copy must not mark an older snapshot as the current event's value.
            *previous_valid = false;
            previous.set(value.value_view());
            *previous_valid = true;
        }
    };

    struct lag_buffered_impl {
        struct retained_ticks {
            retained_ticks(util::buffer buffer, allocator memory, const TimeSeriesType &type)
                : writer{buffer, memory}, reader{std::move(buffer), type} {}

            TimeSeriesTickWriter writer;
            TimeSeriesTickReader reader;
        };

        In<TS_T, optional> value;
        Scalar<i64> n;
        State<retained_ticks *> retained;
        State<i64> pending_count;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            return &value_type.dereferenced_type().with_guarantee_limit(TimeSeriesGuarantee::ordinary);
        }

        void evaluate(EvaluationContext *context) const {
            const auto now = context->evaluation_time();
            if (*retained == nullptr) {
                auto memory = context->runtime_graph().allocation();
                auto buffer = util::buffer::chain(256, memory);
                *retained = memory.new_object<retained_ticks>(std::move(buffer), memory, output.runtime_type().type());
            }

            auto &ticks = **retained;
            if (!ticks.writer.write(value, now)) {
                return;
            }
            if (*pending_count < n.value()) {
                ++*pending_count;
                return;
            }

            ticks.reader.replay(output);
        }

        void stop(EvaluationContext *context) const noexcept { release(*context); }
        void finalize(EvaluationContext *context) const noexcept { release(*context); }

      private:
        void release(EvaluationContext &context) const noexcept {
            if (*retained == nullptr) {
                return;
            }
            auto memory = context.runtime_graph().allocation();
            memory.delete_object(*retained);
            *retained = nullptr;
            *pending_count = 0;
        }
    };

    overload<lag> lag_impl{graph(
        {"value"_n, "n"_n},
        require = [](const WiringArguments &arguments) {
            const auto count = scalar_cast<i64>(*arguments.scalar("n")).value();
            return count < 0 ? reject("n must be nonnegative") : accept;
        },
        [](wp<TS<SCALAR>> value, i64 n) -> wp<OUT> {
            if (n == 0) {
                return value.template as<OUT>();
            }
            if (n == 1) {
                static const auto lag_one = node<lag_one_impl>();
                return lag_one(value).template as<OUT>();
            }

            static const auto lag_buffered = node<lag_buffered_impl>();
            return lag_buffered(value, n).template as<OUT>();
        })};

    overload<lag> lag_collections{graph(
        {"value"_n, "n"_n},
        require = [](const WiringArguments &arguments) {
            const auto count = scalar_cast<i64>(*arguments.scalar("n")).value();
            return count < 0 ? reject("n must be nonnegative") : accept;
        },
        [](wp<TS_T> value, i64 n) -> wp<OUT> {
            if (n == 0) {
                return value.template as<OUT>();
            }

            static const auto lag_buffered = node<lag_buffered_impl>();
            return lag_buffered(value, n).template as<OUT>();
        })};

    overload<lag> lag_duration{graph([](wp<TS_T> value, timedelta_t n) -> wp<OUT> {
        return operators::delay(value, n).template as<OUT>();
    })};

    overload<lag> lag_series_duration{graph([](wp<TS_T> value, wp<TS<timedelta_t>> n) -> wp<OUT> {
        return operators::delay(value, n).template as<OUT>();
    })};
};

} // namespace

void register_stream_operators() {
    register_overloads<stream_overloads>();
}

} // namespace hg::operators::details
