#include <hg/browser/graph_host.hpp>
#include <hg/browser/browser_values.hpp>
#include <hg/browser/browser_types.hpp>

#include "cycle_outputs_lifetime.hpp"
#include "port_nodes.hpp"

#include <hg/details/evaluation_scratch.hpp>
#include <hg/evaluation_context.hpp>
#include <hg/global_state.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/queue.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/time_series/time_series_state.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/time_series/tss/tss_runtime_type.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/wall_clock.hpp>

#include <algorithm>
#include <deque>
#include <limits>
#include <memory_resource>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace hg::browser {

namespace {

const TimeSeriesType &batch_input_type(const TimeSeriesType &type) {
    if (const auto *value = type_cast<TimeSeriesValueType>(&type)) {
        const auto *list = type_cast<ListScalarType>(&value->value_type());
        if (list == nullptr) {
            throw std::invalid_argument{"browser batch queue leaves require scalar lists"};
        }
        return time_series_value_type(list->item_type(), *type.guarantee().value());
    }

    if (const auto *list = type_cast<TimeSeriesListType>(&type)) {
        if (list->item_count() == std::dynamic_extent) {
            throw std::invalid_argument{"browser batch queues require fixed-size TSL"};
        }
        return time_series_list_type(batch_input_type(list->item_type()), list->item_count(),
                                     *type.guarantee().value());
    }

    if (const auto *bundle = type_cast<TimeSeriesBundleType>(&type)) {
        auto fields = std::vector<SchemaField>{};
        fields.reserve(bundle->item_count());
        const auto &schema = bundle->schema();
        for (auto index = std::size_t{}; index != bundle->item_count(); ++index) {
            const auto &field = schema.field(index);
            fields.push_back({bundle->item_name(index), &batch_input_type(bundle->item_type(index)), field.optional});
        }
        return TimeSeriesBundleType::from_fields(fields, *type.guarantee().value());
    }

    if (const auto *dictionary = type_cast<TimeSeriesDictionaryType>(&type)) {
        return time_series_dictionary_type(dictionary->key_type(), batch_input_type(dictionary->value_type()),
                                           *type.guarantee().value());
    }

    throw std::invalid_argument{"browser batch queue type has no scalar list leaves"};
}

literal::TimeSeriesLiteral construct_series_literal(BrowserTypes &types, const TimeSeriesRuntimeType &runtime_type,
                                                    const BrowserPreparedValue &value, BrowserLiteralBuilder &builder,
                                                    BrowserValues &values, allocator &memory) {
    if (value.kind == BrowserPreparedValue::Kind::null_value) {
        return literal::TimeSeriesLiteral(literal::INVALID);
    }
    const auto &type = runtime_type.type();
    if (type_cast<TimeSeriesValueType>(&type) != nullptr) {
        const auto &scalar_runtime = static_cast<const TimeSeriesValueRuntimeType &>(runtime_type).scalar_runtime_type();
        return types.construct_literal(scalar_runtime, value, builder, values, memory);
    }

    if (const auto *list = type_cast<TimeSeriesListType>(&type)) {
        if (value.kind != BrowserPreparedValue::Kind::time_series_list) {
            throw std::invalid_argument{"browser TSL value must contain indexed changes"};
        }
        auto entries = std::vector<literal::TimeSeriesLiteral>{};
        const auto &prepared_entries = std::get<BrowserPreparedValueEntries>(value.payload);
        entries.reserve(prepared_entries.size());
        for (const auto &entry : prepared_entries) {
            if (entry.operation != BrowserPreparedValueEntry::Operation::tick || entry.index >= list->item_count()) {
                throw std::invalid_argument{"browser TSL entry has an invalid index or operation"};
            }
            auto index_value = ScalarValue<i64>{static_cast<i64>(entry.index), memory};
            const auto index = builder.scalar(ScalarValue<>{std::move(index_value)});
            auto child = construct_series_literal(types, runtime_type.item_runtime_type(entry.index), entry.value,
                                                  builder, values, memory);
            entries.push_back(builder.sequence({index, child}));
        }
        return builder.sequence(std::move(entries));
    }

    if (const auto *bundle = type_cast<TimeSeriesBundleType>(&type)) {
        if (value.kind != BrowserPreparedValue::Kind::time_series_bundle) {
            throw std::invalid_argument{"browser TSB value must contain field changes"};
        }
        auto entries = std::vector<literal::TimeSeriesLiteral>{};
        const auto &prepared_entries = std::get<BrowserPreparedValueEntries>(value.payload);
        entries.reserve(prepared_entries.size());
        for (const auto &entry : prepared_entries) {
            if (entry.operation != BrowserPreparedValueEntry::Operation::tick || entry.index >= bundle->item_count()) {
                throw std::invalid_argument{"browser TSB entry has an invalid field or operation"};
            }
            auto name_value = ScalarValue<util::symbol>{bundle->item_name(entry.index), memory};
            const auto name = builder.scalar(ScalarValue<>{std::move(name_value)});
            auto child = construct_series_literal(types, runtime_type.item_runtime_type(entry.index), entry.value,
                                                  builder, values, memory);
            entries.push_back(builder.sequence({name, child}));
        }
        return builder.sequence(std::move(entries));
    }

    if (type_cast<TimeSeriesSetType>(&type) != nullptr) {
        if (value.kind != BrowserPreparedValue::Kind::time_series_set) {
            throw std::invalid_argument{"browser TSS value must contain add and remove keys"};
        }
        const auto &set = static_cast<const details::TimeSeriesSetRuntimeType &>(runtime_type);
        auto entries = std::vector<literal::TimeSeriesLiteral>{};
        const auto &prepared_entries = std::get<BrowserPreparedValueEntries>(value.payload);
        entries.reserve(prepared_entries.size());
        for (const auto &entry : prepared_entries) {
            if (entry.operation != BrowserPreparedValueEntry::Operation::add &&
                entry.operation != BrowserPreparedValueEntry::Operation::remove) {
                throw std::invalid_argument{"browser TSS entries must add or remove keys"};
            }
            auto key = types.construct_literal(set.key_runtime_type(), entry.key, builder, values, memory);
            entries.push_back(entry.operation == BrowserPreparedValueEntry::Operation::remove
                                  ? builder.removed(key)
                                  : key);
        }
        return builder.sequence(std::move(entries));
    }

    if (type_cast<TimeSeriesDictionaryType>(&type) != nullptr) {
        if (value.kind != BrowserPreparedValue::Kind::time_series_dictionary) {
            throw std::invalid_argument{"browser TSD value must contain add, update, and remove entries"};
        }
        const auto &dictionary = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(runtime_type);
        auto entries = std::vector<literal::TimeSeriesLiteral>{};
        const auto &prepared_entries = std::get<BrowserPreparedValueEntries>(value.payload);
        entries.reserve(prepared_entries.size());
        for (const auto &entry : prepared_entries) {
            if (entry.operation != BrowserPreparedValueEntry::Operation::add &&
                entry.operation != BrowserPreparedValueEntry::Operation::tick &&
                entry.operation != BrowserPreparedValueEntry::Operation::remove) {
                throw std::invalid_argument{"browser TSD entry has an invalid operation"};
            }
            auto key = types.construct_literal(dictionary.key_runtime_type(), entry.key, builder, values, memory);
            auto item = entry.operation == BrowserPreparedValueEntry::Operation::remove
                            ? literal::TimeSeriesLiteral(literal::REMOVE)
                            : construct_series_literal(types, dictionary.item_runtime_type(), entry.value, builder,
                                                       values, memory);
            entries.push_back(builder.sequence({key, item}));
        }
        return builder.sequence(std::move(entries));
    }

    if (type_cast<TimeSeriesReferenceType>(&type) != nullptr) {
        throw std::invalid_argument{"browser queues do not support reference time series"};
    }

    const auto plan = types.resolve(runtime_type, BrowserTimeSeriesOperation::construct);
    const auto &descriptor = types.describe(type);
    if (plan == nullptr || descriptor.codec_id.empty() || plan->codec_id != descriptor.codec_id ||
        plan->encoding_version != descriptor.encoding_version) {
        throw std::invalid_argument{"browser queue provider codec does not match its type descriptor"};
    }
    return plan->construct(type, value, builder, values, memory);
}

} // namespace

