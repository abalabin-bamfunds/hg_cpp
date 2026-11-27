#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <hg/frame/frame.hpp>
#include <hg/python/scalar_conversion.hpp>
#include <hg/python/type_descriptor.hpp>
#include <hg/type/schema.hpp>
#include <hg/util/scope_exit.hpp>

#ifdef HG_FRAME_PYTHON_ARROW
#include <hg/frame/arrow.hpp>

#include <arrow/c/bridge.h>
#include <arrow/c/helpers.h>
#include <arrow/table.h>
#endif

#include <memory>
#include <memory_resource>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nb = nanobind;
using namespace nanobind::literals;

namespace {

using hg::Scalar;
using hg::ScalarValue;
using hg::python::PythonScalarConversionContext;
using hg::python::PythonScalarConversions;

hg::allocator python_frame_allocator() {
    return hg::allocator{*std::pmr::new_delete_resource()};
}

class PythonNativeFrame {
  public:
    explicit PythonNativeFrame(Scalar<> value) : value_{copy(value)} {}

    Scalar<> value() const { return value_.view(); }

    std::size_t size() const { return hg::Scalar<hg::frame::Frame<hg::SCHEMA>>::from(value_).value().size(); }

    const hg::ScalarType &type() const noexcept { return value_.type(); }

  private:
    static ScalarValue<> copy(Scalar<> value) {
        auto memory = python_frame_allocator();
        return ScalarValue<>{value, memory};
    }

