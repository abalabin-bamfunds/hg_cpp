#include <hg/type/time_series_variable.hpp>

#include <hg/type/type_resolution_error.hpp>

#include <memory>
#include <optional>

namespace hg {
namespace {

struct GenericTimeSeriesVariableTypeKey {
    const TypeVariableType<TimeSeriesType> *variable;
    GuaranteeParameter guarantee;

    bool operator==(const GenericTimeSeriesVariableTypeKey &) const = default;
};

struct GenericTimeSeriesVariableTypeKeyHash {
    std::size_t operator()(const GenericTimeSeriesVariableTypeKey &key) const noexcept {
        auto result = std::hash<const TypeVariableType<TimeSeriesType> *>{}(key.variable);
        const auto guarantee = key.guarantee.value()
                                   ? std::hash<int>{}(static_cast<int>(*key.guarantee.value())) ^ std::size_t{1}
                                   : std::hash<const GuaranteeVariable *>{}(key.guarantee.variable()) ^ std::size_t{2};
        return result ^ (guarantee + (result << 6U) + (result >> 2U));
    }
};

} // namespace

const GenericTimeSeriesVariableType &generic_time_series_variable_type(
    const TypeVariableType<TimeSeriesType> &variable, GuaranteeParameter guarantee) {
    const auto key = GenericTimeSeriesVariableTypeKey{&variable, guarantee};
    return TypeRegistry::instance().get_or_create<GenericTimeSeriesVariableType, GenericTimeSeriesVariableTypeKeyHash>(
        key, [&] { return std::make_unique<GenericTimeSeriesVariableType>(variable, guarantee); });
}

const TimeSeriesType &details::TypeVariableCategory<TimeSeriesType,
                                                    TypeVariableType<TimeSeriesType>>::with_guarantee(
    GuaranteeParameter guarantee) const {
    return generic_time_series_variable_type(static_cast<const TypeVariableType<TimeSeriesType> &>(*this), guarantee);
}

void GenericTimeSeriesVariableType::append_name(std::string &result) const {
    result += variable().format_name();
    append_guarantee(result);
}

const TimeSeriesType &GenericTimeSeriesVariableType::with_guarantee(GuaranteeParameter guarantee) const {
    return generic_time_series_variable_type(*variable_, guarantee);
}

bool GenericTimeSeriesVariableType::do_match(const Type &supplied, TypeMap &type_map) const {
    return do_match(supplied, type_map, std::nullopt);
}

bool GenericTimeSeriesVariableType::do_match(const Type &supplied, TypeMap &type_map,
                                             std::optional<TimeSeriesGuarantee> reference_limit) const {
    const auto *time_series = type_cast<TimeSeriesType>(&supplied);
    if (time_series == nullptr || !time_series->is_resolved()) {
        return false;
    }

    const auto &structure = time_series->with_guarantee(TimeSeriesGuarantee::ordinary);
    const auto supplied_guarantee = *time_series->guarantee().value();
    const auto observed_guarantee = reference_limit ? weakest(supplied_guarantee, *reference_limit)
                                                    : supplied_guarantee;
    auto trial = type_map.overlay();
    if (!variable_->match(structure, trial, reference_limit) || !guarantee().match(observed_guarantee, trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

const Type &GenericTimeSeriesVariableType::resolve(const TypeMap &type_map) const {
    const auto &resolved = variable_->resolve(type_map);
    const auto *time_series = type_cast<TimeSeriesType>(&resolved);
    if (time_series == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"time series variable"},
                                  "time series variable resolved outside its category"};
    }

    return time_series->with_guarantee(guarantee().resolve(type_map));
}

} // namespace hg
