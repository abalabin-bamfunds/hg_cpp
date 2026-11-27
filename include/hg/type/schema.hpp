#pragma once

#include <hg/type/type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/schema_metadata.hpp>
#include <hg/util/symbol.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <typeindex>
#include <variant>
#include <vector>

namespace hg {

class SchemaType : public Type {
  public:
    virtual std::size_t field_count() const noexcept { return std::dynamic_extent; }
};

enum class SchemaTypeRole { scalar, time_series };

// A type that owns a schema parameter reports the role of that immediate parameter. A schema can be owned by
// different roles at different points in one signature, so the role belongs to the owner rather than the schema.
class SchemaTypeOwner {
  public:
    virtual ~SchemaTypeOwner() = default;
    virtual const SchemaType &schema_type() const noexcept = 0;
    virtual SchemaTypeRole schema_type_role() const noexcept = 0;
};

// Engine and extension descriptor. Runtime-defined schemas use HG-allocated identities.
class RuntimeSchemaId {
  public:
    bool operator==(const RuntimeSchemaId &) const noexcept = default;
    std::uint64_t value() const noexcept { return value_; }

  private:
    explicit RuntimeSchemaId(std::uint64_t value) noexcept : value_{value} {}

    friend RuntimeSchemaId new_runtime_schema_id();

    std::uint64_t value_;
};

using SchemaTemplatePrimary = std::variant<std::type_index, RuntimeSchemaId>;

struct TemplateSchemaIdentity {
    SchemaTemplatePrimary primary;
    std::vector<const Type *> arguments;

    bool operator==(const TemplateSchemaIdentity &) const noexcept = default;

    void remove_argument_variables(std::vector<const Variable *> &variables) const;
};

using SchemaIdentity = std::variant<std::monostate, std::type_index, RuntimeSchemaId, TemplateSchemaIdentity>;

struct SchemaField {
    util::symbol name;
    const Type *type;
    bool optional{};

    bool operator==(const SchemaField &) const noexcept = default;
};

struct SchemaBinding {
    util::symbol name;
    TypeMapValue value;

    bool operator==(const SchemaBinding &) const = default;
};

class Schema final : public SchemaType {
  public:
    Schema(util::symbol name, SchemaIdentity identity, const Schema *base, std::vector<SchemaField> fields,
           SchemaMetadata metadata = {}, util::symbol qualified_name = {},
           std::optional<std::vector<const Variable *>> declared_variables = std::nullopt,
           std::span<const SchemaBinding> bindings = {}, bool local_cpp_type = false);
    Schema(util::symbol name, SchemaIdentity identity, const Schema *base, SchemaMetadata metadata = {},
           util::symbol qualified_name = {},
           std::optional<std::vector<const Variable *>> declared_variables = std::nullopt,
           std::span<const SchemaBinding> bindings = {}, bool local_cpp_type = false);

    util::symbol name() const noexcept { return name_; }
    util::symbol qualified_name() const noexcept { return concrete_qualified_name_; }
    util::symbol declaration_qualified_name() const noexcept { return declaration_qualified_name_; }
    // Variables that need named bindings beyond this schema's template identity arguments.
    std::span<const Variable *const> declared_variables() const noexcept { return declared_variables_; }
    std::span<const SchemaBinding> bindings() const noexcept { return bindings_; }
    void bind_qualified_name(util::symbol qualified_name) const;
    const SchemaIdentity &identity() const noexcept { return identity_; }
    bool named() const noexcept { return !std::holds_alternative<std::monostate>(identity_); }
    bool is_local_cpp_type() const noexcept { return local_cpp_type_; }
    const Schema *resolution_origin() const noexcept { return resolution_origin_; }
    void bind_resolution_origin(const Schema &origin) const noexcept;
    const Schema *base() const noexcept { return base_; }
    const SchemaMetadata &direct_metadata() const noexcept { return direct_metadata_; }
    const SchemaMetadata &metadata() const noexcept { return metadata_; }
    std::span<const SchemaField> direct_fields() const noexcept { return direct_fields_; }
    std::span<const SchemaField> fields() const noexcept { return fields_; }
    std::size_t field_count() const noexcept override { return fields_.size(); }
    bool is_finalized() const noexcept { return finalized_; }
    void finalize(std::span<const SchemaField> fields);
    void finalize(std::span<const SchemaField> fields, const Schema *base,
                  std::vector<const Variable *> declared_variables, std::span<const SchemaBinding> bindings);
    void append_name(std::string &result) const override { result += name_.text(); }
    void append_qualified_name(std::string &result) const override {
        const auto name = qualified_name();
        result += name.has_value() ? name.text() : name_.text();
    }
    const SchemaField &field(std::size_t index) const { return fields_.at(index); }
    const SchemaField *find(util::symbol name) const noexcept;
    bool derives_from(const Schema &schema) const noexcept;

    bool is_resolved() const noexcept override;
    void for_each_child_type(void *context, ChildVisitor visitor) const override;
    [[nodiscard]] const Schema &resolve(const TypeMap &type_map) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map,
                                std::optional<TimeSeriesGuarantee> reference_limit) const override;

  private:
    util::symbol name_;
    mutable util::symbol declaration_qualified_name_;
    mutable util::symbol concrete_qualified_name_;
    SchemaIdentity identity_;
    const Schema *base_;
    SchemaMetadata direct_metadata_;
    SchemaMetadata metadata_;
    std::vector<SchemaField> direct_fields_;
    std::vector<SchemaField> fields_;
    std::vector<const Variable *> declared_variables_;
    std::vector<SchemaBinding> bindings_;
    bool infer_declared_variables_{};
    bool local_cpp_type_{};
    mutable const Schema *resolution_origin_{};
    bool finalized_{false};
};

// Reserves recursive schemas and publishes them to the canonical schema cache after completion.
class SchemaRegistration {
  public:
    SchemaRegistration();
    ~SchemaRegistration();
    SchemaRegistration(const SchemaRegistration &) = delete;
    SchemaRegistration &operator=(const SchemaRegistration &) = delete;

    [[nodiscard]] Schema &reserve_schema(util::symbol name, SchemaIdentity identity, const Schema *base,
                                         SchemaMetadata metadata = {}, util::symbol qualified_name = {},
                                         std::optional<std::vector<const Variable *>> declared_variables = std::nullopt,
                                         std::span<const SchemaBinding> bindings = {}, bool local_cpp_type = false);
    [[nodiscard]] const Type &register_owned(std::unique_ptr<Type> type);
    [[nodiscard]] const Schema &resolve(const Schema &schema, const TypeMap &type_map);
    void commit();
    static SchemaRegistration *current() noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Engine and extension APIs for runtime schema identity and canonical descriptors.
[[nodiscard]] RuntimeSchemaId new_runtime_schema_id();
[[nodiscard]] const Schema &schema(util::symbol name, SchemaIdentity identity, const Schema *base,
                                   std::span<const SchemaField> fields, SchemaMetadata metadata = {},
                                   util::symbol qualified_name = {},
                                   std::optional<std::vector<const Variable *>> declared_variables = std::nullopt,
                                   std::span<const SchemaBinding> bindings = {}, bool local_cpp_type = false);
[[nodiscard]] const Schema &anonymous_schema(std::span<const SchemaField> fields, SchemaMetadata metadata = {});

} // namespace hg
