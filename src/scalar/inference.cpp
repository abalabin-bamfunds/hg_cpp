#include <hg/scalar/inference.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/util/static_storage.hpp>

#include <algorithm>

namespace hg {

ScalarInferenceDispatch::ScalarInferenceDispatch() = default;

ScalarInferenceDispatch::~ScalarInferenceDispatch() {
    sources_.release(memory_.memory_resource());
}

ScalarInferenceDispatch &ScalarInferenceDispatch::instance() noexcept {
    static auto dispatch = util::static_storage<ScalarInferenceDispatch>{};
    return dispatch.get();
}

void ScalarInferenceDispatch::append_scalar_destinations(
    const Type &type, const TypeMap &type_map, std::vector<const ScalarType *> &destinations) {
    if (!type.is_resolved()) {
        try {
            const auto &resolved_type = type.resolve(type_map);
            if (&resolved_type != &type) {
                append_scalar_destinations(resolved_type, type_map, destinations);
                return;
            }
        } catch (const TypeResolutionError &) {
        }
    }

    if (const auto *time_series_value = type_cast<TimeSeriesValueType>(&type)) {
        append_scalar_destinations(time_series_value->value_type(), type_map, destinations);
        return;
    }

    const auto append_alternatives = [&](const auto *variable) {
        if (variable == nullptr) {
            return false;
        }
        for (const auto *alternative : variable->alternatives()) {
            append_scalar_destinations(*alternative, type_map, destinations);
        }
        return true;
    };
    if (append_alternatives(dynamic_cast<const TypeVariableType<Type> *>(&type)) ||
        append_alternatives(dynamic_cast<const TypeVariableType<ScalarType> *>(&type)) ||
        append_alternatives(dynamic_cast<const TypeVariableType<TimeSeriesType> *>(&type))) {
        return;
    }

    if (const auto *scalar = type_cast<ScalarType>(&type);
        scalar != nullptr && std::ranges::find(destinations, scalar) == destinations.end()) {
        destinations.push_back(scalar);
    }
}

ScalarInferenceDispatch::DestinationDispatch &
ScalarInferenceDispatch::operations_for(const ScalarRuntimeType &source) {
    return *sources_.try_emplace(&source, memory_.memory_resource(), memory_).first;
}

const ScalarInferenceOperations *ScalarInferenceDispatch::find(const ScalarRuntimeType &source,
                                                               const ScalarType &destination) const noexcept {
    const auto *source_operations = sources_.find(&source);
    return source_operations == nullptr ? nullptr : source_operations->find(destination);
}

bool ScalarInferenceDispatch::has_source(const ScalarRuntimeType &source) const noexcept {
    return sources_.contains(&source);
}

bool ScalarInferenceDispatch::has_destination(const ScalarType &destination) const noexcept {
    for (const auto entry : sources_) {
        if (entry.value.find(destination) != nullptr) {
            return true;
        }
    }
    return false;
}

} // namespace hg
