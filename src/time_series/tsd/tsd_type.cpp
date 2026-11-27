#include <hg/type/time_series_dict_type.hpp>

#include <hg/scalar/runtime_type.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/symbol.hpp>

#include "../../type/type_registration.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <vector>

namespace hg {
namespace {

class ResolvedTimeSeriesDictionaryType final : public TimeSeriesDictionaryType {
  public:
    ResolvedTimeSeriesDictionaryType(const ScalarType &key_type, const TimeSeriesType &value_type,
                                     const TimeSeriesType &key_set_type, TimeSeriesGuarantee guarantee)
        : TimeSeriesDictionaryType(key_type, value_type, key_set_type, guarantee) {
        set_default_runtime_type_factory([](const TimeSeriesType &type) -> const TimeSeriesRuntimeType & {
            const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(type);
            const auto &key = resolve_default_scalar_runtime_type(dictionary.key_type());
            const auto &item = resolve_default_time_series_runtime_type(dictionary.value_type());
            return details::time_series_dictionary_runtime_type(dictionary, key, item);
        });
    }

    bool is_resolved() const noexcept override { return true; }
    [[nodiscard]] const Type &resolve(const TypeMap &) const override { return *this; }
};

struct TimeSeriesDictionaryTypeKey {
    const ScalarType *key_type;
    const TimeSeriesType *value_type;
    TimeSeriesGuarantee guarantee;

    bool operator==(const TimeSeriesDictionaryTypeKey &) const = default;
};

struct TimeSeriesDictionaryTypeKeyHash {
    std::size_t operator()(const TimeSeriesDictionaryTypeKey &key) const noexcept {
        auto result = std::hash<const ScalarType *>{}(key.key_type);
        result ^= std::hash<const TimeSeriesType *>{}(key.value_type) + (result << 6U) + (result >> 2U);
        result ^= std::hash<int>{}(static_cast<int>(key.guarantee)) + (result << 6U) + (result >> 2U);
        return result;
    }
};

struct GenericTimeSeriesDictionaryTypeKey {
    const ScalarType *key_type;
    const TimeSeriesType *value_type;
    const TimeSeriesType *key_set_type;
    GuaranteeParameter guarantee;

    bool operator==(const GenericTimeSeriesDictionaryTypeKey &) const = default;
};

struct GenericTimeSeriesDictionaryTypeKeyHash {
    std::size_t operator()(const GenericTimeSeriesDictionaryTypeKey &key) const noexcept {
        auto result = std::hash<const ScalarType *>{}(key.key_type);
        result ^= std::hash<const TimeSeriesType *>{}(key.value_type) + (result << 6U) + (result >> 2U);
        result ^= std::hash<const TimeSeriesType *>{}(key.key_set_type) + (result << 6U) + (result >> 2U);
        const auto guarantee_hash = key.guarantee.value()
                                        ? std::hash<int>{}(static_cast<int>(*key.guarantee.value())) ^ std::size_t{1}
                                        : std::hash<const GuaranteeVariable *>{}(key.guarantee.variable()) ^
                                              std::size_t{2};
        result ^= guarantee_hash + (result << 6U) + (result >> 2U);
        return result;
    }
};

} // namespace

void TimeSeriesDictionaryType::append_name(std::string &result) const {
    result += "TSD<";
    result += key_type().format_name();
    result += ", ";
    result += value_type().format_name();
    append_guarantee(result);
    result += '>';
}

void TimeSeriesDictionaryType::append_qualified_name(std::string &result) const {
    result += "TSD<";
    result += key_type().format_qualified_name();
    result += ", ";
    result += value_type().format_qualified_name();
    append_guarantee(result);
    result += '>';
}

const TimeSeriesType &TimeSeriesDictionaryType::reference_free_type() const {
    if (!is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSD"},
                                  "an unresolved time series type cannot be made reference-free"};
    }
    const auto &value = value_type().reference_free_type();
    return &value == &value_type() ? *this : time_series_dictionary_type(key_type(), value, *guarantee().value());
}

