#include "../value/scalar/test_scalar_provider.hpp"
#include "../utils/counting_memory_resource.hpp"
#include "test_shared_literal_sentinel.hpp"

#include <hg/feedback.hpp>
#include <hg/graph.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/literal/sentinel.hpp>
#include <hg/node.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/data.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/literal_operations.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/time_series_tick_comparison.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/time_series/input_data.hpp>
#include <hg/time_series/literal_operations.hpp>
#include <hg/time_series/output_binding.hpp>
#include <hg/time_series/output_state.hpp>
#include <hg/time_series/ref/ref_input_sample.hpp>
#include <hg/time_series/ref/ref_storage.hpp>
#include <hg/time_series/tick_operations.hpp>
#include <hg/time_series/queue_operations.hpp>
#include <hg/time_series/time_series_type_traits.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/time_series/tsb/tsb_runtime_type.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/time_series/tsd/tsd_output.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/time_series/tss/tss_runtime_type.hpp>
#include <hg/type/declaration_variables.hpp>
#include <hg/type/guarantee_variable.hpp>
#include <hg/type/scalar_variable.hpp>
#include <hg/type/signature.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

using namespace hg;

namespace provider {

inline bool *view_invalidation_observer{};
inline int copied_series_count{};
inline int written_tick_count{};
inline int replayed_tick_count{};
inline int discarded_tick_count{};
inline int run_graph_comparison_count{};
inline int reference_sample_factory_calls{};
inline int reference_samples_created{};
inline int reference_samples_destroyed{};

struct ScalarTickState {
    int writes{};
    int reads{};
    int discards{};
    int fail_on_write{};
};

inline ScalarTickState scalar_tick_state;
inline int failed_tsd_write_count{};
inline int payload_write_count{};
inline int wire_tick_discard_count{};
inline bool incompatible_replay_called{};
inline bool throw_before_scalar_read_callback{};
inline bool throw_after_scalar_read_callback{};
inline bool throw_after_bundle_key_read_callback{};
inline int bundle_key_read_count{};
inline int bundle_key_discard_count{};
struct QueueOperationState {
    const hg::TimeSeriesRuntimeType *projected_type{};
    const hg::TimeSeriesRuntimeType *written_type{};
    const hg::TimeSeriesType *discarded_type{};
    int project_calls{};
    int write_calls{};
    int conflict_calls{};
    int apply_calls{};
    int discard_calls{};
    bool last_incoming_valid{};
    bool fail_apply{};
    hg::i64 last_applied_value{};
    hg::i64 last_discarded_value{};
};
inline QueueOperationState queue_operation_state;
struct QueueOwnedOperationState {
    int project_calls{};
    int write_calls{};
    int conflict_calls{};
    int apply_calls{};
    int discard_calls{};
    bool fail_write{};
    bool fail_apply{};
    hg::i64 last_applied_value{};
    hg::i64 last_discarded_value{};
};
inline QueueOwnedOperationState queue_owned_operation_state;

template <template <typename, auto...> typename Field> struct QueueConflictBundle {
    Field<hg::TS<hg::i64>> first;
    Field<hg::TS<test_scalar_provider::value>> later;
};

using QueueConflictSeries = hg::TSB<QueueConflictBundle>;

template <template <typename, auto...> typename Field> struct ProviderValueBundle {
    Field<hg::TS<test_scalar_provider::value>> value;
};

using ProviderValueTimeSeriesBundle = hg::TSB<ProviderValueBundle>;
inline int scalar_literal_semantic_calls{};
inline int scalar_literal_runtime_calls{};
inline const literal::ScalarLiteral *expected_scalar_literal{};
inline bool scalar_literal_address_matches{};
inline int time_series_literal_semantic_calls{};
inline int time_series_literal_runtime_calls{};
inline int time_series_literal_skip_calls{};
inline int time_series_literal_invalid_calls{};
inline int series_runtime_type_calls{};
inline int series_runtime_type_construction_calls{};

inline constexpr auto write_tick = [](const auto &input, auto &writer, hg::allocator &) {
    ++written_tick_count;
    const auto value = input.value();
    writer.write_integer(value);
};

template <typename Item>
struct Number {};

class NumberType final : public hg::ScalarType {
  public:
    explicit NumberType(const hg::ScalarType &item) : item_{&item} {}

    const hg::ScalarType &item_type() const noexcept { return *item_; }
    bool is_resolved() const noexcept override { return item_->is_resolved(); }
    const hg::Type &resolve(const hg::TypeMap &type_map) const override;

  protected:
    bool do_match(const hg::Type &supplied, hg::TypeMap &type_map) const override;

  private:
    const hg::ScalarType *item_;
};

const NumberType &number_type(const hg::ScalarType &item) {
    static auto types = hg::util::static_storage<std::map<const hg::ScalarType *, const NumberType *>>{};
    auto &canonical_types = types.get();
    const auto [entry, inserted] = canonical_types.try_emplace(&item, nullptr);
    if (inserted) {
        try {
            entry->second = &hg::TypeRegistry::instance().register_owned(std::make_unique<NumberType>(item));
        } catch (...) {
            canonical_types.erase(entry);
            throw;
        }
    }
    return *entry->second;
}

const hg::Type &NumberType::resolve(const hg::TypeMap &type_map) const {
    const auto *item = hg::type_cast<hg::ScalarType>(&item_type().resolve(type_map));
    if (item == nullptr) {
        throw hg::TypeResolutionError{hg::TypeResolutionErrorCode::invalid_type_map, hg::util::symbol{"Number"},
                                      "number item type did not resolve to a scalar type"};
    }
    return number_type(*item);
}

bool NumberType::do_match(const hg::Type &supplied, hg::TypeMap &type_map) const {
    const auto *number = dynamic_cast<const NumberType *>(&supplied);
    if (number == nullptr || !number->is_resolved()) {
        return false;
    }

    return item_type().match(number->item_type(), type_map);
}

template <typename Item, auto... Properties>
struct Series : hg::TimeSeriesDeclaration<Series<Item, Properties...>, Properties...> {};

template <template <typename, auto...> typename Field> struct SampleBundle {
    Field<Series<hg::i64>> value;
};

template <template <typename, auto...> typename Field> struct QueueProviderBundle {
    Field<Series<hg::i64>> value;
};

template <template <typename, auto...> typename Field> struct QueueOwnedProviderPairBundle {
    Field<Series<Number<bool>>> first;
    Field<Series<Number<bool>>> second;
};

using OwnedPayloadSeries = Series<Number<bool>>;
using TsdFailureSeries = Series<Number<hg::byte>>;
using FailBeforePayloadSeries = Series<Number<double>>;
using UnreadPayloadSeries = Series<Number<hg::symbol>>;
using ThrowingReplaySeries = Series<Number<hg::string>>;
using WireWriteFailureSeries = Series<Number<bool>, hg::TimeSeriesGuarantee::final>;
using WireReplayFailureSeries = Series<Number<hg::string>, hg::TimeSeriesGuarantee::final>;
using ReplayRegistrationSeries = Series<Number<hg::date_time_t>>;
using IncompatibleReplaySeries = Series<Number<hg::i64>>;
using WriteRegistrationSeries = Series<Number<hg::i64>, hg::TimeSeriesGuarantee::final>;
using RuntimeReplaySeries = Series<Number<hg::timedelta_t>, hg::TimeSeriesGuarantee::deduplicated>;
using RuntimeOutputSeries = Series<Number<hg::date_time_t>, hg::TimeSeriesGuarantee::deduplicated>;
using FeedbackSeries = Series<Number<hg::i64>, hg::TimeSeriesGuarantee::deduplicated>;

enum class OutputFormat { view };
inline constexpr auto view = OutputFormat::view;

class SeriesType final : public hg::TimeSeriesType {
  public:
    SeriesType(const hg::ScalarType &item, hg::GuaranteeParameter guarantee)
        : TimeSeriesType{guarantee}, item_{&item} {}

    const hg::ScalarType &item_type() const noexcept { return *item_; }
    bool is_resolved() const noexcept override { return item_->is_resolved() && guarantee().is_resolved(); }
    const hg::TimeSeriesType &with_guarantee(hg::GuaranteeParameter guarantee) const override;
    const hg::Type &resolve(const hg::TypeMap &type_map) const override;

  protected:
    bool do_match(const hg::Type &supplied, hg::TypeMap &type_map) const override;

  private:
    const hg::ScalarType *item_;
};

const hg::TimeSeriesRuntimeType &series_runtime_type(const hg::TimeSeriesType &type);

struct SeriesTypeKey {
    const hg::ScalarType *item;
    hg::GuaranteeParameter guarantee;

    bool operator==(const SeriesTypeKey &) const = default;
};

struct SeriesTypeKeyHash {
    std::size_t operator()(const SeriesTypeKey &key) const noexcept {
        const auto item = std::hash<const hg::ScalarType *>{}(key.item);
        const auto guarantee = key.guarantee.value()
                                   ? std::hash<int>{}(static_cast<int>(*key.guarantee.value())) ^ std::size_t{1}
                                   : std::hash<const hg::GuaranteeVariable *>{}(key.guarantee.variable()) ^
                                         std::size_t{2};
        return item ^ (guarantee << 1);
    }
};

const SeriesType &series_type(const hg::ScalarType &item, hg::GuaranteeParameter guarantee) {
    return hg::TypeRegistry::instance().get_or_create<SeriesType, SeriesTypeKeyHash>(
        SeriesTypeKey{&item, guarantee}, [&] {
            auto type = std::make_unique<SeriesType>(item, guarantee);
            type->set_default_runtime_type_factory(&series_runtime_type);
            return type;
        });
}

const hg::TimeSeriesType &SeriesType::with_guarantee(hg::GuaranteeParameter guarantee) const {
    return series_type(item_type(), guarantee);
}

const hg::Type &SeriesType::resolve(const hg::TypeMap &type_map) const {
    const auto *item = hg::type_cast<hg::ScalarType>(&item_type().resolve(type_map));
    if (item == nullptr) {
        throw hg::TypeResolutionError{hg::TypeResolutionErrorCode::invalid_type_map, hg::util::symbol{"Series"},
                                      "series item type did not resolve to a scalar type"};
    }
    return series_type(*item, guarantee().resolve(type_map));
}

bool SeriesType::do_match(const hg::Type &supplied, hg::TypeMap &type_map) const {
    const auto *series = dynamic_cast<const SeriesType *>(&supplied);
    if (series == nullptr || !series->is_resolved()) {
        return false;
    }

    auto trial = type_map.overlay();
    if (!item_type().match(series->item_type(), trial) ||
        !guarantee().match(*series->guarantee().value(), trial)) {
        return false;
    }
    type_map.apply(std::move(trial));
    return true;
}

class SeriesRuntimeType final : public hg::TimeSeriesRuntimeType {
  public:
    explicit SeriesRuntimeType(const hg::TimeSeriesType &type)
        : TimeSeriesRuntimeType{type, sizeof(hg::i64), alignof(hg::i64), false, false, true} {
        ++series_runtime_type_construction_calls;
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<hg::i64 *>(destination));
    }

    void destroy_value(void *value, hg::allocator &) const noexcept override {
        std::destroy_at(static_cast<hg::i64 *>(value));
    }

    void copy(const hg::TimeSeriesInputData &input, hg::OutputState &output) const override {
        ++copied_series_count;
        if (!input.valid()) {
            output.invalidate();
            return;
        }

        *static_cast<hg::i64 *>(output.mutable_data()) = *static_cast<const hg::i64 *>(input.data());
        output.publish();
    }

    hg::details::ReferenceSampleFactory reference_sample_factory() const noexcept override;
};

const hg::TimeSeriesRuntimeType &series_runtime_type(const hg::TimeSeriesType &type) {
    ++series_runtime_type_calls;
    static auto types = hg::util::static_storage<
        std::map<const hg::TimeSeriesType *, std::unique_ptr<SeriesRuntimeType>>>{};
    auto &runtime_types = types.get();
    const auto [entry, inserted] = runtime_types.try_emplace(&type);
    if (inserted) {
        entry->second = std::make_unique<SeriesRuntimeType>(type);
    }
    return *entry->second;
}

void register_queue_operations(const hg::TimeSeriesRuntimeType &runtime_type) {
    auto &dispatch = hg::TimeSeriesDispatch<hg::TimeSeriesQueueOperations>::instance();
    if (dispatch.find_exact(runtime_type) == nullptr) {
        auto operations = hg::TimeSeriesQueueOperations::for_runtime(
            [](const hg::TimeSeriesRuntimeType &type, const literal::TimeSeriesLiteral &,
               hg::ScalarBufferProjectionContext &projection) {
                queue_operation_state.projected_type = &type;
                ++queue_operation_state.project_calls;
                projection.write_bytes(sizeof(hg::i64));
            },
            [](const hg::TimeSeriesRuntimeType &type, const literal::TimeSeriesLiteral &literal,
               hg::ScalarBufferWriteContext &writer, hg::allocator &memory) {
                queue_operation_state.written_type = &type;
                ++queue_operation_state.write_calls;
                auto value_owner = hg::ScalarValue<hg::i64>::from_literal(literal, memory);
                const auto value = value_owner.view().value();
                writer.write_bytes(std::as_bytes(std::span{&value, std::size_t{1}}));
            },
            [](const hg::TimeSeriesRuntimeType::ConstItem &item, hg::EvaluationTime now, bool incoming_valid,
               hg::util::buffer_reader &reader) {
                ++queue_operation_state.conflict_calls;
                queue_operation_state.last_incoming_valid = incoming_valid;
                if (incoming_valid) {
                    (void)reader.read_raw<hg::i64>();
                    return item.last_updated.time() == now;
                }
                return item.last_updated.valid() && item.last_updated.time() == now;
            },
            [](hg::util::buffer_reader &reader, hg::OutputState &output) {
                ++queue_operation_state.apply_calls;
                const auto value = reader.read_raw<hg::i64>();
                queue_operation_state.last_applied_value = value;
                if (queue_operation_state.fail_apply) {
                    throw std::runtime_error{"provider queue apply failed after consuming its payload"};
                }
                *static_cast<hg::i64 *>(output.mutable_data()) = value;
                output.publish();
            });
        if (!dispatch.add(runtime_type, std::move(operations))) {
            throw std::logic_error{"provider queue runtime operations were already registered"};
        }
    }

    if (dispatch.find_exact(runtime_type.type()) == nullptr) {
        auto operations = hg::TimeSeriesQueueOperations::for_type(
            [](const hg::TimeSeriesType &type, hg::util::buffer_reader &reader) {
                queue_operation_state.discarded_type = &type;
                queue_operation_state.last_discarded_value = reader.read_raw<hg::i64>();
                ++queue_operation_state.discard_calls;
            });
        if (!dispatch.add(runtime_type.type(), std::move(operations))) {
            throw std::logic_error{"provider queue semantic operations were already registered"};
        }
    }
}

class SampledSeries final : public hg::details::ReferenceSample {
  public:
    SampledSeries(const hg::TimeSeriesType &type, hg::details::ResolvedTimeSeries previous,
                  hg::details::ResolvedTimeSeries current, hg::EvaluationTime evaluation_time,
                  hg::allocator &memory)
        : runtime_type{&series_runtime_type(type)}, previous_source{previous}, current_source{current},
          sampled_last_updated{hg::TimeSeriesState::from_validity_transition(
              evaluation_time, previous.last_updated.valid_before(evaluation_time), current.last_updated.valid())},
          memory{memory} {
        ++reference_samples_created;
    }

    ~SampledSeries() override { ++reference_samples_destroyed; }

    void retain() noexcept override { ++reference_count; }
    void release() noexcept override {
        if (--reference_count == 0) {
            memory.delete_object(this);
        }
    }

    hg::TimeSeriesRuntimeType::ConstItem input() const noexcept override {
        return {*runtime_type, sampled_last_updated, current_source.storage};
    }

    hg::details::ResolvedTimeSeries previous() const noexcept override { return previous_source; }

  private:
    const hg::TimeSeriesRuntimeType *runtime_type;
    hg::details::ResolvedTimeSeries previous_source;
    hg::details::ResolvedTimeSeries current_source;
    hg::TimeSeriesState sampled_last_updated;
    hg::allocator memory;
    std::size_t reference_count{1};
};

hg::details::ReferenceSample *create_sampled_series(const hg::TimeSeriesType &type,
                                                     hg::details::ResolvedTimeSeries previous,
                                                     hg::details::ResolvedTimeSeries current,
                                                     hg::EvaluationTime evaluation_time, hg::allocator &memory) {
    ++reference_sample_factory_calls;
    if ((previous.runtime_type == nullptr && current.runtime_type == nullptr) ||
        (!previous.valid() && !current.valid())) {
        return nullptr;
    }
    return memory.new_object<SampledSeries>(type, previous, current, evaluation_time, memory);
}

hg::details::ReferenceSampleFactory SeriesRuntimeType::reference_sample_factory() const noexcept {
    return &create_sampled_series;
}

struct SeriesViewStorage {
    hg::i64 value{};
    hg::i64 guard{};
};

hg::i64 scalar_literal_number(const literal::ScalarLiteral &literal, hg::allocator &memory) {
    const auto fields = literal.visit(
        [](const literal::ScalarLiteralItem &) -> std::span<const literal::ScalarLiteral> {
            throw std::invalid_argument{"provider scalar literal requires a one-field sequence"};
        },
        [](std::span<const literal::ScalarLiteral> values) { return values; }).value();
    if (fields.size() != 1) {
        throw std::invalid_argument{"provider scalar literal requires exactly one field"};
    }

    const auto tagged = literal::TaggedLiteral::from(fields.front());
    if (tagged) {
        if (tagged->sentinel != *test_shared_literal_sentinel::extension() ||
            &tagged->argument != test_shared_literal_sentinel::extension_argument()) {
            throw std::invalid_argument{"provider received an unsupported literal sentinel"};
        }
        const auto value = hg::ScalarValue<hg::i64>::from_literal(tagged->argument, memory);
        return value.view().value();
    }
    const auto value = hg::ScalarValue<hg::i64>::from_literal(fields.front(), memory);
    return value.view().value();
}

void construct_scalar_literal_semantic(const literal::ScalarLiteral &literal,
                                       const hg::ScalarRuntimeType &runtime_type, void *destination,
                                       hg::allocator &memory) {
    ++scalar_literal_semantic_calls;
    scalar_literal_address_matches = &literal == expected_scalar_literal;
    const auto storage =
        test_scalar_provider::storage{static_cast<int>(scalar_literal_number(literal, memory) + 10)};
    runtime_type.construct_from_input(destination, hg::Scalar<test_scalar_provider::value>::from(storage), memory);
}

void construct_scalar_literal_runtime(const literal::ScalarLiteral &literal,
                                      const hg::ScalarRuntimeType &runtime_type, void *destination,
                                      hg::allocator &memory) {
    ++scalar_literal_runtime_calls;
    scalar_literal_address_matches = &literal == expected_scalar_literal;
    const auto storage =
        test_scalar_provider::storage{static_cast<int>(scalar_literal_number(literal, memory) + 100)};
    runtime_type.construct_from_input(destination, hg::Scalar<test_scalar_provider::value>::from(storage), memory);
}

void fail_scalar_literal_construction(const literal::ScalarLiteral &, const hg::ScalarRuntimeType &, void *,
                                      hg::allocator &) {
    throw std::runtime_error{"provider scalar literal construction failed"};
}

bool register_scalar_literal_handlers() {
    static const auto registered = [] {
        auto &dispatch = hg::ScalarDispatch<hg::ScalarLiteralOperations>::instance();
        return dispatch.add(hg::cpp_scalar_type<test_scalar_provider::value>(),
                            hg::ScalarLiteralOperations{&construct_scalar_literal_semantic}) &&
               dispatch.add(test_scalar_provider::canonicalizing_runtime_type(),
                            hg::ScalarLiteralOperations{&construct_scalar_literal_runtime}) &&
               dispatch.add(test_scalar_provider::copy_only_semantic_type(),
                            hg::ScalarLiteralOperations{&fail_scalar_literal_construction});
    }();
    return registered;
}

struct SeriesLiteralUpdate {
    enum class Kind { value, skip, invalid } kind;
    hg::i64 value;
};

hg::i64 time_series_literal_number(const literal::ScalarLiteralItem &literal) {
    if (const auto tagged = literal::TaggedLiteral::from(literal)) {
        if (tagged->sentinel != *test_shared_literal_sentinel::extension() ||
            &tagged->argument != test_shared_literal_sentinel::extension_argument()) {
            throw std::invalid_argument{"provider received an unsupported literal sentinel"};
        }
        const auto value = hg::ScalarValue<hg::i64>::from_literal(tagged->argument);
        return value.view().value();
    }
    return literal.visit_scalar([](const auto *value) -> hg::i64 {
        using Value = std::remove_cvref_t<decltype(*value)>;
        if constexpr (std::same_as<Value, hg::Scalar<hg::i64>>) {
            return value->value();
        } else {
            throw std::invalid_argument{"provider time-series literal requires an i64 value"};
        }
    }).value();
}

SeriesLiteralUpdate read_series_literal(const literal::TimeSeriesLiteral &literal) {
    if (const auto sentinel = literal::Sentinel::from(literal)) {
        if (*sentinel == literal::SKIP) {
            return {SeriesLiteralUpdate::Kind::skip, 0};
        }
        if (*sentinel == literal::INVALID) {
            return {SeriesLiteralUpdate::Kind::invalid, 0};
        }
    }
    if (const auto tagged = literal::TaggedLiteral::from(literal)) {
        if (tagged->sentinel != *test_shared_literal_sentinel::extension() ||
            &tagged->argument != test_shared_literal_sentinel::extension_argument()) {
            throw std::invalid_argument{"provider received an unsupported literal sentinel"};
        }
        const auto value = hg::ScalarValue<hg::i64>::from_literal(tagged->argument);
        return {SeriesLiteralUpdate::Kind::value, value.view().value()};
    }
    return literal.visit(
        [](const literal::ScalarLiteralItem &item) {
            return SeriesLiteralUpdate{SeriesLiteralUpdate::Kind::value, time_series_literal_number(item)};
        },
        [](std::span<const literal::ScalarLiteral>) -> SeriesLiteralUpdate {
            throw std::invalid_argument{"provider scalar time series literal must contain one item"};
        }).value();
}

class SeriesViewRuntimeType final : public hg::TimeSeriesRuntimeType {
  public:
    explicit SeriesViewRuntimeType(const hg::TimeSeriesType &type)
        : TimeSeriesRuntimeType{type, sizeof(SeriesViewStorage), alignof(SeriesViewStorage), false, false, true} {}

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<SeriesViewStorage *>(destination));
    }

    void destroy_value(void *value, hg::allocator &) const noexcept override {
        std::destroy_at(static_cast<SeriesViewStorage *>(value));
    }
};

const hg::TimeSeriesRuntimeType &series_view_runtime_type(const hg::TimeSeriesType &type) {
    static auto types = hg::util::static_storage<
        std::map<const hg::TimeSeriesType *, std::unique_ptr<SeriesViewRuntimeType>>>{};
    auto &runtime_types = types.get();
    const auto [entry, inserted] = runtime_types.try_emplace(&type);
    if (inserted) {
        entry->second = std::make_unique<SeriesViewRuntimeType>(type);
    }
    return *entry->second;
}