class GraphHost::Implementation {
  public:
    Implementation(std::shared_ptr<const CompiledGraph> graph,
                   std::vector<std::shared_ptr<const AdaptorDescription>> descriptions, BrowserLimits limits) {
        if (graph == nullptr) {
            throw std::invalid_argument{"browser graph host requires a compiled graph"};
        }
        lifetime_ = std::make_shared<internal::CycleOutputsLifetime>();
        lifetime_->graph = std::move(graph);
        lifetime_->adaptors = std::move(descriptions);
        lifetime_->limits = limits;
        types_ = std::make_shared<BrowserTypes>();
        lifetime_->types = types_;
        auto upstream_memory = std::make_shared<std::pmr::synchronized_pool_resource>();
        lifetime_->memory = std::make_shared<BrowserAllocationResource>(
            std::move(upstream_memory), limits.max_retained_capacity);
        values_ = std::make_shared<BrowserValues>(lifetime_, lifetime_->memory, limits.max_values);
        lifetime_->values = values_;
        global_state_ = std::make_unique<GlobalState>(allocator{*lifetime_->memory});
        validate_descriptions();
    }

    ~Implementation() { dispose(); }

    void start(EvaluationTime start_time) {
        if (disposed_ || runtime_graph_ != nullptr) {
            throw std::logic_error{"browser graph host has already started or been disposed"};
        }
        if (!TimeSeriesState::can_represent(start_time)) {
            throw std::invalid_argument{"browser graph start time cannot be represented by a time series"};
        }

        auto memory = allocator{*lifetime_->memory};
        global_state_->write([&](GlobalState::WriteAccess &state) {
            for (const auto &[key, adaptor] : adaptors_) {
                state.set(internal::global_state_key(adaptor->description().key()),
                          ScalarValue<Opaque<std::shared_ptr<Adaptor>>>{adaptor, memory});
            }
        });
        runtime_graph_ = std::make_unique<RuntimeGraph>(*lifetime_->graph, memory, *global_state_);
        scratch_ = std::make_unique<hg::details::EvaluationScratch>(memory.memory_resource());
        global_context_.emplace(runtime_graph_->make_global_evaluation_context(
            *global_state_, *scratch_, SystemWallClock::instance()));

        running_ = true;
        try {
            auto context = EvaluationContext{*global_context_, start_time, *runtime_graph_};
            runtime_graph_->start(context);
            lifetime_->capacity_baseline.store(lifetime_->memory->allocated_capacity(), std::memory_order_relaxed);
            evaluate_cycle(start_time);
        } catch (...) {
            fail_run();
            throw;
        }
    }

