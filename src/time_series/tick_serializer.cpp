#include <hg/time_series/tick_serializer.hpp>
#include <hg/util/static_storage.hpp>

#include <hg/node/details/output_factory.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/time_series/details/scalar_literal.hpp>
#include <hg/time_series/queue_operations.hpp>
#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/time_series/tss/tss_runtime_type.hpp>
#include <hg/time_series/tsw/tsw_runtime_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/time_series_window_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>
#include <utility>

namespace hg {

template <> TimeSeriesDispatch<TimeSeriesTickOperations> &
TimeSeriesDispatch<TimeSeriesTickOperations>::instance() noexcept {
    static auto dispatch = util::static_storage<TimeSeriesDispatch<TimeSeriesTickOperations>>{};
    return dispatch.get();
}

template <> TimeSeriesDispatch<TimeSeriesQueueOperations> &
TimeSeriesDispatch<TimeSeriesQueueOperations>::instance() noexcept {
    static auto dispatch = util::static_storage<TimeSeriesDispatch<TimeSeriesQueueOperations>>{};
    return dispatch.get();
}

namespace details {

TickHeader TickHeader::read(util::buffer_reader &reader) {
    const auto raw = reader.read_raw<std::uint8_t>();
    if ((raw & ~known_mask) != 0) {
        throw std::logic_error{"invalid time series tick header"};
    }

    const auto operation = static_cast<TickOperation>(raw & operation_mask);
    const auto valid = (raw & valid_mask) != 0;
    if ((operation == TickOperation::remove || operation == TickOperation::end) && valid) {
        throw std::logic_error{"invalid time series tick header flags"};
    }
    return {operation, valid};
}

void TickHeader::write(ScalarBufferWriteContext &writer) const {
    if ((operation == TickOperation::remove || operation == TickOperation::end) && valid) {
        throw std::logic_error{"invalid time series tick header flags"};
    }

    const std::uint8_t raw = static_cast<std::uint8_t>(operation) | (valid ? valid_mask : 0);
    writer.write_bytes(std::as_bytes(std::span{&raw, std::size_t{1}}));
}

namespace {

enum class LiteralMarker { value, skip, invalid, remove, removed, clear };

LiteralMarker marker(const literal::TimeSeriesLiteral &literal) {
    const auto sentinel = literal::Sentinel::from(literal);
    if (sentinel != nullptr && *sentinel == literal::SKIP) {
        return LiteralMarker::skip;
    }
    if (sentinel != nullptr && *sentinel == literal::INVALID) {
        return LiteralMarker::invalid;
    }
    if (sentinel != nullptr && *sentinel == literal::REMOVE) {
        return LiteralMarker::remove;
    }
    if (sentinel != nullptr && *sentinel == literal::CLEAR) {
        return LiteralMarker::clear;
    }

    if (const auto tagged = literal::TaggedLiteral::from(literal)) {
        if (tagged->sentinel == literal::REMOVED) {
            return LiteralMarker::removed;
        }
        if (tagged->sentinel == literal::CLEAR) {
            return LiteralMarker::clear;
        }
    }
    return LiteralMarker::value;
}

class QueueMessageCodec {
  public:
    QueueMessageCodec(const TimeSeriesRuntimeType &runtime_type, ScalarBufferWriteContext *writer,
                      allocator &memory, QueueMode mode) noexcept
        : runtime_type_{&runtime_type}, writer_{writer}, memory_{&memory}, mode_{mode},
          queue_dispatch_{&TimeSeriesDispatch<TimeSeriesQueueOperations>::instance()},
          projection_{sizeof(QueueMessageHeader)} {}

    bool write_root(const literal::TimeSeriesLiteral &literal) {
        const auto value_marker = marker(literal);
        const auto window = type_cast<TimeSeriesWindowType>(&runtime_type_->type());
        if (value_marker == LiteralMarker::skip) {
            return false;
        }
        if (value_marker == LiteralMarker::invalid) {
            if (!supports_literal_invalidation(*runtime_type_)) {
                throw std::invalid_argument{"this time-series type does not support literal invalidation"};
            }
            write_header({TickOperation::tick, false});
            return true;
        }
        if (value_marker != LiteralMarker::value &&
            !(value_marker == LiteralMarker::clear && window != nullptr)) {
            throw std::invalid_argument{"a root time-series literal cannot use REMOVE or REMOVED"};
        }

        write_header({TickOperation::tick, true});
        write_payload(*runtime_type_, literal);
        return true;
    }

    std::size_t frame_size() const {
        auto result = projection_;
        result.write_bytes(util::details::alignment_padding(result.position(), alignof(QueueMessageHeader)));
        return result.position();
    }

    void pad_to(std::size_t size) {
        if (size < projection_.position()) {
            throw std::logic_error{"queue message projection is smaller than its payload"};
        }
        write_zeroes(size - projection_.position());
    }

  private:
    bool supports_literal_invalidation(const TimeSeriesRuntimeType &runtime_type) const {
        const auto &type = runtime_type.type();
        if (type_cast<TimeSeriesValueType>(&type) != nullptr || type_cast<TimeSeriesListType>(&type) != nullptr ||
            type_cast<TimeSeriesBundleType>(&type) != nullptr || type_cast<TimeSeriesSetType>(&type) != nullptr ||
            type_cast<TimeSeriesDictionaryType>(&type) != nullptr) {
            return true;
        }
        if (const auto *window = type_cast<TimeSeriesWindowType>(&type)) {
            const auto period = window->period().value();
            return period && period->is_count();
        }
        if (type_cast<TimeSeriesReferenceType>(&type) != nullptr) {
            return false;
        }
        const auto *operations = queue_dispatch_->find(runtime_type, &TimeSeriesQueueOperations::has_write);
        const auto *type_operations =
            queue_dispatch_->find(runtime_type.type(), &TimeSeriesQueueOperations::has_discard);
        return operations != nullptr && operations->has_project() &&
               queue_dispatch_->find(runtime_type, &TimeSeriesQueueOperations::has_conflicts) != nullptr &&
               queue_dispatch_->find(runtime_type, &TimeSeriesQueueOperations::has_apply) != nullptr &&
               type_operations != nullptr;
    }

    void write_zeroes(std::size_t size) {
        if (size == 0) {
            return;
        }
        if (writer_ != nullptr) {
            const auto zeroes = std::array<std::byte, alignof(QueueMessageHeader)>{};
            while (size != 0) {
                const auto count = std::min(size, zeroes.size());
                writer_->write_bytes(std::span{zeroes}.first(count));
                size -= count;
                projection_.write_bytes(count);
            }
            return;
        }
        projection_.write_bytes(size);
    }

    template <typename T> void write_raw(const T &value) {
        static_assert(std::is_trivially_copyable_v<T>);
        if (writer_ != nullptr) {
            hg::details::write_bytes(*writer_, value);
        }
        projection_.write_bytes(sizeof(T));
    }