class UnsupportedCopyRuntimeType final : public hg::TimeSeriesRuntimeType {
  public:
    explicit UnsupportedCopyRuntimeType(const hg::TimeSeriesType &type) : TimeSeriesRuntimeType{type} {}

    void construct_initial_value(void *) const noexcept override {}
    void destroy_value(void *, hg::allocator &) const noexcept override {}
};

} // namespace provider

namespace hg {

template <typename Item, auto... Properties> struct time_series_type_traits<provider::Series<Item, Properties...>> {
    using semantic_type = provider::SeriesType;

    static constexpr bool generic = scalar_declaration_traits<Item>::generic;
    static constexpr bool supported = scalar_declaration_traits<Item>::generic || scalar_type_mapped<Item>;

    template <typename, std::size_t, TimeSeriesTypeRole> static const TimeSeriesType &get(GuaranteeParameter guarantee) {
        const auto &item = cpp_scalar_type<Item>();
        if constexpr (generic) {
            static const auto type = provider::SeriesType{item, guarantee};
            return type;
        } else if (!guarantee.is_resolved()) {
            static const auto type = provider::SeriesType{item, guarantee};
            return type;
        }
        return provider::series_type(item, *guarantee.value());
    }
};

template <typename Item> struct scalar_type_traits<provider::Number<Item>> {
    static const ScalarType &type() { return provider::number_type(cpp_scalar_type<Item>()); }
};

template <typename Item> struct scalar_declaration_traits<provider::Number<Item>> {
    static constexpr bool generic = scalar_declaration_traits<Item>::generic;
    static constexpr bool is_collection = false;
    static constexpr bool supports_implicit_argument = scalar_declaration_traits<Item>::supports_implicit_argument;
    static constexpr bool supports_time_series = true;
};

template <typename Item> struct declaration_variable_traits<provider::Number<Item>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        ::hg::for_each_declaration_variable<Item>(std::forward<Visitor>(visitor));
    }
};

template <typename Item, auto... Properties> struct time_series_runtime_traits<provider::Series<Item, Properties...>> {
    static const TimeSeriesRuntimeType &get(const TimeSeriesType &type) {
        return provider::series_runtime_type(type);
    }
};

template <typename Item, auto... SeriesProperties>
struct output_declaration_traits<Out<provider::Series<Item, SeriesProperties...>, provider::view>> {
    using time_series_type = provider::Series<Item, SeriesProperties...>;

    static const TimeSeriesRuntimeType &runtime(const TimeSeriesType &type) {
        return provider::series_view_runtime_type(type);
    }
};

template <>
struct output_declaration_traits<Out<provider::Series<i64, TimeSeriesGuarantee::final>, provider::view>> {
    using time_series_type = provider::Series<i64, TimeSeriesGuarantee::final>;

    // This declaration's view API uses the same runtime representation as its default API.
    static const TimeSeriesRuntimeType &runtime(const TimeSeriesType &type) {
        return provider::series_runtime_type(type);
    }
};

template <>
struct output_declaration_traits<Out<provider::Series<string>, provider::view>> {
    using time_series_type = provider::Series<string>;

    static const TimeSeriesRuntimeType &runtime(const TimeSeriesType &) {
        return provider::series_view_runtime_type(provider::Series<i64>::type());
    }
};

template <typename Item, auto... SeriesProperties>
struct declaration_variable_traits<provider::Series<Item, SeriesProperties...>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        ::hg::for_each_declaration_variable<Item>(std::forward<Visitor>(visitor));
        TimeSeriesDeclarationProperties<SeriesProperties...>::for_each_variable(std::forward<Visitor>(visitor));
    }
};

template <typename Item, auto... SeriesProperties, auto... Properties>
class In<provider::Series<Item, SeriesProperties...>, Properties...>
    : public InputActivityControl<InputProperties<Properties...>::dynamic_activity> {
    using ParsedProperties = InputProperties<Properties...>;
    using ActivityControl = InputActivityControl<ParsedProperties::dynamic_activity>;

  public:
    explicit In(const TimeSeriesInputData &data, bool *activity = nullptr) noexcept
        : ActivityControl{activity}, data_{data} {}

    bool valid() const noexcept { return data_.valid(); }
    bool became_valid() const noexcept { return data_.became_valid(); }
    bool became_invalid() const noexcept { return data_.became_invalid(); }
    bool modified() const noexcept { return data_.modified(); }
    EvaluationTime last_updated() const noexcept { return data_.last_updated(); }
    i64 value() const noexcept { return *static_cast<const i64 *>(data_.data()); }
    const TimeSeriesRuntimeType &runtime_type() const noexcept { return data_.runtime_type(); }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        return In<TS_T>{data_}.visit(std::forward<Functions>(functions)...);
    }

    static constexpr auto name = ParsedProperties::name;
    static constexpr auto activity = ParsedProperties::activity;
    static constexpr auto validity = ParsedProperties::validity;
    static constexpr auto dynamic_binding = ParsedProperties::dynamic_binding;
    static constexpr auto dynamic_activity = ParsedProperties::dynamic_activity;

  private:
    TimeSeriesInputData data_;
};

template <typename Item, bool DirectStorage, auto... Properties> class SeriesOutput {
  public:
    using storage_type = i64;

    explicit SeriesOutput(TimeSeriesOutputBinding binding) noexcept : binding_{std::move(binding)} {}

    SeriesOutput(TimeSeriesState &last_updated, storage_type &value, EvaluationContext &context)
        requires(DirectStorage && !scalar_declaration_traits<Item>::generic)
        : binding_{last_updated, &value, cpp_time_series_runtime_type<provider::Series<Item, Properties...>>(),
                   context} {}

    void set(i64 value) const {
        *static_cast<i64 *>(binding_->mutable_data()) = value;
        binding_->publish();
    }

    void invalidate() const {
        if constexpr (!DirectStorage) {
            if (provider::view_invalidation_observer != nullptr) {
                *provider::view_invalidation_observer = true;
            }
        }
        binding_->invalidate();
    }
    bool valid() const noexcept { return binding_->valid(); }
    const TimeSeriesRuntimeType &runtime_type() const noexcept { return binding_->runtime_type(); }
    OutputState &output_state() const noexcept { return binding_.get(); }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        auto erased = Out<TS_T>{TimeSeriesOutputBinding{binding_.get()}};
        return erased.visit(std::forward<Functions>(functions)...);
    }

    using time_series_type = provider::Series<Item, Properties...>;

  private:
    TimeSeriesOutputBinding binding_;
};

template <typename Item, auto... Properties>
class Out<provider::Series<Item, Properties...>> : public SeriesOutput<Item, true, Properties...> {
    using Base = SeriesOutput<Item, true, Properties...>;

  public:
    using Base::Base;
};

template <typename Item, auto... Properties>
class Out<provider::Series<Item, Properties...>, provider::view>
    : public SeriesOutput<Item, false, Properties...> {
    using Base = SeriesOutput<Item, false, Properties...>;

  public:
    using Base::Base;
};

} // namespace hg

namespace provider {

template <typename Output> void apply_provider_literal(const literal::TimeSeriesLiteral &literal, hg::OutputState &state) {
    auto erased = hg::Out<hg::TS_T>{hg::TimeSeriesOutputBinding{state}};
    auto output = erased.as_output<Output>();
    const auto update = read_series_literal(literal);
    if (update.kind == SeriesLiteralUpdate::Kind::skip) {
        ++time_series_literal_skip_calls;
        return;
    }
    if (update.kind == SeriesLiteralUpdate::Kind::invalid) {
        ++time_series_literal_invalid_calls;
        output.invalidate();
        return;
    }

    output.set(update.value);
}

void apply_series_literal_semantic(const literal::TimeSeriesLiteral &literal, hg::OutputState &output) {
    ++time_series_literal_semantic_calls;
    apply_provider_literal<hg::Out<RuntimeOutputSeries>>(literal, output);
}

void apply_series_literal_runtime(const literal::TimeSeriesLiteral &literal, hg::OutputState &output) {
    ++time_series_literal_runtime_calls;
    apply_provider_literal<hg::Out<RuntimeOutputSeries, view>>(literal, output);
}

bool register_time_series_literal_handlers() {
    using Series = RuntimeOutputSeries;
    static const auto registered = [] {
        auto &dispatch = hg::TimeSeriesDispatch<hg::TimeSeriesLiteralOperations>::instance();
        return dispatch.add(Series::type(),
                            hg::TimeSeriesLiteralOperations{&apply_series_literal_semantic}) &&
               dispatch.add(series_view_runtime_type(Series::type()),
                            hg::TimeSeriesLiteralOperations{&apply_series_literal_runtime});
    }();
    return registered;
}

} // namespace provider

TEST_CASE("signature resolution uses the provider type's normal resolution API",
          "[type][time_series][feature:type-system][declaration:generic]") {
    using ITEM = ScalarVariable<"PROVIDER_SIGNATURE_ITEM">;
    static const auto guarantee =
        util::static_storage<GuaranteeVariable>{util::symbol{"PROVIDER_SIGNATURE_GUARANTEE"}};
    const auto &generic_series = provider::series_type(ITEM::type(), guarantee.get());
    const auto signature = Signature{util::symbol{"provider_signature"},
                                     {Parameter{util::symbol{"series"}, &generic_series}}, generic_series};

    const auto unresolved = signature.resolve(TypeMap{});
    CHECK(unresolved.parameter(0).type == &generic_series);
    CHECK(unresolved.output() == &generic_series);

    auto type_map = TypeMap{};
    type_map.set(ITEM::type(), &int64_type());
    type_map.set(guarantee.get(), TimeSeriesGuarantee::final);
    const auto resolved = signature.resolve(type_map);
    const auto &expected = provider::series_type(int64_type(), TimeSeriesGuarantee::final);
    CHECK(resolved.parameter(0).type == &expected);
    CHECK(resolved.output() == &expected);
}

TEST_CASE("generic output copy uses the provider runtime for its output layout",
          "[feature:node-api][feature:test-graph][series:generic][declaration:runtime][transition:update]") {
    using Series = provider::Series<i64>;
    provider::copied_series_count = 0;

    const auto provide = node([](In<TS<i64>> input, Out<Series, provider::view> output) { output.set(*input); });

    const auto copy = node([](In<TS_T> input, Out<TS_T> output) { output.copy(input); });

    const auto consume = node([](In<Series> input, Out<TS<i64>> output) { output.set(input.value()); });

    const auto graph = [&](wp<TS<i64>> input) { return consume(copy(provide(input))); };

    CHECK(hg::run_graph(graph, std::array<i64, 2>{41, 82}).equals<i64>({41, 82}));
    CHECK(provider::copied_series_count == 2);
}

TEST_CASE("a provider runtime without a copy implementation rejects copying",
          "[feature:node-api][series:value][declaration:runtime][transition:update]") {
    using Series = provider::Series<i64>;
    const auto &input_runtime = cpp_time_series_runtime_type<TS<i64>>();
    const auto runtime = provider::UnsupportedCopyRuntimeType{Series::type()};
    auto input_state = TimeSeriesState{};
    input_state.publish(MIN_DT + std::chrono::microseconds{1});
    auto input_value = i64{41};
    const auto input = TimeSeriesInputData{input_runtime, input_state, &input_value};
    auto output = OutputState{runtime};

    CHECK_THROWS_AS(runtime.copy(input, output), std::logic_error);
}

TEST_CASE("provider runtime types create reference samples with requested semantic identity",
          "[feature:time-series-provider][feature:reference][sampling][series:generic]") {
    using Series = provider::Series<i64>;

    const auto &requested_runtime = provider::series_runtime_type(Series::type());
    const auto &source_runtime = provider::series_view_runtime_type(Series::type());
    const auto previous_time = MIN_DT + std::chrono::microseconds{1};
    const auto current_time = previous_time + std::chrono::microseconds{1};
    const auto evaluation_time = current_time + std::chrono::microseconds{1};
    auto previous_value = provider::SeriesViewStorage{.value = 17};
    auto current_value = provider::SeriesViewStorage{.value = 42};
    const auto previous = details::ResolvedTimeSeries{TimeSeriesState{previous_time}, &previous_value,
                                                       &source_runtime};
    const auto current = details::ResolvedTimeSeries{TimeSeriesState{current_time}, &current_value,
                                                      &source_runtime};
    auto memory_resource = counting_memory_resource{};
    auto memory = allocator{memory_resource};
    provider::reference_sample_factory_calls = 0;
    provider::reference_samples_created = 0;
    provider::reference_samples_destroyed = 0;

    auto sample = details::SampledReferenceChange::create(requested_runtime, previous, current,
                                                           evaluation_time, memory);
    REQUIRE(sample);
    CHECK(provider::reference_sample_factory_calls == 1);
    CHECK(provider::reference_samples_created == 1);
    CHECK(memory_resource.allocations() == 1);

    const auto input = sample.input();
    CHECK(&input.runtime_type == &requested_runtime);
    CHECK(&input.runtime_type.type() == &requested_runtime.type());
    CHECK(&input.runtime_type != &source_runtime);
    CHECK(input.value == &current_value);
    CHECK(*static_cast<const i64 *>(input.value) == 42);
    CHECK(input.last_updated.time() == evaluation_time);
    CHECK(sample.previous().runtime_type == &source_runtime);
    CHECK(sample.previous().storage == &previous_value);

    sample.retain();
    sample.release();
    CHECK(memory_resource.allocations() == 1);
    sample.release();
    CHECK(memory_resource.allocations() == 0);
    CHECK(provider::reference_samples_destroyed == 1);
}

TEST_CASE("fixed collection samples dispatch to provider child runtimes and release nested samples",
          "[feature:time-series-provider][feature:reference][sampling][tsb][series:generic]") {
    using Bundle = TSB<provider::SampleBundle>;

    const auto &runtime_type = cpp_time_series_runtime_type<Bundle>();
    auto source_memory = allocator{};
    auto *previous_storage = source_memory.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
    runtime_type.construct_runtime_value(previous_storage, source_memory);
    const auto release_previous = util::scope_exit{[&]() noexcept {
        runtime_type.destroy_value(previous_storage, source_memory);
        source_memory.deallocate_bytes(previous_storage, runtime_type.value_size(), runtime_type.value_alignment());
    }};
    auto *current_storage = source_memory.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
    runtime_type.construct_runtime_value(current_storage, source_memory);
    const auto release_current = util::scope_exit{[&]() noexcept {
        runtime_type.destroy_value(current_storage, source_memory);
        source_memory.deallocate_bytes(current_storage, runtime_type.value_size(), runtime_type.value_alignment());
    }};

    const auto previous_time = MIN_DT + std::chrono::microseconds{1};
    const auto current_time = previous_time + std::chrono::microseconds{1};
    const auto evaluation_time = current_time + std::chrono::microseconds{1};
    const auto previous_item = runtime_type.item(previous_storage, 0);
    const auto current_item = runtime_type.item(current_storage, 0);
    *static_cast<i64 *>(previous_item.value) = 17;
    *static_cast<i64 *>(current_item.value) = 29;
    previous_item.last_updated.publish(previous_time);
    current_item.last_updated.publish(current_time);

    auto sample_memory_resource = counting_memory_resource{};
    auto sample_memory = allocator{sample_memory_resource};
    provider::reference_sample_factory_calls = 0;
    provider::reference_samples_created = 0;
    provider::reference_samples_destroyed = 0;

    auto sample = details::SampledReferenceChange::create(
        runtime_type,
        {TimeSeriesState{previous_time}, previous_storage, &runtime_type},
        {TimeSeriesState{current_time}, current_storage, &runtime_type}, evaluation_time, sample_memory);
    REQUIRE(sample);
    const auto input = sample.input();
    CHECK(&input.runtime_type.type() == &runtime_type.type());
    CHECK(provider::reference_sample_factory_calls == 0);

    const auto item = input.runtime_type.item(input.last_updated, input.value, 0);
    const auto &item_runtime = provider::series_runtime_type(provider::Series<i64>::type());
    CHECK(provider::reference_sample_factory_calls == 1);
    CHECK(provider::reference_samples_created == 1);
    CHECK(&item.runtime_type == &item_runtime);
    CHECK(&item.runtime_type.type() == &item_runtime.type());
    CHECK(item.value == current_item.value);
    CHECK(*static_cast<const i64 *>(item.value) == 29);
    CHECK(item.last_updated.time() == evaluation_time);

    sample.release();
    CHECK(sample_memory_resource.allocations() == 0);
    CHECK(provider::reference_samples_destroyed == 1);
}

TEST_CASE("a provider reference samples retargeted valid sources at the reference time",
          "[feature:time-series-provider][feature:reference][sampling][series:generic][feature:test-graph]") {
    using Series = provider::Series<i64>;

    struct Observation {
        i64 value;
        EvaluationTime sample_time;
        EvaluationTime selection_time;
    };

    auto observations = std::vector<Observation>{};
    provider::reference_sample_factory_calls = 0;
    provider::reference_samples_created = 0;
    provider::reference_samples_destroyed = 0;

    const auto provide = node([](In<TS<i64>> input, Out<Series, provider::view> output) {
        output.set(*input);
    });
    const auto select = node(
        [](In<TS<bool>> choose_second, In<REF<Series>, passive> first, In<REF<Series>, passive> second,
           Out<REF<Series>> output) { output.copy(*choose_second ? second : first); });
    const auto consume = node([&](In<Series> input, In<TS<bool>> choose_second, Out<TS<i64>> output) {
        observations.push_back({input.value(), input.last_updated(), choose_second.last_updated()});
        output.set(input.value());
    });
    const auto graph = [&](wp<TS<i64>> first, wp<TS<i64>> second, wp<TS<bool>> choose_second) {
        return consume(select(choose_second, provide(first), provide(second)), choose_second);
    };

    const auto actual = hg::run_graph(graph, {101, literal::SKIP, literal::SKIP},
                                      {202, literal::SKIP, literal::SKIP}, {false, true, false});

    CHECK(actual.equals<i64>({101, 202, 101}));
    REQUIRE(observations.size() == 3);
    for (const auto &observation : observations)
        CHECK(observation.sample_time == observation.selection_time);
    CHECK(provider::reference_sample_factory_calls == 3);
    CHECK(provider::reference_samples_created == 3);
    CHECK(provider::reference_samples_destroyed == 3);
}

struct RuntimeProviderViewDefinition {
    using output_time_series_type = provider::Series<hg::i64>;
    using output_declaration_type = hg::Out<output_time_series_type, provider::view>;

    RuntimeProviderViewDefinition()
        : signature_{hg::util::symbol{"runtime_provider_view"},
                     {{hg::util::symbol{"input"}, &hg::TS<hg::i64>::type()}},
                     output_time_series_type::type()} {}

    const hg::Signature &signature() const { return signature_; }

    static void evaluate(hg::NodeInvocation<> invocation) {
        const auto input = invocation.input<hg::In<hg::TS<hg::i64>>>(0);
        const auto output = invocation.output_as<output_declaration_type>();
        if (*input == 0) {
            output.invalidate();
        } else {
            output.set(*input);
        }
    }

    hg::Signature signature_;
};

namespace provider {

inline constexpr auto replay_tick_view = [](auto &reader, const auto &output) {
    ++replayed_tick_count;
    output.set(reader.template read_integer<hg::i64>());
};

inline constexpr auto replay_tick_default = [](auto &reader, const auto &output) {
    ++replayed_tick_count;
    output.set(reader.template read_integer<hg::i64>());
};

inline constexpr auto replay_tick_view_override = [](auto &reader, const auto &output) {
    output.set(reader.template read_integer<hg::i64>() + 100);
};

void discard_tick(const hg::TimeSeriesType &, hg::NativeTickReadContext &reader) {
    reader.discard_scalar<hg::i64>();
    ++discarded_tick_count;
}

class allocation_counter : public std::pmr::memory_resource {
  public:
    std::size_t allocations{};
    std::size_t deallocations{};

  private:
    void *do_allocate(std::size_t size, std::size_t alignment) override {
        ++allocations;
        return std::pmr::new_delete_resource()->allocate(size, alignment);
    }

