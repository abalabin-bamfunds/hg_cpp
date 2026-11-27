#include <hg/frame/frame.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/time_series/tsb/tsb.hpp>

#include <memory_resource>
#include <vector>

namespace hg::frame {
namespace {

using namespace hg::literals;

template <template <typename, auto...> typename Field>
using COMBINE_COLUMNS = BundleSchemaVariableDeclaration<"FRAME_COMBINE_COLUMNS", Field>;
template <template <typename, auto...> typename Field>
using COMBINE_RESULT = SchemaVariableDeclaration<"FRAME_COMBINE_RESULT">;

struct ColumnReader {
    std::size_t input_index{};
    ColumnView<> (*read)(const TimeSeriesInputData &){};
};

struct ColumnSeriesReader {
    std::size_t input_index{};
    details::FrameViewColumnReadFunction read{};
};

struct CombineTSCColumnInputs {
    explicit CombineTSCColumnInputs(std::pmr::memory_resource &memory) : columns{&memory} {}

    std::pmr::vector<details::FrameViewColumnInput> columns;

    static FrameColumnReadBinding column_binding(const void *context, std::size_t index) {
        return static_cast<const CombineTSCColumnInputs *>(context)->columns[index].binding;
    }

    static const util::index<> *modified_rows(const void *context, std::size_t index) noexcept {
        const auto &column = static_cast<const CombineTSCColumnInputs *>(context)->columns[index];
        return column.modified ? column.modified_rows : nullptr;
    }

    static bool column_changed(const void *context, std::size_t index) noexcept {
        return static_cast<const CombineTSCColumnInputs *>(context)->columns[index].modified;
    }

    static void each_changed_column(const void *context, void *target,
                                    FrameReadStorage::changed_column_visitor visit) {
        const auto &columns = static_cast<const CombineTSCColumnInputs *>(context)->columns;
        for (auto index = std::size_t{}; index != columns.size(); ++index)
            if (columns[index].modified)
                visit(target, index);
    }

    static const RowIdentity *row_identity(const details::FrameViewColumnInput &column) noexcept {
        return std::visit([](const auto &storage) { return storage.row_identity; }, column.storage);
    }

    bool modified() const noexcept {
        return std::ranges::any_of(columns, &details::FrameViewColumnSource::modified);
    }

    void validate_keys(const Schema &schema) const {
        const auto &output_layout = details::native_frame_layout(schema);
        if (output_layout.key_fields.empty())
            return;

        const auto &key_column = columns[output_layout.key_fields.front()];
        const auto *key_identity = row_identity(key_column);
        const auto key_source = key_identity == nullptr ? RowKeySource{} : key_identity->keys;
        if (key_source.owner == nullptr || key_source.layout == nullptr ||
            key_source.layout->key_fields.size() != output_layout.key_fields.size())
            throw std::invalid_argument{"frame::combine keyed output requires the complete source key tuple"};

        const auto &physical_layout = key_source.owner->layout();
        if (physical_layout.key_fields.size() != output_layout.key_fields.size())
            throw std::invalid_argument{"frame::combine keyed output requires the complete source key tuple"};

        for (auto key_index = std::size_t{}; key_index != output_layout.key_fields.size(); ++key_index) {
            const auto output_column_index = output_layout.key_fields[key_index];
            const auto &output_column = columns[output_column_index];
            const auto *identity = row_identity(output_column);
            if (identity == nullptr || identity->keys.owner != key_source.owner || identity->keys.layout == nullptr ||
                identity->keys.layout->key_fields.size() != output_layout.key_fields.size())
                throw std::invalid_argument{"frame::combine keyed output columns must retain one source key tuple"};

            const auto source_column_index = physical_layout.key_fields[key_index];
            const auto &source_field = physical_layout.fields[source_column_index];
            if (source_field.structure != nullptr)
                throw std::invalid_argument{"frame::combine keyed output requires scalar source key columns"};
            const auto source_binding = source_field.read_binding(
                key_source.owner->column_storage(source_column_index));
            if (output_column.binding.native != source_binding.native)
                throw std::invalid_argument{"frame::combine keyed output must borrow each source key column"};
        }
    }