    void write_header(TickHeader header) {
        if (writer_ != nullptr) {
            header.write(*writer_);
        }
        projection_.write_bytes(sizeof(std::uint8_t));
    }

    static const ScalarBufferOperations *write_operations(const ScalarRuntimeType &runtime_type) {
        const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
        const auto *selected = dispatch.find(runtime_type, &ScalarBufferOperations::has_write);
        if (selected != nullptr) {
            if (!selected->has_project()) {
                throw std::invalid_argument{"queue messages require a matching scalar projection operation"};
            }
            if (dispatch.find(runtime_type.type(), &ScalarBufferOperations::has_read) == nullptr ||
                dispatch.find(runtime_type.type(), &ScalarBufferOperations::has_discard) == nullptr) {
                throw std::invalid_argument{"queue messages require semantic scalar read and discard operations"};
            }
            return selected;
        }

        if (dispatch.find(runtime_type.type(), [](const auto &candidate) {
                return candidate.has_read() || candidate.has_discard();
            }) != nullptr) {
            throw std::invalid_argument{"queue message scalar fallback conflicts with semantic read or discard"};
        }
        return nullptr;
    }

    template <typename Function>
    void with_scalar_value(const ScalarRuntimeType &runtime_type, const literal::ScalarLiteral &literal,
                           Function &&function) {
        literal.visit(
            [&](const literal::ScalarLiteralItem &item) {
                item.visit_scalar([&](const auto *source) {
                    const auto &source_data = details::scalar_data(*source);
                    if (&source_data.runtime_type() == &runtime_type) {
                        std::invoke(function, Scalar<>::from(source_data));
                        return;
                    }

                    auto value = ScalarValue<>::from_literal(runtime_type, literal, *memory_);
                    std::invoke(function, Scalar<>::from(value));
                });
            },
            [&](std::span<const literal::ScalarLiteral>) {
                auto value = ScalarValue<>::from_literal(runtime_type, literal, *memory_);
                std::invoke(function, Scalar<>::from(value));
            });
    }

    void write_scalar(const ScalarRuntimeType &runtime_type, const literal::ScalarLiteral &literal) {
        if (type_cast<BuiltinScalarType>(&runtime_type.type()) == nullptr) {
            const auto *operations = write_operations(runtime_type);
            if (operations != nullptr) {
                with_scalar_value(runtime_type, literal, [&](Scalar<> value) {
                    operations->project(value, projection_);
                    if (writer_ != nullptr) {
                        operations->write(value, *writer_, *memory_);
                    }
                });
                return;
            }
        }

        auto inline_encoding = false;
        if (const auto *builtin = type_cast<BuiltinScalarType>(&runtime_type.type())) {
            builtin->visit_builtin_type([&]<typename Builtin>() {
                using Stored = scalar_stored_t<Builtin>;
                if constexpr (std::is_trivially_copyable_v<Stored> &&
                              !scalar_storage_traits<Builtin>::uses_shared_handle) {
                    inline_encoding = true;
                    if (writer_ != nullptr) {
                        auto value = ScalarValue<>::from_literal(runtime_type, literal, *memory_);
                        const auto canonical = scalar_cast<Builtin>(value.view()).value();
                        write_raw(canonical);
                    } else {
                        projection_.write_bytes(sizeof(Stored));
                    }
                }
            });
        }
        if (inline_encoding) {
            return;
        }

        projection_.emplace<ScalarValue<>>();
        if (writer_ != nullptr) {
            auto value = ScalarValue<>::from_literal(runtime_type, literal, *memory_);
            writer_->write(std::move(value));
        }
    }

    static std::span<const literal::ScalarLiteral> sequence(const literal::ScalarLiteral &literal,
                                                           const char *message) {
        return literal.visit(
            [message](const literal::ScalarLiteralItem &) -> std::span<const literal::ScalarLiteral> {
                throw std::invalid_argument{message};
            },
            [](std::span<const literal::ScalarLiteral> values) { return values; })
            .value();
    }

    void write_indexed_child(const TimeSeriesRuntimeType &runtime_type,
                             const literal::TimeSeriesLiteral &literal, item_id_t index) {
        const auto value_marker = marker(literal);
        if (value_marker == LiteralMarker::skip) {
            return;
        }
        if (value_marker == LiteralMarker::invalid) {
            if (!supports_literal_invalidation(runtime_type)) {
                throw std::invalid_argument{"this time-series item does not support literal invalidation"};
            }
            write_header({TickOperation::tick, false});
            write_raw(index);
            return;
        }
        if (value_marker != LiteralMarker::value &&
            !(value_marker == LiteralMarker::clear &&
              type_cast<TimeSeriesWindowType>(&runtime_type.type()) != nullptr)) {
            throw std::invalid_argument{"a nested time-series literal cannot use REMOVE or REMOVED"};
        }

        write_header({TickOperation::tick, true});
        write_raw(index);
        write_payload(runtime_type, literal);
    }

