#include <hg/time_series/ref/ref_runtime_type.hpp>

#include <hg/runtime_type_registry.hpp>

#include <hg/time_series/ref/ref_storage.hpp>
#include <hg/time_series/details/output_state.hpp>
#include <hg/time_series/ref/ref_input.hpp>
#include <hg/time_series/ref/ref_output.hpp>
#include <hg/node/details/output_factory.hpp>
#include <functional>
#include <memory>

namespace hg {

namespace details {
namespace {

class RoutedTimeSeriesReferenceRuntimeType final : public TimeSeriesReferenceRuntimeType {
  public:
    explicit RoutedTimeSeriesReferenceRuntimeType(const TimeSeriesReferenceType &type) noexcept
        : TimeSeriesReferenceRuntimeType{type, sizeof(ItemReference), alignof(ItemReference)} {}

    Reference reference(const void *value) const override {
        return Reference{const_cast<ItemReference *>(static_cast<const ItemReference *>(value))};
    }
};

} // namespace
} // namespace details

void TimeSeriesReferenceRuntimeType::copy(const TimeSeriesInputData &input, OutputState &output) const {
    if (input.valid() && type_cast<TimeSeriesReferenceType>(&input.runtime_type().type()) == nullptr) {
        throw std::invalid_argument{"reference copy requires a reference input"};
    }

    auto source = In<REF<TS_T>>{input};
    auto target = details::output_factory::make<Out<REF<TS_T>>>(output);
    target.copy(source);
}

void TimeSeriesReferenceRuntimeType::invalidate_output(const OutputState &output) const {
    *static_cast<Reference *>(output.mutable_data()) = nullptr;
    output.invalidate_value();
}

const TimeSeriesRuntimeType &time_series_reference_runtime_type(const TimeSeriesReferenceType &type) {
    return RuntimeTypeRegistry::instance().get_or_create<TimeSeriesReferenceRuntimeType,
                                                          const TimeSeriesReferenceType *,
                                                          std::hash<const TimeSeriesReferenceType *>>(
        &type, [&] { return std::make_unique<TimeSeriesReferenceRuntimeType>(type); });
}

const TimeSeriesRuntimeType &details::routed_time_series_reference_runtime_type(const TimeSeriesReferenceType &type) {
    return RuntimeTypeRegistry::instance().get_or_create<details::RoutedTimeSeriesReferenceRuntimeType,
                                                          const TimeSeriesReferenceType *,
                                                          std::hash<const TimeSeriesReferenceType *>>(
        &type, [&] { return std::make_unique<details::RoutedTimeSeriesReferenceRuntimeType>(type); });
}

} // namespace hg