    FrameReadStorage read_storage(const Schema &schema, const RuntimeType &source_runtime) const {
        const auto &first = columns.front();
        return visit_cell_type(*first.binding.cell_type, [&]<typename Cell>(std::type_identity<Cell>) {
            const auto &storage = std::get<ColumnStorage<Cell>>(first.storage);
            const auto view = ColumnSeriesView<Cell>{storage};
            const auto membership_modified = first.modified;
            const auto &key_fields = details::native_frame_layout(schema).key_fields;
            const auto *identity = key_fields.empty() ? storage.row_identity :
                row_identity(columns[key_fields.front()]);
            return FrameReadStorage{
                .schema = &schema,
                .rows = storage.visible_rows,
                .row_identity = identity,
                .cycle_start_domain = storage.cycle_start_domain,
                .valid = true,
                .modified = modified(),
                .size = view.size(),
                .added = membership_modified ? std::addressof(view.added()) : nullptr,
                .removed = membership_modified ? std::addressof(view.removed()) : nullptr,
                .changed = membership_modified ? std::addressof(view.modified()) : nullptr,
                .column_modified_context = this,
                .modified_column = &modified_rows,
                .change_time = membership_modified ? first.change_time : first.last_updated,
                .last_updated = first.last_updated,
                .columns_context = this,
                .column_binding = &column_binding,
                .changed_columns_context = this,
                .column_changed = &column_changed,
                .for_each_changed_column = &each_changed_column,
                .source_owner = storage.native,
                .source_runtime = &source_runtime,
            };
        });
    }
};

const ScalarType *combine_column_cell_type(const Type &type) {
    if (const auto *series = type_cast<TimeSeriesType>(&type)) {
        const auto *value = type_cast<TimeSeriesValueType>(&series->dereferenced_type());
        const auto *column = value == nullptr ? nullptr : dynamic_cast<const ColumnType *>(&value->value_type());
        return column == nullptr ? nullptr : std::addressof(column->cell_type());
    }

    const auto *column = dynamic_cast<const ColumnType *>(&type);
    return column == nullptr ? nullptr : std::addressof(column->cell_type());
}

const TimeSeriesBundleType *combine_columns_type(const WiringArguments &arguments) {
    const auto *series = type_cast<TimeSeriesType>(std::addressof(arguments.resolved_type("columns")));
    return series == nullptr ? nullptr : type_cast<TimeSeriesBundleType>(&series->dereferenced_type());
}

const TimeSeriesBundleType *combine_named_columns_type(const WiringArguments &arguments) {
    const auto &type = TSB<COMBINE_COLUMNS>::type().resolve(arguments.type_map());
    const auto *series = type_cast<TimeSeriesType>(std::addressof(type));
    return series == nullptr ? nullptr : type_cast<TimeSeriesBundleType>(&series->dereferenced_type());
}

const Schema &combine_columns_schema(const TimeSeriesBundleType &columns) {
    if (columns.item_count() == 0)
        throw WiringError{"frame::combine requires at least one column"};

    auto fields = std::vector<SchemaField>{};
    fields.reserve(columns.item_count());
    for (auto index = std::size_t{}; index != columns.item_count(); ++index) {
        const auto &source_field = columns.schema().field(index);
        const auto *cell_type = combine_column_cell_type(columns.item_type(index));
        if (cell_type == nullptr)
            throw WiringError{"frame::combine requires every field to be a Column<T> or TS<Column<T>>"};
        if (source_field.optional)
            throw WiringError{"frame::combine requires every column field to be present"};
        fields.push_back({source_field.name, cell_type, false});
    }
    return anonymous_schema(fields);
}

const ScalarType *combine_column_series_cell_type(const Type &type) {
    const auto *column = dynamic_cast<const ColumnSeriesType *>(&type);
    return column == nullptr ? nullptr : std::addressof(column->cell_type());
}

const Schema &combine_column_series_schema(const TimeSeriesBundleType &columns) {
    if (columns.item_count() == 0)
        throw WiringError{"frame::combine requires at least one column"};

    auto fields = std::vector<SchemaField>{};
    fields.reserve(columns.item_count());
    for (auto index = std::size_t{}; index != columns.item_count(); ++index) {
        const auto &source_field = columns.schema().field(index);
        const auto *cell_type = combine_column_series_cell_type(columns.item_type(index));
        if (cell_type == nullptr)
            throw WiringError{"frame::combine requires every field to be a TSC<T>"};
        if (source_field.optional)
            throw WiringError{"frame::combine requires every column field to be present"};
        fields.push_back({source_field.name, cell_type, false});
    }
    return anonymous_schema(fields);
}

template <cell_type Cell> ColumnView<> read_column(const TimeSeriesInputData &input) {
    const auto column = In<TS<Column<Cell>>>{input}.value_view().value();
    return ColumnView<>{column};
}

ColumnReader column_reader(std::size_t input_index, const ScalarType &cell_type) {
    return visit_cell_type(cell_type, [input_index]<typename Cell>(std::type_identity<Cell>) {
        return ColumnReader{input_index, &read_column<Cell>};
    });
}

enum class CombineOutput { frame_value, frame_series };

const Schema *requested_frame_schema(const WiringArguments &arguments, CombineOutput expected) {
    const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<OUT>());
    const auto *requested = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
    if (requested == nullptr || *requested == std::addressof(::hg::details::type_parameter<OUT>()))
        return nullptr;