    void do_deallocate(void *storage, std::size_t size, std::size_t alignment) override {
        ++deallocations;
        std::pmr::new_delete_resource()->deallocate(storage, size, alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }
};

struct alignas(std::max_align_t) owned_provider_payload {
    hg::ScalarValue<> value;
};

inline constexpr auto write_owned_payload_value = [](auto &writer, hg::allocator &memory, std::string value) {
    auto count = std::uint32_t{1};
    writer.write_integer(count);
    const auto marker = hg::i64{17};
    writer.write_integer(marker);
    const auto payload = hg::ScalarValue<hg::string>{std::move(value), memory};
    writer.write_scalar(payload.view());
};

inline constexpr auto write_owned_payload = [](const auto &, auto &writer, hg::allocator &memory) {
    write_owned_payload_value(writer, memory, "provider-owned retained payload that needs allocated storage");
};

inline constexpr auto write_two_owned_payloads_then_fail = [](const auto &, auto &writer, hg::allocator &memory) {
    auto count = std::uint32_t{2};
    writer.write_integer(count);
    const auto marker = hg::i64{29};
    writer.write_integer(marker);
    const auto first_value = hg::ScalarValue<hg::string>{
        std::string{"first provider-owned payload with allocated storage"}, memory};
    const auto second_value = hg::ScalarValue<hg::string>{
        std::string{"second provider-owned payload with allocated storage"}, memory};
    writer.write_scalar(first_value.view());
    writer.write_scalar(second_value.view());
    throw std::runtime_error{"provider write failed after writing two payloads"};
};

inline constexpr auto replay_owned_payload_record = [](auto &reader, const auto &output) {
    const auto count = reader.template read_integer<std::uint32_t>();
    output.set(reader.template read_integer<hg::i64>());
    for (auto index = std::uint32_t{}; index < count; ++index) {
        reader.template visit_scalar<hg::string>([](const auto &, auto *) {});
    }
};

inline constexpr auto replay_owned_payload_then_fail = [](auto &reader, const auto &) {
    (void)reader.template read_integer<std::uint32_t>();
    (void)reader.template read_integer<hg::i64>();
    reader.template visit_scalar<hg::string>([](const auto &, auto *) {});
    throw std::runtime_error{"provider replay failed after reading its payload"};
};

void discard_owned_payload(const hg::TimeSeriesType &, hg::NativeTickReadContext &reader) {
    (void)reader.read_integer<std::uint32_t>();
    (void)reader.read_integer<hg::i64>();
    reader.visit_scalar<hg::string>([](const auto &, auto *) {});
}

void discard_owned_payload_record(const hg::TimeSeriesType &, hg::NativeTickReadContext &reader) {
    const auto count = reader.read_integer<std::uint32_t>();
    (void)reader.read_integer<hg::i64>();
    for (auto index = std::uint32_t{}; index < count; ++index) {
        reader.visit_scalar<hg::string>([](const auto &, auto *) {});
    }
}

inline constexpr auto write_second_payload_then_fail = [](const auto &input, auto &writer, hg::allocator &memory) {
    if (++payload_write_count == 2) {
        write_two_owned_payloads_then_fail(input, writer, memory);
    }
    write_owned_payload(input, writer, memory);
};

inline constexpr auto write_tsd_payload_then_fail = [](const auto &, auto &writer, hg::allocator &memory) {
    if (++failed_tsd_write_count == 2) {
        throw std::runtime_error{"provider write failed in a later TSD entry"};
    }
    write_owned_payload_value(writer, memory, "owned payload in the first completed TSD entry");
};

inline constexpr auto fail_before_payload = [](const auto &, auto &, hg::allocator &) {
    throw std::runtime_error{"provider write failed before producing a value"};
};

void write_provider_scalar(hg::Scalar<test_scalar_provider::value> value,
                           hg::ScalarBufferWriteContext &writer, hg::allocator &memory) {
    const auto number = value.value().get();
    writer.write_bytes(std::as_bytes(std::span{&number, std::size_t{1}}));
    if (number == 79) {
        const auto payload_storage = test_scalar_provider::storage{number};
        auto payload = hg::ScalarValue<>{hg::Scalar<test_scalar_provider::value>::from(
                                             payload_storage),
                                         memory};
        writer.write(owned_provider_payload{std::move(payload)});
    }
    if (number == 73 || number == 91) {
        const auto text = number == 73 ? "provider payload with value-dependent size"
                                       : "provider payload emitted before a deliberate write failure";
        const auto stored = hg::ScalarValue<hg::string>{text, memory};
        auto payload = hg::ScalarValue<>{stored, memory};
        writer.write(owned_provider_payload{std::move(payload)});
    }
    const auto write = ++scalar_tick_state.writes;
    if (number == 91) {
        throw std::runtime_error{"provider scalar write failed after an owned payload"};
    }
    if (write == scalar_tick_state.fail_on_write) {
        const auto partial = 29;
        writer.write_bytes(std::as_bytes(std::span{&partial, std::size_t{1}}));
        throw std::runtime_error{"scalar handler write failed"};
    }
}

void project_provider_scalar(hg::Scalar<test_scalar_provider::value> value,
                             hg::ScalarBufferProjectionContext &projection) {
    projection.write_bytes(sizeof(int));
    const auto number = value.value().get();
    if (number == 73 || number == 79 || number == 91) {
        projection.emplace<owned_provider_payload>();
    }
}

void project_provider_scalar_semantic(hg::Scalar<test_scalar_provider::value> value,
                                      hg::ScalarBufferProjectionContext &projection) {
    (void)value;
    projection.write_bytes(sizeof(int) + 32);
}

void read_provider_scalar(hg::util::buffer_reader &reader, auto consume) {
    ++scalar_tick_state.reads;
    const auto number = reader.read_raw<int>();
    if (number == 79) {
        const auto &payload = reader.peek<owned_provider_payload>();
        const auto value = hg::scalar_cast<test_scalar_provider::value>(payload.value.view());
        reader.consume<owned_provider_payload>();
        if (throw_before_scalar_read_callback) {
            throw std::runtime_error{"provider scalar read failed before callback"};
        }
        consume(value);
        if (throw_after_scalar_read_callback) {
            throw std::runtime_error{"provider scalar read failed after callback"};
        }
        return;
    }
    if (number == 73 || number == 91) {
        reader.consume<owned_provider_payload>();
    }
    const auto storage = test_scalar_provider::storage{number};
    consume(hg::Scalar<test_scalar_provider::value>::from(storage));
}

void discard_provider_scalar(const hg::ScalarType &, hg::util::buffer_reader &reader) {
    const auto number = reader.read_raw<int>();
    if (number == 73 || number == 79 || number == 91) {
        reader.skip<owned_provider_payload>();
    }
    ++scalar_tick_state.discards;
}

void discard_owned_payload_and_count(const hg::TimeSeriesType &type, hg::NativeTickReadContext &reader) {
    discard_owned_payload_record(type, reader);
    ++discarded_tick_count;
}

inline constexpr auto fail_incompatible_replay = [](auto &, const auto &) {
    incompatible_replay_called = true;
};

bool register_provider_scalar_buffer_handlers() {
    static const auto registered = [] {
        auto semantic = hg::ScalarBufferOperations::for_read<test_scalar_provider::value>(
            [](const hg::ScalarType &, auto &reader, auto consume) { read_provider_scalar(reader, consume); });
        semantic.set_discard(discard_provider_scalar);
        semantic.set_project<test_scalar_provider::value>(project_provider_scalar_semantic);
        auto runtime = hg::ScalarBufferOperations{};
        runtime.set_write<test_scalar_provider::value>(write_provider_scalar);
        runtime.set_project<test_scalar_provider::value>(project_provider_scalar);
        auto unprojected_runtime = hg::ScalarBufferOperations{};
        unprojected_runtime.set_write<test_scalar_provider::value>(write_provider_scalar);
        auto &dispatch = hg::ScalarDispatch<hg::ScalarBufferOperations>::instance();
        return dispatch.add(hg::cpp_scalar_type<test_scalar_provider::value>(), std::move(semantic)) &&
               dispatch.add(hg::cpp_scalar_runtime_type<test_scalar_provider::value>(), std::move(runtime)) &&
               dispatch.add(test_scalar_provider::canonicalizing_runtime_type(), std::move(unprojected_runtime));
    }();
    return registered;
}

void register_owned_queue_operations(const hg::TimeSeriesRuntimeType &runtime_type) {
    auto &dispatch = hg::TimeSeriesDispatch<hg::TimeSeriesQueueOperations>::instance();
    if (dispatch.find_exact(runtime_type) == nullptr) {
        auto operations = hg::TimeSeriesQueueOperations::for_runtime(
            [](const hg::TimeSeriesRuntimeType &, const literal::TimeSeriesLiteral &,
               hg::ScalarBufferProjectionContext &projection) {
                ++queue_owned_operation_state.project_calls;
                projection.write_bytes(sizeof(hg::i64) + sizeof(std::uint32_t));
                projection.emplace<hg::ScalarValue<>>();
            },
            [](const hg::TimeSeriesRuntimeType &, const literal::TimeSeriesLiteral &literal,
               hg::ScalarBufferWriteContext &writer, hg::allocator &memory) {
                ++queue_owned_operation_state.write_calls;
                auto value_owner = hg::ScalarValue<hg::i64>::from_literal(literal, memory);
                const auto value = value_owner.view().value();
                const auto count = std::uint32_t{1};
                writer.write_bytes(std::as_bytes(std::span{&value, std::size_t{1}}));
                writer.write_bytes(std::as_bytes(std::span{&count, std::size_t{1}}));
                const auto stored = hg::ScalarValue<hg::string>{"provider queue payload that owns allocated storage",
                                                                memory};
                auto payload = hg::ScalarValue<>{stored, memory};
                writer.write(std::move(payload));
                if (queue_owned_operation_state.fail_write) {
                    throw std::runtime_error{"provider queue write failed after an owned payload"};
                }
            },
            [](const hg::TimeSeriesRuntimeType::ConstItem &item, hg::EvaluationTime now, bool incoming_valid,
               hg::util::buffer_reader &reader) {
                ++queue_owned_operation_state.conflict_calls;
                if (incoming_valid) {
                    (void)reader.read_raw<hg::i64>();
                    const auto count = reader.read_raw<std::uint32_t>();
                    for (auto index = std::uint32_t{}; index < count; ++index) {
                        reader.consume<hg::ScalarValue<>>();
                    }
                    return item.last_updated.time() == now;
                }
                return item.last_updated.valid() && item.last_updated.time() == now;
            },
            [](hg::util::buffer_reader &reader, hg::OutputState &output) {
                ++queue_owned_operation_state.apply_calls;
                const auto value = reader.read_raw<hg::i64>();
                const auto count = reader.read_raw<std::uint32_t>();
                for (auto index = std::uint32_t{}; index < count; ++index) {
                    auto payload = reader.read<hg::ScalarValue<>>();
                }
                queue_owned_operation_state.last_applied_value = value;
                if (queue_owned_operation_state.fail_apply) {
                    throw std::runtime_error{"provider queue apply failed after an owned payload"};
                }
                *static_cast<hg::i64 *>(output.mutable_data()) = value;
                output.publish();
            });
        if (!dispatch.add(runtime_type, std::move(operations))) {
            throw std::logic_error{"owned provider queue runtime operations were already registered"};
        }
    }

    if (dispatch.find_exact(runtime_type.type()) == nullptr) {
        auto operations = hg::TimeSeriesQueueOperations::for_type(
            [](const hg::TimeSeriesType &, hg::util::buffer_reader &reader) {
                (void)reader.read_raw<hg::i64>();
                const auto count = reader.read_raw<std::uint32_t>();
                for (auto index = std::uint32_t{}; index < count; ++index) {
                    reader.skip<hg::ScalarValue<>>();
                    ++queue_owned_operation_state.discard_calls;
                }
            });
        if (!dispatch.add(runtime_type.type(), std::move(operations))) {
            throw std::logic_error{"owned provider queue semantic operations were already registered"};
        }
    }
}

void register_default_tick_handlers() {
    static const auto registered = [] {
        using Series = provider::Series<hg::i64>;
        auto &dispatch = hg::TimeSeriesDispatch<hg::TimeSeriesTickOperations>::instance();
        auto semantic = hg::TimeSeriesTickOperations::for_type<Series>(
            write_tick, replay_tick_default, discard_tick);
        auto runtime = hg::TimeSeriesTickOperations::for_write<Series>(write_tick);
        runtime.set_replay<hg::Out<Series, provider::view>>(replay_tick_view);
        return dispatch.add(Series::type(), std::move(semantic)) &&
               dispatch.add(provider::series_view_runtime_type(Series::type()), std::move(runtime));
    }();
    if (!registered) {
        throw std::logic_error{"provider tick handlers could not be registered"};
    }
}

struct TickDelayStorage {
    explicit TickDelayStorage(hg::allocator memory)
        : buffer{hg::util::buffer::chain(256, memory)}, reader{buffer, Series<hg::i64>::type()},
          writer{buffer, memory} {
        register_default_tick_handlers();
    }

    hg::util::buffer buffer;
    hg::TimeSeriesTickReader reader;
    hg::TimeSeriesTickWriter writer;
};

struct OneTickDelay {
    static constexpr bool uses_timed_scheduling = true;

    hg::In<Series<hg::i64>, hg::optional> input;
    hg::Out<Series<hg::i64>, provider::view> output;
    hg::State<TickDelayStorage *> storage;

    void start(hg::EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        *storage = memory.new_object<TickDelayStorage>(memory);
    }

    void evaluate(hg::EvaluationContext *context) const {
        if ((*storage)->reader.has_next()) {
            (*storage)->reader.replay(hg::Out<hg::TS_T>{hg::TimeSeriesOutputBinding{output.output_state()}});
        }

        if ((*storage)->writer.write(input, context->evaluation_time())) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        }
    }

    void stop(hg::EvaluationContext *context) const noexcept {
        auto memory = context->runtime_graph().allocation();
        memory.delete_object(*storage);
        *storage = nullptr;
    }
};

struct Aggregate {
    hg::In<Series<hg::i64>> input;
    hg::Out<Series<hg::i64>> output;

    void evaluate() const { output.set(input.value()); }
};

struct ViewAggregate {
    hg::In<hg::TS<hg::i64>> input;
    hg::Out<Series<hg::i64>, provider::view> output;

    void evaluate() const { output.set(*input); }
};

using ContextAction = std::function<void(hg::EvaluationContext &)>;

struct ContextActionNode {
    hg::Scalar<hg::Opaque<ContextAction *>> action;
    hg::In<hg::TS<hg::i64>> trigger;
    hg::Out<hg::TS<hg::i64>> result;

    void evaluate(hg::EvaluationContext *context) const {
        (**action)(*context);
        result.set(*trigger);
    }
};

} // namespace provider

TEST_CASE("a provider declaration exposes public semantic and runtime customizations",
          "[type][time_series][feature:type-system][declaration:runtime]") {
    static_assert(!details::direct_time_series_output<Out<provider::Series<i64>, provider::view>>);
    using Series = provider::Series<i64>;
    const auto &semantic_type = Series::type();
    const auto &runtime_type = cpp_time_series_runtime_type<Series>();

    CHECK(TypeRegistry::instance().contains(provider::number_type(int_type())));
    CHECK(TypeRegistry::instance().contains(semantic_type));
    CHECK(&runtime_type.type() == &semantic_type);
    CHECK(&resolve_time_series_runtime_type(semantic_type) == &runtime_type);
    CHECK_NOTHROW(register_time_series_runtime_type(runtime_type));

    const auto &canonical_value = cpp_time_series_runtime_type<TS<i64>>();
    const auto &unrelated_value = cpp_time_series_runtime_type<TS<string>>();
    const auto unrelated_runtime_types = std::array<const TimeSeriesRuntimeType *, 1>{&unrelated_value};
    CHECK(&resolve_time_series_runtime_type(TS<i64>::type(), unrelated_runtime_types) == &canonical_value);

    const auto supplied = provider::SeriesRuntimeType{semantic_type};
    const auto supplied_runtime_types = std::array<const TimeSeriesRuntimeType *, 1>{&supplied};
    CHECK(&resolve_time_series_runtime_type(semantic_type, supplied_runtime_types) == &supplied);
    CHECK_THROWS_AS(register_time_series_runtime_type(supplied), std::invalid_argument);

    const auto unresolved = provider::SeriesRuntimeType{provider::Series<hg::SCALAR>::type()};
    CHECK_THROWS_AS(register_time_series_runtime_type(unresolved), std::invalid_argument);

    const auto wrong_value_family = provider::SeriesRuntimeType{TS<i64>::type()};
    CHECK_THROWS_AS(register_time_series_runtime_type(wrong_value_family), std::invalid_argument);

    const auto &wrong_value_component =
        time_series_value_runtime_type(TS<string>::type(), cpp_scalar_runtime_type<i64>());
    CHECK_THROWS_AS(register_time_series_runtime_type(wrong_value_component), std::invalid_argument);

    const auto &wrong_set_component =
        details::time_series_set_runtime_type(TSS<string>::type(), cpp_scalar_runtime_type<i64>());
    CHECK_THROWS_AS(register_time_series_runtime_type(wrong_set_component), std::invalid_argument);

    const auto &wrong_dictionary_component = details::time_series_dictionary_runtime_type(
        TSD<i64, TS<string>>::type(), cpp_scalar_runtime_type<string>(), cpp_time_series_runtime_type<TS<string>>());
    CHECK_THROWS_AS(register_time_series_runtime_type(wrong_dictionary_component), std::invalid_argument);
}

TEST_CASE("registered time-series runtimes take precedence over semantic defaults",
          "[type][time_series][feature:type-system][declaration:runtime]") {
    using Series = provider::Series<test_scalar_provider::layout_value, TimeSeriesGuarantee::final>;
    const auto &semantic_type = Series::type();
    static const auto supplied = provider::SeriesRuntimeType{semantic_type};

    register_time_series_runtime_type(supplied);
    provider::series_runtime_type_calls = 0;
    provider::series_runtime_type_construction_calls = 0;

    const auto &runtime_type = resolve_time_series_runtime_type(semantic_type);

    CHECK(&runtime_type == &supplied);
    CHECK(provider::series_runtime_type_calls == 0);
    CHECK(provider::series_runtime_type_construction_calls == 0);

    const auto &default_runtime_type = resolve_default_time_series_runtime_type(semantic_type);

    CHECK(&default_runtime_type != &supplied);
    CHECK(provider::series_runtime_type_calls > 0);
    CHECK(provider::series_runtime_type_construction_calls > 0);
}

TEST_CASE("time-series runtime resolution applies nested scalar overrides",
          "[type][time_series][feature:type-system][declaration:runtime]") {
    const auto &first_scalar = test_scalar_provider::canonicalizing_runtime_type();
    const auto &second_scalar = test_scalar_provider::immutable_snapshot_runtime_type();
    const auto first_available = std::array<const ScalarRuntimeType *, 1>{&first_scalar};
    const auto second_available = std::array<const ScalarRuntimeType *, 1>{&second_scalar};
    const auto &default_scalar = resolve_default_scalar_runtime_type(cpp_scalar_type<test_scalar_provider::value>());

    using ListSeries = TS<List<test_scalar_provider::value>>;
    const auto &first_list_series_runtime = resolve_time_series_runtime_type(ListSeries::type(), {}, first_available);
    const auto &first_list_runtime = static_cast<const ScalarListRuntimeType &>(
        static_cast<const TimeSeriesValueRuntimeType &>(first_list_series_runtime).scalar_runtime_type());
    const auto &second_list_series_runtime = resolve_time_series_runtime_type(ListSeries::type(), {}, second_available);
    const auto &second_list_runtime = static_cast<const ScalarListRuntimeType &>(
        static_cast<const TimeSeriesValueRuntimeType &>(second_list_series_runtime).scalar_runtime_type());

    CHECK(&first_list_runtime.item_runtime_type() == &first_scalar);
    CHECK(&second_list_runtime.item_runtime_type() == &second_scalar);
    CHECK(first_list_runtime.item_runtime_type().size() != second_list_runtime.item_runtime_type().size());
    CHECK(&resolve_time_series_runtime_type(ListSeries::type(), {}, first_available) == &first_list_series_runtime);
    CHECK(&resolve_time_series_runtime_type(ListSeries::type(), {}, second_available) == &second_list_series_runtime);

    const auto &default_list_series_runtime = resolve_default_time_series_runtime_type(ListSeries::type());
    const auto &default_list_runtime = static_cast<const ScalarListRuntimeType &>(
        static_cast<const TimeSeriesValueRuntimeType &>(default_list_series_runtime).scalar_runtime_type());
    CHECK(&default_list_runtime.item_runtime_type() == &default_scalar);
    CHECK(&resolve_default_time_series_runtime_type(ListSeries::type()) == &default_list_series_runtime);

    using Bundle = provider::ProviderValueTimeSeriesBundle;
    const auto &first_bundle_runtime = resolve_time_series_runtime_type(Bundle::type(), {}, first_available);
    const auto &first_value_runtime = static_cast<const TimeSeriesValueRuntimeType &>(
        first_bundle_runtime.item_layout(0).runtime_type);
    const auto &second_bundle_runtime = resolve_time_series_runtime_type(Bundle::type(), {}, second_available);
    const auto &second_value_runtime = static_cast<const TimeSeriesValueRuntimeType &>(
        second_bundle_runtime.item_layout(0).runtime_type);

    CHECK(&first_value_runtime.scalar_runtime_type() == &first_scalar);
    CHECK(&second_value_runtime.scalar_runtime_type() == &second_scalar);
    CHECK(first_value_runtime.value_size() != second_value_runtime.value_size());
    CHECK(&resolve_time_series_runtime_type(Bundle::type(), {}, first_available) == &first_bundle_runtime);
    CHECK(&resolve_time_series_runtime_type(Bundle::type(), {}, second_available) == &second_bundle_runtime);

    const auto &default_bundle_runtime = resolve_default_time_series_runtime_type(Bundle::type());
    const auto &default_value_runtime = static_cast<const TimeSeriesValueRuntimeType &>(
        default_bundle_runtime.item_layout(0).runtime_type);
    CHECK(&default_value_runtime.scalar_runtime_type() == &default_scalar);
    CHECK(&resolve_default_time_series_runtime_type(Bundle::type()) == &default_bundle_runtime);
}

TEST_CASE("a plain list parameter reads values from composed item storage",
          "[evaluation][scalar][list][feature:node-api][feature:scalar-storage]") {
    using Value = test_scalar_provider::value;

    const auto item = ScalarValue<Value>{Value{23}};
    auto item_data = details::scalar_data(item);
    const auto available = std::array<const ScalarRuntimeType *, 1>{
        &test_scalar_provider::immutable_snapshot_runtime_type()};
    const auto &runtime_type = resolve_scalar_runtime_type(cpp_scalar_type<List<Value>>(), available);
    const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                              allocator &memory) {
        const auto &list_runtime = static_cast<const ScalarListRuntimeType &>(runtime_type);
        list_runtime.construct_initial_value(destination);
        list_runtime.append(destination, *static_cast<const ScalarData *>(context), memory);
    };
    const auto values = ScalarValue<>::from_construction(runtime_type, {&item_data, construct});
    const auto input = values.view();
    const auto inspect = node([](List<Value> list) { return static_cast<i64>(list[0].get()); });
    const auto forward = node([](List<Value> list) { return list; });
    const auto forward_and_inspect = [&] { return inspect(forward(input)); };

    CHECK(hg::run_graph(inspect, input).equals<i64>({23}));
    CHECK(hg::run_graph(forward_and_inspect).equals<i64>({23}));
}

TEST_CASE("plain set and dictionary parameters read provider-backed items",
          "[evaluation][scalar][set][dict][feature:node-api][feature:scalar-storage]") {
    using Value = test_scalar_provider::value;
    using View = test_scalar_provider::value_view;

    auto first_storage = test_scalar_provider::storage{23};
    auto second_storage = test_scalar_provider::storage{37};
    const auto values = std::array{View{std::addressof(first_storage.number)},
                                   View{std::addressof(second_storage.number)}};
    const auto set = ScalarValue<Set<Value>>{values};
    const auto dictionary = ScalarValue<Dict<i64, Value>>{
        std::array{std::pair{i64{1}, values[0]}, std::pair{i64{2}, values[1]}}};
    const auto set_sum = node([](Set<Value> items) {
        auto result = i64{};
        for (const auto item : items) {
            result += item.get();
        }
        return result;
    });
    const auto dict_sum = node([](Dict<i64, Value> items) { return items.at(1).get() + items.at(2).get(); });

    CHECK(hg::run_graph(set_sum, set).equals<i64>({60}));
    CHECK(hg::run_graph(dict_sum, dictionary).equals<i64>({60}));
}

struct ProviderCollectionState {
    State<Set<test_scalar_provider::value>> values;
    State<Dict<i64, test_scalar_provider::value>> dictionary;
    Out<TS<i64>> output;

    static constexpr bool schedule_on_start = true;

    void start() const {
        (void)values->insert(test_scalar_provider::value{23});
        (void)values->insert(test_scalar_provider::value{37});
        dictionary->insert_or_assign(1, test_scalar_provider::value{23});
        dictionary->insert_or_assign(2, test_scalar_provider::value{37});

        auto set_sum = i64{};
        for (const auto value : *values) {
            set_sum += value.get();
        }
        output.set(static_cast<i64>(values->size()) + set_sum + dictionary->at(2).get());
    }

    void evaluate() const {}
};

TEST_CASE("state mutates and reads collections of provider values",
          "[evaluation][state][scalar][set][dict][feature:scalar-storage]") {
    const auto state = node<ProviderCollectionState>();

    CHECK(hg::run_graph([&] { return state(); }).equals<i64>({99}));
}

TEST_CASE("resolved built-in time-series types provide default runtime factories",
          "[type][time_series][feature:type-system][declaration:runtime]") {
    using Series = TS<i64>;
    using Reference = REF<Series>;
    using List = TSL<Series, 2>;
    using Set = TSS<i64>;
    using Dictionary = TSD<i64, Series>;
    using Bundle = provider::ProviderValueTimeSeriesBundle;

    const auto check_default = [](const TimeSeriesType &type) {
        CHECK(type.default_runtime_type_factory() != nullptr);
        CHECK(&resolve_default_time_series_runtime_type(type).type() == &type);
    };

    check_default(Series::type());
    check_default(Reference::type());
    check_default(List::type());
    check_default(Set::type());
    check_default(Dictionary::type());
    check_default(Bundle::type());
}

