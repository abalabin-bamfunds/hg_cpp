#include <hg/type/time_series_reference_type.hpp>
#include <hg/time_series/ref/ref_runtime_type.hpp>

#include <hg/type/type_map.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/type/type_resolution_error.hpp>

#include <stdexcept>
#include <memory>
#include <utility>

namespace hg {
namespace {

class ResolvedTimeSeriesReferenceType final : public TimeSeriesReferenceType {
  public:
    ResolvedTimeSeriesReferenceType(const TimeSeriesType &target_type, TimeSeriesGuarantee guarantee)
        : TimeSeriesReferenceType(target_type, guarantee) {
        set_default_runtime_type_factory([](const TimeSeriesType &type) -> const TimeSeriesRuntimeType & {
            return time_series_reference_runtime_type(static_cast<const TimeSeriesReferenceType &>(type));
        });
    }

    bool is_resolved() const noexcept override { return true; }
    [[nodiscard]] const Type &resolve(const TypeMap &) const override { return *this; }
};

struct ReferenceTypeKey {
    const TimeSeriesType *target_type;
    TimeSeriesGuarantee guarantee;

    bool operator==(const ReferenceTypeKey &) const = default;
};

struct ReferenceTypeKeyHash {
    std::size_t operator()(const ReferenceTypeKey &key) const noexcept {
        const auto target = std::hash<const TimeSeriesType *>{}(key.target_type);
        const auto guarantee = std::hash<int>{}(static_cast<int>(key.guarantee));
        return target ^ (guarantee << 1U);
    }
};

struct GenericReferenceTypeKey {
    const TimeSeriesType *target_type;
    const GuaranteeVariable *guarantee_variable;
    std::optional<TimeSeriesGuarantee> guarantee_value;

    bool operator==(const GenericReferenceTypeKey &) const = default;
};

struct GenericReferenceTypeKeyHash {
    std::size_t operator()(const GenericReferenceTypeKey &key) const noexcept {
        auto result = std::hash<const TimeSeriesType *>{}(key.target_type);
        result ^= std::hash<const GuaranteeVariable *>{}(key.guarantee_variable) + (result << 6U) + (result >> 2U);
        result ^= std::hash<int>{}(static_cast<int>(key.guarantee_value.value_or(TimeSeriesGuarantee::ordinary))) +
                  (result << 6U) + (result >> 2U);
        return result;
    }
};

} // namespace

void TimeSeriesReferenceType::append_name(std::string &result) const {
    result += "REF<";
    result += target_type().format_name();
    append_guarantee(result);
    result += '>';
}

void TimeSeriesReferenceType::append_qualified_name(std::string &result) const {
    result += "REF<";
    result += target_type().format_qualified_name();
    append_guarantee(result);
    result += '>';
}

const TimeSeriesReferenceType &time_series_reference_type(const TimeSeriesType &target_type,
                                                          TimeSeriesGuarantee guarantee) {
    if (!target_type.is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"REF"},
                                  "reference target type is unresolved"};
    }

    if (type_cast<TimeSeriesReferenceType>(&target_type) != nullptr) {
        throw std::invalid_argument{"a time series reference cannot target another reference"};
    }

    return TypeRegistry::instance().get_or_create<ResolvedTimeSeriesReferenceType, ReferenceTypeKeyHash>(
        ReferenceTypeKey{&target_type, guarantee},
        [&] { return std::make_unique<ResolvedTimeSeriesReferenceType>(target_type, guarantee); });
}

const TimeSeriesReferenceType &details::inherited_reference_transport_type(
    const TimeSeriesReferenceType &target_type) {
    return TypeRegistry::instance().get_or_create<ResolvedTimeSeriesReferenceType, ReferenceTypeKeyHash>(
        ReferenceTypeKey{&target_type, TimeSeriesGuarantee::const_},
        [&] { return std::make_unique<ResolvedTimeSeriesReferenceType>(target_type, TimeSeriesGuarantee::const_); });
}

