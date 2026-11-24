#include <hg/scalar/details/portable_buffer_codec.hpp>
#include <hg/scalar/details/portable_integer.hpp>

#include <hg/scalar/bundle/runtime_type.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/enum/scalar_type.hpp>
#include <hg/scalar/bytes_builder.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/set/runtime_type.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/string_builder.hpp>
#include <hg/scalar/struct/runtime_type.hpp>
#include <hg/scalar/struct/scalar_type.hpp>
#include <hg/scalar/tuple/runtime_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/time_series/wire_tick_encoding.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

namespace hg::details {
namespace {

std::uint32_t checked_size(std::size_t size) {
    if (size > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error{"portable scalar length exceeds the 32-bit wire limit"};
    }
    return static_cast<std::uint32_t>(size);
}

std::size_t add_minimum_size(std::size_t left, std::size_t right) noexcept {
    if (right > std::numeric_limits<std::size_t>::max() - left) {
        return std::numeric_limits<std::size_t>::max();
    }
    return left + right;
}

std::size_t minimum_encoded_size(const ScalarType &type) {
    auto result = std::size_t{};
    type.visit(
        [&](const BuiltinScalarType *builtin_type) {
            builtin_type->visit_builtin_type([&]<typename T>() {
                result = WireScalarEncoding<T>::minimum_size;
            });
        },
        [&](const EnumScalarType *enum_type) { result = enum_type->underlying_size(); },
        [&](const ListScalarType *) { result = 4; },
        [&](const SetScalarType *) { result = 4; },
        [&](const DictScalarType *) { result = 4; },
        [&](const TupleScalarType *tuple_type) {
            for (auto index = std::size_t{}; index < tuple_type->size(); ++index) {
                result = add_minimum_size(result, minimum_encoded_size(tuple_type->item_type(index)));
            }
        },
        [&](const StructScalarType *struct_type) {
            for (const auto &field : struct_type->fields()) {
                result = add_minimum_size(result, minimum_encoded_size(type_cast<ScalarType>(*field.type)));
            }
        },
        [&](const HierarchicalScalarType *hierarchical_type) {
            const auto &schema = static_cast<const ResolvedHierarchicalScalarType &>(*hierarchical_type);
            result = 4;
            for (const auto &field : schema.fields()) {
                const auto field_size = field.optional ? 1 : minimum_encoded_size(type_cast<ScalarType>(*field.type));
                result = add_minimum_size(result, field_size);
            }
        },
        [&](const ScalarType *) {},
        ddv::noop);
    return result;
}

void check_collection_count(std::size_t minimum_item_size, std::uint32_t count, WireTickReadContext &reader) {
    if (minimum_item_size == 0) {
        return;
    }
    if (count > std::numeric_limits<std::size_t>::max() / minimum_item_size) {
        throw std::invalid_argument{"portable collection count exceeds the remaining payload"};
    }
    reader.require_bytes(static_cast<std::size_t>(count) * minimum_item_size,
                         "portable collection count exceeds the remaining payload");
}

void write_value(Scalar<> value, const ScalarType &type, WireTickWriteContext &writer);

class PortableScalarDecoder {
  public:
    explicit PortableScalarDecoder(WireTickReadContext &reader) noexcept
        : memory_{&reader.memory}, codec_{&reader} {}

    ScalarValue<> read(const ScalarType &type) {
        if (type_cast<HierarchicalScalarType>(&type) != nullptr) {
            const auto &declared = static_cast<const ResolvedHierarchicalScalarType &>(type);
            const auto &actual = read_hierarchical_schema(declared);
            const auto &runtime_type = resolve_default_scalar_runtime_type(actual);
            auto context = DecodeContext{this, &actual};
            return ScalarValue<>::from_construction(runtime_type, {&context, &construct_hierarchical_value}, *memory_);
        }

        const auto &runtime_type = resolve_default_scalar_runtime_type(type);
        return ScalarValue<>::from_construction(runtime_type, {this, &construct}, *memory_);
    }