    EvaluationResult evaluate(EvaluationTime now, std::size_t cycle_budget) {
        if (!running_ || disposed_) {
            throw std::logic_error{"browser graph host is not running"};
        }

        auto result = EvaluationResult{};
        while (result.cycles < cycle_budget) {
            if (lifetime_->output_pressure_reached()) {
                result.output_pressure = true;
                break;
            }
            const auto cycle_time = next_ready_cycle(now);
            if (!cycle_time) {
                break;
            }
            try {
                evaluate_cycle(*cycle_time);
            } catch (...) {
                fail_run();
                throw;
            }
            ++result.cycles;
        }

        result.outputs = drain_outputs();
        result.output_pressure = result.output_pressure || lifetime_->output_pressure_reached();
        if (!result.output_pressure) {
            result.next_deadline = next_deadline(now);
        }
        return result;
    }

    std::vector<std::shared_ptr<CycleOutputs>> drain_outputs() {
        auto result = std::vector<std::shared_ptr<CycleOutputs>>{};
        result.reserve(ready_outputs_.size());
        while (!ready_outputs_.empty()) {
            result.push_back(std::move(ready_outputs_.front()));
            ready_outputs_.pop_front();
        }
        return result;
    }

    std::vector<BrowserPortDescription> ports() {
        auto result = std::vector<BrowserPortDescription>{};
        if (disposed_) {
            return result;
        }
        for (const auto &description : lifetime_->adaptors) {
            for (const auto &port : description->ports()) {
                result.push_back({std::string{description->key().text()}, port.id, port.slot, port.name,
                                  port.direction, port.mode,
                                  port.direction == PortDirection::queue
                                      ? types_->describe(queue_ports_.at(port.id).input_runtime_type->type()).id
                                      : types_->describe(*port.type).id});
            }
        }
        return result;
    }

    std::vector<BrowserAdaptorInfo> adaptors() const {
        auto result = std::vector<BrowserAdaptorInfo>{};
        if (lifetime_ == nullptr) {
            return result;
        }
        result.reserve(lifetime_->adaptors.size());
        for (const auto &description : lifetime_->adaptors) {
            result.push_back({std::string{description->key().text()}, std::string{description->contract().text()},
                              description->config()});
        }
        return result;
    }

    bool write(std::uint32_t port_id, const literal::TimeSeriesLiteral &value) {
        if (!running_ || disposed_) {
            return false;
        }
        const auto found = queue_ports_.find(port_id);
        if (found == queue_ports_.end()) {
            throw std::out_of_range{"browser queue port ID was not declared"};
        }
        return found->second.adaptor->write(port_id, value);
    }

