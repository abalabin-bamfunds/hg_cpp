#include <nanobind/nanobind.h>

#include <hg/frame/frame.hpp>
#include <hg/type/schema.hpp>

#include <hg/python/type_descriptor.hpp>

#include <stdexcept>

namespace nb = nanobind;

NB_MODULE(_hg_frame, module) {
    module.doc() = "Python graph support for the HG frame extension.";

    module.def("_frame_type", [](const hg::python::TypeDescriptor &schema) {
        const auto *schema_type = dynamic_cast<const hg::SchemaType *>(&schema.type());
        if (schema_type == nullptr) {
            throw nb::type_error("Frame[...] requires a schema declaration");
        }
        return hg::python::TypeDescriptor{hg::frame::frame_type(*schema_type)};
    });
    module.def("_frame_series_type", [](const hg::python::TypeDescriptor &schema) {
        const auto *schema_type = dynamic_cast<const hg::SchemaType *>(&schema.type());
        if (schema_type == nullptr) {
            throw nb::type_error("TSF[...] requires a schema declaration");
        }
        return hg::python::TypeDescriptor{hg::frame::frame_series_type(
            *schema_type, hg::GuaranteeParameter{hg::TimeSeriesGuarantee::ordinary})};
    });
}