const TimeSeriesType &TimeSeriesReferenceType::dereferenced_type() const {
    if (!is_resolved() || !target_type().is_resolved() || !guarantee().value()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"REF"},
                                  "an unresolved reference cannot be dereferenced"};
    }

    return target_type().with_guarantee_limit(reference_limit());
}

const TimeSeriesType &TimeSeriesReferenceType::reference_free_type() const {
    return dereferenced_type().reference_free_type();
}

TimeSeriesGuarantee TimeSeriesReferenceType::reference_limit() const {
    const auto reference_guarantee = guarantee().value();
    if (!reference_guarantee) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"REF"},
                                  "an unresolved reference has no guarantee limit"};
    }

    if (*reference_guarantee == TimeSeriesGuarantee::final || *reference_guarantee == TimeSeriesGuarantee::const_) {
        return *reference_guarantee;
    }

    return TimeSeriesGuarantee::ordinary;
}

const GenericTimeSeriesReferenceType &generic_time_series_reference_type(
    const TimeSeriesType &target_type, TimeSeriesGuarantee guarantee) {
    return generic_time_series_reference_type(target_type, GuaranteeParameter{guarantee});
}

const GenericTimeSeriesReferenceType &generic_time_series_reference_type(
    const TimeSeriesType &target_type, GuaranteeParameter guarantee) {
    const auto key = GenericReferenceTypeKey{&target_type, guarantee.variable(), guarantee.value()};
    return TypeRegistry::instance().get_or_create<GenericTimeSeriesReferenceType, GenericReferenceTypeKeyHash>(
        key, [&] { return std::make_unique<GenericTimeSeriesReferenceType>(target_type, guarantee); });
}

const TimeSeriesReferenceType &time_series_reference_type(const TimeSeriesType &target_type,
                                                          GuaranteeParameter guarantee) {
    if (target_type.is_resolved() && guarantee.value()) {
        return time_series_reference_type(target_type, *guarantee.value());
    }
    return generic_time_series_reference_type(target_type, guarantee);
}

const TimeSeriesType &TimeSeriesReferenceType::with_guarantee(GuaranteeParameter guarantee) const {
    return time_series_reference_type(target_type(), guarantee);
}

const TimeSeriesType &TimeSeriesReferenceType::do_with_guarantees_from(
    const TimeSeriesType &source, std::optional<TimeSeriesGuarantee> reference_limit) const {
    const auto *source_reference = type_cast<TimeSeriesReferenceType>(&source);
    const auto &source_target = source_reference == nullptr ? source : source_reference->target_type();
    auto source_reference_guarantee =
        source_reference == nullptr ? TimeSeriesGuarantee::const_ : *source_reference->guarantee().value();
    if (reference_limit) {
        source_reference_guarantee = weakest(source_reference_guarantee, *reference_limit);
    }
    const auto &target = target_type().with_guarantees_from(source_target);
    const auto guarantee = strongest(*this->guarantee().value(), source_reference_guarantee);
    return time_series_reference_type(target, guarantee);
}

const TimeSeriesType *TimeSeriesReferenceType::common_type(const TimeSeriesType &other) const {
    const auto *reference = type_cast<TimeSeriesReferenceType>(&other);
    if (reference == nullptr || !is_resolved() || !reference->is_resolved()) {
        return nullptr;
    }

    const auto *common_target = target_type().common_type(reference->target_type());
    if (common_target == nullptr) {
        return nullptr;
    }

    const auto common_guarantee = weakest(*guarantee().value(), *reference->guarantee().value());
    return &time_series_reference_type(*common_target, common_guarantee);
}

const Type &GenericTimeSeriesReferenceType::resolve(const TypeMap &type_map) const {
    const auto &resolved_target = target_type().resolve(type_map);
    const auto *target = type_cast<TimeSeriesType>(&resolved_target);
    if (target == nullptr || type_cast<TimeSeriesReferenceType>(target) != nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"REF"},
                                  "reference target did not resolve to a non-reference time series type"};
    }

    const auto resolved_guarantee = guarantee().resolve(type_map);
    return time_series_reference_type(*target, resolved_guarantee);
}

} // namespace hg