    bool queue_is_open(std::uint32_t port_id) const noexcept {
        if (!running_ || disposed_) {
            return false;
        }
        const auto found = queue_ports_.find(port_id);
        return found != queue_ports_.end() && found->second.adaptor->is_open(port_id);
    }

    bool write(std::uint32_t port_id, const BrowserPreparedValue &value) {
        if (!running_ || disposed_) {
            return false;
        }
        const auto found = queue_ports_.find(port_id);
        if (found == queue_ports_.end()) {
            throw std::out_of_range{"browser queue port ID was not declared"};
        }
        if (!found->second.adaptor->is_open(port_id)) {
            return false;
        }
        auto memory = allocator{*lifetime_->memory};
        auto builder = BrowserLiteralBuilder{};
        const auto value_literal = construct_series_literal(*types_, *found->second.input_runtime_type, value, builder,
                                                            *values_, memory);
        return found->second.adaptor->write(port_id, value_literal);
    }

    void stop() noexcept {
        if (runtime_graph_ == nullptr) {
            return;
        }
        fail_run();
    }

    void fail_run() noexcept {
        runtime_graph_->close_queue();
        for (auto &[key, adaptor] : adaptors_) {
            adaptor->end_cycle();
        }
        if (running_) {
            auto context = EvaluationContext{*global_context_, runtime_graph_->evaluation_time(), *runtime_graph_};
            runtime_graph_->stop(context);
        }
        running_ = false;
    }

    void dispose() noexcept {
        if (disposed_) {
            return;
        }
        stop();
        runtime_graph_.reset();
        global_context_.reset();
        scratch_.reset();
        global_state_.reset();
        adaptors_.clear();
        queue_ports_.clear();
        ready_outputs_.clear();
        values_.reset();
        lifetime_.reset();
        disposed_ = true;
    }

    bool running() const noexcept { return running_; }
    std::shared_ptr<BrowserValues> values() const noexcept { return values_; }
    BrowserTypes &types() noexcept { return *types_; }

  private:
    struct QueuePortBinding {
        Adaptor *adaptor;
        const TimeSeriesRuntimeType *input_runtime_type;
    };

    void validate_descriptions() {
        auto port_ids = std::unordered_set<std::uint32_t>{};
        for (const auto &description : lifetime_->adaptors) {
            if (description == nullptr) {
                throw std::invalid_argument{"browser graph host received a null adaptor description"};
            }
            const auto key = std::string{description->key().text()};
            if (key.empty() || description->contract().text().empty()) {
                throw std::invalid_argument{"browser adaptor key and contract must not be empty"};
            }
            auto adaptor = std::make_shared<Adaptor>(description);
            auto *adaptor_pointer = adaptor.get();
            if (!adaptors_.emplace(key, std::move(adaptor)).second) {
                throw std::invalid_argument{"browser adaptor key is duplicated"};
            }
            auto slots = std::unordered_set<std::uint32_t>{};
            for (const auto &port : description->ports()) {
                if (port.id == std::numeric_limits<std::uint32_t>::max() || port.type == nullptr ||
                    !slots.insert(port.slot).second || !port_ids.insert(port.id).second) {
                    throw std::invalid_argument{"browser adaptor port IDs, slots, and types must be unique and valid"};
                }
                if (port.direction == PortDirection::queue) {
                    const auto &runtime_type = resolve_default_time_series_runtime_type(*port.type);
                    details::validate_queue_output_type(runtime_type, port.mode);
                    types_->validate_queue(runtime_type, port.mode);
                    const auto &input_type = port.mode == QueueMode::batch ? batch_input_type(*port.type) : *port.type;
                    const auto &input_runtime_type = resolve_default_time_series_runtime_type(input_type);
                    queue_ports_.emplace(port.id,
                                         QueuePortBinding{adaptor_pointer, &input_runtime_type});
                } else {
                    const auto &runtime_type = resolve_default_time_series_runtime_type(*port.type);
                    types_->validate_sink(runtime_type);
                }
            }
        }
    }