    void write_payload(const TimeSeriesRuntimeType &runtime_type, const literal::TimeSeriesLiteral &literal) {
        runtime_type.type().visit(
            [&](const TimeSeriesValueType *) {
                const auto &value_runtime = static_cast<const TimeSeriesValueRuntimeType &>(runtime_type);
                const auto &scalar_runtime_type = value_runtime.scalar_runtime_type();
                if (mode_ == QueueMode::batch) {
                    if (type_cast<ListScalarType>(&scalar_runtime_type.type()) == nullptr) {
                        throw std::invalid_argument{"batch queue leaves require a scalar list"};
                    }
                    const auto &list = static_cast<const ScalarListRuntimeType &>(scalar_runtime_type);
                    write_scalar(list.item_runtime_type(), literal);
                    return;
                }
                write_scalar(scalar_runtime_type, literal);
            },
            [&](const TimeSeriesListType *list_type) {
                const auto values = sequence(literal, "a TSL update requires a sequence");
                const auto sparse = list_type->item_count() == std::dynamic_extent;
                const auto index_at = [&](std::size_t position) {
                    const auto entry = scalar_literal::pair(values[position],
                                                           "a TSL update entry requires an index and a value");
                    return scalar_literal::list_index(*entry.first);
                };
                for (auto position = std::size_t{}; position < values.size(); ++position) {
                    const auto index = index_at(position);
                    if (!std::in_range<item_id_t>(index) || index == key_set_item_id ||
                        (!sparse && index >= list_type->item_count())) {
                        throw std::invalid_argument{"a TSL update index is out of range"};
                    }
                    for (auto previous = std::size_t{}; previous < position; ++previous) {
                        if (index_at(previous) == index) {
                            throw std::invalid_argument{"a TSL update contains a duplicate index"};
                        }
                    }
                }
                for (auto position = std::size_t{}; position < values.size(); ++position) {
                    const auto &value = values[position];
                    const auto entry = scalar_literal::pair(value,
                                                           "a TSL update entry requires an index and a value");
                    const auto index = index_at(position);
                    const auto child = entry.second;
                    const auto id = static_cast<item_id_t>(index);
                    const auto value_marker = marker(*child);
                    if (value_marker == LiteralMarker::skip) {
                        continue;
                    }
                    if (value_marker == LiteralMarker::removed) {
                        throw std::invalid_argument{"REMOVED is only valid as a TSS item"};
                    }
                    if (value_marker == LiteralMarker::remove) {
                        if (!sparse) {
                            throw std::invalid_argument{"REMOVE requires a sparse TSL"};
                        }
                        write_header({TickOperation::remove});
                        write_raw(id);
                        continue;
                    }
                    const auto &item_runtime_type = sparse ? runtime_type.item_runtime_type(id)
                                                           : runtime_type.item_layout(id).runtime_type;
                    write_indexed_child(item_runtime_type, *child, id);
                }
                write_header({TickOperation::end});
            },
            [&](const TimeSeriesBundleType *bundle_type) {
                const auto values = sequence(literal, "a TSB update requires a sequence");
                const auto field_index = [&](std::string_view name) {
                    for (auto index = std::size_t{}; index < bundle_type->item_count(); ++index) {
                        if (bundle_type->item_name(index).text() == name) {
                            return index;
                        }
                    }
                    throw std::invalid_argument{"a TSB update contains an unknown field"};
                };
                const auto index_at = [&](std::size_t position) {
                    const auto entry = scalar_literal::pair(
                        values[position], "a TSB update entry requires a field name and a value");
                    const auto name = scalar_literal::field_name(*entry.first);
                    return field_index(name);
                };
                for (auto position = std::size_t{}; position < values.size(); ++position) {
                    const auto index = index_at(position);
                    for (auto previous = std::size_t{}; previous < position; ++previous) {
                        if (index_at(previous) == index) {
                            throw std::invalid_argument{"a TSB update contains a duplicate field"};
                        }
                    }
                }
                for (auto position = std::size_t{}; position < values.size(); ++position) {
                    const auto &value = values[position];
                    const auto entry = scalar_literal::pair(
                        value, "a TSB update entry requires a field name and a value");
                    const auto index = index_at(position);
                    const auto child = entry.second;
                    write_indexed_child(runtime_type.item_layout(static_cast<item_id_t>(index)).runtime_type, *child,
                                        static_cast<item_id_t>(index));
                }
                write_header({TickOperation::end});
            },
            [&](const TimeSeriesSetType *) {
                const auto values = sequence(literal, "a TSS update requires a sequence");
                const auto &set_runtime = static_cast<const TimeSeriesSetRuntimeType &>(runtime_type);
                for (const auto &value : values) {
                    const auto value_marker = marker(value);
                    if (value_marker == LiteralMarker::skip) {
                        continue;
                    }
                    if (value_marker == LiteralMarker::invalid || value_marker == LiteralMarker::remove) {
                        throw std::invalid_argument{"invalid marker in TSS update"};
                    }
                    if (value_marker == LiteralMarker::removed) {
                        const auto removed = literal::TaggedLiteral::from(value);
                        write_header({TickOperation::remove});
                        write_scalar(set_runtime.key_runtime_type(), removed->argument);
                        continue;
                    }
                    write_header({TickOperation::add});
                    write_scalar(set_runtime.key_runtime_type(), value);
                }
                write_header({TickOperation::end});
            },
            [&](const TimeSeriesDictionaryType *) {
                const auto values = sequence(literal, "a TSD update requires a sequence");
                const auto &dictionary_runtime = static_cast<const TimeSeriesDictionaryRuntimeType &>(runtime_type);
                for (const auto &value : values) {
                    const auto entry = scalar_literal::pair(value, "a TSD update entry requires a key and a value");
                    const auto value_marker = marker(*entry.second);
                    if (value_marker == LiteralMarker::skip) {
                        continue;
                    }
                    if (value_marker == LiteralMarker::removed) {
                        throw std::invalid_argument{"REMOVED is only valid as a TSS item"};
                    }
                    if (value_marker == LiteralMarker::remove) {
                        write_header({TickOperation::remove});
                        write_scalar(dictionary_runtime.key_runtime_type(), *entry.first);
                        continue;
                    }
                    if (value_marker == LiteralMarker::invalid &&
                        !supports_literal_invalidation(dictionary_runtime.item_runtime_type())) {
                        throw std::invalid_argument{"this time-series item does not support literal invalidation"};
                    }
                    if (value_marker == LiteralMarker::clear &&
                        type_cast<TimeSeriesWindowType>(&dictionary_runtime.item_runtime_type().type()) == nullptr) {
                        throw std::invalid_argument{"CLEAR requires a TSW item"};
                    }
                    write_header({TickOperation::tick, value_marker != LiteralMarker::invalid});
                    write_scalar(dictionary_runtime.key_runtime_type(), *entry.first);
                    if (value_marker == LiteralMarker::value || value_marker == LiteralMarker::clear) {
                        write_payload(dictionary_runtime.item_runtime_type(), *entry.second);
                    }
                }
                write_header({TickOperation::end});
            },
            [&](const TimeSeriesWindowType *) {
                const auto clear = marker(literal) == LiteralMarker::clear;
                const auto tagged = literal::TaggedLiteral::from(literal);
                const auto addition = clear && tagged && tagged->sentinel == literal::CLEAR
                                          ? std::addressof(tagged->argument)
                                          : (clear ? nullptr : std::addressof(literal));
                if (addition != nullptr && marker(*addition) != LiteralMarker::value) {
                    throw std::invalid_argument{"a TSW addition must be a scalar value"};
                }

                write_raw(static_cast<std::uint8_t>(clear));
                write_raw(static_cast<std::uint32_t>(addition == nullptr ? 0 : 1));
                if (addition != nullptr) {
                    const auto &window_runtime = static_cast<const TimeSeriesWindowRuntimeType &>(runtime_type);
                    write_scalar(window_runtime.item_runtime_type(), *addition);
                }
            },
            [&](const TimeSeriesReferenceType *) {
                throw std::invalid_argument{"retained reference time series ticks are not supported"};
            },
            [&] {
                const auto *operations = queue_dispatch_->find(runtime_type, &TimeSeriesQueueOperations::has_write);
                if (operations == nullptr || !operations->has_project() ||
                    queue_dispatch_->find(runtime_type, &TimeSeriesQueueOperations::has_conflicts) == nullptr ||
                    queue_dispatch_->find(runtime_type, &TimeSeriesQueueOperations::has_apply) == nullptr) {
                    throw std::invalid_argument{
                        "queue messages require runtime project, write, conflict, and apply operations"};
                }
                const auto *type_operations =
                    queue_dispatch_->find(runtime_type.type(), &TimeSeriesQueueOperations::has_discard);
                if (type_operations == nullptr) {
                    throw std::invalid_argument{"queue messages require a semantic discard operation"};
                }
                operations->project(runtime_type, literal, projection_);
                if (writer_ != nullptr) {
                    operations->write(runtime_type, literal, *writer_, *memory_);
                }
            });
    }

