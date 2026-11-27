#include <hg/frame/frame.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>

namespace hg::frame {
namespace {

RequirementResult require_flat_frame_snapshot(const WiringArguments &arguments) {
    const auto *series = type_cast<TimeSeriesType>(&arguments.resolved_type(0));
    if (series == nullptr)
        return reject("frame snapshot conversion requires a time series input");

    const auto &input = series->dereferenced_type();
    const SchemaType *schema{};
    if (const auto *frame_series = dynamic_cast<const FrameSeriesType *>(&input)) {
        schema = std::addressof(frame_series->schema_type());
    } else if (const auto *value = dynamic_cast<const TimeSeriesValueType *>(&input)) {
        if (const auto *frame = dynamic_cast<const FrameType *>(&value->value_type()))
            schema = std::addressof(frame->schema_type());
    }

    if (schema == nullptr)
        return reject("frame snapshot conversion requires a resolved frame schema");
    try {
        details::require_flat_frame_schema(*schema, "frame snapshot conversion");
    } catch (const std::invalid_argument &error) {
        return reject(error.what());
    }
    return accept;
}

template <typename Result> bool requests_result(const WiringArguments &arguments) {
    const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<operators::CONVERT_RESULT>());
    const auto *requested_type = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
    const auto *requested = requested_type == nullptr || *requested_type == nullptr
                                ? nullptr
                                : type_cast<TimeSeriesType>(*requested_type);
    if (requested == nullptr)
        return false;

    const auto &result = static_cast<const TimeSeriesType &>(Result::type().resolve(arguments.type_map()));
    auto type_map = arguments.type_map().overlay();
    return requested->match(result, type_map);
}

struct FrameSnapshotConversions {
    overload<operators::convert> frame_to_series{graph<operators::CONVERT_RESULT>(
        require = [](const WiringArguments &arguments) {
            return requests_result<TSF<SCHEMA>>(arguments) ? require_flat_frame_snapshot(arguments)
                                                            : reject("frame snapshot conversion requires TSF output");
        },
        [](wp<TS<Frame<SCHEMA>>> value) -> wp<operators::CONVERT_RESULT> {
            static const auto copy = node([](In<TS<Frame<SCHEMA>>> input, Out<TSF<SCHEMA>> output) {
                output.replace_snapshot(input.value_view());
            });
            return wp<operators::CONVERT_RESULT>{copy(value)};
        })};

    overload<operators::convert> series_to_frame{graph<operators::CONVERT_RESULT>(
        require = [](const WiringArguments &arguments) {
            return requests_result<TS<Frame<SCHEMA>>>(arguments)
                       ? accept
                       : reject("frame snapshot conversion requires Frame output");
        },
        [](wp<TSF<SCHEMA>> value) -> wp<operators::CONVERT_RESULT> {
            static const auto copy = node([](In<TSF<SCHEMA>> input, Out<TS<Frame<SCHEMA>>> output) {
                output.set_value(input.value_view());
            });
            return wp<operators::CONVERT_RESULT>{copy(value)};
        })};
};

template <cell_type Cell> struct ColumnSnapshotConversions {
    overload<operators::convert> column_to_series{graph<operators::CONVERT_RESULT>(
        require = [](const WiringArguments &arguments) {
            return requests_result<TSC<Cell>>(arguments)
                       ? accept
                       : reject("column snapshot conversion requires TSC output");
        },
        [](wp<TS<Column<Cell>>> value) -> wp<operators::CONVERT_RESULT> {
            static const auto copy = node([](In<TS<Column<Cell>>> input, Out<TSC<Cell>> output) {
                output.clear();
                const auto column = input.value_view().value();
                column.batches([&](const ColumnBatch<Cell> &batch) {
                    for (auto position = std::size_t{}; position != batch.size; ++position)
                        output.add(batch.is_valid(position)
                                       ? std::optional<cell_value_t<Cell>>{batch.value_at(position)}
                                       : std::nullopt);
                });
            });
            return wp<operators::CONVERT_RESULT>{copy(value)};
        })};

    overload<operators::convert> series_to_column{graph<operators::CONVERT_RESULT>(
        require = [](const WiringArguments &arguments) {
            return requests_result<TS<Column<Cell>>>(arguments)
                       ? accept
                       : reject("column snapshot conversion requires Column output");
        },
        [](wp<TSC<Cell>> value) -> wp<operators::CONVERT_RESULT> {
            static const auto copy = node([](In<TSC<Cell>> input, Out<TS<Column<Cell>>> output) {
                output.set_value(input.value_view());
            });
            return wp<operators::CONVERT_RESULT>{copy(value)};
        })};
};

const auto registered = [] {
    register_overloads<FrameSnapshotConversions>();
    register_overloads<ColumnSnapshotConversions<bool>>();
    register_overloads<ColumnSnapshotConversions<i64>>();
    register_overloads<ColumnSnapshotConversions<double>>();
    register_overloads<ColumnSnapshotConversions<string>>();
    register_overloads<ColumnSnapshotConversions<symbol>>();
    register_overloads<ColumnSnapshotConversions<date_t>>();
    register_overloads<ColumnSnapshotConversions<date_time_t>>();
    return true;
}();

} // namespace
} // namespace hg::frame