    ScalarValue<> value_;
};

#ifdef HG_FRAME_PYTHON_ARROW

template <typename T> T take_arrow(arrow::Result<T> result) {
    if (!result.ok()) {
        throw std::invalid_argument{result.status().ToString()};
    }
    return std::move(result).ValueUnsafe();
}

void check_arrow(arrow::Status status) {
    if (!status.ok()) {
        throw std::invalid_argument{status.ToString()};
    }
}

std::shared_ptr<arrow::Table> import_arrow_table(nb::handle value, const hg::Schema &schema) {
    auto provider = nb::object{};
    const auto pandas = nb::module_::import_("sys").attr("modules").attr("get")("pandas");
    if (!pandas.is_none() && nb::isinstance(value, pandas.attr("DataFrame"))) {
        provider = nb::module_::import_("pyarrow").attr("Table").attr("from_pandas")(
            value, "preserve_index"_a = false);
    } else if (nb::hasattr(value, "__arrow_c_stream__")) {
        provider = nb::borrow<nb::object>(value);
    } else if (nb::hasattr(value, "__dataframe__")) {
        const auto interchange = nb::module_::import_("pyarrow.interchange");
        provider = interchange.attr("from_dataframe")(value, "allow_copy"_a = true);
    } else {
        throw nb::type_error("Frame input requires Arrow C stream or DataFrame interchange support");
    }

    auto capsule = provider.attr("__arrow_c_stream__")();
    auto *stream = static_cast<ArrowArrayStream *>(PyCapsule_GetPointer(capsule.ptr(), "arrow_array_stream"));
    if (stream == nullptr) {
        nb::raise_python_error();
    }
    auto reader = take_arrow(arrow::ImportRecordBatchReader(stream));
    auto table = take_arrow(arrow::Table::FromRecordBatchReader(reader.get()));

    if (table->num_columns() != static_cast<int>(schema.field_count())) {
        throw std::invalid_argument{"Frame input column names do not match the declared schema"};
    }

    auto indices = std::vector<int>{};
    indices.reserve(schema.field_count());
    for (std::size_t index = 0; index != schema.field_count(); ++index) {
        const auto column_index = table->schema()->GetFieldIndex(schema.field(index).name.text());
        if (column_index < 0) {
            throw std::invalid_argument{"Frame input column names do not match the declared schema"};
        }
        indices.push_back(column_index);
    }
    return take_arrow(table->SelectColumns(indices));
}

ScalarValue<> from_arrow_table(nb::handle value, const hg::Schema &schema) {
    auto table = import_arrow_table(value, schema);
    auto imported = take_arrow(hg::frame::from_arrow(std::move(table), schema));
    const auto &runtime = static_cast<const hg::frame::FrameScalarRuntimeType &>(imported.runtime_type());
    const auto storage = runtime.read_storage(hg::details::scalar_data(imported));
    auto columns = std::vector<hg::frame::ColumnView<>>{};
    columns.reserve(schema.field_count());
    for (std::size_t index = 0; index != schema.field_count(); ++index) {
        columns.push_back(storage.generic_column(index));
    }
    auto persistent_memory = python_frame_allocator();
    auto snapshot = hg::frame::make_frame_value(persistent_memory, schema, storage.size, columns);
    return ScalarValue<>{std::move(snapshot)};
}

std::shared_ptr<arrow::Table> export_arrow_table(Scalar<> value) {
    const auto frame = hg::Scalar<hg::frame::Frame<hg::SCHEMA>>::from(value).value();
    return take_arrow(hg::frame::copy_to_arrow(frame));
}

void release_arrow_stream(void *pointer) noexcept {
    auto *stream = static_cast<ArrowArrayStream *>(pointer);
    if (stream->release != nullptr) {
        ArrowArrayStreamRelease(stream);
    }
    delete stream;
}

nb::capsule to_arrow_capsule(std::shared_ptr<arrow::Table> table) {
    auto reader = std::make_shared<arrow::TableBatchReader>(std::move(table));
    auto *stream = new ArrowArrayStream{};
    auto cleanup = hg::util::scope_exit{[&]() noexcept { release_arrow_stream(stream); }};
    check_arrow(arrow::ExportRecordBatchReader(reader, stream));
    auto capsule = nb::capsule{stream, "arrow_array_stream", &release_arrow_stream};
    cleanup.release();
    return capsule;
}

nb::capsule to_arrow_capsule(Scalar<> value) { return to_arrow_capsule(export_arrow_table(value)); }

nb::object to_python_arrow(Scalar<> value, const PythonScalarConversions &) {
    auto capsule = to_arrow_capsule(value);
    const auto pyarrow = nb::module_::import_("pyarrow");
    auto reader = pyarrow.attr("RecordBatchReader").attr("_import_from_c_capsule")(capsule);
    return pyarrow.attr("Table").attr("from_batches")(reader);
}

nb::object to_python_polars(Scalar<> value, const PythonScalarConversions &conversions) {
    const auto table = to_python_arrow(value, conversions);
    return nb::module_::import_("polars").attr("from_arrow")(table);
}

nb::object to_python_pandas(Scalar<> value, const PythonScalarConversions &conversions) {
    const auto table = to_python_arrow(value, conversions);
    const auto pandas = nb::module_::import_("pandas");
    return table.attr("to_pandas")("types_mapper"_a = pandas.attr("ArrowDtype"));
}

#endif

ScalarValue<> from_python_frame(const hg::ScalarType &type, nb::handle value, hg::allocator &memory,
                               const PythonScalarConversions &) {
    if (nb::isinstance<PythonNativeFrame>(value)) {
        const auto &native = nb::cast<const PythonNativeFrame &>(value);
        if (!type.accepts(native.type())) {
            throw nb::type_error("NativeFrame schema does not match the declared Frame schema");
        }
        return ScalarValue<>{native.value(), memory};
    }

#ifdef HG_FRAME_PYTHON_ARROW
    const auto &frame_type = static_cast<const hg::frame::FrameType &>(type);
    const auto &schema = static_cast<const hg::Schema &>(frame_type.schema_type());
    return from_arrow_table(value, schema);
#else
    throw nb::type_error("Frame input requires the optional Arrow adapter or hg_frame.NativeFrame");
#endif
}

bool accepts_python_frame_value(const hg::ScalarType &, nb::handle value) {
    if (nb::isinstance<PythonNativeFrame>(value) || nb::hasattr(value, "__arrow_c_stream__") ||
        nb::hasattr(value, "__dataframe__")) {
        return true;
    }

    auto *pandas = PyDict_GetItemString(PyImport_GetModuleDict(), "pandas");
    if (pandas == nullptr || !nb::hasattr(pandas, "DataFrame")) {
        return false;
    }
    return nb::isinstance(value, nb::getattr(pandas, "DataFrame"));
}

nb::object to_python_native(Scalar<> value, const PythonScalarConversions &) {
    return nb::cast(PythonNativeFrame{value});
}

PythonScalarConversionContext conversion_context(std::string_view representation) {
    auto context = PythonScalarConversionContext{};
    if (representation == "native") {
        context.add<hg::frame::FrameType>({.to_python = &to_python_native});
        return context;
    }
#ifdef HG_FRAME_PYTHON_ARROW
    if (representation == "arrow") {
        context.add<hg::frame::FrameType>({.to_python = &to_python_arrow});
        return context;
    }
    if (representation == "polars") {
        context.add<hg::frame::FrameType>({.to_python = &to_python_polars});
        return context;
    }
    if (representation == "pandas") {
        context.add<hg::frame::FrameType>({.to_python = &to_python_pandas});
        return context;
    }
#else
    if (representation == "arrow" || representation == "polars" || representation == "pandas") {
        throw nb::import_error("Frame representation requires hg_frame built with Arrow support");
    }
#endif
    throw nb::value_error("frame must be 'native', 'arrow', 'polars', or 'pandas'");
}

} // namespace

NB_MODULE(_hg_frame, module) {
    module.doc() = "Python graph support for the HG frame extension.";

    nb::class_<PythonNativeFrame>(module, "NativeFrame")
        .def_prop_ro("size", &PythonNativeFrame::size)
        .def("__len__", &PythonNativeFrame::size)
#ifdef HG_FRAME_PYTHON_ARROW
        .def("__arrow_c_stream__",
             [](const PythonNativeFrame &value, nb::handle requested_schema) {
                 if (!requested_schema.is_none()) {
                     throw nb::type_error("NativeFrame does not support requested Arrow schema conversion");
                 }
                 return to_arrow_capsule(value.value());
             },
             "requested_schema"_a = nb::none())
#endif
        ;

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
    module.def("_frame_conversion_context", [](std::string representation) {
        return conversion_context(representation);
    });

    if (!hg::python::scalar_conversions().add<hg::frame::FrameType>(
            {.from_python = &from_python_frame,
             .accepts_python_value = &accepts_python_frame_value,
             .to_python = &to_python_native})) {
        throw std::logic_error{"Python Frame scalar conversions were registered twice"};
    }
}
