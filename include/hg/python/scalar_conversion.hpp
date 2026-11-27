#pragma once

#include <hg/allocator.hpp>
#include <hg/python/chrono.hpp>
#include <hg/python/enum.hpp>
#include <hg/python/export.hpp>
#include <hg/scalar/dispatch.hpp>
#include <hg/type/schema.hpp>
#include <hg/scalar/enum/scalar_type.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/util/symbol.hpp>

#include <ddv/visitable.h>
#include <nanobind/nanobind.h>

#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

namespace hg {
class TypeMap;
}

namespace hg::python {

class CallbackLifetime;
class PythonScalarConversions;

// Module initialization binds the internal read-only memoryview exporter before conversions run.
HG_PYTHON_API void bind_bytes_exporter(nanobind::module_ &module);

// Scalar declaration used as a bound for Python-object scalar variables.
struct PythonObject {};

using ScalarToPython = nanobind::object (*)(Scalar<>, const PythonScalarConversions &);
using ScalarToPythonView = nanobind::object (*)(Scalar<>, const PythonScalarConversions &,
                                                const std::shared_ptr<CallbackLifetime> &, std::uint64_t);
using PythonToScalar = ScalarValue<> (*)(const ScalarType &, nanobind::handle, allocator &,
                                         const PythonScalarConversions &);
using PythonValueRecognition = bool (*)(const ScalarType &, nanobind::handle);

struct PythonCollectionSource;
struct PythonSequenceSource;
struct PythonHomogeneousSequenceSource;
struct PythonSetSource;
struct PythonDictionarySource;

using PythonCollectionSourceVisitor =
    ddv::mux<PythonCollectionSource, PythonSequenceSource, PythonHomogeneousSequenceSource, PythonSetSource,
             PythonDictionarySource>;

struct PythonCollectionSource : ddv::visitable<PythonCollectionSource, PythonCollectionSourceVisitor> {
    VISITOR_SUPPORT()

    explicit PythonCollectionSource(const ScalarType &python_type) noexcept : python_type{&python_type} {}
    virtual ~PythonCollectionSource() = default;

    const ScalarType *python_type{};
};

struct PythonSequenceSource final : PythonCollectionSource {
    VISITOR_SUPPORT()

    PythonSequenceSource(const ScalarType &python_type, std::vector<const ScalarType *> items)
        : PythonCollectionSource{python_type}, items{std::move(items)} {}

    std::vector<const ScalarType *> items;
};

struct PythonHomogeneousSequenceSource final : PythonCollectionSource {
    VISITOR_SUPPORT()

    // item_type is the shared source type of the first 16 items in a longer tuple or list.
    PythonHomogeneousSequenceSource(const ScalarType &python_type, const ScalarType &item_type)
        : PythonCollectionSource{python_type}, item_type{&item_type} {}

    const ScalarType *item_type{};
};

struct PythonSetSource final : PythonCollectionSource {
    VISITOR_SUPPORT()

    PythonSetSource(const ScalarType &python_type, std::vector<const ScalarType *> items)
        : PythonCollectionSource{python_type}, items{std::move(items)} {}

    std::vector<const ScalarType *> items;
};

struct PythonDictionarySource final : PythonCollectionSource {
    using entry_type = std::pair<const ScalarType *, const ScalarType *>;

    VISITOR_SUPPORT()

    PythonDictionarySource(const ScalarType &python_type, std::vector<entry_type> entries)
        : PythonCollectionSource{python_type}, entries{std::move(entries)} {}

    std::vector<entry_type> entries;
};

// Returns the structural source descriptor attached to a wiring-only Python type, if present.
HG_PYTHON_API const PythonCollectionSource *python_collection_source(const ScalarType &type) noexcept;

struct PythonScalarOperations {
    PythonToScalar from_python{};
    PythonValueRecognition accepts_python_value{};
    ScalarToPython to_python{};
    ScalarToPythonView to_python_view{};
};

// Scalar presentation overrides selected for one Python node definition.
class HG_PYTHON_API PythonScalarConversionContext {
  public:
    template <typename SemanticClass> void add(PythonScalarOperations operations) {
        static_assert(std::is_base_of_v<ScalarType, SemanticClass>,
                      "Python scalar conversion overrides require a ScalarType-derived class");
        if (operations.from_python != nullptr || operations.accepts_python_value != nullptr) {
            throw std::invalid_argument{"Python scalar conversion contexts may override presentation only"};
        }
        if (operations.to_python == nullptr && operations.to_python_view == nullptr) {
            throw std::invalid_argument{"a Python scalar presentation override must provide an operation"};
        }
        add(typeid(SemanticClass), std::move(operations));
    }

    void merge(const PythonScalarConversionContext &other);
    bool affects(const Type &type) const;
    ScalarToPython to_python_handler(const ScalarRuntimeType &runtime_type) const noexcept;
    ScalarToPythonView to_python_view_handler(const ScalarRuntimeType &runtime_type) const noexcept;

  private:
    struct Registration {
        const std::type_info *semantic_class;
        PythonScalarOperations operations;
    };

    void add(const std::type_info &semantic_class, PythonScalarOperations operations);
    void rebuild_dispatch();

    std::vector<Registration> registrations_;
    std::shared_ptr<ScalarDispatch<PythonScalarOperations>> dispatch_;
};

// Maps Python classes and scalar types to their Python conversion handlers.
class HG_PYTHON_API PythonScalarConversions {
    struct Impl;

  public:
    PythonScalarConversions();
    ~PythonScalarConversions();