    const auto *requested_series = type_cast<TimeSeriesType>(*requested);
    if (requested_series == nullptr)
        throw WiringError{"frame::combine requires a time series output type"};

    const SchemaType *requested_schema{};
    if (const auto *frame_series = dynamic_cast<const FrameSeriesType *>(requested_series)) {
        if (expected != CombineOutput::frame_series)
            throw WiringError{"frame::combine with scalar Column inputs requires TS<Frame<Schema>> output"};
        if (!frame_series->guarantee().is_resolved() ||
            frame_series->guarantee().value() != TimeSeriesGuarantee::ordinary)
            throw WiringError{"frame::combine requires an ordinary TSF output type"};
        requested_schema = std::addressof(frame_series->schema_type());
    } else {
        const auto *value = type_cast<TimeSeriesValueType>(&requested_series->dereferenced_type());
        const auto *frame = value == nullptr ? nullptr : dynamic_cast<const FrameType *>(&value->value_type());
        if (frame == nullptr)
            throw WiringError{"frame::combine requires a frame output type"};
        if (expected != CombineOutput::frame_value)
            throw WiringError{"frame::combine with TSC inputs requires TSF output"};
        requested_schema = std::addressof(frame->schema_type());
    }

    try {
        const auto &resolved = requested_schema->resolve(arguments.type_map());
        const auto *schema = dynamic_cast<const Schema *>(std::addressof(resolved));
        return schema != nullptr && schema->is_resolved() ? schema : nullptr;
    } catch (const TypeResolutionError &error) {
        if (error.code() == TypeResolutionErrorCode::unmapped_variable)
            return nullptr;
        throw;
    }
}

const Schema &validate_result_schema(const Schema &inferred, const Schema *requested) {
    if (requested == nullptr)
        return inferred;
    if (requested->field_count() != inferred.field_count())
        throw WiringError{"frame::combine output schema has a different number of columns"};
    for (const auto &field : inferred.fields()) {
        const auto *requested_field = requested->find(field.name);
        if (requested_field == nullptr || requested_field->type != field.type || requested_field->optional)
            throw WiringError{"frame::combine output schema does not match its named columns"};
    }
    return *requested;
}

struct CombineScalarColumnsNode {
    In<TSB<COMBINE_COLUMNS>, all_valid> columns;
    Scalar<Opaque<std::vector<ColumnReader>>> readers;
    Out<TS<Frame<COMBINE_RESULT>>> output;

