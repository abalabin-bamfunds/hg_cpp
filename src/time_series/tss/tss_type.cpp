#include <hg/type/time_series_set_type.hpp>

#include <hg/scalar/runtime_type.hpp>
#include <hg/time_series/tss/tss_runtime_type.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/symbol.hpp>

#include "../../type/type_registration.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <vector>

namespace hg {
namespace {

class ResolvedTimeSeriesSetType final : public TimeSeriesSetType {
  public:
    ResolvedTimeSeriesSetType(const ScalarType &item_type, TimeSeriesGuarantee guarantee)
        : TimeSeriesSetType(item_type, guarantee) {
        set_default_runtime_type_factory([](const TimeSeriesType &type) -> const TimeSeriesRuntimeType & {
            const auto &set = static_cast<const TimeSeriesSetType &>(type);
            return details::time_series_set_runtime_type(set, resolve_default_scalar_runtime_type(set.item_type()));
        });
    }

    bool is_resolved() const noexcept override { return true; }
    [[nodiscard]] const Type &resolve(const TypeMap &) const override { return *this; }
};

struct TimeSeriesSetTypeKey {
    const ScalarType *item;
    TimeSeriesGuarantee guarantee;

    bool operator==(const TimeSeriesSetTypeKey &) const = default;
};

struct TimeSeriesSetTypeKeyHash {
    std::size_t operator()(const TimeSeriesSetTypeKey &key) const noexcept {
        const auto item = std::hash<const ScalarType *>{}(key.item);
        const auto guarantee = std::hash<int>{}(static_cast<int>(key.guarantee));
        return item ^ (guarantee << 1U);
    }
};

struct GenericTimeSeriesSetTypeKey {
    const ScalarType *item;
    const GuaranteeVariable *guarantee_variable;
    std::optional<TimeSeriesGuarantee> guarantee_value;

    bool operator==(const GenericTimeSeriesSetTypeKey &) const = default;
};

struct GenericTimeSeriesSetTypeKeyHash {
    std::size_t operator()(const GenericTimeSeriesSetTypeKey &key) const noexcept {
        auto result = std::hash<const ScalarType *>{}(key.item);
        result ^= std::hash<const GuaranteeVariable *>{}(key.guarantee_variable) + (result << 6U) + (result >> 2U);
        result ^= std::hash<int>{}(static_cast<int>(key.guarantee_value.value_or(TimeSeriesGuarantee::ordinary))) +
                  (result << 6U) + (result >> 2U);
        return result;
    }
};

} // namespace

void TimeSeriesSetType::append_name(std::string &result) const {
    result += "TSS<";
    result += item_type().format_name();
    append_guarantee(result);
    result += '>';
}

void TimeSeriesSetType::append_qualified_name(std::string &result) const {
    result += "TSS<";
    result += item_type().format_qualified_name();
    append_guarantee(result);
    result += '>';
}

const TimeSeriesType &TimeSeriesSetType::with_guarantee(GuaranteeParameter guarantee) const {
    return time_series_set_type(item_type(), guarantee);
}

bool TimeSeriesSetType::do_match(const Type &supplied, TypeMap &type_map) const {
    const auto *set = type_cast<TimeSeriesSetType>(&supplied);
    if (set == nullptr || !set->guarantee().value()) {
        return false;
    }

    auto trial = type_map.overlay();
    const auto item_matches = item_type().is_resolved() ? &item_type() == &set->item_type()
                                                        : item_type().match(set->item_type(), trial);
    if (!item_matches || !guarantee().match(*set->guarantee().value(), trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

const Type &GenericTimeSeriesSetType::resolve(const TypeMap &type_map) const {
    const auto &resolved_item = item_type().resolve(type_map);
    const auto *scalar = type_cast<ScalarType>(&resolved_item);
    if (scalar == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSS"},
                                  "time series set item did not resolve to a scalar type"};
    }
    if (scalar->is_resolved() && !scalar->supports_hash()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSS"},
                                  "time series set item type does not support hashing"};
    }

    const auto resolved_guarantee = guarantee().resolve(type_map);
    return time_series_set_type(*scalar, resolved_guarantee);
}

const GenericTimeSeriesSetType &generic_time_series_set_type(const ScalarType &item_type,
                                                             GuaranteeParameter guarantee) {
    const auto key = GenericTimeSeriesSetTypeKey{&item_type, guarantee.variable(), guarantee.value()};
    return TypeRegistry::instance().get_or_create<GenericTimeSeriesSetType, GenericTimeSeriesSetTypeKeyHash>(
        key, [&] { return std::make_unique<GenericTimeSeriesSetType>(item_type, guarantee); });
}

const TimeSeriesSetType &time_series_set_type(const ScalarType &item_type, GuaranteeParameter guarantee) {
    if (item_type.is_resolved() && guarantee.value()) {
        return time_series_set_type(item_type, *guarantee.value());
    }
    return generic_time_series_set_type(item_type, guarantee);
}

const TimeSeriesSetType &time_series_set_type(const ScalarType &item_type, TimeSeriesGuarantee guarantee) {
    if (!item_type.is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSS"},
                                  "time series set item type is unresolved"};
    }

    if (!item_type.supports_hash()) {
        throw std::invalid_argument{"time series set item type does not support hashing"};
    }
    if (auto *registration = details::SemanticTypeRegistration::current()) {
        registration->require_hash(item_type, details::HashRequirement::time_series_set_item);
    }

    return TypeRegistry::instance().get_or_create<ResolvedTimeSeriesSetType, TimeSeriesSetTypeKeyHash>(
        TimeSeriesSetTypeKey{&item_type, guarantee},
        [&] { return std::make_unique<ResolvedTimeSeriesSetType>(item_type, guarantee); });
}

} // namespace hg
