#pragma once

#include <hg/type/fixed_item_time_series_type.hpp>
#include <hg/type/guarantee_parameter.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/time_series_list_type.hpp>

#include <cassert>
#include <optional>

namespace hg {

class TimeSeriesDictionaryType : public FixedItemTimeSeriesType {
  public:
    VISITOR_SUPPORT()

    void append_name(std::string &result) const override;
    void append_qualified_name(std::string &result) const override;
    const ScalarType &key_type() const noexcept { return *key_type_; }
    const TimeSeriesType &value_type() const noexcept { return *value_type_; }
    const TimeSeriesType &key_set_type() const noexcept { return *key_set_type_; }
    const TimeSeriesListType &values_type() const noexcept { return *values_type_; }
    void for_each_child_type(void *context, ChildVisitor visitor) const override {
        visitor(context, key_type());
        visitor(context, value_type());
        visitor(context, key_set_type());
        visitor(context, values_type());
    }
    bool contains_reference() const override { return value_type().contains_reference(); }
    const TimeSeriesType &reference_free_type() const override;
    [[nodiscard]] const TimeSeriesType &with_guarantee(GuaranteeParameter guarantee) const override;
    [[nodiscard]] const TimeSeriesType &do_with_guarantees_from(
        const TimeSeriesType &source, std::optional<TimeSeriesGuarantee> reference_limit) const override;
    const TimeSeriesType &with_guarantee_limit(TimeSeriesGuarantee limit) const override;
    const TimeSeriesType *common_type(const TimeSeriesType &other) const override;

    std::size_t item_count() const noexcept final { return 2; }
    const TimeSeriesType &item_type(std::size_t index) const final;
    item_id_t item_id(std::size_t index) const noexcept final {
        assert(index < item_count());
        return index == 0 ? key_set_item_id : values_item_id;
    }
    bool requires_reference_representation_for(const TimeSeriesType &supplied) const noexcept final;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map,
                                std::optional<TimeSeriesGuarantee> reference_limit) const override;

  protected:
    TimeSeriesDictionaryType(const ScalarType &key_type, const TimeSeriesType &value_type,
                             const TimeSeriesType &key_set_type, GuaranteeParameter guarantee)
        : FixedItemTimeSeriesType(guarantee), key_type_(&key_type), value_type_(&value_type),
          key_set_type_(&key_set_type),
          values_type_(&time_series_list_type(value_type, std::dynamic_extent, guarantee)) {}

  private:
    const ScalarType *key_type_;
    const TimeSeriesType *value_type_;
    const TimeSeriesType *key_set_type_;
    const TimeSeriesListType *values_type_;
};

class GenericTimeSeriesDictionaryType final : public TimeSeriesDictionaryType {
  public:
    GenericTimeSeriesDictionaryType(const ScalarType &key_type, const TimeSeriesType &value_type,
                                    const TimeSeriesType &key_set_type, GuaranteeParameter guarantee)
        : TimeSeriesDictionaryType(key_type, value_type, key_set_type, guarantee) {}

    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
};

const TimeSeriesDictionaryType &time_series_dictionary_type(const ScalarType &key_type,
                                                            const TimeSeriesType &value_type,
                                                            TimeSeriesGuarantee guarantee);
const TimeSeriesDictionaryType &time_series_dictionary_type(const ScalarType &key_type,
                                                            const TimeSeriesType &value_type,
                                                            GuaranteeParameter guarantee);
const TimeSeriesDictionaryType &time_series_dictionary_type(const ScalarType &key_type,
                                                            const TimeSeriesType &value_type,
                                                            const TimeSeriesType &key_set_type,
                                                            GuaranteeParameter guarantee);
const GenericTimeSeriesDictionaryType &generic_time_series_dictionary_type(
    const ScalarType &key_type, const TimeSeriesType &value_type, const TimeSeriesType &key_set_type,
    GuaranteeParameter guarantee);

} // namespace hg