    void evaluate(EvaluationContext *context) const {
        auto scratch = context->scratch().memory_resource();
        auto views = std::pmr::vector<ColumnView<>>{&scratch};
        const auto &column_readers = readers.value();
        views.reserve(column_readers.size());
        for (const auto &reader : column_readers)
            views.push_back(reader.read(columns.input_data().item(static_cast<item_id_t>(reader.input_index))));

        const auto row_count = views.front().size();
        const auto &value_type = static_cast<const TimeSeriesValueType &>(output.runtime_type().type());
        const auto &frame_type = static_cast<const FrameType &>(value_type.value_type());
        const auto &schema = static_cast<const Schema &>(frame_type.schema_type());
        output.set_value(make_frame_value(schema, row_count, std::span<const ColumnView<>>{views}));
    }
};

RequirementResult require_scalar_columns(const WiringArguments &arguments, const TimeSeriesBundleType *columns) {
    if (columns == nullptr)
        return reject("frame::combine requires a named bundle of columns");
    try {
        const auto &inferred = combine_columns_schema(*columns);
        static_cast<void>(validate_result_schema(inferred, requested_frame_schema(arguments, CombineOutput::frame_value)));
    } catch (const WiringError &error) {
        return reject(error.what());
    }
    return accept;
}

const TimeSeriesType *resolve_scalar_columns(const TimeSeriesBundleType *columns) {
    if (columns == nullptr)
        return nullptr;
    try {
        const auto &inferred = combine_columns_schema(*columns);
        return std::addressof(time_series_value_type(frame_type(inferred), TimeSeriesGuarantee::ordinary));
    } catch (const WiringError &) {
        return nullptr;
    }
}

wp<OUT> wire_scalar_columns(const WiringArguments &arguments, WiringPoint columns) {
    const auto &bundle = static_cast<const TimeSeriesBundleType &>(columns.type().dereferenced_type());
    const auto &inferred = combine_columns_schema(bundle);
    const auto &schema = validate_result_schema(
        inferred, requested_frame_schema(arguments, CombineOutput::frame_value));
    auto readers = std::vector<ColumnReader>(schema.field_count());
    for (auto index = std::size_t{}; index != bundle.item_count(); ++index) {
        const auto *target_field = schema.find(bundle.schema().field(index).name);
        const auto target_index = static_cast<std::size_t>(target_field - schema.fields().data());
        const auto *cell_type = combine_column_cell_type(bundle.item_type(index));
        readers[target_index] = column_reader(index, *cell_type);
    }

    static const auto implementation = node<CombineScalarColumnsNode>();
    auto reader_value = ScalarValue<Opaque<std::vector<ColumnReader>>>{std::move(readers)};
    return wp<OUT>{implementation[type<schema_type<COMBINE_RESULT>> = schema](
        "columns"_n = columns, "readers"_n = std::move(reader_value))};
}

const auto combine_scalar_columns = operators::combine.overload(graph<OUT>(
    "name"_n = "frame_combine_scalar_columns",
    require = [](const WiringArguments &arguments) {
        return require_scalar_columns(arguments, combine_columns_type(arguments));
    },
    resolve<OUT> = [](const WiringArguments &arguments) {
        return resolve_scalar_columns(combine_columns_type(arguments));
    },
    [](const WiringArguments &arguments, wp<TSB<COMBINE_COLUMNS>, "columns"_n> columns) {
        return wire_scalar_columns(arguments, columns);
    }));

const auto combine_scalar_named_columns = operators::combine.overload(graph<OUT>(
    "name"_n = "frame_combine_scalar_named_columns",
    require = [](const WiringArguments &arguments) {
        return require_scalar_columns(arguments, combine_named_columns_type(arguments));
    },
    resolve<OUT> = [](const WiringArguments &arguments) {
        return resolve_scalar_columns(combine_named_columns_type(arguments));
    },
    [](const WiringArguments &arguments, wp<TSB<COMBINE_COLUMNS>, "columns"_n, var_kwargs> columns) {
        return wire_scalar_columns(arguments, columns);
    }));

struct CombineTSCColumnsNode {
    In<TSB<COMBINE_COLUMNS>, all_valid> columns;
    Scalar<Opaque<std::vector<ColumnSeriesReader>>> readers;
    Out<TSF<COMBINE_RESULT>, view> output;