    PythonScalarConversions(const PythonScalarConversions &) = default;
    PythonScalarConversions &operator=(const PythonScalarConversions &) = default;

    template <typename SemanticClass> [[nodiscard]] bool add(PythonScalarOperations operations) {
        static_assert(std::is_base_of_v<ScalarType, SemanticClass>,
                      "Python scalar operation registrations require a ScalarType-derived class");
        if (operations.from_python == nullptr && operations.to_python == nullptr &&
            operations.to_python_view == nullptr && operations.accepts_python_value == nullptr) {
            throw std::invalid_argument{"a Python scalar semantic class requires at least one operation"};
        }
        return operation_dispatch().template add<SemanticClass>(std::move(operations));
    }
    [[nodiscard]] const ScalarType &add_python_type(nanobind::handle python_type);
    [[nodiscard]] const ScalarType &add_python_generic_type(nanobind::handle python_type,
                                                            std::span<const Type *const> arguments,
                                                            std::span<const std::vector<const Type *>> constraints,
                                                            nanobind::handle python_annotation = {});
    [[nodiscard]] const ScalarType &resolve_python_generic_type(const ScalarType &source,
                                                                std::span<const Type *const> arguments);
    void register_python_dataclass_schema(const ScalarType &type, const Schema &schema);
    // Call during wiring with the GIL. This lazily discovers dataclass fields and returns null for non-dataclasses.
    const Schema *python_dataclass_schema(const ScalarType &type, const TypeMap &type_map) const;
    // Read schema metadata discovered during wiring without importing Python or reflecting at evaluation time.
    const Schema *cached_python_dataclass_schema(const ScalarType &type) const;
    [[nodiscard]] bool add_python_type(nanobind::handle python_type, const ScalarType &type);
    [[nodiscard]] const ScalarType &add_python_schema(nanobind::handle python_type, const hg::Schema &schema);
    void add_python_time_series_schema(nanobind::handle python_type, const hg::Schema &schema);
    [[nodiscard]] const EnumScalarType &add_python_enum(nanobind::handle python_type, const EnumScalarType &type);
    void add_python_schema_template(nanobind::handle python_type, const hg::Schema &scalar_schema,
                                    const hg::Schema &time_series_schema);
    // Node definitions retain an override context while using the shared converter registry.
    PythonScalarConversions with_context(PythonScalarConversionContext context) const;
    // Enables or bypasses scalar identity caching in both directions, including nested conversions.
    PythonScalarConversions with_identity_cache(bool enabled) const;
    bool identity_cache_enabled() const noexcept { return identity_cache_enabled_; }
    void merge_default_context(const PythonScalarConversionContext &context);
    bool context_affects(const Type &type) const;
    // Releases registry-owned Python references while the GIL is held and all graphs are stopped.
    void release_python_references() noexcept;
    nanobind::object python_schema_class(const hg::Schema &schema) const;
    nanobind::object python_object_class(const ScalarType &type) const;
    nanobind::object python_type_annotation(const Type &type, const TypeMap &type_map) const;
    void clear_python_type_annotations() noexcept;
    const ScalarType &python_object_root_type() const;
    // Selects built-in handlers, then descriptor-class handlers before structural conversion.
    ScalarToPython to_python_handler(const ScalarRuntimeType &runtime_type) const noexcept;
    nanobind::object to_python(Scalar<> value) const;
    nanobind::object make_symbol(nanobind::handle value) const;
    util::symbol symbol_from_python(nanobind::handle value) const;
    nanobind::object symbol_to_python(util::symbol value) const;
    // Produces a direct node argument. A borrowed result must use the supplied callback lifetime.
    nanobind::object to_python_view(Scalar<> value, const std::shared_ptr<CallbackLifetime> &lifetime,
                                    std::uint64_t generation) const;
    const ScalarType &type_from_python(nanobind::handle python_type) const;
    // Tests an exact Python class registration without inferring a Python-object scalar type.
    bool has_explicit_python_type(nanobind::handle python_type) const;
    [[nodiscard]] ScalarValue<> from_python(nanobind::handle value, allocator &memory) const;
    [[nodiscard]] ScalarValue<> from_python(const ScalarType &type, nanobind::handle value, allocator &memory) const;
    // Returns the wiring-time source type for a Python value. Requires the GIL.
    const ScalarType &concrete_source_type(nanobind::handle value) const;
    bool can_from_python(const ScalarType &type) const noexcept;
    // Tests whether a provider recognizes a Python value as its scalar shape. Defaults to true. Requires the GIL.
    bool accepts_python_value(const ScalarType &type, nanobind::handle value) const;
    // Returns a built-in or descriptor-class handler for this type, if one is registered.
    PythonToScalar from_python_handler(const ScalarType &type) const noexcept;

  private:
    ScalarDispatch<PythonScalarOperations> &operation_dispatch() noexcept;
    const ScalarType &add_python_enum(nanobind::handle python_type);
    static const ScalarRuntimeType &python_enum_runtime_type_for_type(const ScalarType &type);
    static nanobind::object to_python_enum(Scalar<> value, const PythonScalarConversions &conversions);

    std::shared_ptr<Impl> impl_;
    std::shared_ptr<const PythonScalarConversionContext> default_context_;
    std::shared_ptr<const PythonScalarConversionContext> context_;
    bool identity_cache_enabled_{true};
};

HG_PYTHON_API PythonScalarConversions &scalar_conversions();

} // namespace hg::python

namespace hg {

template <> struct scalar_type_traits<python::PythonObject> {
    static const ScalarType &type() { return python::scalar_conversions().python_object_root_type(); }
};

} // namespace hg