    void read_value(const ScalarType &type, const ScalarRuntimeType &runtime_type, void *destination,
                    allocator &memory) {
        type.visit(
            [&](const BuiltinScalarType *builtin_type) {
                builtin_type->visit_builtin_type([&]<typename T>() {
                    codec_->template visit_scalar<T>([&](Scalar<T> value, ScalarValue<T> *owned) {
                        if (owned != nullptr) {
                            runtime_type.construct_initial_value(destination);
                            auto rollback = util::scope_exit{
                                [&]() noexcept { runtime_type.destroy(destination, memory); }};
                            std::move(*owned).move_to(runtime_type, destination);
                            rollback.release();
                        } else {
                            runtime_type.construct_from_input(destination, scalar_data(value), memory);
                        }
                    });
                });
            },
            [&](const ListScalarType *list_type) {
                const auto &list_runtime = static_cast<const ScalarListRuntimeType &>(runtime_type);
                const auto count = codec_->read_integer<std::uint32_t>();
                check_collection_count(minimum_encoded_size(list_type->item_type()), count, *codec_);
                auto context = DecodeContext{this, &list_type->item_type()};
                list_runtime.construct_items_with(destination, memory, count, {&context, &construct_list_item});
            },
            [&](const SetScalarType *set_type) {
                const auto &set_runtime = static_cast<const ScalarSetRuntimeType &>(runtime_type);
                const auto count = codec_->read_integer<std::uint32_t>();
                check_collection_count(minimum_encoded_size(set_type->item_type()), count, *codec_);
                runtime_type.construct_runtime_value(destination, memory);
                auto rollback = util::scope_exit{[&]() noexcept { runtime_type.destroy(destination, memory); }};
                for (auto index = std::uint32_t{}; index < count; ++index) {
                    auto context = DecodeContext{this, &set_type->item_type()};
                    if (!set_runtime.insert_with(destination, memory, {&context, &construct_item})) {
                        throw std::invalid_argument{"portable set contains a duplicate value"};
                    }
                }
                rollback.release();
            },
            [&](const DictScalarType *dict_type) {
                const auto &dict_runtime = static_cast<const ScalarDictRuntimeType &>(runtime_type);
                const auto count = codec_->read_integer<std::uint32_t>();
                const auto item_size = add_minimum_size(minimum_encoded_size(dict_type->key_type()),
                                                        minimum_encoded_size(dict_type->mapped_type()));
                check_collection_count(item_size, count, *codec_);
                runtime_type.construct_runtime_value(destination, memory);
                auto rollback = util::scope_exit{[&]() noexcept { runtime_type.destroy(destination, memory); }};
                for (auto index = std::uint32_t{}; index < count; ++index) {
                    auto key_context = DecodeContext{this, &dict_type->key_type()};
                    auto mapped_context = DecodeContext{this, &dict_type->mapped_type()};
                    if (!dict_runtime.try_emplace_with(destination, memory, {&key_context, &construct_item},
                                                       {&mapped_context, &construct_item})) {
                        throw std::invalid_argument{"portable dictionary contains a duplicate key"};
                    }
                }
                rollback.release();
            },
            [&](const TupleScalarType *tuple_type) {
                const auto &tuple_runtime = static_cast<const ScalarTupleRuntimeType &>(runtime_type);
                auto context = DecodeContext{this, tuple_type};
                tuple_runtime.construct_fields_with(destination, memory, {&context, &construct_field});
            },
            [&](const StructScalarType *struct_type) {
                const auto &struct_runtime = static_cast<const StructScalarRuntimeType &>(runtime_type);
                auto context = DecodeContext{this, struct_type};
                struct_runtime.construct_fields_with(destination, memory, {&context, &construct_field});
            },
            [&](const HierarchicalScalarType *hierarchical_type) {
                const auto &declared = static_cast<const ResolvedHierarchicalScalarType &>(*hierarchical_type);
                const auto &actual = read_hierarchical_schema(declared);

                if (&actual == &declared) {
                    const auto &hierarchical_runtime = static_cast<const HierarchicalScalarRuntimeType &>(runtime_type);
                    auto context = DecodeContext{this, &actual};
                    hierarchical_runtime.construct_fields_with(destination, memory,
                                                               {&context, &construct_hierarchical_field});
                    return;
                }

                const auto &actual_runtime = static_cast<const HierarchicalScalarRuntimeType &>(
                    resolve_default_scalar_runtime_type(actual));
                auto context = DecodeContext{this, &actual};
                auto value = ScalarValue<>::from_construction(
                    actual_runtime, {&context, &construct_hierarchical_value}, memory);
                runtime_type.construct_from_input(destination, scalar_data(value), memory);
            },
            [&](const ScalarType *) {
                const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
                const ScalarBufferOperations *operations = dispatch.find_exact(runtime_type);
                if (operations == nullptr || !operations->has_wire_read()) {
                    operations = dispatch.find_exact(type);
                }
                if (operations == nullptr || !operations->has_wire_read()) {
                    throw std::invalid_argument{"portable encoding is not registered for scalar type"};
                }

                struct Destination {
                    const ScalarRuntimeType *runtime_type;
                    void *data;
                    allocator *memory;
                    bool constructed;
                } state{&runtime_type, destination, &memory, false};
                const auto consume = ScalarBufferValueConsumer{
                    &state,
                    [](void *context, Scalar<> value) {
                        auto &state = *static_cast<Destination *>(context);
                        if (state.constructed) {
                            throw std::logic_error{"portable scalar read handler supplied more than one value"};
                        }
                        state.runtime_type->construct_from_input(state.data, scalar_data(value), *state.memory);
                        state.constructed = true;
                    }};
                auto cleanup = util::scope_exit{[&]() noexcept {
                    if (state.constructed) {
                        runtime_type.destroy(destination, memory);
                    }
                }};
                operations->read_wire(*codec_, consume);
                if (!state.constructed) {
                    throw std::invalid_argument{"portable scalar read handler did not supply a value"};
                }
                cleanup.release();
            },
            ddv::noop);
    }

