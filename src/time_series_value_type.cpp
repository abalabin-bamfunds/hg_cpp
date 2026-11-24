#include <hg/type/time_series_value_type.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>

#include <cstddef>
#include <memory>
#include <utility>

namespace hg {
namespace {

class ResolvedTimeSeriesValueType final : public TimeSeriesValueType {
  public:
    ResolvedTimeSeriesValueType(const ScalarType &value_type, TimeSeriesGuarantee guarantee)
        : TimeSeriesValueType(value_type, guarantee) {
        set_default_runtime_type_factory([](const TimeSeriesType &type) -> const TimeSeriesRuntimeType & {
            const auto &value = static_cast<const TimeSeriesValueType &>(type);
            return time_series_value_runtime_type(value, resolve_default_scalar_runtime_type(value.value_type()));
        });
    }

    bool is_resolved() const noexcept override { return true; }

    [[nodiscard]] const Type &resolve(const TypeMap &) const override { return *this; }
};

struct TimeSeriesValueTypeKey {
    const ScalarType *value_type;
    TimeSeriesGuarantee guarantee;

    bool operator==(const TimeSeriesValueTypeKey &) const = default;
};

struct TimeSeriesValueTypeKeyHash {
    std::size_t operator()(const TimeSeriesValueTypeKey &key) const noexcept {
        const auto type = std::hash<const ScalarType *>{}(key.value_type);
        const auto guarantee = std::hash<int>{}(static_cast<int>(key.guarantee));

        return type ^ (guarantee << 1U);
    }
};

struct GenericTimeSeriesValueTypeKey {
    const ScalarType *value_type;
    const GuaranteeVariable *guarantee_variable;
    std::optional<TimeSeriesGuarantee> guarantee_value;

    bool operator==(const GenericTimeSeriesValueTypeKey &) const = default;
};

struct GenericTimeSeriesValueTypeKeyHash {
    std::size_t operator()(const GenericTimeSeriesValueTypeKey &key) const noexcept {
        auto result = std::hash<const ScalarType *>{}(key.value_type);
        result ^= std::hash<const GuaranteeVariable *>{}(key.guarantee_variable) + (result << 6U) + (result >> 2U);
        result ^= std::hash<int>{}(static_cast<int>(key.guarantee_value.value_or(TimeSeriesGuarantee::ordinary))) +
                  (result << 6U) + (result >> 2U);
        return result;
    }
};

} // namespace

void TimeSeriesValueType::format_name(std::string &result) const {
    result += "TS<";
    value_type().format_name(result);
    append_guarantee(result);
    result += '>';
}

void TimeSeriesValueType::format_qualified_name(std::string &result) const {
    result += "TS<";
    value_type().format_qualified_name(result);
    append_guarantee(result);
    result += '>';
}

const TimeSeriesValueType &time_series_value_type(const ScalarType &value_type, TimeSeriesGuarantee guarantee) {
    if (!value_type.is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TS"},
                                  "time series value type is unresolved"};
    }
    if (guarantee == TimeSeriesGuarantee::deduplicated && !value_type.supports_equality()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TS"},
                                  "a deduplicated time series requires a scalar type that supports equality",
                                  nullptr, &value_type};
    }

    return TypeRegistry::instance().get_or_create<ResolvedTimeSeriesValueType, TimeSeriesValueTypeKeyHash>(
        TimeSeriesValueTypeKey{&value_type, guarantee},
        [&] { return std::make_unique<ResolvedTimeSeriesValueType>(value_type, guarantee); });
}

const GenericTimeSeriesValueType &generic_time_series_value_type(const ScalarType &value_type,
                                                                 GuaranteeParameter guarantee) {
    const auto key = GenericTimeSeriesValueTypeKey{&value_type, guarantee.variable(), guarantee.value()};
    return TypeRegistry::instance().get_or_create<GenericTimeSeriesValueType, GenericTimeSeriesValueTypeKeyHash>(
        key, [&] { return std::make_unique<GenericTimeSeriesValueType>(value_type, guarantee); });
}

const TimeSeriesValueType &time_series_value_type(const ScalarType &value_type, GuaranteeParameter guarantee) {
    if (value_type.is_resolved() && guarantee.value()) {
        return time_series_value_type(value_type, *guarantee.value());
    }
    return generic_time_series_value_type(value_type, guarantee);
}

const TimeSeriesType &TimeSeriesValueType::with_guarantee(TimeSeriesGuarantee guarantee) const {
    return time_series_value_type(value_type(), guarantee);
}

bool TimeSeriesValueType::do_match(const Type &supplied, TypeMap &type_map) const {
    const auto *time_series = type_cast<TimeSeriesValueType>(&supplied);
    if (time_series == nullptr || !time_series->guarantee().value()) {
        return false;
    }

    auto trial_type_map = type_map.overlay();
    if (!value_type().match(time_series->value_type(), trial_type_map) ||
        !guarantee().match(*time_series->guarantee().value(), trial_type_map)) {
        return false;
    }

    type_map.apply(std::move(trial_type_map));
    return true;
}

const Type &GenericTimeSeriesValueType::resolve(const TypeMap &type_map) const {
    const auto &resolved_value_type = value_type().resolve(type_map);
    const auto *scalar_type = type_cast<ScalarType>(&resolved_value_type);
    if (scalar_type == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TS"},
                                  "time series value type did not resolve to a scalar type"};
    }

    const auto resolved_guarantee = guarantee().resolve(type_map);
    if (!scalar_type->is_resolved()) {
        if (resolved_guarantee == TimeSeriesGuarantee::deduplicated && !scalar_type->supports_equality()) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TS"},
                                      "a deduplicated time series requires a scalar type that supports equality",
                                      nullptr, scalar_type};
        }

        return generic_time_series_value_type(*scalar_type, resolved_guarantee);
    }

    return time_series_value_type(*scalar_type, resolved_guarantee);
}

} // namespace hg