TEST_CASE("ordinary aggregate runtime resolution composes registered child runtimes",
          "[type][time_series][feature:type-system][declaration:runtime]") {
    using Child = TS<test_scalar_provider::value, TimeSeriesGuarantee::final>;
    using Outer = TSL<Child, 1>;

    const auto &alternate = time_series_value_runtime_type(
        Child::type(), test_scalar_provider::immutable_snapshot_runtime_type());
    register_time_series_runtime_type(alternate);

    const auto &outer = resolve_time_series_runtime_type(Outer::type());

    CHECK(&outer.item_runtime_type(0) == &alternate);

    const auto &default_child = resolve_default_time_series_runtime_type(Child::type());
    const auto &default_outer = resolve_default_time_series_runtime_type(Outer::type());

    CHECK(&default_outer.item_runtime_type(0) == &default_child);
    CHECK(&default_outer.item_runtime_type(0) != &alternate);
}

TEST_CASE("typed extension inputs defer default runtime lookup until wiring",
          "[testing][evaluation][feature:test-graph][series:generic]") {
    using EmptySeries = provider::Series<test_scalar_provider::layout_value, TimeSeriesGuarantee::deduplicated>;
    using SkippedSeries = provider::Series<test_scalar_provider::copy_only_value>;
    const auto identity = [](wp<> input) { return input; };

    provider::series_runtime_type_calls = 0;
    provider::series_runtime_type_construction_calls = 0;
    const auto empty_input = input<EmptySeries>({});
    CHECK(provider::series_runtime_type_calls == 0);
    CHECK(provider::series_runtime_type_construction_calls == 0);
    const auto empty = run_graph(identity, empty_input);
    CHECK(provider::series_runtime_type_calls > 0);
    CHECK(provider::series_runtime_type_construction_calls > 0);
    CHECK(empty.equals({literal::SKIP}));

    provider::series_runtime_type_calls = 0;
    provider::series_runtime_type_construction_calls = 0;
    REQUIRE(TimeSeriesDispatch<TimeSeriesLiteralOperations>::instance().add(
        SkippedSeries::type(),
        TimeSeriesLiteralOperations{&provider::apply_provider_literal<Out<SkippedSeries>>}));
    const auto skipped_input = input<SkippedSeries>({literal::SKIP});
    CHECK(provider::series_runtime_type_calls == 0);
    CHECK(provider::series_runtime_type_construction_calls == 0);
    const auto skipped = run_graph(identity, skipped_input);
    CHECK(provider::series_runtime_type_calls > 0);
    CHECK(provider::series_runtime_type_construction_calls > 0);
    CHECK(skipped.equals({literal::SKIP}));
}

TEST_CASE("scalar literal construction dispatches by runtime then semantic type",
          "[feature:scalar-api][scalar:opaque][declaration:runtime]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_scalar_literal_handlers());

    const auto source = i64{7};
    const auto literal_fields = std::array{literal::ScalarLiteral(source)};
    const auto literal = literal::ScalarLiteral{std::span{literal_fields}};
    provider::scalar_literal_semantic_calls = 0;
    provider::scalar_literal_runtime_calls = 0;

    const auto semantic = ScalarValue<>::from_literal(test_scalar_provider::preserving_runtime_type(), literal);
    CHECK(scalar_cast<Value>(semantic.view()).value().get() == 17);
    CHECK(provider::scalar_literal_semantic_calls == 1);
    CHECK(provider::scalar_literal_runtime_calls == 0);

    const auto exact = ScalarValue<>::from_literal(test_scalar_provider::canonicalizing_runtime_type(), literal);
    CHECK(scalar_cast<Value>(exact.view()).value().get() == 107);
    CHECK(provider::scalar_literal_semantic_calls == 1);
    CHECK(provider::scalar_literal_runtime_calls == 1);

    const auto typed = ScalarValue<Value>::from_literal(literal);
    CHECK(typed.view().value().get() == 17);
    CHECK(provider::scalar_literal_semantic_calls == 2);
}

TEST_CASE("scalar literal extension handlers construct nested collection items",
          "[feature:scalar-api][scalar:list][declaration:runtime]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_scalar_literal_handlers());

    const auto values = ScalarValue<List<Value>>::from_literal({{i64{3}}, {i64{9}}});
    const auto list = values.view();

    REQUIRE(list.size() == 2);
    CHECK(list[0].value().get() == 13);
    CHECK(list[1].value().get() == 19);
}

TEST_CASE("extension sentinels reach scalar literal providers through time-series and nested payloads",
          "[feature:scalar-api][feature:time-series-storage][series:value][scalar:opaque]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_scalar_literal_handlers());

    const auto instruction = literal::ScalarLiteral(*test_shared_literal_sentinel::extension_call());
    const auto extension_fields = std::array{instruction};
    const auto extension_literal = literal::ScalarLiteral{std::span{extension_fields}};
    provider::expected_scalar_literal = &extension_literal;
    provider::scalar_literal_address_matches = false;
    const auto scalar = ScalarValue<Value>::from_literal(extension_literal);
    CHECK(scalar.view().value().get() == 81);
    CHECK(provider::scalar_literal_address_matches);

    const auto &runtime_type = cpp_time_series_runtime_type<TS<Value>>();
    auto last_updated = TimeSeriesState{};
    auto output_storage = test_scalar_provider::storage{};
    auto output_state = OutputState{runtime_type};
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    output_state.bind(last_updated, &output_storage, evaluation_time);
    auto output = Out<TS<Value>>{TimeSeriesOutputBinding{output_state}};
    provider::expected_scalar_literal = &extension_literal;
    provider::scalar_literal_address_matches = false;
    auto memory = allocator{};
    auto *allocation_owner = details::ScalarAllocationPool::create(memory);
    auto release_allocation_owner = util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
    const auto allocation_context = details::ScalarAllocationContext{memory, *allocation_owner, &output_storage, 0};
    output.apply(extension_literal);
    CHECK(output_storage.number == 81);
    CHECK(provider::scalar_literal_address_matches);

    const auto nested_instruction = literal::ScalarLiteral(*test_shared_literal_sentinel::extension_call());
    const auto nested_payload_fields = std::array{nested_instruction};
    const auto nested_payload = literal::ScalarLiteral{std::span{nested_payload_fields}};
    const auto nested_fields = std::array{nested_payload};
    const auto nested_literal = literal::ScalarLiteral{std::span{nested_fields}};
    provider::expected_scalar_literal = &nested_fields.front();
    provider::scalar_literal_address_matches = false;
    const auto nested = ScalarValue<List<Value>>::from_literal(nested_literal);
    REQUIRE(nested.view().size() == 1);
    CHECK(nested.view()[0].value().get() == 81);
    CHECK(provider::scalar_literal_address_matches);
}

TEST_CASE("extension time-series handlers consume shared sentinel instructions",
          "[feature:time-series-view][feature:test-graph][series:value]") {
    using Series = provider::RuntimeOutputSeries;
    REQUIRE(provider::register_time_series_literal_handlers());

    const auto &runtime_type = provider::series_view_runtime_type(Series::type());
    auto last_updated = TimeSeriesState{};
    auto value = provider::SeriesViewStorage{};
    auto state = OutputState{runtime_type};
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    state.bind(last_updated, &value, evaluation_time);
    auto output = Out<TS_T>{TimeSeriesOutputBinding{state}};

    provider::time_series_literal_runtime_calls = 0;
    output.apply(literal::TimeSeriesLiteral(*test_shared_literal_sentinel::extension_call()));

    CHECK(value.value == 71);
    CHECK(last_updated.valid());
    CHECK(provider::time_series_literal_runtime_calls == 1);
}

TEST_CASE("scalar literal construction rejects unsupported destinations and releases failed allocations",
          "[feature:scalar-api][scalar:opaque][declaration:runtime]") {
    REQUIRE(provider::register_scalar_literal_handlers());
    const auto source = i64{7};
    const auto fields = std::array{literal::ScalarLiteral(source)};
    const auto literal = literal::ScalarLiteral{std::span{fields}};

    CHECK_THROWS_AS((ScalarValue<>::from_literal(cpp_scalar_runtime_type<i64>(), literal)), std::invalid_argument);

    auto resource = counting_memory_resource{};
    auto memory = allocator{resource};
    CHECK_THROWS_AS(
        (ScalarValue<>::from_literal(test_scalar_provider::preserving_copy_only_runtime_type(), literal, memory)),
        std::runtime_error);
    CHECK(resource.allocations() == 0);
}

TEST_CASE("erased time-series literal updates use runtime handlers and publish through collections",
          "[feature:time-series-view][feature:test-graph][series:fixed-tsl][declaration:runtime]") {
    using Series = provider::RuntimeOutputSeries;
    REQUIRE(provider::register_time_series_literal_handlers());

    const auto &runtime_type = provider::series_view_runtime_type(Series::type());
    auto last_updated = TimeSeriesState{};
    auto value = provider::SeriesViewStorage{};
    auto state = OutputState{runtime_type};
    const auto time = MIN_DT + std::chrono::microseconds{1};
    state.bind(last_updated, &value, time);
    auto output = Out<TS_T>{TimeSeriesOutputBinding{state}};

    provider::time_series_literal_runtime_calls = 0;
    provider::time_series_literal_semantic_calls = 0;
    output.apply(literal::TimeSeriesLiteral(i64{12}));

    CHECK(value.value == 12);
    CHECK(last_updated.valid());
    CHECK(last_updated.time() == time);
    CHECK(provider::time_series_literal_runtime_calls == 1);
    CHECK(provider::time_series_literal_semantic_calls == 0);

    const auto make_list =
        node([](In<TS<i64>> input, Out<TSL<Series, 1>> output) { output.apply({{i64{0}, input.value()}}); });

    const auto consume = node([](In<TSL<Series, 1>> input, Out<TS<i64>> output) { output.set(input[0].value()); });

    const auto graph = [&](wp<TS<i64>> input) { return consume(make_list(input)); };

    provider::time_series_literal_semantic_calls = 0;
    const auto result = hg::run_graph(graph, {4, 8});
    CHECK(result.equals<i64>({4, 8}));
    CHECK(provider::time_series_literal_semantic_calls == 2);
}

TEST_CASE("time-series literal providers receive markers and missing handlers fail",
          "[feature:time-series-view][series:value][declaration:runtime]") {
    using Series = provider::RuntimeOutputSeries;
    REQUIRE(provider::register_time_series_literal_handlers());

    auto last_updated = TimeSeriesState{};
    auto value = i64{};
    auto state = OutputState{provider::series_runtime_type(Series::type())};
    const auto time = MIN_DT + std::chrono::microseconds{1};
    state.bind(last_updated, &value, time);
    const auto output = Out<TS_T>{TimeSeriesOutputBinding{state}};

    provider::time_series_literal_skip_calls = 0;
    provider::time_series_literal_invalid_calls = 0;
    output.apply(literal::TimeSeriesLiteral(literal::SKIP));
    CHECK(provider::time_series_literal_skip_calls == 1);
    CHECK_FALSE(last_updated.valid());

    output.apply(literal::TimeSeriesLiteral(i64{12}));
    CHECK(last_updated.valid());
    CHECK(value == 12);
    output.apply(literal::TimeSeriesLiteral(literal::INVALID));
    CHECK(provider::time_series_literal_invalid_calls == 1);
    CHECK_FALSE(last_updated.valid());

    using UnsupportedSeries = provider::Series<provider::Number<double>>;
    auto unsupported_value = i64{};
    auto unsupported_state = OutputState{provider::series_runtime_type(UnsupportedSeries::type())};
    unsupported_state.bind(last_updated, &unsupported_value, time);
    const auto unsupported = Out<TS_T>{TimeSeriesOutputBinding{unsupported_state}};
    CHECK_THROWS_AS(unsupported.apply(literal::TimeSeriesLiteral(i64{1})), std::invalid_argument);
}

TEST_CASE("an extension time series limits its leaf guarantee through its factory",
          "[type][time_series][feature:type-system][declaration:runtime]"
          "[guarantee:final][guarantee:const]") {
    const auto &source = provider::series_type(int64_type(), TimeSeriesGuarantee::const_);

    CHECK(&source.with_guarantee_limit(TimeSeriesGuarantee::final) ==
          &provider::series_type(int64_type(), TimeSeriesGuarantee::final));
    CHECK(&source.with_guarantee_limit(TimeSeriesGuarantee::const_) == &source);
}

TEST_CASE("provider inputs and configured outputs bind through public owners",
          "[value][time_series][feature:time-series-view]") {
    using Series = provider::Series<i64>;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_value = i64{17};
    const auto input_state = TimeSeriesState{time};
    const auto input_data =
        TimeSeriesInputData{cpp_time_series_runtime_type<Series>(), input_state, &input_value, true};
    const auto input = In<Series>{input_data};

    CHECK(input.valid());
    CHECK(input.modified());
    CHECK(input.value() == 17);

    auto output_time = TimeSeriesState{};
    auto output_value = i64{};
    auto state = OutputState{cpp_time_series_runtime_type<Series>()};
    state.bind(output_time, &output_value, time);
    auto output = Out<Series>{TimeSeriesOutputBinding{state}};
    output.set(23);

    CHECK(output_value == 23);
    CHECK(output_time.time() == time);

    const auto erased_input = In<TS_T>{input_data};
    CHECK_THROWS_AS(erased_input.as<TS<string>>(), std::bad_cast);
    auto input_visited = false;
    erased_input.visit(
        [&](const In<TS_T> *value) {
            input_visited = &value->runtime_type() == &cpp_time_series_runtime_type<Series>();
        },
        ddv::noop);
    const auto input_result = erased_input.visit([](const In<TS_T> *value) { return value->valid(); }, ddv::noop);

    auto erased_output = Out<TS_T>{TimeSeriesOutputBinding{state}};
    auto output_visited = false;
    erased_output.visit(
        [&](const Out<TS_T> *value) {
            output_visited = &value->runtime_type() == &cpp_time_series_runtime_type<Series>();
        },
        ddv::noop);
    const auto output_result = erased_output.visit([](const Out<TS_T> *value) { return value->valid(); }, ddv::noop);

    CHECK(input_visited);
    CHECK(output_visited);
    REQUIRE(input_result);
    REQUIRE(output_result);
    CHECK(*input_result);
    CHECK(*output_result);
}

TEST_CASE("provider input casts accept compatible generic declarations",
          "[value][time_series][feature:time-series-view][series:generic][declaration:generic]") {
    using Series = provider::Series<i64>;
    using GenericSeries = provider::Series<hg::SCALAR>;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto value = i64{17};
    const auto state = TimeSeriesState{time};
    const auto data = TimeSeriesInputData{cpp_time_series_runtime_type<Series>(), state, &value, true};
    const auto erased_input = In<TS_T>{data};

    const auto generic_input = erased_input.as<GenericSeries>();
    CHECK(generic_input.value() == 17);
    CHECK(&generic_input.runtime_type() == &cpp_time_series_runtime_type<Series>());
    CHECK(&generic_input.runtime_type().type() == &Series::type());
    CHECK_THROWS_AS(erased_input.as<TS<hg::SCALAR>>(), std::bad_cast);
}

TEST_CASE("tick write dispatch reaches provider-defined time series",
          "[evaluation][feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::Series<i64>;
    provider::register_default_tick_handlers();
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input_data =
        TimeSeriesInputData{cpp_time_series_runtime_type<Series>(), input_state, &input_value, true};
    const auto input = In<Series>{input_data};

    const auto buffer = util::buffer::chain(256);
    auto writer = TimeSeriesTickWriter{buffer};
    provider::written_tick_count = 0;

    CHECK(writer.write(input, time));
    CHECK(provider::written_tick_count == 1);
    auto reader = TimeSeriesTickReader{buffer, Series::type()};
    const auto output_time = time + std::chrono::microseconds{1};
    auto output_last_updated = TimeSeriesState{};
    auto output_value = provider::SeriesViewStorage{};
    auto output_state = OutputState{provider::series_view_runtime_type(Series::type())};
    output_state.bind(output_last_updated, &output_value, output_time);
    auto output = Out<TS_T>{TimeSeriesOutputBinding{output_state}};

    CHECK(reader.replay(output));
    CHECK(output_last_updated.valid());
    CHECK(output_last_updated.time() == output_time);
    CHECK(output_value.value == 17);
}

TEST_CASE("run_graph captures provider time series with registered literal comparison",
          "[testing][evaluation][feature:test-graph][series:generic][declaration:concrete]") {
    using Series = provider::Series<i64>;
    provider::register_default_tick_handlers();

    auto comparison = testing::TickLiteralComparison{
        .compare = [](util::buffer_reader &reader, const TimeSeriesType &, const literal::TimeSeriesLiteral &expected) {
            ++provider::run_graph_comparison_count;
            const auto actual = reader.read_raw<i64>();
            auto memory = allocator{};
            const auto tagged = literal::TaggedLiteral::from(expected);
            const auto &value = tagged && tagged->sentinel == literal::REMOVED ? tagged->argument : expected;
            const auto wanted = ScalarValue<i64>::from_literal(value, memory);
            return wanted.view().value() == actual;
        }};
    auto &comparison_dispatch = TimeSeriesDispatch<testing::TickLiteralComparison>::instance();
    REQUIRE(comparison_dispatch.add(Series::type(), std::move(comparison)));

    const auto publish = node([](In<TS<i64>> input, Out<Series> output) {
        if (*input == -1) {
            output.invalidate();
            return;
        }
        output.set(*input);
    });

    const auto graph = [&](wp<TS<i64>> input) { return publish(input); };
    const auto ticks = std::array<i64, 3>{17, -1, 31};
    provider::written_tick_count = 0;
    provider::discarded_tick_count = 0;
    provider::run_graph_comparison_count = 0;

    {
        const auto result = hg::run_graph(graph, ticks);
        CHECK(result.equals({17, literal::INVALID, 31}));
        CHECK(provider::run_graph_comparison_count == 2);
        CHECK_FALSE(result.equals({17, literal::INVALID, 32}));
        CHECK(provider::run_graph_comparison_count == 4);
        CHECK(result.equals({17, literal::INVALID, 31}));
        CHECK(provider::run_graph_comparison_count == 6);
    }

    CHECK(provider::written_tick_count == 2);
    CHECK(provider::discarded_tick_count == 2);

    const auto publish_dictionary =
        node([](In<TS<i64>> input, Out<TSD<i64, Series>> output) { output[1].set(*input); });

    const auto dictionary_graph = [&](wp<TS<i64>> input) { return publish_dictionary(input); };
    const auto dictionary_ticks = std::array<i64, 1>{17};
    provider::run_graph_comparison_count = 0;
    const auto dictionary_result = hg::run_graph(dictionary_graph, dictionary_ticks);
    CHECK(dictionary_result.equals({{{1, literal::REMOVED(17)}}}));
    CHECK(provider::run_graph_comparison_count == 1);
}

TEST_CASE("run_graph compares provider scalar values in nested time-series inputs",
          "[testing][evaluation][feature:test-graph][series:generic][series:tsd][scalar:opaque]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_scalar_literal_handlers());
    REQUIRE(provider::register_provider_scalar_buffer_handlers());

    const auto identity = [](wp<> input) { return wp<>{input}; };
    const auto series = hg::run_graph(identity, hg::input<TS<Value>>({{7}, {9}}));

    const auto dictionary =
        hg::run_graph(identity, hg::input<TSD<i64, TS<Value>>>({{{1, {7}}}, {{1, {9}}}}));

    CHECK(series.equals({{7}, {9}}));
    CHECK(dictionary.equals({{{1, {7}}}, {{1, {9}}}}));
}

TEST_CASE("run_graph accepts raw provider scalar values and preserves explicit histories",
          "[testing][evaluation][feature:test-graph][series:value][scalar:opaque]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_scalar_literal_handlers());

    const auto read = node([](In<TS<Value>> input) { return input.value().get(); });
    provider::scalar_literal_semantic_calls = 0;

    const auto initial_scalar = run_graph(read, Value{7});
    const auto direct_constant = run_graph([&] { return read(operators::const_(Value{7})); });

    CHECK(direct_constant.equals<i64>({7}));
    CHECK(initial_scalar.equals<i64>({7}));
    CHECK(provider::scalar_literal_semantic_calls == 0);

    const auto initial = run_graph(read, {7});

    CHECK(initial.equals<i64>({17}));
    CHECK(provider::scalar_literal_semantic_calls == 1);

    provider::scalar_literal_semantic_calls = 0;
    const auto history = run_graph(read, ticks({{7}, {9}}));

    CHECK(history.equals<i64>({17, 19}));
    CHECK(provider::scalar_literal_semantic_calls == 2);
}

TEST_CASE("a provider i64 tick uses a nine-byte record",
          "[feature:time-series-storage][series:generic][declaration:concrete][scalar:i64]") {
    using Series = provider::Series<i64>;
    provider::register_default_tick_handlers();
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input =
        In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value, true}};

    const auto buffer = util::buffer::contiguous(32);
    auto writer = TimeSeriesTickWriter{buffer};

    REQUIRE(writer.write(input, time));
    CHECK(buffer.bytes().size() == 1 + sizeof(input_value));
    auto reader = TimeSeriesTickReader{buffer, Series::type()};
    CHECK(reader.discard());
}

TEST_CASE("provider scalar buffer actions can use different exact type registrations",
          "[feature:time-series-storage][series:value][scalar:generic][declaration:concrete]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
    const auto *semantic = dispatch.find_exact(cpp_scalar_type<Value>());
    const auto *runtime = dispatch.find_exact(cpp_scalar_runtime_type<Value>());
    REQUIRE(semantic != nullptr);
    REQUIRE(runtime != nullptr);
    CHECK_FALSE(semantic->has_write());
    CHECK(semantic->has_read());
    CHECK(semantic->has_discard());
    CHECK(runtime->has_write());
    CHECK_FALSE(runtime->has_read());
    CHECK_FALSE(runtime->has_discard());

    provider::scalar_tick_state = {};
    const auto time = MIN_DT + std::chrono::microseconds{1};
    const auto input_state = TimeSeriesState{time};
    const auto input_storage = test_scalar_provider::storage{17};
    const auto input = In<TS<Value>>{
        TimeSeriesInputData{cpp_time_series_runtime_type<TS<Value>>(), input_state, &input_storage, true}};
    const auto buffer = util::buffer::contiguous(32);
    auto writer = TimeSeriesTickWriter{buffer};
    REQUIRE(writer.write(input, time));
    CHECK(buffer.bytes().size() == 1 + sizeof(int));

    auto output_time = TimeSeriesState{};
    auto output_storage = test_scalar_provider::storage{};
    auto output_state = OutputState{cpp_time_series_runtime_type<TS<Value>>()};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_storage, evaluation_time);
    const auto output = Out<TS<Value>>{TimeSeriesOutputBinding{output_state}};
    auto reader = TimeSeriesTickReader{buffer, TS<Value>::type()};

    CHECK(reader.replay(output));
    CHECK(output_storage.number == 17);
    CHECK(provider::scalar_tick_state.discards == 1);
    CHECK_FALSE(reader.has_next());
}

