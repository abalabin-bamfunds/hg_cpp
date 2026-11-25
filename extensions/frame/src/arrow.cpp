#include <hg/frame/arrow.hpp>
#include <hg/runtime_type_registry.hpp>

#include <stdexcept>
#include <typeindex>

namespace hg::frame::arrow_details {
namespace {

template <cell_type T>
void construct_arrow_column_literal(const literal::ScalarLiteral &literal, const ScalarRuntimeType &runtime,
                                    void *destination, allocator &memory) {
    const auto &native_runtime = cpp_scalar_runtime_type<Column<T>>();
    auto value = ScalarValue<>::from_literal(native_runtime, literal, memory);
    const auto column = hg::details::scalar_data_value<Column<T>>(hg::details::scalar_data(value));
    auto array = copy_to_arrow(column);
    if (!array.ok())
        throw std::runtime_error{array.status().ToString()};
    static_cast<void>(runtime);
    std::construct_at(static_cast<ArrowColumnReadSource<T> *>(destination), std::move(array).ValueUnsafe());
}

void construct_arrow_column_literal(const literal::ScalarLiteral &literal, const ScalarRuntimeType &runtime,
                                    void *destination, allocator &memory) {
    const auto &column = static_cast<const ColumnType &>(runtime.type());
    visit_cell_type(column.cell_type(), [&](auto identity) {
        using T = typename decltype(identity)::type;
        construct_arrow_column_literal<T>(literal, runtime, destination, memory);
    });
}

void construct_arrow_frame_literal(const literal::ScalarLiteral &literal, const ScalarRuntimeType &runtime,
                                   void *destination, allocator &memory) {
    const auto &frame_type = static_cast<const FrameType &>(runtime.type());
    const auto &native_runtime = frame_snapshot_runtime_type(frame_type);
    auto value = ScalarValue<>::from_literal(native_runtime, literal, memory);
    const auto source = hg::details::scalar_data(value);
    const auto native_storage = static_cast<const FrameScalarRuntimeType &>(native_runtime).read_storage(source);
    auto frame = details::frame_view<hg::SCHEMA>(native_storage, source);
    auto table = copy_to_arrow(frame);
    if (!table.ok())
        throw std::runtime_error{table.status().ToString()};
    const auto &schema = static_cast<const Schema &>(frame_type.schema_type());
    std::construct_at(static_cast<ArrowRuntimeFrameStorage *>(destination), std::move(table).ValueUnsafe(), schema);
}

class RuntimeSchemaFrameScalarRuntime final : public FrameScalarRuntimeType {
  public:
    explicit RuntimeSchemaFrameScalarRuntime(const FrameType &type)
        : FrameScalarRuntimeType{type, sizeof(ArrowRuntimeFrameStorage), alignof(ArrowRuntimeFrameStorage), false,
                                 true, false} {
        details::require_flat_frame_schema(type.schema_type(), "Arrow frame runtime");
    }

    FrameReadStorage read_storage(const ScalarData &source) const override {
        return frame_read_storage(*static_cast<const ArrowRuntimeFrameStorage *>(source.data()), this);
    }

    void read_value(ScalarDataMode mode, std::uintptr_t data, void *destination) const override {
        auto source = ScalarData{*this, data, mode};
        auto value = details::frame_view<hg::SCHEMA>(read_storage(source), source);
        std::construct_at(static_cast<FrameView<hg::SCHEMA> *>(destination), std::move(value));
    }

    const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &) const override { return *this; }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<ArrowRuntimeFrameStorage *>(destination));
    }
    void copy_construct(void *destination, const void *source, allocator &) const override {
        std::construct_at(static_cast<ArrowRuntimeFrameStorage *>(destination),
                          *static_cast<const ArrowRuntimeFrameStorage *>(source));
    }
    std::size_t hash(const void *) const noexcept override { return 0; }
    void destroy(void *value, allocator &) const noexcept override {
        std::destroy_at(static_cast<ArrowRuntimeFrameStorage *>(value));
    }
    bool accepts_input(const ScalarRuntimeType &source) const noexcept override { return &source == this; }

  protected:
    void do_construct_from_input(void *destination, const ScalarData &source, allocator &) const override {
        std::construct_at(static_cast<ArrowRuntimeFrameStorage *>(destination),
                          *static_cast<const ArrowRuntimeFrameStorage *>(source.data()));
    }
    void do_assign_from_input(void *destination, const ScalarData &source) const override {
        auto replacement = *static_cast<const ArrowRuntimeFrameStorage *>(source.data());
        *static_cast<ArrowRuntimeFrameStorage *>(destination) = std::move(replacement);
    }
};

const auto registered_literal_operations = []<typename... T>() {
    (static_cast<void>(ScalarDispatch<ScalarLiteralOperations>::instance()
                          .add<ArrowScalarRuntime<Column<T>, ArrowColumnReadSource<T>, ColumnView<T>>>(
                              ScalarLiteralOperations{&construct_arrow_column_literal})), ...);
    static_cast<void>(ScalarDispatch<ScalarLiteralOperations>::instance().add<RuntimeSchemaFrameScalarRuntime>(
        ScalarLiteralOperations{&construct_arrow_frame_literal}));
    return true;
}.operator()<bool, i64, double, date_t, date_time_t, string, symbol>();

} // namespace

const ScalarRuntimeType &canonical_scalar_runtime(const ScalarType &type, const std::type_info &identity,
                                                  scalar_runtime_factory factory) {
    const auto key = std::type_index{identity};
    const auto &runtime = RuntimeTypeRegistry::instance()
                             .get_or_create<ScalarRuntimeType, std::type_index, std::hash<std::type_index>>(
                                 key, factory);
    if (&runtime.type() != &type)
        throw std::logic_error{"Arrow scalar runtime has a non-canonical scalar type"};
    return runtime;
}

const ScalarRuntimeType &runtime_schema_frame_scalar_runtime(const FrameType &type) {
    if (!type.is_resolved())
        throw std::invalid_argument{"Arrow frame runtime requires a resolved frame type"};
    static_cast<void>(frame_snapshot_runtime_type(type));

    return RuntimeTypeRegistry::instance()
        .get_or_create<ScalarRuntimeType, const FrameType *, std::hash<const FrameType *>>(
            std::addressof(type), [&] { return std::make_unique<RuntimeSchemaFrameScalarRuntime>(type); });
}

} // namespace hg::frame::arrow_details