  private:
    struct DecodeContext {
        PortableScalarDecoder *decoder;
        const ScalarType *type;
    };

    const ResolvedHierarchicalScalarType &read_hierarchical_schema(const ResolvedHierarchicalScalarType &declared) {
        if (declared.schema().is_local_cpp_type()) {
            throw std::invalid_argument{"portable serialization does not support local C++ schemas"};
        }
        const auto name = codec_->read_scalar<symbol>();
        if (!name.has_value()) {
            return declared;
        }

        const auto *actual = TypeRegistry::instance().find_scalar_schema(name);
        if (actual == nullptr) {
            throw std::invalid_argument{"portable hierarchical scalar names an unknown schema"};
        }
        if (!actual->derives_from(declared)) {
            throw std::invalid_argument{"portable hierarchical scalar is incompatible with its declared type"};
        }
        return *actual;
    }

    static void construct(void *context, const ScalarRuntimeType &runtime_type, void *destination, allocator &memory) {
        auto &decoder = *static_cast<PortableScalarDecoder *>(context);
        decoder.read_value(runtime_type.type(), runtime_type, destination, memory);
    }

    static void construct_item(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                               allocator &memory) {
        auto &decode = *static_cast<DecodeContext *>(context);
        decode.decoder->read_value(*decode.type, runtime_type, destination, memory);
    }

    static bool construct_list_item(void *context, std::size_t, const ScalarRuntimeType &runtime_type,
                                    void *destination, allocator &memory) {
        construct_item(context, runtime_type, destination, memory);
        return true;
    }

    static bool construct_field(void *context, std::size_t index, const ScalarRuntimeType &runtime_type,
                                void *destination, allocator &memory) {
        auto &decode = *static_cast<DecodeContext *>(context);
        if (const auto *tuple = type_cast<TupleScalarType>(decode.type)) {
            decode.decoder->read_value(tuple->item_type(index), runtime_type, destination, memory);
            return true;
        }
        const auto &structure = static_cast<const StructScalarType &>(*decode.type);
        decode.decoder->read_value(type_cast<ScalarType>(*structure.field(index).type), runtime_type, destination,
                                   memory);
        return true;
    }

    static bool construct_hierarchical_field(void *context, std::size_t index, const ScalarRuntimeType &runtime_type,
                                             void *destination, allocator &memory) {
        auto &decode = *static_cast<DecodeContext *>(context);
        const auto &schema = static_cast<const ResolvedHierarchicalScalarType &>(*decode.type);
        const auto &field = schema.field(index);
        if (field.optional) {
            const auto present = decode.decoder->codec_->read_integer<std::uint8_t>();
            if (present > 1) {
                throw std::invalid_argument{"portable optional-field presence must be zero or one"};
            }
            if (present == 0) {
                return false;
            }
        }
        decode.decoder->read_value(type_cast<ScalarType>(*field.type), runtime_type, destination, memory);
        return true;
    }

    static void construct_hierarchical_value(void *context, const ScalarRuntimeType &runtime_type,
                                             void *destination, allocator &memory) {
        auto &decode = *static_cast<DecodeContext *>(context);
        const auto &hierarchical_runtime = static_cast<const HierarchicalScalarRuntimeType &>(runtime_type);
        hierarchical_runtime.construct_fields_with(destination, memory,
                                                   {&decode, &construct_hierarchical_field});
    }

