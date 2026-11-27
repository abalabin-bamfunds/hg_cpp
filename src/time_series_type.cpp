#include <hg/type/time_series_type.hpp>

#include <hg/type/fixed_item_time_series_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/type_resolution_error.hpp>

#include <algorithm>
#include <array>
#include <span>
#include <string_view>

namespace hg {

bool TimeSeriesType::contains_reference() const { return false; }

bool TimeSeriesType::requires_reference_representation_for(const TimeSeriesType &supplied) const noexcept {
    const auto *requested_reference = type_cast<TimeSeriesReferenceType>(this);
    const auto *supplied_reference = type_cast<TimeSeriesReferenceType>(&supplied);
    if ((requested_reference == nullptr) != (supplied_reference == nullptr)) {
        return true;
    }
    if (requested_reference == nullptr) {
        return false;
    }

    return requested_reference->target_type().requires_reference_representation_for(supplied_reference->target_type());
}

const TimeSeriesType &TimeSeriesType::dereferenced_type() const { return *this; }

const TimeSeriesType &TimeSeriesType::reference_free_type() const {
    if (!is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"time series"},
                                  "an unresolved time series type cannot be made reference-free"};
    }
    if (contains_reference()) {
        throw std::invalid_argument{"a time series type containing references must define its reference-free type"};
    }
    return *this;
}

void TimeSeriesType::append_guarantee(std::string &result) const {
    if (const auto value = guarantee().value(); value && *value != TimeSeriesGuarantee::ordinary) {
        constexpr auto names = std::array<std::string_view, 4>{"", "deduplicated", "final", "const"};
        result += ", ";
        result += names[static_cast<std::size_t>(*value)];
    } else if (const auto *variable = guarantee().variable()) {
        result += ", ";
        result += variable->name().text();
    }
}

const TimeSeriesType &TimeSeriesType::with_guarantee(GuaranteeParameter guarantee) const {
    if (this->guarantee() == guarantee) {
        return *this;
    }

    throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"guarantee"},
                              "an unresolved time series type cannot change guarantee"};
}

const TimeSeriesType &TimeSeriesType::with_guarantees_from(
    const TimeSeriesType &source, std::optional<TimeSeriesGuarantee> reference_limit) const {
    if (this == &source && !reference_limit) {
        return *this;
    }

    auto effective_limit = reference_limit;
    auto *observed_source = &source;
    if (type_cast<TimeSeriesReferenceType>(this) == nullptr) {
        if (const auto *source_reference = type_cast<TimeSeriesReferenceType>(&source)) {
            const auto source_limit = source_reference->reference_limit();
            effective_limit = effective_limit ? weakest(*effective_limit, source_limit) : source_limit;
            observed_source = &source_reference->target_type();
        }
    }

    return do_with_guarantees_from(*observed_source, effective_limit);
}

const TimeSeriesType &TimeSeriesType::do_with_guarantees_from(
    const TimeSeriesType &source, std::optional<TimeSeriesGuarantee> reference_limit) const {
    auto source_guarantee = *source.guarantee().value();
    if (reference_limit) {
        source_guarantee = weakest(source_guarantee, *reference_limit);
    }

    return with_guarantee(strongest(*guarantee().value(), source_guarantee));
}

const TimeSeriesType &TimeSeriesType::with_guarantee_limit(TimeSeriesGuarantee limit) const {
    if (!is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"guarantee"},
                                  "an unresolved time series type cannot limit its guarantee"};
    }

    const auto current = guarantee().value();
    const auto limited = weakest(*current, limit);
    if (limited == *current) {
        return *this;
    }

    return with_guarantee(limited);
}

const TimeSeriesType *TimeSeriesType::common_type(const TimeSeriesType &other) const {
    const auto own_guarantee = guarantee().value();
    const auto other_guarantee = other.guarantee().value();
    if (!is_resolved() || !other.is_resolved() || !own_guarantee || !other_guarantee) {
        return nullptr;
    }

    const auto &own_shape = with_guarantee(TimeSeriesGuarantee::ordinary);
    const auto &other_shape = other.with_guarantee(TimeSeriesGuarantee::ordinary);
    if (&own_shape != &other_shape) {
        return nullptr;
    }

    return &own_shape.with_guarantee(weakest(*own_guarantee, *other_guarantee));
}

bool FixedItemTimeSeriesType::requires_reference_representation_for(const TimeSeriesType &supplied) const noexcept {
    if (TimeSeriesType::requires_reference_representation_for(supplied)) {
        return true;
    }

    const auto *collection = dynamic_cast<const FixedItemTimeSeriesType *>(&supplied);
    if (collection == nullptr) {
        return false;
    }

    const auto available_items = std::min(item_count(), collection->item_count());
    const auto count = available_items == std::dynamic_extent ? 1 : available_items;
    for (auto index = std::size_t{}; index < count; ++index) {
        if (item_type(index).requires_reference_representation_for(collection->item_type(index))) {
            return true;
        }
    }
    return false;
}

} // namespace hg