    void evaluate(EvaluationContext *context) const {
        auto memory = context->scratch().memory_resource();
        auto column_inputs = CombineTSCColumnInputs{memory};
        const auto &column_readers = readers.value();
        column_inputs.columns.resize(column_readers.size());
        for (std::size_t index = 0; index != column_readers.size(); ++index) {
            const auto &reader = column_readers[index];
            reader.read(columns.input_data().item(static_cast<item_id_t>(reader.input_index)),
                        column_inputs.columns[index]);
        }

        const auto input_columns = std::span<const details::FrameViewColumnInput>{column_inputs.columns};
        column_inputs.validate_keys(output.schema());
        const auto base_input = columns.input_data().item(
            static_cast<item_id_t>(column_readers[0].input_index));
        const auto source = column_inputs.read_storage(output.schema(), base_input.runtime_type());
        output.bind_projection_columns(source, input_columns);
    }
};

RequirementResult require_tsc_columns(const WiringArguments &arguments, const TimeSeriesBundleType *columns) {
    if (columns == nullptr)
        return reject("frame::combine requires a named bundle of columns");
    try {
        const auto &inferred = combine_column_series_schema(*columns);
        static_cast<void>(validate_result_schema(
            inferred, requested_frame_schema(arguments, CombineOutput::frame_series)));
    } catch (const WiringError &error) {
        return reject(error.what());
    }
    return accept;
}

const TimeSeriesType *resolve_tsc_columns(const TimeSeriesBundleType *columns) {
    if (columns == nullptr)
        return nullptr;
    try {
        const auto &inferred = combine_column_series_schema(*columns);
        return std::addressof(frame_series_type(inferred, TimeSeriesGuarantee::ordinary));
    } catch (const WiringError &) {
        return nullptr;
    }
}

wp<OUT> wire_tsc_columns(const WiringArguments &arguments, WiringPoint columns) {
    const auto &bundle = static_cast<const TimeSeriesBundleType &>(columns.type().dereferenced_type());
    const auto &inferred = combine_column_series_schema(bundle);
    const auto &schema = validate_result_schema(
        inferred, requested_frame_schema(arguments, CombineOutput::frame_series));
    auto readers = std::vector<ColumnSeriesReader>(schema.field_count());
    for (auto index = std::size_t{}; index != bundle.item_count(); ++index) {
        const auto *target_field = schema.find(bundle.schema().field(index).name);
        const auto target_index = static_cast<std::size_t>(target_field - schema.fields().data());
        const auto *cell_type = combine_column_series_cell_type(bundle.item_type(index));
        readers[target_index] = {index, details::frame_view_column_read_function(*cell_type)};
    }

    static const auto implementation = node<CombineTSCColumnsNode>();
    auto reader_value = ScalarValue<Opaque<std::vector<ColumnSeriesReader>>>{std::move(readers)};
    return wp<OUT>{implementation[type<schema_type<COMBINE_RESULT>> = schema](
        "columns"_n = columns, "readers"_n = std::move(reader_value))};
}

const auto combine_tsc_columns = operators::combine.overload(graph<OUT>(
    "name"_n = "frame_combine_tsc_columns",
    require = [](const WiringArguments &arguments) {
        return require_tsc_columns(arguments, combine_columns_type(arguments));
    },
    resolve<OUT> = [](const WiringArguments &arguments) {
        return resolve_tsc_columns(combine_columns_type(arguments));
    },
    [](const WiringArguments &arguments, wp<TSB<COMBINE_COLUMNS>, "columns"_n> columns) {
        return wire_tsc_columns(arguments, columns);
    }));

const auto combine_tsc_named_columns = operators::combine.overload(graph<OUT>(
    "name"_n = "frame_combine_tsc_named_columns",
    require = [](const WiringArguments &arguments) {
        return require_tsc_columns(arguments, combine_named_columns_type(arguments));
    },
    resolve<OUT> = [](const WiringArguments &arguments) {
        return resolve_tsc_columns(combine_named_columns_type(arguments));
    },
    [](const WiringArguments &arguments, wp<TSB<COMBINE_COLUMNS>, "columns"_n, var_kwargs> columns) {
        return wire_tsc_columns(arguments, columns);
    }));

} // namespace
} // namespace hg::frame
