#pragma once

#include <hg/type/fixed_item_time_series_type.hpp>
#include <hg/type/guarantee_parameter.hpp>
#include <hg/type/schema.hpp>
#include <hg/util/symbol.hpp>

#include <cstddef>
#include <optional>
#include <span>

namespace hg {

class TimeSeriesBundleType : public FixedItemTimeSeriesType, public SchemaTypeOwner {
  public:
    VISITOR_SUPPORT()

    void append_name(std::string &result) const override;
    void append_qualified_name(std::string &result) const override;
    static const TimeSeriesBundleType &from_fields(
        std::span<const SchemaField> fields,
        TimeSeriesGuarantee guarantee = TimeSeriesGuarantee::ordinary);

    const SchemaType &schema_type() const noexcept override { return *schema_; }
    SchemaTypeRole schema_type_role() const noexcept final { return SchemaTypeRole::time_series; }
    void for_each_child_type(void *context, ChildVisitor visitor) const override {
        visitor(context, schema_type());
    }
    const Schema &schema() const;
    bool contains_reference() const override;
    const TimeSeriesType &reference_free_type() const override;
    std::size_t item_count() const noexcept final;
    const TimeSeriesType &item_type(std::size_t index) const final;
    util::symbol item_name(std::size_t index) const;
    std::optional<std::size_t> find_item_index(util::symbol name) const;
    [[nodiscard]] const TimeSeriesType &with_guarantee(GuaranteeParameter guarantee) const override;
    [[nodiscard]] const TimeSeriesType &do_with_guarantees_from(
        const TimeSeriesType &source, std::optional<TimeSeriesGuarantee> reference_limit) const override;
    const TimeSeriesType &with_guarantee_limit(TimeSeriesGuarantee limit) const override;
    const TimeSeriesType *common_type(const TimeSeriesType &other) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map,
                                std::optional<TimeSeriesGuarantee> reference_limit) const override;

  protected:
    TimeSeriesBundleType(const SchemaType &schema, GuaranteeParameter guarantee);

  private:
    static const Schema *common_schema(const Schema &left, const Schema &right);
    static const Schema &limit_schema_guarantees(const Schema &schema, TimeSeriesGuarantee limit);

    const SchemaType *schema_;
};

class GenericTimeSeriesBundleType final : public TimeSeriesBundleType {
  public:
    GenericTimeSeriesBundleType(const SchemaType &schema, GuaranteeParameter guarantee)
        : TimeSeriesBundleType(schema, guarantee) {}

    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
};

const TimeSeriesBundleType &time_series_bundle_type(const Schema &schema, TimeSeriesGuarantee guarantee);
const TimeSeriesBundleType &time_series_bundle_type(const SchemaType &schema, GuaranteeParameter guarantee);
const GenericTimeSeriesBundleType &generic_time_series_bundle_type(const SchemaType &schema,
                                                                   GuaranteeParameter guarantee);

} // namespace hg