    const TimeSeriesRuntimeType *runtime_type_;
    ScalarBufferWriteContext *writer_;
    allocator *memory_;
    QueueMode mode_;
    const TimeSeriesDispatch<TimeSeriesQueueOperations> *queue_dispatch_;
    ScalarBufferProjectionContext projection_;
};

} // namespace

void validate_queue_output_type(const TimeSeriesType &type, QueueMode mode) {
    auto validate_type = [&](auto &&self, const TimeSeriesType &current) -> void {
        if (current.guarantee().value() != TimeSeriesGuarantee::ordinary) {
            throw std::invalid_argument{"queue outputs require the ordinary guarantee"};
        }

        current.visit(
            [&](const TimeSeriesValueType *value) {
                if (mode == QueueMode::batch && type_cast<ListScalarType>(&value->value_type()) == nullptr) {
                    throw std::invalid_argument{"batch queue leaves require a scalar list"};
                }
            },
            [&](const TimeSeriesListType *list) {
                self(self, list->item_type());
            },
            [&](const TimeSeriesBundleType *bundle) {
                for (auto id = item_id_t{}; id < bundle->item_count(); ++id) {
                    self(self, bundle->item_type(id));
                }
            },
            [&](const TimeSeriesDictionaryType *dictionary) { self(self, dictionary->value_type()); },
            [&](const TimeSeriesSetType *) {
                if (mode == QueueMode::batch) {
                    throw std::invalid_argument{"batch queues do not support TSS outputs"};
                }
            },
            [&](const TimeSeriesWindowType *window) {
                if (mode == QueueMode::batch) {
                    throw std::invalid_argument{"batch queues do not support TSW outputs"};
                }
                const auto period = window->period().value();
                if (!period || !period->is_count()) {
                    throw std::invalid_argument{"queue messages cannot construct duration TSW history"};
                }
            },
            [&](const TimeSeriesReferenceType *reference) {
                if (mode == QueueMode::batch) {
                    throw std::invalid_argument{"batch queues do not support reference outputs"};
                }
                self(self, reference->target_type());
            },
            [&] {
                if (mode == QueueMode::batch) {
                    throw std::invalid_argument{"batch queues do not support provider-defined output types"};
                }
            });
    };

    validate_type(validate_type, type);
}

void validate_queue_output_type(const TimeSeriesRuntimeType &runtime_type, QueueMode mode) {
    validate_queue_output_type(runtime_type.type(), mode);
    const auto &queue_dispatch = TimeSeriesDispatch<TimeSeriesQueueOperations>::instance();

    auto validate_runtime = [&](auto &&self, const TimeSeriesRuntimeType &current) -> void {
        current.type().visit(
            [&](const TimeSeriesValueType *) {},
            [&](const TimeSeriesListType *list) {
                if (list->item_count() == std::dynamic_extent) {
                    self(self, current.item_runtime_type(0));
                    return;
                }
                for (auto id = item_id_t{}; id < list->item_count(); ++id) {
                    self(self, current.item_runtime_type(id));
                }
            },
            [&](const TimeSeriesBundleType *bundle) {
                for (auto id = item_id_t{}; id < bundle->item_count(); ++id) {
                    self(self, current.item_runtime_type(id));
                }
            },
            [&](const TimeSeriesDictionaryType *) {
                self(self, static_cast<const TimeSeriesDictionaryRuntimeType &>(current).item_runtime_type());
            },
            [&](const TimeSeriesSetType *) {},
            [&](const TimeSeriesWindowType *) {},
            [&](const TimeSeriesReferenceType *) {},
            [&] {
                if (mode == QueueMode::batch) {
                    throw std::invalid_argument{"batch queues do not support provider-defined output types"};
                }
                const auto *runtime_operations = queue_dispatch.find(current, &TimeSeriesQueueOperations::has_write);
                if (runtime_operations == nullptr || !runtime_operations->has_project() ||
                    queue_dispatch.find(current, &TimeSeriesQueueOperations::has_conflicts) == nullptr ||
                    queue_dispatch.find(current, &TimeSeriesQueueOperations::has_apply) == nullptr) {
                    throw std::invalid_argument{
                        "queue output runtime requires project, write, conflict, and apply operations"};
                }

                const auto *semantic_operations =
                    queue_dispatch.find(current.type(), &TimeSeriesQueueOperations::has_discard);
                if (semantic_operations == nullptr) {
                    throw std::invalid_argument{"queue output type requires a semantic discard operation"};
                }
            });
    };

    validate_runtime(validate_runtime, runtime_type);
}

TimeSeriesTickDiscard::TimeSeriesTickDiscard(
    util::buffer_reader &reader, const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch, QueueMode mode,
    const TimeSeriesDispatch<TimeSeriesQueueOperations> *queue_dispatch)
    : reader_{&reader}, dispatch_{&dispatch}, mode_{mode}, queue_dispatch_{queue_dispatch} {}

void TimeSeriesTickDiscard::apply(const TimeSeriesType &type) {
    const auto header = TickHeader::read(*reader_);
    if (header.operation != TickOperation::tick) {
        throw std::logic_error{"time series tick record does not start with a tick header"};
    }
    if (header.valid) {
        apply_payload(type);
    }
}

void TimeSeriesTickDiscard::apply_payload(const TimeSeriesType &type) {
    type.visit(
        [&](const TimeSeriesValueType *value_type) {
            if (mode_ == QueueMode::batch) {
                const auto *list = type_cast<ListScalarType>(&value_type->value_type());
                if (list == nullptr) {
                    throw std::invalid_argument{"batch queue leaves require a scalar list"};
                }
                discard_scalar(list->item_type());
                return;
            }
            discard_scalar(value_type->value_type());
        },
        [&](const TimeSeriesListType *list_type) {
            const auto sparse = list_type->item_count() == std::dynamic_extent;
            for (;;) {
                const auto item_header = TickHeader::read(*reader_);
                if (item_header.operation == TickOperation::end) {
                    break;
                }
                if (item_header.operation == TickOperation::remove) {
                    if (!sparse) {
                        throw std::logic_error{"a fixed list tick cannot remove an item"};
                    }
                    (void)reader_->read_raw<item_id_t>();
                    continue;
                }
                if (item_header.operation != TickOperation::tick && item_header.operation != TickOperation::add) {
                    throw std::logic_error{"invalid list tick entry"};
                }
                if (item_header.operation == TickOperation::add && !sparse) {
                    throw std::logic_error{"a fixed list tick cannot add an item"};
                }
                const auto item_id = reader_->read_raw<item_id_t>();
                discard_child(list_type->item_type(item_id), item_header);
            }
        },
        [&](const TimeSeriesBundleType *bundle_type) {
            for (;;) {
                const auto item_header = TickHeader::read(*reader_);
                if (item_header.operation == TickOperation::end) {
                    break;
                }
                if (item_header.operation != TickOperation::tick) {
                    throw std::logic_error{"invalid bundle tick entry"};
                }
                const auto item_id = reader_->read_raw<item_id_t>();
                discard_child(bundle_type->item_type(item_id), item_header);
            }
        },
        [&](const TimeSeriesSetType *set_type) {
            for (;;) {
                const auto entry_header = TickHeader::read(*reader_);
                if (entry_header.operation == TickOperation::end) {
                    break;
                }
                if (entry_header.operation != TickOperation::add &&
                    entry_header.operation != TickOperation::remove) {
                    throw std::logic_error{"invalid TSS tick entry"};
                }
                discard_scalar(set_type->item_type());
            }
        },
        [&](const TimeSeriesDictionaryType *dictionary_type) {
            for (;;) {
                const auto entry_header = TickHeader::read(*reader_);
                if (entry_header.operation == TickOperation::end) {
                    break;
                }
                if (entry_header.operation != TickOperation::add && entry_header.operation != TickOperation::tick &&
                    entry_header.operation != TickOperation::remove) {
                    throw std::logic_error{"invalid TSD tick entry"};
                }
                discard_scalar(dictionary_type->key_type());
                if (entry_header.operation != TickOperation::remove) {
                    discard_child(dictionary_type->value_type(), entry_header);
                }
            }
        },
        [&](const TimeSeriesWindowType *window_type) {
            const auto clear = reader_->read_raw<std::uint8_t>();
            if (clear > 1) {
                throw std::logic_error{"invalid TSW clear flag"};
            }

            const auto removed_count = queue_dispatch_ == nullptr ? reader_->read_raw<std::uint32_t>() : 0;
            if (const auto period = window_type->period().value(); period && period->is_count() &&
                removed_count > static_cast<std::uint64_t>(period->value)) {
                throw std::logic_error{"invalid count TSW removal count"};
            }
            for (auto index = std::uint32_t{}; index < removed_count; ++index) {
                (void)reader_->read_raw<EvaluationTime::duration::rep>();
                discard_scalar(window_type->item_type());
            }

            const auto addition_count = reader_->read_raw<std::uint32_t>();

            for (auto index = std::uint32_t{}; index < addition_count; ++index) {
                if (queue_dispatch_ == nullptr) {
                    (void)reader_->read_raw<EvaluationTime::duration::rep>();
                }
                discard_scalar(window_type->item_type());
            }

            if (queue_dispatch_ == nullptr && window_type->period().value()->is_duration()) {
                (void)reader_->read_raw<EvaluationTime::duration::rep>();
                const auto warmup_complete = reader_->read_raw<std::uint8_t>();
                if (warmup_complete > 1) {
                    throw std::logic_error{"invalid TSW warmup completion flag"};
                }
            }
        },
        [&](const TimeSeriesReferenceType *) {
            throw std::invalid_argument{"retained reference time series ticks are not supported"};
        },
        [&] {
            if (queue_dispatch_ != nullptr) {
                const auto *operations = queue_dispatch_->find(type, &TimeSeriesQueueOperations::has_discard);
                if (operations == nullptr) {
                    throw std::invalid_argument{"no queue discard operation is registered for this time series type"};
                }
                operations->discard(type, *reader_);
                return;
            }

            const auto *operations = dispatch_->find(type, &TimeSeriesTickOperations::has_discard);
            if (operations == nullptr) {
                throw std::invalid_argument{"no tick discard operation is registered for this time series type"};
            }
            auto codec = NativeTickReadContext{*reader_, true};
            operations->discard(type, codec);
        });
}

void TimeSeriesTickDiscard::discard_child(const TimeSeriesType &type, TickHeader header) {
    if (header.operation != TickOperation::add && header.operation != TickOperation::tick) {
        throw std::logic_error{"invalid time series collection entry"};
    }
    if (header.valid) {
        apply_payload(type);
    }
}

void TimeSeriesTickDiscard::discard_scalar(const ScalarType &type) {
    if (const auto *builtin = type_cast<BuiltinScalarType>(&type)) {
        builtin->visit_builtin_type([&]<typename Builtin>() {
            using Stored = scalar_stored_t<Builtin>;
            if constexpr (details::NativeScalarEncoding<Builtin>::raw) {
                reader_->consume(sizeof(Stored));
            } else {
                reader_->skip<ScalarValue<>>();
            }
        });
        return;
    }

    const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
    const auto *operations = dispatch.find(type, &ScalarBufferOperations::has_discard);
    if (operations != nullptr) {
        operations->discard(type, *reader_);
        return;
    }
    if (dispatch.find(type, [](const auto &candidate) {
            return candidate.has_write() || candidate.has_read();
        }) != nullptr) {
        throw std::invalid_argument{"no native scalar discard operation is registered for this type"};
    }

    reader_->skip<ScalarValue<>>();
}

namespace {

class QueueTickInspect {
  public:
    explicit QueueTickInspect(
        util::buffer_reader &reader, QueueMode mode,
        const TimeSeriesDispatch<TimeSeriesQueueOperations> &queue_dispatch) noexcept
        : reader_{reader}, mode_{mode}, queue_dispatch_{queue_dispatch} {}