TEST_CASE("queue collection inspection stops at its first conflict",
          "[feature:time-series-storage][series:tsb][queue][transition:update]") {
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    provider::scalar_tick_state = {};

    using Series = provider::QueueConflictSeries;
    const auto previous_time = MIN_DT + std::chrono::microseconds{1};
    const auto evaluation_time = previous_time + std::chrono::microseconds{1};
    auto memory_resource = std::pmr::monotonic_buffer_resource{};
    auto allocator = hg::allocator{memory_resource};
    const auto &runtime_type = cpp_time_series_runtime_type<Series>();

    auto *input_storage = allocator.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
    runtime_type.construct_runtime_value(input_storage, allocator);
    auto destroy_input = util::scope_exit{[&]() noexcept {
        runtime_type.destroy_value(input_storage, allocator);
        allocator.deallocate_bytes(input_storage, runtime_type.value_size(), runtime_type.value_alignment());
    }};
    auto input_time = TimeSeriesState{evaluation_time};
    auto first_input = runtime_type.item(input_storage, 0);
    first_input.last_updated.publish(evaluation_time);
    *static_cast<i64 *>(first_input.value) = 42;
    auto later_input = runtime_type.item(input_storage, 1);
    later_input.last_updated.publish(evaluation_time);
    static_cast<test_scalar_provider::storage *>(later_input.value)->number = 17;
    REQUIRE(runtime_type.mark_item_modified(input_storage, 0, evaluation_time, false, allocator));
    REQUIRE(runtime_type.mark_item_modified(input_storage, 1, evaluation_time, false, allocator));

    const auto input = In<Series>{TimeSeriesInputData{runtime_type, input_time, input_storage, true}};
    const auto buffer = util::buffer::contiguous(128);
    auto writer = TimeSeriesTickWriter{buffer};
    REQUIRE(writer.write(input, evaluation_time));

    auto *output_storage = allocator.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
    runtime_type.construct_runtime_value(output_storage, allocator);
    auto destroy_output = util::scope_exit{[&]() noexcept {
        runtime_type.destroy_value(output_storage, allocator);
        allocator.deallocate_bytes(output_storage, runtime_type.value_size(), runtime_type.value_alignment());
    }};
    auto output_time = TimeSeriesState{evaluation_time};
    auto first_output = runtime_type.item(output_storage, 0);
    first_output.last_updated.publish(evaluation_time);
    auto later_output = runtime_type.item(output_storage, 1);
    later_output.last_updated.publish(previous_time);

    auto output = OutputState{runtime_type};
    output.bind(output_time, output_storage, evaluation_time);
    auto reader = util::buffer_reader{buffer};
    const auto pending_size = reader.readable().size();
    const auto reads_before = provider::scalar_tick_state.reads;

    CHECK_FALSE(details::QueueTickApply{reader, QueueMode::standard}.apply(output));
    CHECK(reader.readable().size() == pending_size);
    CHECK(provider::scalar_tick_state.reads == reads_before);
}

TEST_CASE("queue providers project, inspect, and apply their payloads",
          "[feature:time-series-storage][series:generic][declaration:concrete][queue]") {
    using Series = provider::Series<i64>;
    const auto &runtime_type = provider::series_runtime_type(Series::type());
    provider::queue_operation_state = {};
    provider::register_queue_operations(runtime_type);

    const auto previous_time = MIN_DT + std::chrono::microseconds{1};
    const auto evaluation_time = previous_time + std::chrono::microseconds{1};
    auto buffer_writer_family = util::concurrent_buffer_writer{128, 4};
    auto buffer = buffer_writer_family.current_block();
    auto writer = details::QueueMessageWriter{buffer_writer_family, 43, runtime_type};
    REQUIRE(writer.write(literal::TimeSeriesLiteral(i64{37})));
    CHECK(provider::queue_operation_state.projected_type == &runtime_type);
    CHECK(provider::queue_operation_state.written_type == &runtime_type);
    CHECK(provider::queue_operation_state.project_calls == 2);
    CHECK(provider::queue_operation_state.write_calls == 1);

    auto output_time = TimeSeriesState{evaluation_time};
    auto output_value = i64{5};
    auto output_state = OutputState{runtime_type};
    output_state.bind(output_time, &output_value, evaluation_time);
    auto reader = details::QueueMessageReader{buffer};

    CHECK_FALSE(reader.apply(output_state, QueueMode::standard));
    CHECK(reader.next_target() == 43);
    CHECK(provider::queue_operation_state.conflict_calls == 1);
    CHECK(provider::queue_operation_state.last_incoming_valid);
    CHECK(provider::queue_operation_state.apply_calls == 0);

    output_time.publish(previous_time);
    REQUIRE(reader.apply(output_state, QueueMode::standard));
    CHECK(output_value == 37);
    CHECK(output_time.time() == evaluation_time);
    CHECK(provider::queue_operation_state.conflict_calls == 2);
    CHECK(provider::queue_operation_state.apply_calls == 1);
    CHECK_FALSE(reader.next_target());
}

TEST_CASE("queue providers apply invalidation and discard encoded payloads",
          "[feature:time-series-storage][series:generic][declaration:concrete][queue]") {
    using Series = provider::Series<i64>;
    const auto &runtime_type = provider::series_runtime_type(Series::type());
    provider::queue_operation_state = {};
    provider::register_queue_operations(runtime_type);

    const auto previous_time = MIN_DT + std::chrono::microseconds{1};
    const auto evaluation_time = previous_time + std::chrono::microseconds{1};
    auto output_time = TimeSeriesState{evaluation_time};
    auto output_value = i64{5};
    auto output_state = OutputState{runtime_type};
    output_state.bind(output_time, &output_value, evaluation_time);

    auto invalidation_writer_family = util::concurrent_buffer_writer{128, 4};

    auto invalidation_buffer = invalidation_writer_family.current_block();
    auto invalidation_writer = details::QueueMessageWriter{invalidation_writer_family, 44, runtime_type};
    REQUIRE(invalidation_writer.write(literal::TimeSeriesLiteral(literal::INVALID)));
    output_time.publish(previous_time);
    auto invalidation_reader = details::QueueMessageReader{invalidation_buffer};
    REQUIRE(invalidation_reader.apply(output_state, QueueMode::standard));
    CHECK_FALSE(output_time.valid());
    CHECK_FALSE(provider::queue_operation_state.last_incoming_valid);
    CHECK(provider::queue_operation_state.conflict_calls == 1);

    auto discard_writer_family = util::concurrent_buffer_writer{128, 4};

    auto discard_buffer = discard_writer_family.current_block();
    auto discard_writer = details::QueueMessageWriter{discard_writer_family, 45, runtime_type};
    REQUIRE(discard_writer.write(literal::TimeSeriesLiteral(i64{91})));
    auto discard_reader = details::QueueMessageReader{discard_buffer};
    REQUIRE(discard_reader.discard(Series::type()));
    CHECK(provider::queue_operation_state.discarded_type == &Series::type());
    CHECK(provider::queue_operation_state.discard_calls == 1);
    CHECK(provider::queue_operation_state.last_discarded_value == 91);
    CHECK_FALSE(discard_reader.next_target());
}

TEST_CASE("queue providers use exact runtime registrations",
          "[feature:time-series-storage][series:generic][declaration:concrete][queue]") {
    using Series = provider::Series<i64>;
    const auto &runtime_type = provider::series_runtime_type(Series::type());
    provider::queue_operation_state = {};
    provider::register_queue_operations(runtime_type);

    auto buffer_writer_family = util::concurrent_buffer_writer{128, 4};

    auto buffer = buffer_writer_family.current_block();
    const auto &alternate_runtime_type = provider::series_view_runtime_type(Series::type());
    CHECK(&alternate_runtime_type.type() == &runtime_type.type());
    CHECK_THROWS_AS((details::QueueMessageWriter{buffer_writer_family, 46, alternate_runtime_type}), std::invalid_argument);
    auto reader = util::concurrent_buffer_reader{buffer};
    CHECK(reader.readable().empty());

    const auto &unsupported_runtime_type = provider::series_runtime_type(provider::Series<double>::type());
    CHECK_THROWS_AS((details::QueueMessageWriter{buffer_writer_family, 47, unsupported_runtime_type}), std::invalid_argument);
    CHECK(reader.readable().empty());
}

TEST_CASE("queue validation and replay select partial runtime-class actions independently",
          "[feature:time-series-storage][series:generic][declaration:runtime][queue]") {
    using Series = provider::Series<provider::Number<hg::buffer>>;
    const auto &runtime_type = provider::series_runtime_type(Series::type());
    auto &dispatch = TimeSeriesDispatch<TimeSeriesQueueOperations>::instance();

    auto runtime_class = TimeSeriesQueueOperations{};
    REQUIRE(runtime_class.set_project([](const TimeSeriesRuntimeType &, const literal::TimeSeriesLiteral &,
                                         ScalarBufferProjectionContext &projection) {
        projection.write_bytes(sizeof(i64));
    }));
    REQUIRE(runtime_class.set_conflicts([](const TimeSeriesRuntimeType::ConstItem &, EvaluationTime, bool valid,
                                           util::buffer_reader &reader) {
        if (valid) {
            (void)reader.read_raw<i64>();
        }
        return false;
    }));
    REQUIRE(runtime_class.set_apply([](util::buffer_reader &reader, OutputState &output) {
        *static_cast<i64 *>(output.mutable_data()) = reader.read_raw<i64>();
        output.publish();
    }));
    REQUIRE(dispatch.add<provider::SeriesRuntimeType>(std::move(runtime_class)));

    auto encoding = TimeSeriesQueueOperations{};
    REQUIRE(encoding.set_project([](const TimeSeriesRuntimeType &actual, const literal::TimeSeriesLiteral &,
                                    ScalarBufferProjectionContext &projection) {
        CHECK(&actual == &provider::series_runtime_type(Series::type()));
        projection.write_bytes(sizeof(i64));
    }));
    REQUIRE(encoding.set_write([](const TimeSeriesRuntimeType &actual, const literal::TimeSeriesLiteral &literal,
                                  ScalarBufferWriteContext &writer, allocator &memory) {
        CHECK(&actual == &provider::series_runtime_type(Series::type()));
        const auto owner = ScalarValue<i64>::from_literal(literal, memory);
        const auto value = owner.view().value();
        writer.write_bytes(std::as_bytes(std::span{&value, std::size_t{1}}));
    }));
    REQUIRE(dispatch.add(runtime_type, std::move(encoding)));
    auto semantic = TimeSeriesQueueOperations::for_type([](const TimeSeriesType &actual, util::buffer_reader &reader) {
        CHECK(&actual == &Series::type());
        (void)reader.read_raw<i64>();
    });
    REQUIRE(dispatch.add(Series::type(), std::move(semantic)));

    auto buffer_writer_family = util::concurrent_buffer_writer{128, 4};

    auto buffer = buffer_writer_family.current_block();
    auto writer = details::QueueMessageWriter{buffer_writer_family, 48, runtime_type};
    REQUIRE(writer.write(literal::TimeSeriesLiteral(i64{73})));

    auto output_time = TimeSeriesState{};
    auto output_value = i64{};
    auto output_state = OutputState{runtime_type};
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_value, evaluation_time);
    auto reader = details::QueueMessageReader{buffer};
    REQUIRE(reader.apply(output_state, QueueMode::standard));
    CHECK(output_value == 73);
    CHECK(output_time.valid());
    CHECK_FALSE(reader.next_target());

    REQUIRE(writer.write(literal::TimeSeriesLiteral(literal::INVALID)));
    REQUIRE(reader.apply(output_state, QueueMode::standard));
    CHECK_FALSE(output_time.valid());
    CHECK_FALSE(reader.next_target());

    REQUIRE(writer.write(literal::TimeSeriesLiteral(i64{91})));
    REQUIRE(reader.discard(Series::type()));
    CHECK_FALSE(reader.next_target());

    static const auto unprojected_runtime = provider::SeriesRuntimeType{Series::type()};
    auto unprojected = TimeSeriesQueueOperations{};
    REQUIRE(unprojected.set_write([](const TimeSeriesRuntimeType &, const literal::TimeSeriesLiteral &,
                                     ScalarBufferWriteContext &, allocator &) {}));
    REQUIRE(dispatch.add(unprojected_runtime, std::move(unprojected)));
    CHECK_THROWS_AS((details::QueueMessageWriter{buffer_writer_family, 49, unprojected_runtime}), std::invalid_argument);

    const auto &view_runtime = provider::series_view_runtime_type(Series::type());
    CHECK_THROWS_AS((details::QueueMessageWriter{buffer_writer_family, 49, view_runtime}), std::invalid_argument);
}

TEST_CASE("queue provider replay consumes a failing payload and discards later siblings",
          "[feature:time-series-storage][series:generic][declaration:concrete][queue]") {
    using Series = provider::OwnedPayloadSeries;
    using Bundle = TSB<provider::QueueOwnedProviderPairBundle>;
    const auto &runtime_type = provider::series_runtime_type(Series::type());
    const auto &bundle_runtime_type = cpp_time_series_runtime_type<Bundle>();
    provider::queue_owned_operation_state = {};
    provider::register_owned_queue_operations(runtime_type);

    auto resource = provider::allocation_counter{};
    {
        auto memory = allocator{resource};
        auto buffer_writer_family = util::concurrent_buffer_writer{128, 4};
        auto buffer = buffer_writer_family.current_block();
        auto writer = details::QueueMessageWriter{buffer_writer_family, 48, bundle_runtime_type, memory};
        REQUIRE(writer.write(literal::TimeSeriesLiteral{{"first", i64{11}}, {"second", i64{22}}}));

        auto failure = std::string{};
        auto apply_calls = 0;
        auto discard_calls = 0;
        auto has_next_target = false;
        auto replay_action = provider::ContextAction{[&](EvaluationContext &context) {
            auto *allocation_owner = details::ScalarAllocationPool::create(memory);
            auto release_allocation_owner = util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
            const auto allocation_context = details::ScalarAllocationContext{memory, *allocation_owner, &buffer, 0};
            auto *bundle_storage = memory.allocate_bytes(bundle_runtime_type.value_size(),
                                                         bundle_runtime_type.value_alignment());
            bundle_runtime_type.construct_runtime_value(bundle_storage, memory);
            auto destroy_bundle = util::scope_exit{[&]() noexcept {
                bundle_runtime_type.destroy_value(bundle_storage, memory);
                memory.deallocate_bytes(bundle_storage, bundle_runtime_type.value_size(),
                                        bundle_runtime_type.value_alignment());
            }};
            auto bundle_time = TimeSeriesState{context.evaluation_time()};
            auto bundle_state = OutputState{bundle_runtime_type};
            bundle_state.bind(bundle_time, bundle_storage, context);
            provider::queue_owned_operation_state.fail_apply = true;
            auto reader = details::QueueMessageReader{buffer};

            try {
                reader.apply(bundle_state, QueueMode::standard);
            } catch (const std::runtime_error &error) {
                failure = error.what();
            }
            apply_calls = provider::queue_owned_operation_state.apply_calls;
            discard_calls = provider::queue_owned_operation_state.discard_calls;
            has_next_target = reader.next_target().has_value();
        }};
        auto replay_action_value = ScalarValue<Opaque<provider::ContextAction *>>{&replay_action};
        const auto replay_node = node<provider::ContextActionNode>();
        const auto graph = [&](wp<TS<i64>> trigger) { return replay_node(replay_action_value, trigger); };
        const auto graph_result = run_graph(graph, {79});

        CHECK(graph_result.equals<i64>({79}));
        CHECK(failure == "provider queue apply failed after an owned payload");
        CHECK(apply_calls == 1);
        CHECK(discard_calls == 1);
        CHECK_FALSE(has_next_target);
    }

    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("provider queue conflicts retain owned payloads for retry and apply or discard releases them",
          "[feature:time-series-storage][series:generic][declaration:concrete][queue]") {
    using Series = provider::OwnedPayloadSeries;
    const auto &runtime_type = provider::series_runtime_type(Series::type());
    provider::queue_owned_operation_state = {};
    provider::register_owned_queue_operations(runtime_type);

    auto resource = provider::allocation_counter{};
    {
        auto memory = allocator{resource};
        auto buffer_writer_family = util::concurrent_buffer_writer{128, 4};
        auto buffer = buffer_writer_family.current_block();
        auto writer = details::QueueMessageWriter{buffer_writer_family, 50, runtime_type, memory};
        REQUIRE(writer.write(literal::TimeSeriesLiteral(i64{17})));
        REQUIRE(writer.write(literal::TimeSeriesLiteral(i64{23})));
        const auto deallocations_after_write = resource.deallocations;

        const auto previous_time = MIN_DT + std::chrono::microseconds{1};
        const auto evaluation_time = previous_time + std::chrono::microseconds{1};
        auto output_time = TimeSeriesState{evaluation_time};
        auto output_value = i64{};
        auto output_state = OutputState{runtime_type};
        output_state.bind(output_time, &output_value, evaluation_time);
        auto reader = details::QueueMessageReader{buffer};

        CHECK_FALSE(reader.apply(output_state, QueueMode::standard));
        CHECK(resource.deallocations == deallocations_after_write);
        output_time.publish(previous_time);
        REQUIRE(reader.apply(output_state, QueueMode::standard));
        CHECK(output_value == 17);
        CHECK(resource.deallocations > deallocations_after_write);
        CHECK(reader.discard(Series::type()));
        CHECK_FALSE(reader.next_target());
    }

    CHECK(provider::queue_owned_operation_state.conflict_calls == 2);
    CHECK(provider::queue_owned_operation_state.apply_calls == 1);
    CHECK(provider::queue_owned_operation_state.discard_calls == 1);
    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("failed provider queue writes discard their completed owned payload prefix",
          "[feature:time-series-storage][series:generic][declaration:concrete][queue]") {
    using Series = provider::OwnedPayloadSeries;
    const auto &runtime_type = provider::series_runtime_type(Series::type());
    provider::queue_owned_operation_state = {};
    provider::register_owned_queue_operations(runtime_type);

    auto resource = provider::allocation_counter{};
    {
        auto memory = allocator{resource};
        auto buffer_writer_family = util::concurrent_buffer_writer{128, 4};
        auto buffer = buffer_writer_family.current_block();
        auto writer = details::QueueMessageWriter{buffer_writer_family, 51, runtime_type, memory};
        provider::queue_owned_operation_state.fail_write = true;
        CHECK_THROWS_AS(writer.write(literal::TimeSeriesLiteral(i64{91})), std::runtime_error);
    }

    CHECK(provider::queue_owned_operation_state.write_calls == 1);
    CHECK(provider::queue_owned_operation_state.discard_calls == 1);
    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("queue provider invalidation conflicts through nested bundles",
          "[feature:time-series-storage][series:generic][declaration:concrete][queue]") {
    using Bundle = TSB<provider::QueueProviderBundle>;
    const auto &provider_runtime_type = provider::series_runtime_type(provider::Series<i64>::type());
    const auto &bundle_runtime_type = cpp_time_series_runtime_type<Bundle>();
    provider::queue_operation_state = {};
    provider::register_queue_operations(provider_runtime_type);

    const auto previous_time = MIN_DT + std::chrono::microseconds{1};
    const auto evaluation_time = previous_time + std::chrono::microseconds{1};
    auto buffer_writer_family = util::concurrent_buffer_writer{128, 4};
    auto buffer = buffer_writer_family.current_block();
    auto writer = details::QueueMessageWriter{buffer_writer_family, 49, bundle_runtime_type};
    REQUIRE(writer.write(literal::TimeSeriesLiteral(literal::INVALID)));

    auto memory = allocator{};
    auto *bundle_storage = memory.allocate_bytes(bundle_runtime_type.value_size(),
                                                 bundle_runtime_type.value_alignment());
    bundle_runtime_type.construct_runtime_value(bundle_storage, memory);
    auto destroy_bundle = util::scope_exit{[&]() noexcept {
        bundle_runtime_type.destroy_value(bundle_storage, memory);
        memory.deallocate_bytes(bundle_storage, bundle_runtime_type.value_size(),
                                bundle_runtime_type.value_alignment());
    }};
    auto bundle_time = TimeSeriesState{previous_time};
    auto child = bundle_runtime_type.item(bundle_storage, 0);
    child.last_updated.publish(evaluation_time);
    auto bundle_state = OutputState{bundle_runtime_type};
    bundle_state.bind(bundle_time, bundle_storage, evaluation_time);
    auto reader = details::QueueMessageReader{buffer};

    CHECK_FALSE(reader.apply(bundle_state, QueueMode::standard));
    CHECK(reader.next_target() == 49);
    CHECK_FALSE(provider::queue_operation_state.last_incoming_valid);
    CHECK(provider::queue_operation_state.conflict_calls == 1);
}

TEST_CASE("queue message projection selects the runtime provider projection and follows its value",
          "[feature:time-series-storage][series:value][scalar:generic][declaration:concrete]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    provider::scalar_tick_state = {};

    const auto align_up = [](std::size_t position, std::size_t alignment) {
        return (position + alignment - 1) / alignment * alignment;
    };
    using Header = details::QueueMessageHeader;
    const auto simple_size = align_up(sizeof(Header) + 1 + sizeof(int), alignof(Header));
    const auto owned_payload_end =
        align_up(sizeof(Header) + 1 + sizeof(int), alignof(provider::owned_provider_payload)) +
        sizeof(provider::owned_provider_payload);
    const auto owned_payload_size = align_up(owned_payload_end, alignof(Header));

    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    auto buffer_writer_family = util::concurrent_buffer_writer{1, 1};
    auto buffer = buffer_writer_family.current_block();
    const auto &runtime_type = cpp_time_series_runtime_type<TS<Value>>();
    auto writer = details::QueueMessageWriter{buffer_writer_family, 17, runtime_type, memory};

    REQUIRE(writer.write(literal::TimeSeriesLiteral(Value{17})));
    REQUIRE(writer.write(literal::TimeSeriesLiteral(Value{73})));

    auto reader = util::concurrent_buffer_reader{buffer};
    const auto replay = [&](int expected_number, std::size_t expected_size, std::size_t payload_size) {
        const auto frame = reader.read<Header>();
        CHECK(frame.target == 17);
        CHECK(frame.size == expected_size);
        const auto payload = reader.current_buffer().chunk(0, payload_size);
        auto output_time = TimeSeriesState{};
        auto output_storage = test_scalar_provider::storage{};
        auto output_state = OutputState{runtime_type};
        const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
        output_state.bind(output_time, &output_storage, evaluation_time);
        const auto output = Out<TS<Value>>{TimeSeriesOutputBinding{output_state}};
        auto tick_reader = TimeSeriesTickReader{payload, TS<Value>::type()};
        REQUIRE(tick_reader.replay(output));
        CHECK(output_storage.number == expected_number);
        CHECK_FALSE(tick_reader.has_next());
        reader.consume(frame.size - sizeof(Header));
    };

    replay(17, simple_size, 1 + sizeof(int));
    replay(73, owned_payload_size, owned_payload_end - sizeof(Header));
    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);
    CHECK(reader.readable().empty());
}

TEST_CASE("consuming queue replay keeps a custom scalar owner alive through its read callback",
          "[feature:time-series-storage][series:value][scalar:generic][declaration:concrete][queue]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    provider::scalar_tick_state = {};

    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    const auto &runtime_type = cpp_time_series_runtime_type<TS<Value>>();
    auto buffer_writer_family = util::concurrent_buffer_writer{256, 4};
    auto buffer = buffer_writer_family.current_block();
    auto writer = details::QueueMessageWriter{buffer_writer_family, 29, runtime_type, memory};
    REQUIRE(writer.write(literal::TimeSeriesLiteral(Value{79})));

    auto message_reader = util::concurrent_buffer_reader{buffer};
    const auto frame = message_reader.read<details::QueueMessageHeader>();
    constexpr auto value_offset = (1 + alignof(provider::owned_provider_payload) - 1) /
                                  alignof(provider::owned_provider_payload) *
                                  alignof(provider::owned_provider_payload);
    constexpr auto payload_size = value_offset + sizeof(provider::owned_provider_payload);
    auto tick_reader = util::buffer_reader{message_reader.current_buffer().chunk(0, payload_size)};

    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    auto output_time = TimeSeriesState{};
    auto output_storage = test_scalar_provider::storage{};
    auto output_state = OutputState{runtime_type};
    output_state.bind(output_time, &output_storage, evaluation_time);

    REQUIRE(details::QueueTickApply{tick_reader, QueueMode::elide}.apply(output_state));
    CHECK(output_storage.number == 79);
    CHECK(tick_reader.readable().empty());
    CHECK(provider::scalar_tick_state.reads == 1);
    CHECK(provider::scalar_tick_state.discards == 1);
    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);
    CHECK(frame.target == 29);
}

TEST_CASE("consuming queue replay discards custom scalar payloads when the read hook throws around its callback",
          "[feature:time-series-storage][series:value][scalar:generic][queue]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());

    const auto replay_with_failure = [](bool throw_before_callback) {
        provider::scalar_tick_state = {};
        provider::throw_before_scalar_read_callback = throw_before_callback;
        provider::throw_after_scalar_read_callback = !throw_before_callback;
        auto reset_read_failure_flags = util::scope_exit{[]() noexcept {
            provider::throw_before_scalar_read_callback = false;
            provider::throw_after_scalar_read_callback = false;
        }};

        auto resource = provider::allocation_counter{};
        auto memory = allocator{resource};
        const auto &runtime_type = cpp_time_series_runtime_type<TS<Value>>();
        auto buffer_writer_family = util::concurrent_buffer_writer{256, 4};
        auto buffer = buffer_writer_family.current_block();
        auto writer = details::QueueMessageWriter{buffer_writer_family, 29, runtime_type, memory};
        REQUIRE(writer.write(literal::TimeSeriesLiteral(Value{79})));

        auto message_reader = util::concurrent_buffer_reader{buffer};
        const auto frame = message_reader.read<details::QueueMessageHeader>();
        constexpr auto value_offset = (1 + alignof(provider::owned_provider_payload) - 1) /
                                      alignof(provider::owned_provider_payload) *
                                      alignof(provider::owned_provider_payload);
        constexpr auto payload_size = value_offset + sizeof(provider::owned_provider_payload);
        auto tick_reader = util::buffer_reader{message_reader.current_buffer().chunk(0, payload_size)};

        auto output_time = TimeSeriesState{};
        auto output_storage = test_scalar_provider::storage{};
        auto output_state = OutputState{runtime_type};
        const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
        output_state.bind(output_time, &output_storage, evaluation_time);

        auto failure = std::string{};
        try {
            details::QueueTickApply{tick_reader, QueueMode::elide}.apply(output_state);
        } catch (const std::runtime_error &error) {
            failure = error.what();
        }

        CHECK(failure == (throw_before_callback ? "provider scalar read failed before callback"
                                                : "provider scalar read failed after callback"));
        CHECK(tick_reader.readable().empty());
        CHECK(provider::scalar_tick_state.reads == 1);
        CHECK(provider::scalar_tick_state.discards == 1);
        CHECK(output_time.valid() == !throw_before_callback);
        CHECK(output_storage.number == (throw_before_callback ? 0 : 79));
        CHECK(frame.target == 29);
        CHECK(resource.allocations > 0);
        CHECK(resource.allocations == resource.deallocations);
    };

    replay_with_failure(true);
    replay_with_failure(false);
    provider::throw_before_scalar_read_callback = false;
    provider::throw_after_scalar_read_callback = false;
}

TEST_CASE("queue inspection leaves a provider frame pending when its scalar read hook throws",
          "[feature:time-series-storage][series:value][scalar:generic][queue]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    provider::scalar_tick_state = {};
    provider::throw_before_scalar_read_callback = true;
    auto reset_read_failure_flag =
        util::scope_exit{[]() noexcept { provider::throw_before_scalar_read_callback = false; }};

    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    const auto &runtime_type = cpp_time_series_runtime_type<TS<Value>>();
    auto buffer_writer_family = util::concurrent_buffer_writer{256, 4};
    auto buffer = buffer_writer_family.current_block();
    auto first_writer = details::QueueMessageWriter{buffer_writer_family, 29, runtime_type, memory};
    auto second_writer = details::QueueMessageWriter{buffer_writer_family, 30, runtime_type, memory};
    REQUIRE(first_writer.write(literal::TimeSeriesLiteral(Value{79})));
    REQUIRE(second_writer.write(literal::TimeSeriesLiteral(Value{17})));

    auto output_time = TimeSeriesState{};
    auto output_storage = test_scalar_provider::storage{};
    auto output_state = OutputState{runtime_type};
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_storage, evaluation_time);
    auto reader = details::QueueMessageReader{buffer};

    CHECK_THROWS_AS(reader.apply(output_state, QueueMode::standard), std::runtime_error);
    CHECK_FALSE(output_time.valid());
    CHECK(output_storage.number == 0);
    CHECK(reader.next_target() == 29);
    CHECK(provider::scalar_tick_state.reads == 1);
    CHECK(provider::scalar_tick_state.discards == 0);
    CHECK(resource.allocations > resource.deallocations);

    REQUIRE(reader.discard(TS<Value>::type()));
    CHECK(provider::scalar_tick_state.discards == 1);
    CHECK(resource.allocations == resource.deallocations);
    CHECK(reader.next_target() == 30);
    REQUIRE(reader.apply(output_state, QueueMode::standard));
    CHECK(output_storage.number == 17);
    CHECK_FALSE(reader.next_target());
}