const TimeSeriesType &TimeSeriesDictionaryType::item_type(std::size_t index) const {
    switch (index) {
    case 0: return key_set_type();
    case 1: return values_type();
    default: throw std::out_of_range{"time series dictionary component index is out of range"};
    }
}

const TimeSeriesType &TimeSeriesDictionaryType::with_guarantee(GuaranteeParameter guarantee) const {
    return time_series_dictionary_type(key_type(), value_type(), guarantee);
}

const TimeSeriesType &TimeSeriesDictionaryType::do_with_guarantees_from(
    const TimeSeriesType &source, std::optional<TimeSeriesGuarantee> reference_limit) const {
    const auto &dictionary = type_cast<TimeSeriesDictionaryType>(source);

    const auto &value = value_type().with_guarantees_from(dictionary.value_type(), reference_limit);
    auto source_guarantee = *dictionary.guarantee().value();
    if (reference_limit) {
        source_guarantee = weakest(source_guarantee, *reference_limit);
    }
    const auto guarantee = strongest(*this->guarantee().value(), source_guarantee);
    return time_series_dictionary_type(key_type(), value, guarantee);
}

const TimeSeriesType &TimeSeriesDictionaryType::with_guarantee_limit(TimeSeriesGuarantee limit) const {
    if (!is_resolved()) {
        return TimeSeriesType::with_guarantee_limit(limit);
    }

    const auto current = *guarantee().value();
    const auto &limited_value = value_type().with_guarantee_limit(limit);
    const auto limited_guarantee = weakest(current, limit);
    if (&limited_value == &value_type() && limited_guarantee == current) {
        return *this;
    }

    return time_series_dictionary_type(key_type(), limited_value, limited_guarantee);
}

const TimeSeriesType *TimeSeriesDictionaryType::common_type(const TimeSeriesType &other) const {
    const auto *dictionary = type_cast<TimeSeriesDictionaryType>(&other);
    if (dictionary == nullptr || !is_resolved() || !dictionary->is_resolved() ||
        &key_type() != &dictionary->key_type()) {
        return nullptr;
    }

    const auto *common_value = value_type().common_type(dictionary->value_type());
    if (common_value == nullptr) {
        return nullptr;
    }

    const auto common_guarantee = weakest(*guarantee().value(), *dictionary->guarantee().value());
    return &time_series_dictionary_type(key_type(), *common_value, common_guarantee);
}

bool TimeSeriesDictionaryType::requires_reference_representation_for(const TimeSeriesType &supplied) const noexcept {
    if (TimeSeriesType::requires_reference_representation_for(supplied)) {
        return true;
    }

    const auto *tsd = type_cast<TimeSeriesDictionaryType>(&supplied);
    if (tsd == nullptr) {
        return false;
    }

    return value_type().requires_reference_representation_for(tsd->value_type());
}

bool TimeSeriesDictionaryType::do_match(const Type &supplied, TypeMap &type_map) const {
    return do_match(supplied, type_map, std::nullopt);
}

bool TimeSeriesDictionaryType::do_match(const Type &supplied, TypeMap &type_map,
                                        std::optional<TimeSeriesGuarantee> reference_limit) const {
    const auto *dictionary = type_cast<TimeSeriesDictionaryType>(&supplied);
    if (dictionary == nullptr || !dictionary->guarantee().value()) {
        return false;
    }

    auto trial = type_map.overlay();
    const auto supplied_guarantee = *dictionary->guarantee().value();
    const auto observed_guarantee = reference_limit ? weakest(supplied_guarantee, *reference_limit)
                                                    : supplied_guarantee;
    if (!key_type().match(dictionary->key_type(), trial) ||
        !value_type().match(dictionary->value_type(), trial, reference_limit) ||
        !guarantee().match(observed_guarantee, trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

const Type &GenericTimeSeriesDictionaryType::resolve(const TypeMap &type_map) const {
    const auto &resolved_key = key_type().resolve(type_map);
    const auto &resolved_value = value_type().resolve(type_map);
    const auto *key_scalar = type_cast<ScalarType>(&resolved_key);
    const auto *value = type_cast<TimeSeriesType>(&resolved_value);
    if (key_scalar == nullptr || value == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSD"},
                                  "time series dictionary components did not resolve to the required types"};
    }
    if (key_scalar->is_resolved() && !key_scalar->supports_hash()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSD"},
                                  "time series dictionary key type does not support hashing"};
    }

    const auto *key_set = type_cast<TimeSeriesSetType>(&key_set_type().resolve(type_map));
    if (key_set == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSD"},
                                  "time series dictionary key set did not resolve to a set type"};
    }

    const auto resolved_guarantee = guarantee().resolve(type_map);
    return time_series_dictionary_type(*key_scalar, *value, *key_set, resolved_guarantee);
}