    bool conflicts(const OutputState &output) {
        evaluation_time_ = output.evaluation_time();
        const auto header = TickHeader::read(reader_);
        if (header.operation != TickOperation::tick) {
            throw std::logic_error{"time series tick record does not start with a tick header"};
        }
        return inspect(output.runtime_type().type(), output.runtime_type(), output.mutable_last_updated(),
                       output.data(), header);
    }

  private:
    bool inspect(const TimeSeriesType &type, const TimeSeriesRuntimeType &runtime_type,
                 const TimeSeriesState &last_updated, const void *value, TickHeader header) {
        if (runtime_type.is_reference()) {
            throw std::invalid_argument{"retained reference time series ticks are not supported"};
        }

        if (type_cast<TimeSeriesValueType>(&type) != nullptr) {
            return inspect_value(runtime_type, last_updated, value, header);
        }
        if (type_cast<TimeSeriesListType>(&type) != nullptr || type_cast<TimeSeriesBundleType>(&type) != nullptr) {
            return inspect_items(runtime_type, last_updated, value, header);
        }
        if (const auto *set = type_cast<TimeSeriesSetType>(&type)) {
            return inspect_set(*set, runtime_type, last_updated, value, header);
        }
        if (const auto *dictionary = type_cast<TimeSeriesDictionaryType>(&type)) {
            return inspect_dictionary(*dictionary, runtime_type, last_updated, value, header);
        }
        if (const auto *window = type_cast<TimeSeriesWindowType>(&type)) {
            return inspect_window(*window, last_updated, header);
        }
        const auto *operations = queue_dispatch_.find(runtime_type, &TimeSeriesQueueOperations::has_conflicts);
        if (operations == nullptr) {
            throw std::invalid_argument{"no queue conflict operation is registered for this time series runtime"};
        }

        const auto item = TimeSeriesRuntimeType::ConstItem{runtime_type, last_updated, value};
        return operations->conflicts(item, evaluation_time_, header.valid, reader_);
    }

