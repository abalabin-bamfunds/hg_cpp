#include <hg/adaptors/stream.hpp>
#include <hg/python/enum.hpp>
#include <hg/python/operator.hpp>
#include <hg/python/schema.hpp>
#include <hg/python/wiring_argument.hpp>

#include <nanobind/nanobind.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/string_view.h>

#include <stdexcept>
#include <hg/python/type_descriptor.hpp>

namespace nb = nanobind;

NB_MODULE(_hg_adaptors, module) {
    auto status = nb::enum_<hg::adaptors::StreamStatus>(module, "StreamStatus");
    status.value("OK", hg::adaptors::StreamStatus::OK)
        .value("STALE", hg::adaptors::StreamStatus::STALE)
        .value("WAITING", hg::adaptors::StreamStatus::WAITING)
        .value("NA", hg::adaptors::StreamStatus::NA)
        .value("ERROR", hg::adaptors::StreamStatus::ERROR)
        .value("FATAL", hg::adaptors::StreamStatus::FATAL);
    hg::python::export_enum(module.attr("StreamStatus"), hg::details::enum_scalar_type<hg::adaptors::StreamStatus>());

    module.def("_bind_stream_schema", [](nb::handle python_type, const hg::python::TypeDescriptor &payload) {
        const auto *schema = payload.schema();
        if (schema == nullptr) {
            throw std::invalid_argument{"Stream payload must resolve to a time-series schema"};
        }
        const auto &stream = hg::adaptors::stream_schema(*schema);
        hg::python::export_schema(python_type, stream);
        return hg::python::TypeDescriptor{stream};
    });
    module.def("_bind_data_schema", [](nb::handle python_type, const hg::python::TypeDescriptor &payload) {
        const auto *scalar = hg::type_cast<hg::ScalarType>(&payload.type());
        if (scalar == nullptr) {
            throw std::invalid_argument{"Data payload must resolve to a scalar type"};
        }
        const auto types = hg::adaptors::data_schema(*scalar);
        if (types.scalar->is_resolved()) {
            hg::python::export_schema(python_type, *types.time_series, types.scalar);
        } else {
            hg::python::export_schema(python_type, *types.time_series);
        }
        return hg::python::TypeDescriptor{*types.time_series};
    });

    module.def("combine_status_messages_", &hg::adaptors::combine_status_messages_values,
               nb::arg("message1"), nb::arg("message2"));
    module.def("merge_join_values", &hg::adaptors::merge_join_values,
               nb::arg("str1"), nb::arg("str2"), nb::arg("separator"));
    module.def("register_status_message_pattern", &hg::adaptors::register_status_message_pattern,
               nb::arg("pattern"));

    hg::python::export_operator(module, "combine_statuses", hg::adaptors::combine_statuses);
    hg::python::export_operator(module, "combine_status_messages", hg::adaptors::combine_status_messages);
    hg::python::export_operator(module, "merge_join", hg::adaptors::merge_join);
    hg::python::export_operator(module, "reduce_statuses", hg::adaptors::reduce_statuses);
    hg::python::export_operator(module, "reduce_status_messages", hg::adaptors::reduce_status_messages);
}