    std::optional<EvaluationTime> next_ready_cycle(EvaluationTime now) const {
        auto scheduled = runtime_graph_->next_scheduled_time();
        if (scheduled && *scheduled > now) {
            scheduled.reset();
        }
        const auto wall_time = runtime_graph_->next_wall_clock_time();
        const auto wall_ready = wall_time && *wall_time <= now;
        const auto external_ready = runtime_graph_->has_committed_queue_messages() || wall_ready;

        auto external_time = std::optional<EvaluationTime>{};
        if (external_ready) {
            const auto next_time = runtime_graph_->evaluation_time() + EvaluationTime::duration{1};
            external_time = std::max(now, next_time);
        }

        if (external_time && *external_time > now) {
            external_time.reset();
        }
        if (!scheduled) {
            return external_time;
        }
        if (!external_time || *scheduled <= *external_time) {
            return scheduled;
        }
        return external_time;
    }

    std::optional<EvaluationTime> next_deadline(EvaluationTime now) const {
        auto result = runtime_graph_->next_scheduled_time();
        if (const auto wall_time = runtime_graph_->next_wall_clock_time(); wall_time && (!result || *wall_time < *result)) {
            result = wall_time;
        }
        if (runtime_graph_->has_committed_queue_messages()) {
            const auto next_time = runtime_graph_->evaluation_time() + EvaluationTime::duration{1};
            const auto queue_time = std::max(now, next_time);
            if (!result || queue_time < *result) {
                result = queue_time;
            }
        }
        return result;
    }

    void evaluate_cycle(EvaluationTime time) {
        auto cycle_outputs = std::shared_ptr<CycleOutputs>{new CycleOutputs{lifetime_, time}};
        for (auto &[key, adaptor] : adaptors_) {
            adaptor->begin_cycle(*cycle_outputs);
        }
        auto end_cycle = util::scope_exit{[&]() noexcept {
            for (auto &[key, adaptor] : adaptors_) {
                adaptor->end_cycle();
            }
        }};

        auto context = EvaluationContext{*global_context_, time, *runtime_graph_};
        if (!runtime_graph_->evaluate(context)) {
            throw std::logic_error{"a pending evaluation escaped the browser graph host"};
        }
        cycle_outputs->seal();
        if (!cycle_outputs->empty()) {
            ready_outputs_.push_back(std::move(cycle_outputs));
        }
    }

    std::shared_ptr<internal::CycleOutputsLifetime> lifetime_;
    std::shared_ptr<BrowserValues> values_;
    std::shared_ptr<BrowserTypes> types_;
    std::unique_ptr<GlobalState> global_state_;
    std::unique_ptr<RuntimeGraph> runtime_graph_;
    std::unique_ptr<hg::details::EvaluationScratch> scratch_;
    std::optional<GlobalEvaluationContext> global_context_;
    std::unordered_map<std::string, std::shared_ptr<Adaptor>> adaptors_;
    std::unordered_map<std::uint32_t, QueuePortBinding> queue_ports_;
    std::deque<std::shared_ptr<CycleOutputs>> ready_outputs_;
    bool running_{};
    bool disposed_{};
};

GraphHost::GraphHost(std::shared_ptr<const CompiledGraph> graph,
                     std::vector<std::shared_ptr<const AdaptorDescription>> adaptors, BrowserLimits limits)
    : implementation_{std::make_unique<Implementation>(std::move(graph), std::move(adaptors), limits)} {}

GraphHost::~GraphHost() = default;

void GraphHost::start(EvaluationTime start_time) { implementation_->start(start_time); }

EvaluationResult GraphHost::evaluate(EvaluationTime now, std::size_t cycle_budget) {
    return implementation_->evaluate(now, cycle_budget);
}

std::vector<std::shared_ptr<CycleOutputs>> GraphHost::drain_outputs() { return implementation_->drain_outputs(); }

std::vector<BrowserPortDescription> GraphHost::ports() { return implementation_->ports(); }
std::vector<BrowserAdaptorInfo> GraphHost::adaptors() const { return implementation_->adaptors(); }

bool GraphHost::write(std::uint32_t port_id, const literal::TimeSeriesLiteral &value) {
    return implementation_->write(port_id, value);
}

bool GraphHost::write(std::uint32_t port_id, const BrowserPreparedValue &value) {
    return implementation_->write(port_id, value);
}

void GraphHost::stop() noexcept { implementation_->stop(); }

void GraphHost::dispose() noexcept { implementation_->dispose(); }

bool GraphHost::running() const noexcept { return implementation_->running(); }

std::shared_ptr<BrowserValues> GraphHost::values() const noexcept { return implementation_->values(); }

BrowserTypes &GraphHost::types() noexcept { return implementation_->types(); }

bool GraphHost::queue_is_open(std::uint32_t port_id) const noexcept {
    return implementation_->queue_is_open(port_id);
}

} // namespace hg::browser