    bool inspect_value(const TimeSeriesRuntimeType &runtime_type, const TimeSeriesState &last_updated,
                       const void *value, TickHeader header) {
        if (!header.valid) {
            return last_updated.valid() && last_updated.time() == evaluation_time_;
        }

        if (mode_ == QueueMode::batch) {
            if (last_updated.time() == evaluation_time_ && !last_updated.valid()) {
                return true;
            }

            const auto &value_type = type_cast<TimeSeriesValueType>(runtime_type.type()).value_type();
            const auto &list_type = static_cast<const ListScalarType &>(value_type);
            TimeSeriesTickScalarRead::visit(reader_, list_type.item_type(), [](const Scalar<> &) {});
            return false;
        }

        const auto deduplicated = runtime_type.type().guarantee().value() == TimeSeriesGuarantee::deduplicated;
        if (!deduplicated && last_updated.time() == evaluation_time_) {
            return true;
        }

        const auto &scalar_runtime_type =
            static_cast<const TimeSeriesValueRuntimeType &>(runtime_type).scalar_runtime_type();
        auto changes_value = true;
        TimeSeriesTickScalarRead::visit(reader_, type_cast<TimeSeriesValueType>(runtime_type.type()).value_type(),
                                        [&](const Scalar<> &incoming) {
                                            if (deduplicated && last_updated.valid() &&
                                                scalar_runtime_type.equals(value, scalar_data(incoming))) {
                                                changes_value = false;
                                            }
                                        });
        return changes_value && last_updated.time() == evaluation_time_;
    }

    bool inspect_window(const TimeSeriesWindowType &type, const TimeSeriesState &last_updated, TickHeader header) {
        const auto already_modified = last_updated.time() == evaluation_time_;
        if (!header.valid) {
            return last_updated.valid() && already_modified;
        }

        const auto clear = reader_.read_raw<std::uint8_t>();
        const auto additions = reader_.read_raw<std::uint32_t>();
        if (clear > 1 || additions > 1 || (clear == 0 && additions == 0)) {
            throw std::logic_error{"invalid count TSW queue command"};
        }
        if (additions != 0) {
            TimeSeriesTickScalarRead::visit(reader_, type.item_type(), [](const Scalar<> &) {});
        }
        const auto period = type.period().value();
        if (!period || !period->is_count()) {
            throw std::invalid_argument{"queue messages cannot construct duration TSW history"};
        }
        return already_modified;
    }

    bool inspect_items(const TimeSeriesRuntimeType &runtime_type, const TimeSeriesState &last_updated,
                       const void *value, TickHeader header) {
        const auto *list_type = type_cast<TimeSeriesListType>(&runtime_type.type());
        const auto sparse = list_type != nullptr && list_type->item_count() == std::dynamic_extent;
        if (!header.valid) {
            if (sparse) {
                return last_updated.valid() && last_updated.time() == evaluation_time_;
            }
            return inspect_invalidation(runtime_type, last_updated, value);
        }
        if (sparse && !last_updated.valid() && last_updated.time() == evaluation_time_) {
            return true;
        }

        for (;;) {
            const auto item_header = TickHeader::read(reader_);
            if (item_header.operation == TickOperation::end) {
                return false;
            }
            if (item_header.operation == TickOperation::remove) {
                if (!sparse) {
                    throw std::logic_error{"a fixed list tick cannot remove an item"};
                }
                const auto id = reader_.read_raw<item_id_t>();
                if (value != nullptr) {
                    const auto &sparse_runtime = static_cast<const SparseTimeSeriesListRuntimeType &>(runtime_type);
                    if (sparse_runtime.contains_item_id(value, id) && last_updated.valid() &&
                        last_updated.time() == evaluation_time_ && runtime_type.item_updated(last_updated, value, id)) {
                        return true;
                    }
                }
                continue;
            }
            if (item_header.operation != TickOperation::tick && item_header.operation != TickOperation::add) {
                throw std::logic_error{"invalid time series collection tick entry"};
            }
            if (item_header.operation == TickOperation::add && !sparse) {
                throw std::logic_error{"a fixed list tick cannot add an item"};
            }
            const auto id = reader_.read_raw<item_id_t>();
            if (sparse && value != nullptr) {
                const auto &sparse_runtime = static_cast<const SparseTimeSeriesListRuntimeType &>(runtime_type);
                if (!sparse_runtime.contains_item_id(value, id) && last_updated.valid() &&
                    last_updated.time() == evaluation_time_ &&
                    sparse_runtime.item_in_range(last_updated, value,
                                                 SparseTimeSeriesListRuntimeType::ItemRange::removed, id)) {
                    return true;
                }
            }
            if (value == nullptr ||
                (sparse && !static_cast<const SparseTimeSeriesListRuntimeType &>(runtime_type)
                               .contains_item_id(value, id))) {
                const auto &item_runtime_type = sparse ? runtime_type.item_runtime_type(id)
                                                       : runtime_type.item_layout(id).runtime_type;
                if (inspect(item_runtime_type.type(), item_runtime_type, initial_time_series_state, nullptr,
                            item_header)) {
                    return true;
                }
                continue;
            }

            const auto item = runtime_type.item(last_updated, value, id);
            if (inspect(item.runtime_type.type(), item.runtime_type, item.last_updated, item.value, item_header)) {
                return true;
            }
        }
    }

