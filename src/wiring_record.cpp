#include <hg/graph/details/wiring_record.hpp>

#include <hg/graph/details/wiring_record_overlay.hpp>

#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/literal/value.hpp>
#include <hg/util/scope_exit.hpp>

#include "wiring_storage.hpp"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace hg::details {

static_assert(alignof(WiringRecord) >= alignof(void *));

WiringPoint WiringRecord::point(const WiringRecord &record) noexcept {
    return WiringPoint{record};
}

void WiringRecord::add_materialisation_option(const TimeSeriesType &, double, Signature,
                                             WiringMaterialisationBuilder) const {
    throw WiringError{"this wiring point does not accept materialisation options"};
}

std::vector<WiringMaterialisationOption> WiringRecord::materialisation_options() const { return {}; }

std::optional<WiringErrorContext> WiringRecord::materialisation_context(const TimeSeriesType &) const {
    return std::nullopt;
}

MaterialisationPreparation WiringRecord::prepare_materialisation(const TimeSeriesType &target_type) const {
    if (!target_type.accepts(type())) {
        throw WiringError{"this wiring point does not provide a compatible semantic form"};
    }
    return {};
}

WiringPoint WiringRecord::expand_materialisation(const TimeSeriesType &, std::span<const WiringArgument>,
                                                 std::span<const TimeSeriesType *const>) const {
    throw WiringError{"this wiring point does not provide materialisation options"};
}

WiringRecordOverlay::WiringRecordOverlay(GraphWiring &wiring) noexcept : wiring_{&wiring} {}

WiringRecordOverlay::~WiringRecordOverlay() = default;

WiringPoint WiringRecordOverlay::add(std::unique_ptr<WiringRecord> record) {
    auto &result = *record;
    result.initialize_overlay(*wiring_);
    records_.push_back(std::move(record));
    return WiringRecord::point(result);
}

void WiringRecordOverlay::clear() noexcept {
    records_.clear();
}

WiringPoint add_wiring_record(std::unique_ptr<WiringRecord> record) {
    return WiringContext::current().wiring().register_record(std::move(record));
}

WiringPoint add_item_wiring_record(WiringPoint parent, item_id_t item,
                                   std::unique_ptr<WiringRecord> record) {
    return parent.record()->wiring().register_item_record(parent, item, std::move(record));
}

} // namespace hg::details

namespace hg {

WiringArgument::WiringArgument(Literal value)
    : value_{ScalarArgument{ScalarValue<>{ScalarValue<Opaque<Literal>>{std::move(value)}}}} {}

bool WiringArgument::is_literal() const noexcept {
    return is_scalar() && &scalar_type() == &cpp_scalar_type<Opaque<Literal>>();
}

const Literal &WiringArgument::literal() const {
    if (!is_literal()) {
        throw std::logic_error{"a wiring argument does not contain a literal"};
    }
    const auto value = scalar();
    return Scalar<Opaque<Literal>>::from(value).value();
}

WiringArgument::WiringArgument(WiringPoint point) : value_{TimeSeriesArgument{point}} {
    annotations_.passive = point.is_passive();
    if (point.record() == nullptr) {
        return;
    }
    if (annotations_.passive) {
        return;
    }
    if (const auto *source = point.record()->scalar_argument_source()) {
        annotations_ = source->annotations();
        value_ = copy_value(*source);
    }
}

bool WiringArgument::is_scalar_lifted() const noexcept {
    if (!is_time_series()) {
        return false;
    }
    const auto record = time_series().record();
    return record != nullptr && record->scalar_argument_source() != nullptr;
}

bool WiringPoint::has_default_materialisation() const noexcept {
    return record() != nullptr && record()->has_default_materialisation();
}

void WiringPoint::add_materialisation_option(const TimeSeriesType &target_type, double cost,
                                            Signature input_signature,
                                            WiringMaterialisationBuilder builder) const {
    if (!has_output()) {
        throw WiringError{"a materialisation option requires a wiring point"};
    }

    record()->wiring().add_materialisation_option(*this, target_type, cost, std::move(input_signature),
                                                 std::move(builder));
}

std::vector<WiringMaterialisationOption> WiringPoint::materialisation_options() const {
    if (!has_output()) {
        throw WiringError{"materialisation options require a wiring point"};
    }

    return record()->wiring().materialisation_options(*this);
}

WiringPoint GraphWiring::materialize(WiringPoint point, const TimeSeriesType &type) {
    using details::WiringRecord;

    if (!point.has_output()) {
        throw WiringError{"wiring-point materialization requires an output"};
    }
    const auto &record = *point.record();
    if (&record.wiring() != this) {
        throw WiringError{"a WiringPoint belongs to another GraphWiring"};
    }

    const auto hash = details::wiring_lookup_hash(&record, &type);
    const auto existing = materialized_wiring_points_index_.find(hash, [&](auto position) {
        const auto &entry = materialized_wiring_points_[position];
        return entry.record == &record && entry.type == &type;
    });
    if (existing) {
        auto result = WiringRecord::point(*materialized_wiring_points_[*existing].result);
        return point.is_passive() ? result.with_passive_activity() : result;
    }
    ensure_open();

    if (std::ranges::any_of(active_materialisations_, [&](const auto &request) {
            return request.record == &record && request.type == &type;
        })) {
        throw WiringError{"wiring-point materialization contains a dependency cycle"};
    }
    active_materialisations_.push_back({&record, &type});
    auto remove_active_request = util::scope_exit{[&]() noexcept { active_materialisations_.pop_back(); }};

    auto result = record.materialize(type);
    if (!result.has_output()) {
        throw WiringError{"wiring-point materialization returned no point"};
    }
    if (&result.graph() != this) {
        throw WiringError{"wiring-point materialization returned a wiring point from another graph wiring"};
    }
    if (!result.record()->graph_owned()) {
        throw WiringError{"wiring-point materialization returned a temporary wiring record"};
    }
    if (!type.accepts(result.type())) {
        const auto requested = std::string{type.format_name()};
        const auto produced = std::string{result.type().format_name()};
        throw WiringError{"wiring-point materialization requested " + requested + " but produced " + produced};
    }

    if (!result.record()->has_wired_output() && !result.record()->input_binding(type)) {
        result = materialize(result, type);
    }
    if (!result.record()->has_wired_output() && !result.record()->input_binding(type)) {
        throw WiringError{"wiring-point materialization produced no input binding"};
    }

    if (result.record() != &record) {
        const auto position = static_cast<util::linear_hash_table::position_type>(materialized_wiring_points_.size());
        details::reserve_wiring_capacity(materialized_wiring_points_, materialized_wiring_points_.size() + 1);
        materialized_wiring_points_index_.insert(hash, position, fixed_memory_);
        materialized_wiring_points_.push_back({&record, &type, result.record()});
    }
    return point.is_passive() ? result.with_passive_activity() : result;
}

} // namespace hg
