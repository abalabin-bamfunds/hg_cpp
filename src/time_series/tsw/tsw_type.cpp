#include <hg/type/time_series_window_type.hpp>

#include <hg/scalar/runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/tsw/tsw_runtime_type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/time_series/size_variable.hpp>
#include <hg/type/size_variable.hpp>
#include <hg/util/static_storage.hpp>

#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace hg {
namespace {

class ResolvedTimeSeriesWindowType final : public TimeSeriesWindowType {
  public:
    ResolvedTimeSeriesWindowType(const ScalarType &item_type, WindowPeriod period, WindowPeriod minimum,
                                 TimeSeriesGuarantee guarantee)
        : TimeSeriesWindowType{item_type, WindowPeriodParameter{period}, WindowPeriodParameter{minimum}, guarantee} {
        set_default_runtime_type_factory([](const TimeSeriesType &type) -> const TimeSeriesRuntimeType & {
            const auto &window = static_cast<const TimeSeriesWindowType &>(type);
            const auto &item = resolve_default_scalar_runtime_type(window.item_type());
            return time_series_window_runtime_type(window, item);
        });
    }

    bool is_resolved() const noexcept override { return true; }
    const Type &resolve(const TypeMap &) const override { return *this; }
};

struct WindowTypeKey {
    const ScalarType *item_type;
    WindowPeriod period;
    WindowPeriod minimum;
    TimeSeriesGuarantee guarantee;

    bool operator==(const WindowTypeKey &) const = default;
};

struct WindowTypeKeyHash {
    std::size_t operator()(const WindowTypeKey &key) const noexcept {
        auto result = std::hash<const ScalarType *>{}(key.item_type);
        const auto combine = [&](std::size_t value) {
            result ^= value + std::size_t{0x9e3779b9} + (result << 6) + (result >> 2);
        };
        combine(std::hash<WindowPeriodMode>{}(key.period.mode));
        combine(std::hash<std::int64_t>{}(key.period.value));
        combine(std::hash<WindowPeriodMode>{}(key.minimum.mode));
        combine(std::hash<std::int64_t>{}(key.minimum.value));
        combine(std::hash<int>{}(static_cast<int>(key.guarantee)));
        return result;
    }
};

struct GenericWindowTypeKey {
    const ScalarType *item_type;
    WindowPeriodParameter period;
    WindowPeriodParameter minimum;
    GuaranteeParameter guarantee;

    bool operator==(const GenericWindowTypeKey &) const = default;
};

struct GenericWindowTypeKeyHash {
    std::size_t operator()(const GenericWindowTypeKey &key) const noexcept {
        auto result = std::hash<const ScalarType *>{}(key.item_type);
        const auto combine = [&](std::size_t value) {
            result ^= value + std::size_t{0x9e3779b9} + (result << 6) + (result >> 2);
        };
        const auto hash_period = [&](const WindowPeriodParameter &period) {
            if (const auto value = period.value()) {
                combine(std::hash<WindowPeriodMode>{}(value->mode));
                combine(std::hash<std::int64_t>{}(value->value));
                return;
            }
            combine(std::hash<const WindowPeriodVariable *>{}(period.variable()));
        };
        hash_period(key.period);
        hash_period(key.minimum);
        if (const auto guarantee = key.guarantee.value()) {
            combine(std::hash<int>{}(static_cast<int>(*guarantee)));
        } else {
            combine(std::hash<const GuaranteeVariable *>{}(key.guarantee.variable()));
        }
        return result;
    }
};

void validate_window_periods(WindowPeriod period, WindowPeriod minimum) {
    if (period.is_variable() || minimum.is_variable()) {
        throw std::invalid_argument{"a resolved time series window requires concrete periods"};
    }
    if (period.mode != minimum.mode) {
        throw std::invalid_argument{"time series window period and minimum must use the same unit"};
    }
    if (period.value <= 0) {
        throw std::invalid_argument{"time series window period must be positive"};
    }
    if (minimum.value < (period.is_count() ? 1 : 0) || minimum.value > period.value) {
        throw std::invalid_argument{"time series window minimum is outside the period"};
    }
}

} // namespace