    bool inspect_invalidation(const TimeSeriesRuntimeType &runtime_type, const TimeSeriesState &last_updated,
                              const void *value) {
        if (value == nullptr) {
            return false;
        }

        const auto *list = type_cast<TimeSeriesListType>(&runtime_type.type());
        const auto *bundle = type_cast<TimeSeriesBundleType>(&runtime_type.type());
        if (type_cast<TimeSeriesSetType>(&runtime_type.type()) != nullptr ||
            type_cast<TimeSeriesDictionaryType>(&runtime_type.type()) != nullptr) {
            return false;
        }
        if (list == nullptr && bundle == nullptr) {
            throw std::invalid_argument{"standard queue inspection does not support this invalidation"};
        }

        struct Context {
            QueueTickInspect *inspector;
            const TimeSeriesRuntimeType *runtime_type;
            const TimeSeriesState *last_updated;
            const void *value;
            bool conflicts{};
        } context{this, &runtime_type, &last_updated, value};
        runtime_type.for_each_item_id(value, &context, [](void *data, item_id_t id) {
            auto &current = *static_cast<Context *>(data);
            if (current.conflicts) {
                return;
            }
            const auto item = current.runtime_type->item(*current.last_updated, current.value, id);
            current.conflicts = current.inspector->inspect_invalidation_item(
                item.runtime_type.type(), item.runtime_type, item.last_updated, item.value);
        });
        return context.conflicts;
    }

    bool inspect_invalidation_item(const TimeSeriesType &type, const TimeSeriesRuntimeType &runtime_type,
                                   const TimeSeriesState &last_updated, const void *value) {
        if (type_cast<TimeSeriesValueType>(&type) != nullptr) {
            return last_updated.valid() && last_updated.time() == evaluation_time_;
        }
        if (type_cast<TimeSeriesSetType>(&type) != nullptr ||
            type_cast<TimeSeriesDictionaryType>(&type) != nullptr) {
            return last_updated.valid() && last_updated.time() == evaluation_time_;
        }
        if (type_cast<TimeSeriesListType>(&type) != nullptr || type_cast<TimeSeriesBundleType>(&type) != nullptr) {
            const auto *list = type_cast<TimeSeriesListType>(&type);
            if (list != nullptr && list->item_count() == std::dynamic_extent) {
                return last_updated.valid() && last_updated.time() == evaluation_time_;
            }
            return inspect_invalidation(runtime_type, last_updated, value);
        }

        const auto *operations = queue_dispatch_.find(runtime_type, &TimeSeriesQueueOperations::has_conflicts);
        if (operations == nullptr) {
            throw std::invalid_argument{"no queue conflict operation is registered for this time series runtime"};
        }
        const auto item = TimeSeriesRuntimeType::ConstItem{runtime_type, last_updated, value};
        return operations->conflicts(item, evaluation_time_, false, reader_);
    }

    bool inspect_set(const TimeSeriesSetType &, const TimeSeriesRuntimeType &runtime_type,
                     const TimeSeriesState &last_updated, const void *value, TickHeader header) {
        if (!header.valid) {
            return last_updated.valid() && last_updated.time() == evaluation_time_;
        }

        const auto &set_runtime = static_cast<const TimeSeriesSetRuntimeType &>(runtime_type);
        auto changes_set = !last_updated.valid();

        for (;;) {
            const auto entry_header = TickHeader::read(reader_);
            if (entry_header.operation == TickOperation::end) {
                return changes_set && last_updated.time() == evaluation_time_;
            }
            if (entry_header.operation != TickOperation::add && entry_header.operation != TickOperation::remove) {
                throw std::logic_error{"invalid TSS tick entry"};
            }

            TimeSeriesTickScalarRead::visit(reader_, type_cast<TimeSeriesSetType>(runtime_type.type()).item_type(),
                                            [&](const Scalar<> &key) {
                                                const auto present = last_updated.valid() &&
                                                                     set_runtime.set_contains(value, scalar_data(key));
                                                const auto present_after = entry_header.operation == TickOperation::add;
                                                changes_set = changes_set || present != present_after;
                                            });
            if (changes_set && last_updated.time() == evaluation_time_) {
                return true;
            }
        }
    }

    bool inspect_dictionary(const TimeSeriesDictionaryType &dictionary_type,
                            const TimeSeriesRuntimeType &runtime_type, const TimeSeriesState &last_updated,
                            const void *value, TickHeader header) {
        if (!header.valid) {
            return last_updated.valid() && last_updated.time() == evaluation_time_;
        }
        if (!last_updated.valid() && last_updated.time() == evaluation_time_) {
            return true;
        }

        const auto &dictionary_runtime = static_cast<const TimeSeriesDictionaryRuntimeType &>(runtime_type);
        for (;;) {
            const auto entry_header = TickHeader::read(reader_);
            if (entry_header.operation == TickOperation::end) {
                return false;
            }
            if (entry_header.operation != TickOperation::add && entry_header.operation != TickOperation::tick &&
                entry_header.operation != TickOperation::remove) {
                throw std::logic_error{"invalid TSD tick entry"};
            }

            auto entry_conflicts = false;
            TimeSeriesTickScalarRead::visit(reader_, dictionary_type.key_type(), [&](const Scalar<> &key) {
                const auto key_data = scalar_data(key);
                const auto id = value == nullptr ? util::occupancy_index::npos
                                                 : dictionary_runtime.find_item(value, key_data);
                if (entry_header.operation == TickOperation::remove) {
                    entry_conflicts = id != util::occupancy_index::npos && last_updated.valid() &&
                                      last_updated.time() == evaluation_time_ &&
                                      runtime_type.item_updated(last_updated, value, id);
                    return;
                }

                if (id == util::occupancy_index::npos) {
                    entry_conflicts = value != nullptr && last_updated.valid() &&
                                      last_updated.time() == evaluation_time_ &&
                                      dictionary_runtime.find_removed(last_updated, value, key_data) !=
                                          util::occupancy_index::npos;
                    if (!entry_conflicts) {
                        const auto &item_runtime_type = dictionary_runtime.item_runtime_type();
                        entry_conflicts = inspect(item_runtime_type.type(), item_runtime_type,
                                                  initial_time_series_state, nullptr, entry_header);
                    }
                    return;
                }

                const auto item = runtime_type.item(last_updated, value, id);
                entry_conflicts = inspect(item.runtime_type.type(), item.runtime_type, item.last_updated, item.value,
                                          entry_header);
            });
            if (entry_conflicts) {
                return true;
            }
        }
    }