TEST_CASE("eliding queue replay consumes a provider frame when its scalar read hook throws",
          "[feature:time-series-storage][series:value][scalar:generic][queue]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    provider::scalar_tick_state = {};
    provider::throw_before_scalar_read_callback = true;
    auto reset_read_failure_flag =
        util::scope_exit{[]() noexcept { provider::throw_before_scalar_read_callback = false; }};

    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    const auto &runtime_type = cpp_time_series_runtime_type<TS<Value>>();
    auto buffer_writer_family = util::concurrent_buffer_writer{256, 4};
    auto buffer = buffer_writer_family.current_block();
    auto first_writer = details::QueueMessageWriter{buffer_writer_family, 29, runtime_type, memory};
    auto second_writer = details::QueueMessageWriter{buffer_writer_family, 30, runtime_type, memory};
    REQUIRE(first_writer.write(literal::TimeSeriesLiteral(Value{79})));
    REQUIRE(second_writer.write(literal::TimeSeriesLiteral(Value{17})));

    auto output_time = TimeSeriesState{};
    auto output_storage = test_scalar_provider::storage{};
    auto output_state = OutputState{runtime_type};
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_storage, evaluation_time);
    auto reader = details::QueueMessageReader{buffer};

    CHECK_THROWS_AS(reader.apply(output_state, QueueMode::elide), std::runtime_error);
    CHECK(reader.next_target() == 30);
    CHECK(provider::scalar_tick_state.reads == 1);
    CHECK(provider::scalar_tick_state.discards == 1);
    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);

    REQUIRE(reader.apply(output_state, QueueMode::elide));
    CHECK(output_storage.number == 17);
    CHECK_FALSE(reader.next_target());
    CHECK(provider::scalar_tick_state.discards == 2);
}

TEST_CASE("a custom TSD key hook that throws after its callback does not discard the child twice",
          "[feature:time-series-storage][series:tsd][scalar:generic][queue]") {
    using Key = test_scalar_provider::bundle_provider_value;
    using Dictionary = TSD<Key, TS<i64>>;
    const auto register_bundle_key_read_hook = [] {
        static const auto registered = [] {
            auto operations = ScalarBufferOperations::for_read<Key>([](const ScalarType &, auto &reader, auto consume) {
                auto value_reader = reader.fork();
                const auto &value = value_reader.template peek<ScalarValue<>>();
                reader.template consume<ScalarValue<>>();
                ++provider::bundle_key_read_count;
                const auto key_view = value.view();
                consume(Scalar<Key>::from(key_view));
                if (provider::throw_after_bundle_key_read_callback) {
                    throw std::runtime_error{"bundle key read failed after callback"};
                }
            });
            operations.set_discard([](const ScalarType &, auto &reader) {
                reader.template skip<ScalarValue<>>();
                ++provider::bundle_key_discard_count;
            });
            return ScalarDispatch<ScalarBufferOperations>::instance().add(cpp_scalar_type<Key>(),
                                                                          std::move(operations));
        }();
        return registered;
    };
    REQUIRE(register_bundle_key_read_hook());
    provider::bundle_key_read_count = 0;
    provider::bundle_key_discard_count = 0;
    provider::throw_after_bundle_key_read_callback = true;
    auto reset_read_failure_flag =
        util::scope_exit{[]() noexcept { provider::throw_after_bundle_key_read_callback = false; }};

    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    const auto &runtime_type = cpp_time_series_runtime_type<Dictionary>();
    auto buffer_writer_family = util::concurrent_buffer_writer{256, 4};
    auto buffer = buffer_writer_family.current_block();
    auto payload = util::buffer::contiguous(256);
    {
        auto writer = util::buffer_writer{payload};
        auto buffer_context = ScalarBufferWriteContext{writer};
        details::TickHeader{details::TickOperation::tick, true}.write(buffer_context);
        details::TickHeader{details::TickOperation::add, true}.write(buffer_context);
        const auto key_bundle = bundle<test_scalar_provider::bundle_provider_derived>(memory, i64{79}, i64{91});
        const auto key_bundle_view = key_bundle.view();
        const auto key = test_scalar_provider::bundle_provider_view{
            .value = Scalar<test_scalar_provider::bundle_provider_base_type>::from(key_bundle_view),
        };
        const auto owning_key = ScalarValue<Key>{key};
        buffer_context.write(ScalarValue<>{owning_key, memory});
        const auto child_value = i64{17};
        buffer_context.write_bytes(std::as_bytes(std::span{&child_value, std::size_t{1}}));
        details::TickHeader{details::TickOperation::end}.write(buffer_context);
        writer.commit();
    }
    auto failure = std::string{};
    auto reader_empty = false;
    auto key_read_count = 0;
    auto key_discard_count = 0;
    auto child_valid = false;
    auto child_value = i64{};
    auto replay_action = provider::ContextAction{[&](EvaluationContext &context) {
        auto tick_reader = util::buffer_reader{payload};
        auto *allocation_owner = details::ScalarAllocationPool::create(memory);
        auto release_allocation_owner = util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
        const auto allocation_context = details::ScalarAllocationContext{memory, *allocation_owner, &buffer, 0};
        auto *output_storage = memory.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
        runtime_type.construct_runtime_value(output_storage, memory);
        auto destroy_output = util::scope_exit{[&]() noexcept {
            runtime_type.destroy_value(output_storage, memory);
            memory.deallocate_bytes(output_storage, runtime_type.value_size(), runtime_type.value_alignment());
        }};
        auto output_time = TimeSeriesState{};
        auto output_state = OutputState{runtime_type};
        output_state.bind(output_time, output_storage, context);
        try {
            details::QueueTickApply{tick_reader, QueueMode::elide}.apply(output_state);
        } catch (const std::runtime_error &error) {
            failure = error.what();
        }

        reader_empty = tick_reader.readable().empty();
        key_read_count = provider::bundle_key_read_count;
        key_discard_count = provider::bundle_key_discard_count;
        const auto output = Out<Dictionary>{TimeSeriesOutputBinding{output_state}};
        const auto key_value = bundle<test_scalar_provider::bundle_provider_derived>(memory, i64{79}, i64{91});
        const auto key_value_view = key_value.view();
        const auto output_key = test_scalar_provider::bundle_provider_view{
            .value = Scalar<test_scalar_provider::bundle_provider_base_type>::from(key_value_view),
        };
        const auto output_key_owner = ScalarValue<Key>{output_key};
        const auto output_scalar_key = Scalar<Key>::from(output_key_owner);
        const auto value = output[output_scalar_key];
        child_valid = value.valid();
        if (child_valid) {
            const auto item_id = output.item_id(output_scalar_key);
            child_value = *static_cast<i64 *>(runtime_type.item(output_storage, item_id).value);
        }
    }};
    auto replay_action_value = ScalarValue<Opaque<provider::ContextAction *>>{&replay_action};

    const auto replay_node = node<provider::ContextActionNode>();

    const auto graph = [&](wp<TS<i64>> trigger) { return replay_node(replay_action_value, trigger); };
    const auto graph_result = hg::run_graph(graph, {79});

    CHECK(graph_result.equals<i64>({79}));
    CHECK(failure == "bundle key read failed after callback");
    CHECK(reader_empty);
    CHECK(key_read_count == 1);
    CHECK(key_discard_count == 1);
    CHECK(child_valid);
    CHECK(child_value == 17);
    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("a failed queue provider write destroys its emitted owned payload",
          "[feature:time-series-storage][series:value][scalar:generic][declaration:concrete]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    provider::scalar_tick_state = {};

    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    auto buffer_writer_family = util::concurrent_buffer_writer{256, 4};
    auto buffer = buffer_writer_family.current_block();
    const auto &runtime_type = cpp_time_series_runtime_type<TS<Value>>();
    auto writer = details::QueueMessageWriter{buffer_writer_family, 23, runtime_type, memory};

    CHECK_THROWS_AS(writer.write(literal::TimeSeriesLiteral(Value{91})), std::runtime_error);
    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);

    auto reader = util::concurrent_buffer_reader{buffer};
    const auto frame = reader.read<details::QueueMessageHeader>();
    CHECK(frame.target == std::numeric_limits<std::uint32_t>::max());
    CHECK(frame.size >= sizeof(details::QueueMessageHeader));
}

TEST_CASE("queue message projection does not borrow a semantic hook for an unprojected runtime writer",
          "[feature:time-series-storage][series:value][scalar:generic][declaration:concrete]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    provider::scalar_tick_state = {};

    const auto source = test_scalar_provider::storage{37};
    const auto value = Scalar<Value>::from(test_scalar_provider::canonicalizing_runtime_type(), &source);
    const auto literal_value = literal::TimeSeriesLiteral(value);
    const auto &runtime_type =
        time_series_value_runtime_type(TS<Value>::type(), test_scalar_provider::canonicalizing_runtime_type());
    auto buffer_writer_family = util::concurrent_buffer_writer{128, 4};
    auto buffer = buffer_writer_family.current_block();
    auto writer = details::QueueMessageWriter{buffer_writer_family, 31, runtime_type};

    CHECK_THROWS_AS(writer.write(literal_value), std::invalid_argument);
    auto reader = util::concurrent_buffer_reader{buffer};
    CHECK(reader.readable().empty());
}

TEST_CASE("a provider scalar write handler uses a concurrent reservation context",
          "[feature:scalar-storage][scalar:generic]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
    const auto *semantic = dispatch.find_exact(cpp_scalar_type<Value>());
    const auto *runtime = dispatch.find_exact(cpp_scalar_runtime_type<Value>());
    REQUIRE(semantic != nullptr);
    REQUIRE(runtime != nullptr);

    provider::scalar_tick_state = {};
    auto buffer_writer_family = util::concurrent_buffer_writer{32, 4};
    auto buffer = buffer_writer_family.current_block();
    auto writer = util::concurrent_buffer_writer{buffer_writer_family};
    auto memory = allocator{};
    const auto write = [&](int number) {
        const auto source = test_scalar_provider::storage{number};
        const auto value = Scalar<Value>::from(source);
        auto reservation = writer.reserve(sizeof(int));
        auto context = ScalarBufferWriteContext{reservation};
        runtime->write(Scalar<>::from(value), context, memory);
        reservation.commit();
    };
    write(17);
    write(29);

    auto reader = util::buffer_reader{buffer};
    auto replay = reader.fork();
    auto observed = 0;
    const auto consume = [](void *context, Scalar<> value) {
        *static_cast<int *>(context) = scalar_cast<Value>(value).value().get();
    };
    semantic->read(cpp_scalar_type<Value>(), replay, {&observed, consume});
    CHECK(observed == 17);

    semantic->discard(cpp_scalar_type<Value>(), reader);
    semantic->discard(cpp_scalar_type<Value>(), reader);
    CHECK(provider::scalar_tick_state.writes == 2);
    CHECK(provider::scalar_tick_state.discards == 2);
    CHECK(reader.readable().empty());
}

TEST_CASE("a reserved scalar context aligns typed fields and retains owned values",
          "[feature:scalar-storage][scalar:string][storage:variable]") {
    struct alignas(std::max_align_t) aligned_value {
        explicit aligned_value(int number) : number{number} {}
        int number;
    };

    constexpr auto text = std::string_view{"an owned scalar payload that requires allocated storage"};
    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    auto buffer_writer_family = util::concurrent_buffer_writer{256, 32};
    auto buffer = buffer_writer_family.current_block();
    auto writer = util::concurrent_buffer_writer{buffer_writer_family};
    auto reservation = writer.reserve(128);
    const auto marker = std::byte{'x'};

    {
        const auto source = ScalarValue<string>{text, memory};
        auto context = ScalarBufferWriteContext{reservation};
        context.write_bytes(std::span{&marker, std::size_t{1}});
        context.emplace<aligned_value>(42);
        context.write(ScalarValue<>{source.view(), memory});
        context.write_bytes(std::span{&marker, std::size_t{1}});
        context.write(ScalarValue<>{source.view(), memory});
        reservation.commit();
    }

    CHECK(resource.allocations > resource.deallocations);
    {
        auto reader = util::buffer_reader{buffer};
        CHECK(reader.read_raw<std::byte>() == marker);
        CHECK(reader.read<aligned_value>().number == 42);
        {
            auto replayed = reader.read<ScalarValue<>>();
            CHECK(scalar_cast<string>(replayed.view()).value() == text);
        }
        CHECK(reader.read_raw<std::byte>() == marker);
        reader.skip<ScalarValue<>>();
        CHECK(resource.allocations == resource.deallocations);
    }
    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("discarding a provider scalar tick uses its registered handlers",
          "[feature:time-series-storage][series:value][scalar:generic][declaration:concrete]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    provider::scalar_tick_state = {};
    const auto time = MIN_DT + std::chrono::microseconds{1};
    const auto input_state = TimeSeriesState{time};
    const auto input_storage = test_scalar_provider::storage{17};
    const auto input = In<TS<Value>>{
        TimeSeriesInputData{cpp_time_series_runtime_type<TS<Value>>(), input_state, &input_storage, true}};
    const auto buffer = util::buffer::contiguous(32);
    auto writer = TimeSeriesTickWriter{buffer};
    REQUIRE(writer.write(input, time));
    auto reader = TimeSeriesTickReader{buffer, TS<Value>::type()};

    CHECK(reader.discard());
    CHECK(provider::scalar_tick_state.discards == 1);
    CHECK_FALSE(reader.has_next());
}

TEST_CASE("a failed scalar write preserves the earlier record", "[coverage-exempt]") {
    using Value = test_scalar_provider::value;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());
    provider::scalar_tick_state = {.fail_on_write = 2};
    const auto first_time = MIN_DT + std::chrono::microseconds{1};
    const auto second_time = first_time + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    const auto input_storage = test_scalar_provider::storage{17};
    const auto buffer = util::buffer::contiguous(32);
    auto writer = TimeSeriesTickWriter{buffer};
    input_state.publish(first_time);
    const auto first_input = In<TS<Value>>{
        TimeSeriesInputData{cpp_time_series_runtime_type<TS<Value>>(), input_state, &input_storage, true}};
    REQUIRE(writer.write(first_input, first_time));
    const auto first_record_size = buffer.bytes().size();
    CHECK(first_record_size == 1 + sizeof(int));

    input_state.publish(second_time);
    const auto second_input = In<TS<Value>>{
        TimeSeriesInputData{cpp_time_series_runtime_type<TS<Value>>(), input_state, &input_storage, true}};
    CHECK_THROWS_AS(writer.write(second_input, second_time), std::runtime_error);
    CHECK(buffer.bytes().size() == first_record_size);
    CHECK(provider::scalar_tick_state.discards == 1);

    auto output_time = TimeSeriesState{};
    auto output_storage = test_scalar_provider::storage{};
    auto output_state = OutputState{cpp_time_series_runtime_type<TS<Value>>()};
    const auto evaluation_time = second_time + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_storage, evaluation_time);
    const auto output = Out<TS<Value>>{TimeSeriesOutputBinding{output_state}};
    auto reader = TimeSeriesTickReader{buffer, TS<Value>::type()};

    CHECK(reader.replay(output));
    CHECK(output_storage.number == 17);
    CHECK(provider::scalar_tick_state.discards == 2);
    CHECK_FALSE(reader.has_next());
}

TEST_CASE("runtime-specific provider write replays through its semantic handler",
          "[evaluation][feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::Series<i64>;
    provider::register_default_tick_handlers();
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_storage = provider::SeriesViewStorage{17, 91};
    const auto input = In<Series>{
        TimeSeriesInputData{provider::series_view_runtime_type(Series::type()), input_state, &input_storage, true}};

    const auto buffer = util::buffer::contiguous(32);
    auto writer = TimeSeriesTickWriter{buffer};
    REQUIRE(writer.write(input, time));
    CHECK(buffer.bytes().size() == 1 + sizeof(input_storage.value));

    auto output_time = TimeSeriesState{};
    auto output_value = i64{};
    auto output_state = OutputState{provider::series_runtime_type(Series::type())};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_value, evaluation_time);
    auto output = Out<Series>{TimeSeriesOutputBinding{output_state}};
    auto reader = TimeSeriesTickReader{buffer, Series::type()};

    CHECK(reader.replay(output));
    CHECK(output_value == 17);
    CHECK_FALSE(reader.has_next());

    const auto wire_buffer = util::buffer::chain(2);
    auto wire_writer = WireTimeSeriesTickWriter{wire_buffer};
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    REQUIRE(wire_writer.write(input, time, symbols));

    auto memory = allocator{};
    auto wire_buffers = ScalarValue<List<hg::buffer>>{std::array{wire_buffer}};
    const auto resolver = SymbolResolver{nullptr, [](void *, std::uint32_t) -> symbol {
                                             throw std::invalid_argument{"unexpected symbol resolution"};
                                         }};
    auto wire_context = WireTickReadContext{Scalar<List<hg::buffer>>::from(wire_buffers), memory, resolver};
    auto wire_output_time = TimeSeriesState{};
    auto wire_output_value = i64{};
    auto wire_output_state = OutputState{provider::series_runtime_type(Series::type())};
    const auto wire_evaluation_time = time + std::chrono::microseconds{1};
    wire_output_state.bind(wire_output_time, &wire_output_value, wire_evaluation_time);
    auto wire_output = Out<Series>{TimeSeriesOutputBinding{wire_output_state}};
    auto replay = details::TimeSeriesTickReplay<details::WireTickEncoding>{
        wire_context, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};

    replay.apply_erased(Series::type(), wire_output);

    CHECK(wire_output_value == 17);
    CHECK(wire_context.reader().readable().empty());
}