bool WindowPeriodVariable::match(WindowPeriod supplied, TypeMap &type_map) const {
    if (!supplied.is_resolved()) {
        return false;
    }
    if (const auto *mapped = type_map.find(*this)) {
        const auto *period = std::get_if<WindowPeriod>(mapped);
        if (period == nullptr) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name(),
                                      "window period variable has a non-period mapping"};
        }
        return *period == supplied;
    }
    type_map.set(*this, supplied);
    return true;
}

WindowPeriodParameter WindowPeriodVariable::resolve(const TypeMap &type_map) const {
    const auto *mapping = type_map.find(*this);
    if (mapping == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::unmapped_variable, name(),
                                  "window period variable has no type map entry"};
    }
    const auto *period = std::get_if<WindowPeriod>(mapping);
    if (period != nullptr && period->is_resolved()) {
        return WindowPeriodParameter{*period};
    }
    if (const auto *alias = std::get_if<VariableAlias>(mapping); alias != nullptr && alias->variable == this) {
        return WindowPeriodParameter{*this};
    }
    throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name(),
                              "window period variable has a non-period mapping"};
}

bool WindowPeriodParameter::match(WindowPeriod supplied, TypeMap &type_map) const {
    if (const auto period = value()) {
        return period->is_resolved() && *period == supplied;
    }
    if (const auto *size = size_variable()) {
        if (!supplied.is_count() || !std::in_range<std::size_t>(supplied.value)) {
            return false;
        }
        return size->match(static_cast<std::size_t>(supplied.value), type_map);
    }
    return variable()->match(supplied, type_map);
}

WindowPeriodParameter WindowPeriodParameter::resolve(const TypeMap &type_map) const {
    if (const auto period = value()) {
        if (period->is_variable()) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSW"},
                                      "window period parameter contains an unresolved variable"};
        }
        return *this;
    }
    if (const auto *size = size_variable()) {
        const auto resolved_size = size->resolve(type_map);
        if (const auto value = resolved_size.value()) {
            return WindowPeriodParameter{WindowPeriod{*value}};
        }
        return WindowPeriodParameter{*size};
    }
    return variable()->resolve(type_map);
}

void TimeSeriesWindowType::append_name(std::string &result) const {
    const auto append_period = [&](const WindowPeriodParameter &period) {
        if (const auto value = period.value()) {
            if (value->is_duration()) {
                result += std::to_string(value->value) + "us";
            } else {
                result += std::to_string(value->value);
            }
        } else {
            result += (period.variable() != nullptr ? period.variable()->name() : period.size_variable()->name())
                          .text();
        }
    };

    result += "TSW<";
    result += item_type().format_name();
    result += ", ";
    append_period(period());
    if (minimum() != period()) {
        result += ", ";
        append_period(minimum());
    }
    append_guarantee(result);
    result += '>';
}

void TimeSeriesWindowType::append_qualified_name(std::string &result) const {
    const auto append_period = [&](const WindowPeriodParameter &period) {
        if (const auto value = period.value()) {
            if (value->is_duration()) {
                result += std::to_string(value->value) + "us";
            } else {
                result += std::to_string(value->value);
            }
        } else {
            result += (period.variable() != nullptr ? period.variable()->name() : period.size_variable()->name())
                          .text();
        }
    };

    result += "TSW<";
    result += item_type().format_qualified_name();
    result += ", ";
    append_period(period());
    if (minimum() != period()) {
        result += ", ";
        append_period(minimum());
    }
    append_guarantee(result);
    result += '>';
}

const TimeSeriesType &TimeSeriesWindowType::with_guarantee(GuaranteeParameter guarantee) const {
    return time_series_window_type(item_type(), period(), minimum(), guarantee);
}

const TimeSeriesType &TimeSeriesWindowType::with_guarantee_limit(TimeSeriesGuarantee limit) const {
    if (!is_resolved()) {
        return TimeSeriesType::with_guarantee_limit(limit);
    }
    const auto current = *guarantee().value();
    const auto limited = weakest(current, limit);
    if (limited == current) {
        return *this;
    }
    return time_series_window_type(item_type(), *period().value(), *minimum().value(), limited);
}