    util::buffer_reader &reader_;
    QueueMode mode_;
    const TimeSeriesDispatch<TimeSeriesQueueOperations> &queue_dispatch_;
    EvaluationTime evaluation_time_{MIN_DT};
};

} // namespace

QueueTickApply::QueueTickApply(util::buffer_reader &reader, QueueMode mode) noexcept
    : reader_{&reader}, mode_{mode} {}

bool QueueTickApply::apply(OutputState &output) {
    if (reader_->readable().empty()) {
        return false;
    }

    const auto &queue_dispatch = TimeSeriesDispatch<TimeSeriesQueueOperations>::instance();
    if (mode_ == QueueMode::batch) {
        validate_queue_output_type(output.runtime_type(), mode_);
    }

    const auto &type = output.runtime_type().type();
    if (mode_ == QueueMode::standard || mode_ == QueueMode::batch) {
        auto inspection_reader = reader_->fork();
        auto inspection = QueueTickInspect{inspection_reader, mode_, queue_dispatch};
        if (inspection.conflicts(output)) {
            return false;
        }
    }

    auto context = NativeTickReadContext{*reader_, true};
    auto replay = TimeSeriesTickReplay<NativeTickEncoding>{
        context, TimeSeriesDispatch<TimeSeriesTickOperations>::instance(), mode_, &queue_dispatch};
    auto replay_started = false;
    try {
        auto erased_output = output_factory::make<Out<TS_T>>(output);
        replay_started = true;
        replay.apply_erased(type, erased_output);
    } catch (...) {
        const auto failure = std::current_exception();
        if (!replay_started) {
            try {
                TimeSeriesTickDiscard{*reader_, TimeSeriesDispatch<TimeSeriesTickOperations>::instance(), mode_,
                                      &queue_dispatch}
                    .apply(type);
            } catch (...) {
                std::terminate();
            }
        }
        std::rethrow_exception(failure);
    }

    return true;
}

QueueMessageReader::QueueMessageReader(util::buffer buffer) : reader_{std::move(buffer)} {}

bool QueueMessageReader::has_pending_target() noexcept {
    try {
        return next_target().has_value();
    } catch (const std::logic_error &) {
        // Keep malformed frames unread. Evaluation reports the checked reader error outside this noexcept query.
        return true;
    }
}

std::optional<std::uint32_t> QueueMessageReader::next_target() {
    const auto frame = next_frame();
    if (!frame) {
        return std::nullopt;
    }
    return frame->header.target;
}

bool QueueMessageReader::apply(OutputState &output, QueueMode mode) {
    const auto frame = next_frame();
    if (!frame) {
        return false;
    }

    auto body_reader = util::buffer_reader{frame->body};
    const auto initial_size = body_reader.readable().size();
    try {
        if (!QueueTickApply{body_reader, mode}.apply(output)) {
            return false;
        }
    } catch (...) {
        if (body_reader.readable().size() != initial_size) {
            reader_.consume(frame->extent);
        }
        throw;
    }

    reader_.consume(frame->extent);
    return true;
}

bool QueueMessageReader::discard(const TimeSeriesType &type, QueueMode mode) {
    const auto frame = next_frame();
    if (!frame) {
        return false;
    }

    auto body_reader = util::buffer_reader{frame->body};
    TimeSeriesTickDiscard{body_reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance(), mode,
                          &TimeSeriesDispatch<TimeSeriesQueueOperations>::instance()}
        .apply(type);
    reader_.consume(frame->extent);
    return true;
}

util::buffer QueueMessageReader::current_block() { return reader_.current_block(); }

std::optional<QueueMessageReader::Frame> QueueMessageReader::next_frame() {
    while (!reader_.readable().empty()) {
        // Bound the snapshot so concurrent commits cannot change the header extent calculation.
        auto probe = util::buffer_reader{reader_.current_buffer()};
        const auto bytes_before_header = probe.readable().size();
        const auto header = probe.peek<QueueMessageHeader>();
        probe.consume<QueueMessageHeader>();
        const auto header_extent = bytes_before_header - probe.readable().size();

        if (header.size < sizeof(QueueMessageHeader) + sizeof(std::uint8_t)) {
            throw std::logic_error{"queue message frame is smaller than its tick header"};
        }
        const auto body_size = static_cast<std::size_t>(header.size - sizeof(QueueMessageHeader));
        if (body_size > probe.readable().size()) {
            throw std::logic_error{"queue message frame exceeds its contiguous buffer block"};
        }

        auto body = probe.current_buffer().chunk(0, body_size);
        const auto extent = header_extent + body_size;
        if (header.target == std::numeric_limits<std::uint32_t>::max()) {
            reader_.consume(extent);
            continue;
        }

        return Frame{header, std::move(body), extent};
    }
    return std::nullopt;
}

QueueMessageWriter::QueueMessageWriter(util::concurrent_buffer_writer writer, std::size_t target,
                                       const TimeSeriesRuntimeType &runtime_type, allocator memory, QueueMode mode)
    : writer_{std::move(writer)}, runtime_type_{&runtime_type}, memory_{memory}, mode_{mode} {
    if (target > std::numeric_limits<std::uint32_t>::max()) {
        throw std::invalid_argument{"queue message target is outside the 32-bit range"};
    }
    if (target == std::numeric_limits<std::uint32_t>::max()) {
        throw std::invalid_argument{"queue message target uses the reserved sentinel"};
    }
    validate_queue_output_type(runtime_type, mode_);
    target_ = static_cast<std::uint32_t>(target);
}

std::optional<std::size_t> QueueMessageWriter::project(const literal::TimeSeriesLiteral &literal) {
    auto codec = QueueMessageCodec{*runtime_type_, nullptr, memory_, mode_};
    if (!codec.write_root(literal)) {
        return std::nullopt;
    }
    const auto size = codec.frame_size();
    if (size > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error{"queue message frame exceeds the 32-bit size field"};
    }
    return size;
}

bool QueueMessageWriter::write(const literal::TimeSeriesLiteral &literal) {
    const auto size = project(literal);
    if (!size) {
        return false;
    }

    auto reservation = writer_.reserve(*size, alignof(QueueMessageHeader));
    auto cleanup = util::scope_exit{[&]() noexcept {
        try {
            reservation.read_written([&](util::buffer_reader &reader) {
                try {
                    reader.consume<QueueMessageHeader>();
                    TimeSeriesTickDiscard{reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance(), mode_,
                                          &TimeSeriesDispatch<TimeSeriesQueueOperations>::instance()}
                        .apply(runtime_type_->type());
                } catch (const std::out_of_range &) {
                    // The reader destroys each completed typed value before reaching an incomplete field.
                }
            });
        } catch (...) {
            std::terminate();
        }

        auto bytes = reservation.bytes();
        const auto tombstone = std::numeric_limits<std::uint32_t>::max();
        auto *header = std::launder(reinterpret_cast<QueueMessageHeader *>(bytes.data()));
        header->target = tombstone;
        reservation.commit();
    }};

    auto writer = ScalarBufferWriteContext{reservation};
    const auto frame_size = static_cast<std::uint32_t>(*size);
    writer.write(QueueMessageHeader{target_, frame_size});

    auto codec = QueueMessageCodec{*runtime_type_, &writer, memory_, mode_};
    if (!codec.write_root(literal)) {
        throw std::logic_error{"queue message projection changed during writing"};
    }
    codec.pad_to(*size);

    reservation.commit();
    cleanup.release();
    return true;
}

} // namespace details

} // namespace hg
