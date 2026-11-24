#pragma once

#include <hg/allocator.hpp>
#include <hg/python/chrono.hpp>
#include <hg/python/enum.hpp>
#include <hg/python/export.hpp>
#include <hg/type/schema.hpp>
#include <hg/scalar/dispatch.hpp>
#include <hg/scalar/enum/scalar_type.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/util/symbol.hpp>

#include <nanobind/nanobind.h>

#include <cstdint>
#include <memory>
#include <span>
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
using PythonToScalar = ScalarValue<> (*)(nanobind::handle, allocator &, const PythonScalarConversions &);

// Maps Python classes and scalar types to their Python conversion handlers.
class HG_PYTHON_API PythonScalarConversions {
  public:
    PythonScalarConversions();
    ~PythonScalarConversions();

    PythonScalarConversions(const PythonScalarConversions &) = delete;
    PythonScalarConversions &operator=(const PythonScalarConversions &) = delete;

    [[nodiscard]] bool add(const ScalarType &type, PythonToScalar conversion);
    [[nodiscard]] bool add(const ScalarType &type, ScalarToPython conversion);
    [[nodiscard]] bool add(const ScalarRuntimeType &runtime_type, ScalarToPython conversion);
    [[nodiscard]] bool add(const ScalarType &type, ScalarToPythonView conversion);
    [[nodiscard]] bool add(const ScalarRuntimeType &runtime_type, ScalarToPythonView conversion);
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
    [[nodiscard]] const EnumScalarType &add_python_enum(nanobind::handle python_type, const EnumScalarType &type);
    void add_python_schema_template(nanobind::handle python_type, const hg::Schema &scalar_schema,
                                    const hg::Schema &time_series_schema);
    // Releases registry-owned Python references while the GIL is held and all graphs are stopped.
    void release_python_references() noexcept;
    nanobind::object python_schema_class(const hg::Schema &schema) const;
    nanobind::object python_object_class(const ScalarType &type) const;
    nanobind::object python_type_annotation(const Type &type, const TypeMap &type_map) const;
    void clear_python_type_annotations() noexcept;
    const ScalarType &python_object_root_type() const;
    // Selects an exact runtime handler before a semantic-type handler. Other values use structural conversion.
    ScalarToPython to_python_handler(const ScalarRuntimeType &runtime_type) const noexcept;
    nanobind::object to_python(Scalar<> value) const;
    nanobind::object make_symbol(nanobind::handle value) const;
    util::symbol symbol_from_python(nanobind::handle value) const;
    nanobind::object symbol_to_python(util::symbol value) const;
    // Produces a direct node argument. A borrowed result must use the supplied callback lifetime.
    nanobind::object to_python_view(Scalar<> value, const std::shared_ptr<CallbackLifetime> &lifetime,
                                    std::uint64_t generation) const;
    const ScalarType &type_from_python(nanobind::handle python_type) const;
    [[nodiscard]] ScalarValue<> from_python(nanobind::handle value, allocator &memory) const;
    [[nodiscard]] ScalarValue<> from_python(const ScalarType &type, nanobind::handle value, allocator &memory) const;
    bool can_from_python(const ScalarType &type) const noexcept;
    PythonToScalar from_python_handler(const ScalarType &type) const noexcept;

  private:
    const ScalarType &add_python_enum(nanobind::handle python_type);
    static const ScalarRuntimeType &python_enum_runtime_type_for_type(const ScalarType &type);
    static nanobind::object to_python_enum(Scalar<> value, const PythonScalarConversions &conversions);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

HG_PYTHON_API PythonScalarConversions &scalar_conversions();

} // namespace hg::python

namespace hg {

template <> struct scalar_type_traits<python::PythonObject> {
    static const ScalarType &type() { return python::scalar_conversions().python_object_root_type(); }
};

} // namespace hg