TEST_CASE("consuming TSD replay resumes after provider keys across buffer blocks",
          "[feature:time-series-storage][series:tsd][scalar:generic][transition:update]") {
    using Value = test_scalar_provider::value;
    using Dictionary = TSD<Value, TS<i64>>;
    REQUIRE(provider::register_provider_scalar_buffer_handlers());

    const auto replay = [&](bool fail_before_callback) {
        provider::scalar_tick_state = {};
        provider::throw_before_scalar_read_callback = fail_before_callback;
        provider::throw_after_scalar_read_callback = false;
        const auto reset_read_flags = util::scope_exit{[]() noexcept {
            provider::throw_before_scalar_read_callback = false;
            provider::throw_after_scalar_read_callback = false;
        }};
        auto replay_consumed = false;
        auto replay_failed = false;

        const auto make_dictionary = node([](In<TS<i64>> input, Out<Dictionary> output) {
            output[Value{79}].set(*input);
        });
        const auto replay_dictionary = node([&](In<Dictionary> input, Out<Dictionary> output) {
            auto buffer = util::buffer::chain(2);
            auto writer = TimeSeriesTickWriter{buffer};
            if (!writer.write(input, input.last_updated())) {
                throw std::logic_error{"dictionary input did not produce a tick"};
            }

            auto reader = util::buffer_reader{buffer};
            auto read_context = NativeTickReadContext{reader, true};
            auto tick_replay = details::TimeSeriesTickReplay<details::NativeTickEncoding>{
                read_context, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};
            try {
                tick_replay.apply_erased(Dictionary::type(), output);
            } catch (const std::runtime_error &) {
                replay_failed = true;
            }
            replay_consumed = reader.readable().empty();
        });
        const auto observe = node([&](In<Dictionary> dictionary, Out<TS<i64>> value) {
            if (replay_failed || !dictionary.valid() || !dictionary.contains(Value{79})) {
                return;
            }
            value.set(dictionary[Value{79}].value());
        });
        const auto graph = [&](wp<TS<i64>> input) {
            return observe(replay_dictionary(make_dictionary(input)));
        };

        const auto result = run_graph(graph, {42});
        INFO("observed result: " << result);
        CHECK(replay_consumed);
        CHECK(replay_failed == fail_before_callback);
        CHECK(provider::scalar_tick_state.reads == 1);
        CHECK(provider::scalar_tick_state.discards == 1);
        if (!fail_before_callback) {
            CHECK(result.equals({42}));
        }
    };

    replay(false);
    replay(true);
}

TEST_CASE("failed provider write rolls back all payloads in its record",
          "[feature:time-series-storage][series:generic][scalar:i64][declaration:concrete]") {
    using Series = provider::OwnedPayloadSeries;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto first_input =
        In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value, true}};

    provider::payload_write_count = 0;
    auto operations = TimeSeriesTickOperations::for_type<Series>(provider::write_second_payload_then_fail,
                                                                 provider::replay_owned_payload_record,
                                                                 provider::discard_owned_payload_record);
    REQUIRE(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add(Series::type(), std::move(operations)));
    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};

    {
        const auto buffer = util::buffer::chain(1, memory);
        {
            auto writer = TimeSeriesTickWriter{buffer, memory};
            REQUIRE(writer.write(first_input, time));
        }

        auto failing_writer = TimeSeriesTickWriter{buffer, memory};

        input_state.publish(time + std::chrono::microseconds{1});
        const auto second_input =
            In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value,
                                           true}};
        CHECK_THROWS_AS(failing_writer.write(second_input, time + std::chrono::microseconds{1}), std::runtime_error);

        auto output_time = TimeSeriesState{};
        auto output_value = i64{};
        auto output_state = OutputState{provider::series_runtime_type(Series::type())};
        const auto evaluation_time = time + std::chrono::microseconds{2};
        output_state.bind(output_time, &output_value, evaluation_time);
        const auto output = Out<Series>{TimeSeriesOutputBinding{output_state}};
        auto reader = TimeSeriesTickReader{buffer, Series::type()};
        CHECK(reader.replay(output));
        CHECK(output_value == 17);
        CHECK_FALSE(reader.has_next());
    }

    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("failed TSD write releases owned payloads from completed entries",
          "[feature:time-series-storage][series:tsd][transition:update]") {
    using Series = provider::TsdFailureSeries;
    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    auto buffer = util::buffer::chain(256);
    provider::failed_tsd_write_count = 0;
    auto operations = TimeSeriesTickOperations::for_write<Series>(provider::write_tsd_payload_then_fail);
    REQUIRE(operations.set_discard(provider::discard_owned_payload_record));
    REQUIRE(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add(Series::type(), std::move(operations)));

    const auto populate = node([](In<TS<i64>> input, Out<TSD<i64, Series>> output) {
        output[1].set(*input);
        output[2].set(*input + 1);
    });

    const auto serialize = node([&](In<TSD<i64, Series>> input, Out<TS<bool>> output) {
        auto writer = TimeSeriesTickWriter{buffer, memory};
        auto failed = false;
        try {
            writer.write(input, input.last_updated());
        } catch (const std::runtime_error &) {
            failed = true;
        }
        auto reader = util::buffer_reader{buffer};
        output.set(failed && provider::failed_tsd_write_count == 2 && reader.readable().empty());
    });

    const auto graph = [&](wp<TS<i64>> input) { return serialize(populate(input)); };

    CHECK(hg::run_graph(graph, {17}).equals({true}));
    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("failed provider write before an owned value leaves no record",
          "[feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::FailBeforePayloadSeries;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input =
        In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value, true}};
    auto operations = TimeSeriesTickOperations::for_write<Series>(provider::fail_before_payload);
    REQUIRE(operations.set_discard(provider::discard_owned_payload_record));
    REQUIRE(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add(Series::type(), std::move(operations)));

    const auto buffer = util::buffer::contiguous(64);
    auto writer = TimeSeriesTickWriter{buffer};
    CHECK_THROWS_AS(writer.write(input, time), std::runtime_error);
    CHECK(buffer.bytes().empty());
}

TEST_CASE("failed wire tick writes roll back bytes without native discard callbacks",
          "[feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::WireWriteFailureSeries;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input =
        In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value, true}};
    provider::wire_tick_discard_count = 0;
    auto operations = TimeSeriesTickOperations::for_type<Series>(
        provider::write_two_owned_payloads_then_fail, provider::replay_owned_payload_record,
        [](const TimeSeriesType &, NativeTickReadContext &) { ++provider::wire_tick_discard_count; });
    REQUIRE(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add(Series::type(), std::move(operations)));

    const auto buffer = util::buffer::contiguous(256);
    auto writer = WireTimeSeriesTickWriter{buffer};
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    CHECK_THROWS_AS(writer.write(input, time, symbols), std::runtime_error);
    CHECK(buffer.bytes().empty());
    CHECK(provider::wire_tick_discard_count == 0);
}

TEST_CASE("wire replay preserves provider errors and leaves the unread suffix untouched",
          "[feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::WireReplayFailureSeries;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input =
        In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value, true}};
    provider::wire_tick_discard_count = 0;
    auto operations = TimeSeriesTickOperations::for_type<Series>(
        provider::write_owned_payload,
        [](auto &reader, const auto &) {
            (void)reader.template read_integer<std::uint32_t>();
            throw std::runtime_error{"wire provider replay failed before reading the payload"};
        },
        [](const TimeSeriesType &, NativeTickReadContext &) { ++provider::wire_tick_discard_count; });
    REQUIRE(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add(Series::type(), std::move(operations)));

    const auto buffer = util::buffer::contiguous(256);
    auto writer = WireTimeSeriesTickWriter{buffer};
    auto written_symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    REQUIRE(writer.write(input, time, written_symbols));
    const auto record_size = buffer.bytes().size();
    auto memory = allocator{};
    auto wire_buffers = ScalarValue<List<hg::buffer>>{std::array{buffer}};
    const auto resolver = SymbolResolver{nullptr, [](void *, std::uint32_t) -> symbol {
                                             throw std::invalid_argument{"unexpected symbol resolution"};
                                         }};
    auto wire_context = WireTickReadContext{Scalar<List<hg::buffer>>::from(wire_buffers), memory, resolver};
    auto replay = details::TimeSeriesTickReplay<details::WireTickEncoding>{
        wire_context, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};
    auto output_time = TimeSeriesState{};
    auto output_value = i64{};
    auto output_state = OutputState{provider::series_runtime_type(Series::type())};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_value, evaluation_time);
    const auto output = Out<Series>{TimeSeriesOutputBinding{output_state}};

    auto failure = std::string{};
    try {
        replay.apply_erased(Series::type(), output);
    } catch (const std::runtime_error &error) {
        failure = error.what();
    }

    CHECK(failure == "wire provider replay failed before reading the payload");
    CHECK(wire_context.reader().readable().size() == record_size - 1 - sizeof(std::uint32_t));
    CHECK(provider::wire_tick_discard_count == 0);
}

TEST_CASE("reader destruction discards unread provider-owned payloads",
          "[feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::UnreadPayloadSeries;
    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input =
        In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value, true}};
    auto operations = TimeSeriesTickOperations::for_write<Series>(provider::write_owned_payload);
    REQUIRE(operations.set_discard(provider::discard_owned_payload));
    REQUIRE(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add(Series::type(), std::move(operations)));
    const auto buffer = util::buffer::contiguous(256);

    {
        auto writer = TimeSeriesTickWriter{buffer, memory};
        REQUIRE(writer.write(input, time));
        CHECK(resource.allocations > 0);

        {
            auto reader = TimeSeriesTickReader{buffer, Series::type()};
        }
    }

    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("a throwing provider replay discards its record only once",
          "[feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::ThrowingReplaySeries;
    auto resource = provider::allocation_counter{};
    auto memory = allocator{resource};
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input =
        In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value, true}};
    auto operations = TimeSeriesTickOperations::for_type<Series>(provider::write_owned_payload,
                                                                 provider::replay_owned_payload_then_fail,
                                                                 provider::discard_owned_payload);
    REQUIRE(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add(Series::type(), std::move(operations)));
    const auto buffer = util::buffer::contiguous(256);

    {
        auto writer = TimeSeriesTickWriter{buffer, memory};
        REQUIRE(writer.write(input, time));
        CHECK(resource.allocations > 0);
        auto output_time = TimeSeriesState{};
        auto output_value = i64{};
        auto output_state = OutputState{provider::series_runtime_type(Series::type())};
        const auto evaluation_time = time + std::chrono::microseconds{1};
        output_state.bind(output_time, &output_value, evaluation_time);
        auto output = Out<Series>{TimeSeriesOutputBinding{output_state}};

        {
            auto reader = TimeSeriesTickReader{buffer, Series::type()};
            CHECK_THROWS_AS(reader.replay(output), std::runtime_error);
            CHECK_FALSE(reader.has_next());
        }
    }

    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("tick replay registration is unique per semantic time series type",
          "[evaluation][feature:time-series-storage][series:generic]") {
    using Series = provider::ReplayRegistrationSeries;
    using OtherSeries = provider::OwnedPayloadSeries;
    auto dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>{};
    auto semantic =
        TimeSeriesTickOperations::for_replay<Out<Series, provider::view>>(provider::replay_tick_view);
    CHECK(dispatch.add(Series::type(), semantic));
    const auto *semantic_entry = dispatch.find_exact(Series::type());
    REQUIRE(semantic_entry != nullptr);
    CHECK(dispatch.find(provider::series_runtime_type(Series::type())) == semantic_entry);

    auto duplicate_semantic = TimeSeriesTickOperations::for_replay<Out<Series>>(provider::replay_tick_default);
    CHECK_FALSE(dispatch.add(Series::type(), std::move(duplicate_semantic)));

    auto runtime = TimeSeriesTickOperations::for_replay<Out<Series>>(provider::replay_tick_default);
    CHECK(dispatch.add(provider::series_runtime_type(Series::type()), std::move(runtime)));
    const auto *runtime_entry = dispatch.find_exact(provider::series_runtime_type(Series::type()));
    REQUIRE(runtime_entry != nullptr);
    CHECK(dispatch.find(provider::series_runtime_type(Series::type())) == runtime_entry);

    auto duplicate_runtime =
        TimeSeriesTickOperations::for_replay<Out<Series, provider::view>>(provider::replay_tick_view);
    CHECK_FALSE(dispatch.add(provider::series_runtime_type(Series::type()), std::move(duplicate_runtime)));

    CHECK(dispatch.add(OtherSeries::type(), TimeSeriesTickOperations{}));
    CHECK(dispatch.find_exact(Series::type()) == semantic_entry);
    CHECK(dispatch.find_exact(provider::series_runtime_type(Series::type())) == runtime_entry);
}

TEST_CASE("time series dispatch matches exact provider descriptor classes across semantic types",
          "[feature:type-system][feature:time-series-provider][series:generic][declaration:runtime]") {
    const auto &type = provider::ReplayRegistrationSeries::type();
    const auto &other_type = provider::OwnedPayloadSeries::type();
    const auto &runtime = provider::series_runtime_type(type);
    const auto &other_runtime = provider::series_runtime_type(other_type);
    auto dispatch = TimeSeriesDispatch<int>{};
    REQUIRE(&type != &other_type);
    CHECK(dispatch.find(runtime) == nullptr);

    REQUIRE(dispatch.add<TimeSeriesType>(1));
    REQUIRE(dispatch.add<TimeSeriesRuntimeType>(2));
    CHECK(dispatch.find(type) == nullptr);
    CHECK(dispatch.find(runtime) == nullptr);

    REQUIRE(dispatch.add<provider::SeriesType>(3));
    CHECK_FALSE(dispatch.add<provider::SeriesType>(4));
    const auto *semantic_class = dispatch.find(type);
    REQUIRE(semantic_class != nullptr);
    CHECK(*semantic_class == 3);
    CHECK(dispatch.find(other_type) == semantic_class);
    CHECK(dispatch.find(runtime) == semantic_class);
    CHECK(dispatch.find_exact(type) == nullptr);

    REQUIRE(dispatch.add(type, 5));
    CHECK(dispatch.find(runtime) == dispatch.find_exact(type));
    REQUIRE(dispatch.add<provider::SeriesRuntimeType>(6));
    CHECK_FALSE(dispatch.add<provider::SeriesRuntimeType>(7));
    const auto *runtime_class = dispatch.find(runtime);
    REQUIRE(runtime_class != nullptr);
    CHECK(*runtime_class == 6);
    CHECK(dispatch.find(other_runtime) == runtime_class);
    CHECK(dispatch.find_exact(runtime) == nullptr);

    REQUIRE(dispatch.add(runtime, 8));
    CHECK(dispatch.find(runtime) == dispatch.find_exact(runtime));
    CHECK(*dispatch.find(runtime) == 8);
    CHECK(dispatch.find(other_runtime) == runtime_class);
    CHECK(dispatch.find(other_type) == semantic_class);
}

TEST_CASE("time series dispatch selects optional actions through provider descriptor fallbacks",
          "[feature:type-system][feature:time-series-provider][series:generic][declaration:runtime]") {
    using Series = provider::ReplayRegistrationSeries;
    const auto &type = Series::type();
    const auto &runtime = provider::series_runtime_type(type);
    const auto other_runtime = provider::SeriesRuntimeType{type};
    auto dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>{};
    REQUIRE(dispatch.add<provider::SeriesType>(TimeSeriesTickOperations::for_type<Series>(
        provider::write_tick, provider::replay_tick_default, provider::discard_tick)));
    const auto *semantic_class = dispatch.find(type);
    REQUIRE(semantic_class != nullptr);

    auto semantic = TimeSeriesTickOperations::for_replay<Out<Series>>(provider::replay_tick_default);
    REQUIRE(semantic.set_discard(provider::discard_tick));
    REQUIRE(dispatch.add(type, std::move(semantic)));
    const auto *semantic_instance = dispatch.find_exact(type);
    REQUIRE(dispatch.add<provider::SeriesRuntimeType>(
        TimeSeriesTickOperations::for_replay<Out<Series>>(provider::replay_tick_default)));
    const auto *runtime_class = dispatch.find(runtime);
    REQUIRE(runtime_class != nullptr);
    REQUIRE(dispatch.add(runtime, TimeSeriesTickOperations::for_discard(provider::discard_tick)));
    const auto *runtime_instance = dispatch.find_exact(runtime);
    REQUIRE(runtime_instance != nullptr);

    CHECK(dispatch.find(runtime) == runtime_instance);
    CHECK(dispatch.find(runtime, &TimeSeriesTickOperations::has_discard) == runtime_instance);
    CHECK(dispatch.find(runtime, &TimeSeriesTickOperations::has_replay) == runtime_class);
    CHECK(dispatch.find(runtime, &TimeSeriesTickOperations::has_write) == semantic_class);
    CHECK(dispatch.find(runtime, &TimeSeriesTickOperations::has_wire_replay) == runtime_class);
    CHECK(dispatch.find(runtime, &TimeSeriesTickOperations::has_wire_write) == semantic_class);
    CHECK(dispatch.find(other_runtime, &TimeSeriesTickOperations::has_discard) == semantic_instance);
    CHECK(dispatch.find(type, &TimeSeriesTickOperations::has_replay) == semantic_instance);
    CHECK(dispatch.find(type, &TimeSeriesTickOperations::has_write) == semantic_class);
    CHECK(dispatch.find_exact(other_runtime) == nullptr);

    auto unsupported = TimeSeriesDispatch<TimeSeriesTickOperations>{};
    REQUIRE(unsupported.add<provider::SeriesType>(TimeSeriesTickOperations{}));
    REQUIRE(unsupported.add(type, TimeSeriesTickOperations{}));
    REQUIRE(unsupported.add<provider::SeriesRuntimeType>(TimeSeriesTickOperations{}));
    REQUIRE(unsupported.add(runtime, TimeSeriesTickOperations{}));
    CHECK(unsupported.find(runtime) != nullptr);
    CHECK(unsupported.find(runtime, &TimeSeriesTickOperations::has_write) == nullptr);
    CHECK(unsupported.find(type, &TimeSeriesTickOperations::has_write) == nullptr);
}

TEST_CASE("nested generic TSD replay selects the handler by item runtime representation",
          "[evaluation][feature:test-graph][feature:time-series-storage][series:tsd][series:generic]"
          "[declaration:concrete][transition:update]") {
    using Series = provider::Series<i64, TimeSeriesGuarantee::final>;
    CHECK(&output_declaration_traits<Out<Series, provider::view>>::runtime(Series::type()) ==
          &provider::series_runtime_type(Series::type()));

    auto semantic = TimeSeriesTickOperations::for_write<Series>(provider::write_tick);
    REQUIRE(semantic.set_discard(provider::discard_tick));
    auto runtime = TimeSeriesTickOperations::for_replay<Out<Series, provider::view>>(
        [](auto &reader, const auto &output) { output.set(reader.template read_integer<i64>()); });
    auto &dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>::instance();
    REQUIRE(dispatch.add(Series::type(), std::move(semantic)));
    REQUIRE(dispatch.add(provider::series_runtime_type(Series::type()), std::move(runtime)));

    const auto make_dictionary = node([](In<TS<i64>> input, Out<TSD<i64, Series>> output) { output[1].set(*input); });

    const auto replay_dictionary = node([&](In<TSD<i64, Series>> input, Out<TSD<i64, Series>> output) {
        const auto buffer = util::buffer::contiguous(128);
        auto writer = TimeSeriesTickWriter{buffer};
        if (!writer.write(input, input.last_updated())) {
            throw std::logic_error{"dictionary input did not produce a tick"};
        }

        auto reader = TimeSeriesTickReader{buffer, TSD<i64, Series>::type()};
        if (!reader.replay(output)) {
            throw std::logic_error{"dictionary tick was not replayed"};
        }
    });

    const auto read_item = node([](In<TSD<i64, Series>> input, Out<TS<i64>> output) { output.set(input[1].value()); });

    const auto graph = [&](wp<TS<i64>> input) { return read_item(replay_dictionary(make_dictionary(input))); };

    CHECK(hg::run_graph(graph, {17}).equals({17}));
}

TEST_CASE("provider replay prefers exact runtime handlers over semantic handlers",
          "[evaluation][feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::RuntimeReplaySeries;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_time = TimeSeriesState{};
    input_time.publish(time);
    const auto input_value = i64{17};
    const auto input =
        In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_time, &input_value, true}};

    auto &dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>::instance();
    auto semantic = TimeSeriesTickOperations::for_type<Series, Out<Series, provider::view>>(
        provider::write_tick, provider::replay_tick_view_override, provider::discard_tick);
    REQUIRE(dispatch.add(Series::type(), std::move(semantic)));
    auto runtime = TimeSeriesTickOperations::for_replay<Out<Series, provider::view>>(
        [](auto &reader, const auto &output) { output.set(reader.template read_integer<i64>() + 1000); });
    REQUIRE(dispatch.add(provider::series_view_runtime_type(Series::type()), std::move(runtime)));

    const auto buffer = util::buffer::contiguous(32);
    auto writer = TimeSeriesTickWriter{buffer};
    REQUIRE(writer.write(input, time));

    auto view_state_time = TimeSeriesState{};
    auto view_value = provider::SeriesViewStorage{};
    auto view_state = OutputState{provider::series_view_runtime_type(Series::type())};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    view_state.bind(view_state_time, &view_value, evaluation_time);
    const auto view_output = Out<TS_T>{TimeSeriesOutputBinding{view_state}};
    auto reader = TimeSeriesTickReader{buffer, Series::type()};

    CHECK(reader.replay(view_output));

    CHECK(view_value.value == 1017);
}

TEST_CASE("runtime replay registration does not hide semantic write registration",
          "[evaluation][feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::WriteRegistrationSeries;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input_data =
        TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value, true};
    const auto input = In<Series>{input_data};

    auto &dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>::instance();
    provider::written_tick_count = 0;
    auto semantic = TimeSeriesTickOperations::for_write<Series>(provider::write_tick);
    REQUIRE(semantic.set_discard(provider::discard_tick));
    REQUIRE(dispatch.add(Series::type(), semantic));
    CHECK_FALSE(dispatch.add(Series::type(), std::move(semantic)));
    auto runtime =
        TimeSeriesTickOperations::for_replay<Out<Series, provider::view>>(provider::replay_tick_view);
    REQUIRE(dispatch.add(provider::series_runtime_type(Series::type()), std::move(runtime)));
    const auto buffer = util::buffer::chain(256);
    auto writer = TimeSeriesTickWriter{buffer};
    CHECK(writer.write(input, time));
    CHECK(provider::written_tick_count == 1);
    auto reader = TimeSeriesTickReader{buffer, Series::type()};

    auto output_time = TimeSeriesState{};
    auto output_value = i64{};
    auto output_state = OutputState{provider::series_runtime_type(Series::type())};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_value, evaluation_time);
    const auto output = Out<TS_T>{TimeSeriesOutputBinding{output_state}};

    CHECK(reader.replay(output));
    CHECK(output_value == 17);
}