const GenericTimeSeriesDictionaryType &generic_time_series_dictionary_type(
    const ScalarType &key_type, const TimeSeriesType &value_type, const TimeSeriesType &key_set_type,
    GuaranteeParameter guarantee) {
    const auto key = GenericTimeSeriesDictionaryTypeKey{&key_type, &value_type, &key_set_type, guarantee};
    return TypeRegistry::instance()
        .get_or_create<GenericTimeSeriesDictionaryType, GenericTimeSeriesDictionaryTypeKeyHash>(key, [&] {
            return std::make_unique<GenericTimeSeriesDictionaryType>(key_type, value_type, key_set_type, guarantee);
        });
}

const TimeSeriesDictionaryType &time_series_dictionary_type(const ScalarType &key_type,
                                                            const TimeSeriesType &value_type,
                                                            GuaranteeParameter guarantee) {
    const auto &key_set = time_series_set_type(key_type, guarantee);
    return time_series_dictionary_type(key_type, value_type, key_set, guarantee);
}

const TimeSeriesDictionaryType &time_series_dictionary_type(const ScalarType &key_type,
                                                            const TimeSeriesType &value_type,
                                                            const TimeSeriesType &key_set_type,
                                                            GuaranteeParameter guarantee) {
    if (key_type.is_resolved() && value_type.is_resolved() && key_set_type.is_resolved() && guarantee.value()) {
        return time_series_dictionary_type(key_type, value_type, *guarantee.value());
    }
    return generic_time_series_dictionary_type(key_type, value_type, key_set_type, guarantee);
}

const TimeSeriesDictionaryType &time_series_dictionary_type(const ScalarType &key_type,
                                                            const TimeSeriesType &value_type,
                                                            TimeSeriesGuarantee guarantee) {
    if (!key_type.is_resolved() || !value_type.is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSD"},
                                  "time series dictionary component type is unresolved"};
    }

    static auto types = util::static_storage<
        std::vector<std::pair<TimeSeriesDictionaryTypeKey, const ResolvedTimeSeriesDictionaryType *>>>{};

    const auto &effective_value = value_type.with_guarantee(strongest(*value_type.guarantee().value(), guarantee));
    auto &cache = types.get();
    const auto key = TimeSeriesDictionaryTypeKey{&key_type, &effective_value, guarantee};
    const auto found = std::ranges::find(cache, key, &std::remove_reference_t<decltype(cache)>::value_type::first);
    if (!key_type.supports_hash()) {
        throw std::invalid_argument{"time series dictionary key type does not support hashing"};
    }
    if (auto *registration = details::SemanticTypeRegistration::current()) {
        registration->require_hash(key_type, details::HashRequirement::time_series_dictionary_key);
    }
    if (found != cache.end()) {
        return *found->second;
    }

    const auto &key_set = time_series_set_type(key_type, guarantee);
    const auto &type = TypeRegistry::instance().register_owned(
        std::make_unique<ResolvedTimeSeriesDictionaryType>(key_type, effective_value, key_set, guarantee));
    cache.emplace_back(key, &type);
    return type;
}

} // namespace hg