const TimeSeriesType *TimeSeriesWindowType::common_type(const TimeSeriesType &other) const {
    const auto *window = type_cast<TimeSeriesWindowType>(&other);
    if (window == nullptr || !is_resolved() || !window->is_resolved() || period() != window->period() ||
        minimum() != window->minimum()) {
        return nullptr;
    }
    if (&item_type() != &window->item_type()) {
        return nullptr;
    }
    const auto *common_item = &item_type();
    const auto common_guarantee = weakest(*guarantee().value(), *window->guarantee().value());
    return &time_series_window_type(*common_item, *period().value(), *minimum().value(), common_guarantee);
}

bool TimeSeriesWindowType::do_match(const Type &supplied, TypeMap &type_map) const {
    return do_match(supplied, type_map, std::nullopt);
}

bool TimeSeriesWindowType::do_match(const Type &supplied, TypeMap &type_map,
                                    std::optional<TimeSeriesGuarantee> reference_limit) const {
    const auto *window = type_cast<TimeSeriesWindowType>(&supplied);
    if (window == nullptr || !window->is_resolved() || !window->period().value() ||
        !window->minimum().value() || !window->guarantee().value()) {
        return false;
    }

    auto trial = type_map.overlay();
    const auto supplied_guarantee = *window->guarantee().value();
    const auto observed_guarantee = reference_limit ? weakest(supplied_guarantee, *reference_limit)
                                                    : supplied_guarantee;
    if (!period().match(*window->period().value(), trial) ||
        !minimum().match(*window->minimum().value(), trial) ||
        !item_type().match(window->item_type(), trial, reference_limit) ||
        !guarantee().match(observed_guarantee, trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

const Type &GenericTimeSeriesWindowType::resolve(const TypeMap &type_map) const {
    const auto &resolved_item = item_type().resolve(type_map);
    const auto *scalar = type_cast<ScalarType>(&resolved_item);
    if (scalar == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSW"},
                                  "time series window item did not resolve to a scalar type"};
    }
    const auto resolved_period = period().resolve(type_map);
    const auto resolved_minimum = minimum().resolve(type_map);
    const auto resolved_guarantee = guarantee().resolve(type_map);
    return time_series_window_type(*scalar, resolved_period, resolved_minimum, resolved_guarantee);
}

const GenericTimeSeriesWindowType &generic_time_series_window_type(const ScalarType &item_type,
                                                                  WindowPeriodParameter period,
                                                                  WindowPeriodParameter minimum,
                                                                  GuaranteeParameter guarantee) {
    const auto key = GenericWindowTypeKey{&item_type, period, minimum, guarantee};
    return TypeRegistry::instance().get_or_create<GenericTimeSeriesWindowType, GenericWindowTypeKeyHash>(
        key, [&] { return std::make_unique<GenericTimeSeriesWindowType>(item_type, period, minimum, guarantee); });
}

const TimeSeriesWindowType &time_series_window_type(const ScalarType &item_type,
                                                    WindowPeriodParameter period,
                                                    WindowPeriodParameter minimum,
                                                    GuaranteeParameter guarantee) {
    if (item_type.is_resolved() && period.is_resolved() && minimum.is_resolved() && guarantee.is_resolved()) {
        return time_series_window_type(item_type, *period.value(), *minimum.value(), *guarantee.value());
    }
    return generic_time_series_window_type(item_type, period, minimum, guarantee);
}

const TimeSeriesWindowType &time_series_window_type(const ScalarType &item_type, WindowPeriod period,
                                                    WindowPeriod minimum, TimeSeriesGuarantee guarantee) {
    if (!item_type.is_resolved() || period.is_variable() || minimum.is_variable()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSW"},
                                  "resolved time series window requires resolved item and period types"};
    }
    validate_window_periods(period, minimum);
    static auto types = util::static_storage<
        std::unordered_map<WindowTypeKey, const ResolvedTimeSeriesWindowType *, WindowTypeKeyHash>>{};
    const auto key = WindowTypeKey{&item_type, period, minimum, guarantee};
    if (const auto found = types.get().find(key); found != types.get().end()) {
        return *found->second;
    }
    const auto &result = TypeRegistry::instance().register_owned(
        std::make_unique<ResolvedTimeSeriesWindowType>(item_type, period, minimum, guarantee));
    types.get().try_emplace(key, &result);
    return result;
}

} // namespace hg