TEST_CASE("provider replay accepts an erased output with its runtime representation",
          "[evaluation][feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::Series<provider::Number<i64>>;
    const auto &runtime_type = provider::series_runtime_type(Series::type());
    auto dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>{};
    auto callback_count = 0;
    auto callback_runtime_type = static_cast<const TimeSeriesRuntimeType *>(nullptr);
    auto callback_data = static_cast<const void *>(nullptr);
    auto operations = TimeSeriesTickOperations::for_replay<Out<TS_T>>(
        [&](auto &reader, const auto &output) {
            static_assert(std::same_as<std::remove_cvref_t<decltype(output)>, Out<TS_T>>);
            ++callback_count;
            callback_runtime_type = &output.runtime_type();
            callback_data = output.data();
            auto &state = output.output_state();
            *static_cast<i64 *>(state.mutable_data()) = reader.template read_integer<i64>();
            state.publish();
        });
    REQUIRE(dispatch.add(runtime_type, std::move(operations)));

    const auto buffer = util::buffer::contiguous(32);
    const auto expected_value = i64{42};
    {
        auto writer = util::buffer_writer{buffer};
        auto context = ScalarBufferWriteContext{writer};
        details::TickHeader{details::TickOperation::tick, true}.write(context);
        context.write_bytes(std::as_bytes(std::span{&expected_value, std::size_t{1}}));
        writer.commit();
    }

    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    auto output_time = TimeSeriesState{};
    auto output_value = i64{};
    auto output_state = OutputState{runtime_type};
    output_state.bind(output_time, &output_value, evaluation_time);
    const auto output = Out<TS_T>{TimeSeriesOutputBinding{output_state}};
    auto reader = util::buffer_reader{buffer};
    auto read_context = NativeTickReadContext{reader, false};
    auto replay = details::TimeSeriesTickReplay<details::NativeTickEncoding>{read_context, dispatch};

    replay.apply_erased(Series::type(), output);

    CHECK(callback_count == 1);
    CHECK(callback_runtime_type == &runtime_type);
    CHECK(callback_data == &output_value);
    CHECK(output_value == expected_value);
    CHECK(output.valid());
    CHECK(output.last_updated() == evaluation_time);
}

TEST_CASE("tick replay dispatch reaches provider-declared outputs",
          "[evaluation][feature:time-series-storage][series:generic][declaration:concrete]") {
    using Series = provider::RuntimeOutputSeries;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input_data =
        TimeSeriesInputData{cpp_time_series_runtime_type<Series>(), input_state, &input_value, true};
    const auto input = In<Series>{input_data};

    auto &dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>::instance();
    auto runtime = TimeSeriesTickOperations::for_write<Series>(provider::write_tick);
    REQUIRE(runtime.set_replay<Out<Series>>(provider::replay_tick_default));
    auto semantic = TimeSeriesTickOperations::for_discard(provider::discard_tick);
    REQUIRE(dispatch.add(provider::series_runtime_type(Series::type()), std::move(runtime)));
    REQUIRE(dispatch.add(Series::type(), std::move(semantic)));
    const auto buffer = util::buffer::chain(256);
    auto writer = TimeSeriesTickWriter{buffer};
    CHECK(writer.write(input, time));
    auto reader = TimeSeriesTickReader{buffer, Series::type()};

    auto default_output_time = TimeSeriesState{};
    auto default_output_value = i64{};
    auto default_output_state = OutputState{provider::series_runtime_type(Series::type())};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    default_output_state.bind(default_output_time, &default_output_value, evaluation_time);
    auto default_output = Out<Series>{TimeSeriesOutputBinding{default_output_state}};

    CHECK(reader.replay(default_output));
    CHECK(default_output_value == 17);
}

TEST_CASE("a node delays a configured provider output through ticks",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:generic][declaration:concrete][transition:update]") {
    using Series = provider::Series<i64>;

    const auto provide = node([](In<TS<i64>> input, Out<Series, provider::view> output) { output.set(*input); });

    const auto delay = node<provider::OneTickDelay>();

    const auto consume = node([](In<Series> input, Out<TS<i64>> output) { output.set(input.value()); });

    const auto graph = [&](wp<TS<i64>> input) { return consume(delay(provide(input))); };

    const auto actual = hg::run_graph(graph, {1, 2, 3, 4});

    CHECK(actual.equals<i64>({std::nullopt, 1, 2, 3, 4}));
}

TEST_CASE("feedback uses registered handlers for provider time series",
          "[evaluation][feature:feedback][feature:time-series-storage][feature:timed-scheduling]"
          "[series:generic][declaration:concrete][transition:update]") {
    using Series = provider::FeedbackSeries;
    provider::written_tick_count = 0;
    provider::replayed_tick_count = 0;
    provider::discarded_tick_count = 0;
    auto &dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>::instance();
    auto semantic = TimeSeriesTickOperations::for_type<Series>(
        provider::write_tick, provider::replay_tick_default, provider::discard_tick);
    REQUIRE(dispatch.add(Series::type(), std::move(semantic)));

    const auto provide = node([](In<TS<i64>> input, Out<Series, provider::view> output) { output.set(*input); });

    const auto consume = node([](In<Series> input, Out<TS<i64>> output) { output.set(input.value()); });

    const auto graph = [&](wp<TS<i64>> input) {
        auto loop = feedback<Series>("provider_feedback");
        const wp<Series> feedback_output = loop;
        const auto output = consume(feedback_output);
        loop = provide(input);
        return output;
    };

    const auto actual = hg::run_graph(graph, {2, 5, 7});
    CHECK(actual.equals<i64>({std::nullopt, 2, 5, 7}));
    CHECK(provider::written_tick_count == 3);
    CHECK(provider::replayed_tick_count == 3);
    CHECK(provider::discarded_tick_count == 3);
}

TEST_CASE("a provider output binding works in a callable node",
          "[evaluation][time_series][feature:test-graph]") {
    using Series = provider::Series<i64>;
    static_assert(!details::direct_time_series_input<In<Series>>);
    static_assert(details::direct_time_series_output<Out<Series>>);

    const auto provide = node([](In<TS<i64>> input, Out<Series> output) { output.set(*input); });

    const auto consume = node([](In<Series> input, Out<TS<i64>> output) { output.set(input.value()); });

    const auto graph = [&](wp<TS<i64>> input) { return consume(provide(input)); };

    CHECK(hg::run_graph(graph, {3, 8}).equals<i64>({3, 8}));
}

TEST_CASE("a provider generic series resolves its scalar and guarantee variables",
          "[type][time_series][feature:type-system][declaration:generic]") {
    using Generic = provider::Series<hg::SCALAR, guarantee_variable<"G">>;
    using Concrete = provider::Series<i64>;
    using GenericValue = TS<i64, guarantee_variable<"G">>;
    static_assert(time_series_type_traits<Generic>::generic);
    static_assert(details::direct_time_series_input<In<GenericValue>>);
    static_assert(details::direct_time_series_output<Out<GenericValue>>);

    auto count = 0;
    const auto *guarantee = static_cast<const GuaranteeVariable *>(nullptr);
    for_each_declaration_variable<Generic>([&]<typename Variable>(const auto &value) {
        ++count;
        if constexpr (std::same_as<Variable, GuaranteeVariableDeclaration<"G">>) {
            guarantee = &value;
        }
    });
    CHECK(count == 2);
    REQUIRE(guarantee != nullptr);

    auto type_map = TypeMap{};
    CHECK(Generic::type().match(Concrete::type(), type_map));
    CHECK(&Generic::type().resolve(type_map) == &Concrete::type());
    CHECK(type_map.find(*guarantee) != nullptr);
}

TEST_CASE("a generic provider input matches a concrete provider series", "[evaluation][time_series][feature:test-graph]") {
    using Concrete = provider::Series<i64>;
    using Generic = provider::Series<hg::SCALAR>;
    static_assert(!details::direct_time_series_input<In<Generic>>);

    const auto provide = node([](In<TS<i64>> input, Out<Concrete> output) { output.set(*input); });

    const auto consume = node([](In<Generic> input, Out<TS<i64>> output) { output.set(input.value()); });

    const auto graph = [&](wp<TS<i64>> input) { return consume(provide(input)); };

    CHECK(hg::run_graph(graph, {4, 9}).equals<i64>({4, 9}));
}

TEST_CASE("a provider scalar declaration resolves in a generic series signature",
          "[evaluation][time_series][feature:test-graph]") {
    using Concrete = provider::Series<provider::Number<i64>>;
    using Generic = provider::Series<provider::Number<hg::SCALAR>>;
    static_assert(scalar_declaration_traits<provider::Number<hg::SCALAR>>::generic);

    const auto provide = node([](In<TS<i64>> input, Out<Concrete> output) { output.set(*input); });

    const auto consume = node([](In<Generic> input, Out<TS<i64>> output) { output.set(input.value()); });

    const auto graph = [&](wp<TS<i64>> input) { return consume(provide(input)); };

    CHECK(hg::run_graph(graph, {11, 14}).equals<i64>({11, 14}));
}

TEST_CASE("a builtin collection publishes provider items", "[evaluation][time_series][feature:test-graph]") {
    using Item = provider::Series<i64>;
    using List = TSL<Item, 1>;
    const auto &item_runtime_type = cpp_time_series_runtime_type<Item>();
    const auto available = std::array<const TimeSeriesRuntimeType *, 1>{&item_runtime_type};
    const auto &runtime_type = resolve_time_series_runtime_type(List::type(), available);

    CHECK(&runtime_type.item_layout(0).runtime_type == &item_runtime_type);

    const auto &registered_runtime_type = cpp_time_series_runtime_type<List>();
    static const auto alternate_item_runtime_type = provider::SeriesRuntimeType{Item::type()};
    const auto alternate_available = std::array<const TimeSeriesRuntimeType *, 1>{&alternate_item_runtime_type};
    const auto &alternate_runtime_type = resolve_time_series_runtime_type(List::type(), alternate_available);
    CHECK(&alternate_runtime_type.item_layout(0).runtime_type == &alternate_item_runtime_type);
    CHECK(&alternate_runtime_type != &registered_runtime_type);

    const auto make_list = node([](In<TS<i64>> input, Out<List> output) { output[0].set(*input); });

    const auto consume = node([](In<List> input, Out<TS<i64>> output) { output.set(input[0].value()); });

    const auto graph = [&](wp<TS<i64>> input) { return consume(make_list(input)); };

    CHECK(hg::run_graph(graph, {6, 10}).equals<i64>({6, 10}));
}

TEST_CASE("a sparse builtin list publishes provider items",
          "[evaluation][time_series][feature:test-graph][series:sparse-tsl][scalar:i64]"
          "[declaration:concrete]") {
    using Item = provider::Series<i64>;
    const auto &item_runtime_type = cpp_time_series_runtime_type<Item>();
    static const auto alternate_item_runtime_type = provider::SeriesRuntimeType{Item::type()};
    const auto alternate_available = std::array<const TimeSeriesRuntimeType *, 1>{&alternate_item_runtime_type};

    const auto &default_runtime_type = cpp_time_series_runtime_type<TSL<Item>>();
    CHECK(&default_runtime_type.item_runtime_type(7) == &item_runtime_type);
    const auto &sparse_runtime_type = resolve_time_series_runtime_type(TSL<Item>::type(), alternate_available);
    CHECK(&sparse_runtime_type.item_runtime_type(7) == &alternate_item_runtime_type);
    const auto invalid_sparse_runtime_type = provider::SeriesRuntimeType{TSL<Item>::type()};
    CHECK_THROWS_AS(register_time_series_runtime_type(invalid_sparse_runtime_type), std::invalid_argument);

    static const auto non_copy_item_runtime_type = provider::UnsupportedCopyRuntimeType{Item::type()};
    const auto non_copy_available = std::array<const TimeSeriesRuntimeType *, 1>{&non_copy_item_runtime_type};
    const auto &non_copy_sparse_runtime_type =
        resolve_time_series_runtime_type(TSL<Item>::type(), non_copy_available);
    CHECK_FALSE(non_copy_item_runtime_type.supports_byte_copy_initialization());
    CHECK(non_copy_sparse_runtime_type.supports_byte_copy_initialization());

    const auto make_list = node([](In<TS<i64>> input, Out<TSL<Item>> output) { output[7].set(*input); });
    const auto consume = node([](In<TSL<Item>> input, Out<TS<i64>> output) { output.set(input[7].value()); });
    const auto graph = [&](wp<TS<i64>> input) { return consume(make_list(input)); };

    CHECK(hg::run_graph(graph, {8, 12}).equals<i64>({8, 12}));
}

TEST_CASE("nested sparse lists publish provider items",
          "[evaluation][time_series][feature:test-graph][series:sparse-tsl][scalar:i64]"
          "[declaration:concrete][shape:nested]") {
    using Item = provider::Series<i64>;
    const auto make_nested_list = node([](In<TS<i64>> input, Out<TSL<TSL<Item>>> output) {
        output[7][3].set(*input);
    });
    const auto consume_nested_list = node([](In<TSL<TSL<Item>>> input, Out<TS<i64>> output) {
        output.set(input[7][3].value());
    });
    const auto nested_graph = [&](wp<TS<i64>> input) { return consume_nested_list(make_nested_list(input)); };

    CHECK(hg::run_graph(nested_graph, {13, 17}).equals<i64>({13, 17}));
}

TEST_CASE("an aggregate node binds configured provider outputs through public owners",
          "[evaluation][time_series][feature:test-graph]") {
    using Series = provider::Series<i64>;

    const auto provide = node([](In<TS<i64>> input, Out<Series> output) { output.set(*input); });

    const auto consume = node([](In<Series> input, Out<TS<i64>> output) { output.set(input.value()); });

    const auto aggregate = node<provider::Aggregate>();

    const auto graph = [&](wp<TS<i64>> input) { return consume(aggregate(provide(input))); };

    CHECK(hg::run_graph(graph, {5, 7}).equals<i64>({5, 7}));
}

TEST_CASE("configured provider outputs select distinct callable and aggregate runtimes",
          "[evaluation][time_series][feature:test-graph]") {
    using Series = provider::Series<i64>;
    const auto &default_runtime = cpp_time_series_runtime_type<Series>();
    const auto &view_runtime = provider::series_view_runtime_type(Series::type());
    CHECK(&default_runtime != &view_runtime);
    CHECK(default_runtime.value_size() != view_runtime.value_size());

    const auto *callable_runtime = static_cast<const TimeSeriesRuntimeType *>(nullptr);
    const auto callable_provide =
        node([](In<TS<i64>> input, Out<Series, provider::view> output) { output.set(*input); });

    const auto callable_consume = node([&](In<Series> input, Out<TS<i64>> output) {
        callable_runtime = &input.runtime_type();
        output.set(input.value());
    });

    const auto callable_graph = [&](wp<TS<i64>> input) { return callable_consume(callable_provide(input)); };

    CHECK(hg::run_graph(callable_graph, {2, 3}).equals<i64>({2, 3}));
    CHECK(callable_runtime == &view_runtime);

    const auto *aggregate_runtime = static_cast<const TimeSeriesRuntimeType *>(nullptr);

    const auto aggregate = node<provider::ViewAggregate>();

    const auto aggregate_consume = node([&](In<Series> input, Out<TS<i64>> output) {
        aggregate_runtime = &input.runtime_type();
        output.set(input.value());
    });

    const auto aggregate_graph = [&](wp<TS<i64>> input) { return aggregate_consume(aggregate(input)); };

    CHECK(hg::run_graph(aggregate_graph, {4, 5}).equals<i64>({4, 5}));
    CHECK(aggregate_runtime == &view_runtime);
}

TEST_CASE("a runtime-signature node binds its configured provider output",
          "[evaluation][time_series][feature:test-graph][definition:runtime]") {
    using Series = provider::Series<i64>;
    auto invalidated = false;
    provider::view_invalidation_observer = &invalidated;

    const auto provide = node(RuntimeProviderViewDefinition{});
    const auto *selected_runtime = static_cast<const TimeSeriesRuntimeType *>(nullptr);

    const auto consume = node([&](In<Series> input, Out<TS<i64>> output) {
        selected_runtime = &input.runtime_type();
        output.set(input.value());
    });

    const auto graph = [&](wp<TS<i64>> input) { return consume(provide(input)); };

    const auto actual = hg::run_graph(graph, {12, 0, 14});
    provider::view_invalidation_observer = nullptr;

    CHECK(actual.equals<i64>({12, std::nullopt, 14}));
    CHECK(invalidated);
    CHECK(selected_runtime == &provider::series_view_runtime_type(Series::type()));
}

TEST_CASE("configured output conversion rejects an incompatible semantic time series",
          "[type][time_series][feature:time-series-storage]") {
    using Series = provider::Series<i64>;
    auto time = TimeSeriesState{};
    auto value = provider::SeriesViewStorage{};
    auto state = OutputState{provider::series_view_runtime_type(Series::type())};
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    state.bind(time, &value, evaluation_time);
    const auto erased = Out<TS_T>{TimeSeriesOutputBinding{state}};

    CHECK_THROWS_AS((erased.as_output<Out<provider::Series<string>, provider::view>>()), std::bad_cast);
}

TEST_CASE("tick replay rejects an incompatible configured output declaration",
          "[evaluation][feature:time-series-storage][series:generic]") {
    using Series = provider::IncompatibleReplaySeries;
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{};
    input_state.publish(time);
    const auto input_value = i64{17};
    const auto input =
        In<Series>{TimeSeriesInputData{provider::series_runtime_type(Series::type()), input_state, &input_value, true}};

    provider::incompatible_replay_called = false;
    auto &dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>::instance();
    auto semantic = TimeSeriesTickOperations::for_type<Series>(
        provider::write_tick, provider::replay_tick_default, provider::discard_tick);
    REQUIRE(dispatch.add(Series::type(), std::move(semantic)));
    auto runtime = TimeSeriesTickOperations::for_replay<Out<provider::Series<string>, provider::view>>(
        [](auto &, const auto &) { provider::incompatible_replay_called = true; });
    REQUIRE(dispatch.add(provider::series_view_runtime_type(Series::type()), std::move(runtime)));

    const auto buffer = util::buffer::chain(128);
    auto writer = TimeSeriesTickWriter{buffer};
    REQUIRE(writer.write(input, time));

    auto output_time = TimeSeriesState{};
    auto output_value = provider::SeriesViewStorage{};
    auto output_state = OutputState{provider::series_view_runtime_type(Series::type())};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_value, evaluation_time);
    const auto output = Out<TS_T>{TimeSeriesOutputBinding{output_state}};
    auto reader = TimeSeriesTickReader{buffer, Series::type()};

    CHECK_THROWS_AS(reader.replay(output), std::bad_cast);
    CHECK_FALSE(provider::incompatible_replay_called);
    CHECK_FALSE(reader.has_next());
}

TEST_CASE("ordinary provider outputs use resolved declarations instead of input runtimes",
          "[evaluation][time_series][feature:test-graph]") {
    using Series = provider::Series<i64>;
    using List = TSL<Series, 1>;
    const auto &default_runtime = cpp_time_series_runtime_type<Series>();

    const auto *generic_runtime = static_cast<const TimeSeriesRuntimeType *>(nullptr);

    const auto concrete_provide = node([](In<TS<i64>> input, Out<Series> output) { output.set(*input); });

    const auto generic_copy = node([](In<provider::Series<hg::SCALAR>> input,
                                      Out<provider::Series<hg::SCALAR>> output) { output.set(input.value()); });

    const auto generic_consume = node([&](In<Series> input, Out<TS<i64>> output) {
        generic_runtime = &input.runtime_type();
        output.set(input.value());
    });

    const auto generic_graph = [&](wp<TS<i64>> input) {
        return generic_consume(generic_copy(concrete_provide(input)));
    };

    CHECK(hg::run_graph(generic_graph, {6, 7}).equals<i64>({6, 7}));
    CHECK(generic_runtime == &default_runtime);

    const auto *default_runtime_after_view = static_cast<const TimeSeriesRuntimeType *>(nullptr);

    const auto view_provide = node([](In<TS<i64>> input, Out<Series, provider::view> output) { output.set(*input); });

    const auto default_copy = node([](In<Series> input, Out<Series> output) { output.set(input.value()); });

    const auto default_consume = node([&](In<Series> input, Out<TS<i64>> output) {
        default_runtime_after_view = &input.runtime_type();
        output.set(input.value());
    });

    const auto default_graph = [&](wp<TS<i64>> input) { return default_consume(default_copy(view_provide(input))); };

    CHECK(hg::run_graph(default_graph, {8, 9}).equals<i64>({8, 9}));
    CHECK(default_runtime_after_view == &default_runtime);

    const auto *list_item_runtime = static_cast<const TimeSeriesRuntimeType *>(nullptr);

    const auto make_list = node([](In<Series> input, Out<List> output) { output[0].set(input.value()); });

    const auto list_consume = node([&](In<List> input, Out<TS<i64>> output) {
        const auto item = input[0];
        list_item_runtime = &item.runtime_type();
        output.set(item.value());
    });

    const auto list_graph = [&](wp<TS<i64>> input) { return list_consume(make_list(view_provide(input))); };

    CHECK(hg::run_graph(list_graph, {10, 11}).equals<i64>({10, 11}));
    CHECK(list_item_runtime == &default_runtime);
}

TEST_CASE("a configured provider output invalidates through its declared interface",
          "[evaluation][time_series][feature:test-graph]") {
    using Series = provider::Series<i64>;
    auto invalidated = false;
    provider::view_invalidation_observer = &invalidated;

    const auto source = node([](In<TS<i64>> input, Out<TS<i64>> output) {
        if (*input == 0) {
            output.invalidate();
        } else {
            output.set(*input);
        }
    });

    const auto provide = node([](In<TS<i64>> input, Out<Series, provider::view> output) { output.set(*input); });

    const auto consume = node([](In<Series> input, Out<TS<i64>> output) { output.set(input.value()); });

    const auto graph = [&](wp<TS<i64>> input) { return consume(provide(source(input))); };

    CHECK(hg::run_graph(graph, {12, 0}).equals<i64>({12, std::nullopt}));
    CHECK(invalidated);
    provider::view_invalidation_observer = nullptr;
}

TEST_CASE("a mismatched provider selector does not register a node", "[type][time_series][feature:test-graph]") {
    using Series = provider::Series<string>;

    const auto node = hg::node([](Out<Series, provider::view>) {});
    auto wiring = GraphWiring{};
    auto context = WiringContext{wiring};

    CHECK_THROWS_AS(node(), WiringError);
    CHECK_NOTHROW(wiring.finalize());
    CHECK(wiring.nodes().empty());
    CHECK(wiring.outputs().empty());
}