    allocator *memory_;
    WireTickReadContext *codec_;
};

void write_value(Scalar<> value, const ScalarType &type, WireTickWriteContext &writer) {
    const auto &concrete_type = value.concrete_type();
    if (&concrete_type != &type && !type.accepts(concrete_type)) {
        throw std::invalid_argument{"portable scalar value does not match its declared scalar type"};
    }
    value.visit(
        [&](const Scalar<byte> *item) { writer.write_scalar<byte>(item->value()); },
        [&](const Scalar<bool> *item) { writer.write_scalar<bool>(item->value()); },
        [&](const Scalar<i64> *item) { writer.write_scalar<i64>(item->value()); },
        [&](const Scalar<double> *item) { writer.write_scalar<double>(item->value()); },
        [&](const Scalar<date_t> *item) { writer.write_scalar<date_t>(item->value()); },
        [&](const Scalar<date_time_t> *item) { writer.write_scalar<date_time_t>(item->value()); },
        [&](const Scalar<timedelta_t> *item) { writer.write_scalar<timedelta_t>(item->value()); },
        [&](const Scalar<string> *item) { writer.write_scalar<string>(item->value()); },
        [&](const Scalar<bytes> *item) { writer.write_scalar<bytes>(item->value()); },
        [&](const Scalar<symbol> *item) { writer.write_scalar<symbol>(item->value()); },
        [&](const Scalar<List<SCALAR>> *items) {
            const auto &list_type = static_cast<const ListScalarType &>(type);
            writer.write_integer(checked_size(items->size()));
            for (auto index = std::size_t{}; index < items->size(); ++index) {
                const auto item = (*items)[index];
                write_value(Scalar<>::from(item), list_type.item_type(), writer);
            }
        },
        [&](const Scalar<Set<SCALAR>> *items) {
            const auto &set_type = static_cast<const SetScalarType &>(type);
            writer.write_integer(checked_size(items->size()));
            items->for_each([&](Scalar<SCALAR> item) {
                write_value(Scalar<>::from(item), set_type.item_type(), writer);
            });
        },
        [&](const Scalar<Dict<SCALAR, SCALAR>> *items) {
            const auto &dict_type = static_cast<const DictScalarType &>(type);
            writer.write_integer(checked_size(items->size()));
            items->for_each([&](Scalar<SCALAR> key, Scalar<SCALAR> mapped) {
                write_value(Scalar<>::from(key), dict_type.key_type(), writer);
                write_value(Scalar<>::from(mapped), dict_type.mapped_type(), writer);
            });
        },
        [&](const Scalar<TUPLE> *items) {
            const auto &tuple_type = static_cast<const TupleScalarType &>(type);
            for (auto index = std::size_t{}; index < items->size(); ++index) {
                const auto item = (*items)[index];
                write_value(Scalar<>::from(item), tuple_type.item_type(index), writer);
            }
        },
        [&](const Scalar<STRUCT> *items) {
            const auto &struct_type = static_cast<const StructScalarType &>(type);
            for (auto index = std::size_t{}; index < items->field_count(); ++index) {
                const auto item = (*items)[index];
                write_value(Scalar<>::from(item), type_cast<ScalarType>(*struct_type.field(index).type), writer);
            }
        },
        [&](const Scalar<HIERARCHICAL> *items) {
            const auto &declared = static_cast<const ResolvedHierarchicalScalarType &>(type);
            const auto &actual = static_cast<const ResolvedHierarchicalScalarType &>(concrete_type);
            if (declared.schema().is_local_cpp_type() || actual.schema().is_local_cpp_type()) {
                throw std::invalid_argument{"portable serialization does not support local C++ schemas"};
            }

            auto name = util::symbol{};
            if (&actual != &declared) {
                name = actual.schema().qualified_name();
                if (!name.has_value()) {
                    throw std::invalid_argument{"a derived portable hierarchical scalar requires a qualified name"};
                }
            }
            writer.write_scalar<symbol>(name);

            const auto &schema = actual;
            for (auto index = std::size_t{}; index < items->field_count(); ++index) {
                const auto &field = schema.field(index);
                const auto present = items->present(index);
                if (field.optional) {
                    writer.write_integer(static_cast<std::uint8_t>(present));
                    if (!present) {
                        continue;
                    }
                } else if (!present) {
                    throw std::invalid_argument{"required hierarchical scalar field is absent"};
                }
                const auto item = (*items)[index];
                write_value(Scalar<>::from(item), type_cast<ScalarType>(*field.type), writer);
            }
        },
        [&](const auto *) {
            const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
            const auto *runtime_operations = dispatch.find_exact(value.runtime_type());
            const auto *type_operations = dispatch.find_exact(type);
            if (runtime_operations != nullptr && runtime_operations->has_wire_write()) {
                runtime_operations->write_wire(value, writer, writer.memory);
                return;
            }
            if (type_operations != nullptr && type_operations->has_wire_write()) {
                type_operations->write_wire(value, writer, writer.memory);
                return;
            }
            throw std::invalid_argument{"portable scalar encoding is not registered for this scalar type"};
        },
        ddv::noop);
}

} // namespace

void write_portable_scalar(Scalar<> value, const ScalarType &type, WireTickWriteContext &writer) {
    write_value(value, type, writer);
}

ScalarValue<> read_portable_scalar(WireTickReadContext &reader, const ScalarType &type) {
    return PortableScalarDecoder{reader}.read(type);
}

} // namespace hg::details
