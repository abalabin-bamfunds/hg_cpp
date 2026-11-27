#include <hg/node.hpp>
#include <hg/graph.hpp>
#include <hg/graph/details/nested.hpp>
#include <hg/graph/details/nested_graph_execution.hpp>
#include <hg/operator.hpp>
#include <hg/operators.hpp>
#include <hg/python/input_view.hpp>
#include <hg/python/callback_scope.hpp>
#include <hg/python/gil.hpp>
#include <hg/python/node.hpp>
#include <hg/python/operator.hpp>
#include <hg/python/object.hpp>
#include <hg/python/enum.hpp>
#include <hg/python/graph_definition.hpp>
#include <hg/python/schema.hpp>
#include <hg/python/scalar_conversion.hpp>
#include <hg/python/service.hpp>
#include <hg/python/wiring_point.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/buffer.hpp>
#include <hg/scalar/declaration.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/scalar/inference.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/service.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/static_storage.hpp>

#include <hg/python/type_descriptor.hpp>

#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <variant>

enum class NativeDirection : std::int16_t { UP = -3, DOWN = 8 };

template <> struct hg::enum_traits<NativeDirection> : hg::enum_members<NativeDirection::UP, NativeDirection::DOWN> {};

struct TestScalarFamilyDeclaration {};

namespace {

enum class TestScalarFamilyRepresentation { integer, floating };

class TestScalarFamilyType;
const hg::ScalarRuntimeType &test_scalar_family_runtime(const hg::ScalarType &type);
const TestScalarFamilyType &test_scalar_family_integer_type();
const TestScalarFamilyType &test_scalar_family_floating_type();
const TestScalarFamilyType &test_scalar_family_unresolved_type();
const hg::ScalarRuntimeType &test_scalar_family_boxed_integer_runtime();

class TestScalarFamilyType final : public hg::ScalarType {
  public:
    VISITOR_SUPPORT()

    explicit TestScalarFamilyType(TestScalarFamilyRepresentation representation, bool resolved = true)
        : representation_{representation}, resolved_{resolved} {
        set_default_runtime_type_factory(&test_scalar_family_runtime);
    }

    bool is_resolved() const noexcept override { return resolved_; }
    const hg::Type &resolve(const hg::TypeMap &) const override {
        if (resolved_) {
            return *this;
        }
        if (representation_ == TestScalarFamilyRepresentation::integer) {
            return test_scalar_family_integer_type();
        }
        return test_scalar_family_floating_type();
    }
    void append_name(std::string &result) const override {
        if (!resolved_) {
            result += "test_family_integer_generic";
            return;
        }
        result += representation_ == TestScalarFamilyRepresentation::integer ? "test_family_integer"
                                                                             : "test_family_floating";
    }
    bool supports_equality() const noexcept override { return true; }
    bool supports_hash() const noexcept override { return true; }
    TestScalarFamilyRepresentation representation() const noexcept { return representation_; }

  private:
    TestScalarFamilyRepresentation representation_;
    bool resolved_;
};

template <typename Storage, typename Value = Storage>
class TestScalarFamilyRuntime final : public hg::ScalarRuntimeType {
  public:
    explicit TestScalarFamilyRuntime(const TestScalarFamilyType &type)
        : ScalarRuntimeType{type, sizeof(Storage), alignof(Storage), false, false, true} {}

    bool accepts_input(const hg::ScalarRuntimeType &source) const noexcept override {
        return &source.type() == &type();
    }
    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<Storage *>(destination));
    }
    void construct_from_value(void *destination, const void *source, hg::allocator &) const override {
        construct_value(static_cast<Storage *>(destination), *static_cast<const Value *>(source));
    }
    void copy_construct(void *destination, const void *source, hg::allocator &) const override {
        std::construct_at(static_cast<Storage *>(destination), *static_cast<const Storage *>(source));
    }
    std::size_t hash(const void *value) const override {
        return std::hash<Value>{}(read_value(*static_cast<const Storage *>(value)));
    }
    void destroy(void *value, hg::allocator &) const noexcept override {
        std::destroy_at(static_cast<Storage *>(value));
    }

  private:
    void read_value(hg::ScalarDataMode mode, std::uintptr_t data, void *destination) const override {
        (void)mode;
        std::construct_at(static_cast<Value *>(destination),
                          read_value(*reinterpret_cast<const Storage *>(data)));
    }
    void do_construct_from_input(void *destination, const hg::details::ScalarData &source,
                                 hg::allocator &) const override {
        construct_value(static_cast<Storage *>(destination), hg::details::scalar_data_value<Value>(source));
    }
    void do_assign_from_input(void *destination, const hg::details::ScalarData &source) const override {
        assign_value(*static_cast<Storage *>(destination), hg::details::scalar_data_value<Value>(source));
    }
    bool equals_same_type(const void *value, const hg::details::ScalarData &other) const override {
        return &other.type() == &type() &&
               read_value(*static_cast<const Storage *>(value)) == hg::details::scalar_data_value<Value>(other);
    }

    static Value read_value(const Storage &storage) {
        if constexpr (std::same_as<Storage, Value>) {
            return storage;
        } else {
            return static_cast<Value>(storage[0]);
        }
    }
    static void construct_value(Storage *destination, Value value) {
        if constexpr (std::same_as<Storage, Value>) {
            std::construct_at(destination, value);
        } else {
            std::construct_at(destination, Storage{static_cast<typename Storage::value_type>(value), {}});
        }
    }
    static void assign_value(Storage &destination, Value value) {
        if constexpr (std::same_as<Storage, Value>) {
            destination = value;
        } else {
            destination[0] = static_cast<typename Storage::value_type>(value);
            destination[1] = {};
        }
    }
};

const hg::ScalarRuntimeType &test_scalar_family_runtime(const hg::ScalarType &type) {
    const auto &family_type = static_cast<const TestScalarFamilyType &>(type);
    if (family_type.representation() == TestScalarFamilyRepresentation::integer) {
        static const auto runtime = TestScalarFamilyRuntime<std::int64_t>{family_type};
        return runtime;
    }
    static const auto runtime = TestScalarFamilyRuntime<double>{family_type};
    return runtime;
}

const TestScalarFamilyType &test_scalar_family_integer_type() {
    static const auto type = hg::util::static_storage<TestScalarFamilyType>{TestScalarFamilyRepresentation::integer};
    [[maybe_unused]] static const auto &registration = hg::TypeRegistry::register_static(type.get());
    return type.get();
}

const TestScalarFamilyType &test_scalar_family_floating_type() {
    static const auto type = hg::util::static_storage<TestScalarFamilyType>{TestScalarFamilyRepresentation::floating};
    [[maybe_unused]] static const auto &registration = hg::TypeRegistry::register_static(type.get());
    return type.get();
}

const TestScalarFamilyType &test_scalar_family_unresolved_type() {
    static const auto type = hg::util::static_storage<TestScalarFamilyType>{TestScalarFamilyRepresentation::integer,
                                                                            false};
    [[maybe_unused]] static const auto &registration = hg::TypeRegistry::register_static(type.get());
    return type.get();
}

} // namespace

namespace hg {

template <> struct scalar_type_traits<::TestScalarFamilyDeclaration> {
    static const ScalarType &type() { return test_scalar_family_integer_type(); }
};

} // namespace hg

namespace {

using TEST_FAMILY = hg::ScalarVariable<"TEST_FAMILY", TestScalarFamilyDeclaration>;

const hg::ScalarRuntimeType &test_scalar_family_boxed_integer_runtime() {
    using Storage = std::array<std::int64_t, 2>;
    static const auto runtime = TestScalarFamilyRuntime<Storage, std::int64_t>{test_scalar_family_integer_type()};
    return runtime;
}

template <typename Value>
hg::ScalarValue<> make_test_scalar_family_value(const hg::ScalarRuntimeType &runtime_type, Value value) {
    const auto construction = hg::ScalarConstruction{
        &value,
        +[](void *context, const hg::ScalarRuntimeType &runtime_type, void *destination, hg::allocator &memory) {
            runtime_type.construct_from_value(destination, context, memory);
        }};
    return hg::ScalarValue<>::from_construction(runtime_type, construction);
}

template <typename Value> hg::ScalarValue<> make_test_scalar_family_value(const hg::ScalarType &type, Value value) {
    return make_test_scalar_family_value(hg::resolve_default_scalar_runtime_type(type), value);
}

hg::ScalarValue<> test_scalar_family_from_python(const hg::ScalarType &expected, nanobind::handle value,
                                                 hg::allocator &, const hg::python::PythonScalarConversions &) {
    const auto &family_type = static_cast<const TestScalarFamilyType &>(expected.is_resolved() ? expected
                                                                                             : expected.resolve({}));
    if (family_type.representation() == TestScalarFamilyRepresentation::integer) {
        const auto converted = PyLong_AsLongLong(value.ptr());
        if (converted == -1 && PyErr_Occurred() != nullptr) {
            nanobind::raise_python_error();
        }
        const auto &runtime_type = converted == 8 ? test_scalar_family_boxed_integer_runtime()
                                                  : hg::resolve_default_scalar_runtime_type(family_type);
        return make_test_scalar_family_value(runtime_type, static_cast<std::int64_t>(converted));
    }

    const auto converted = PyFloat_AsDouble(value.ptr());
    if (converted == -1.0 && PyErr_Occurred() != nullptr) {
        nanobind::raise_python_error();
    }
    return make_test_scalar_family_value(family_type, converted);
}

nanobind::object test_scalar_family_to_python(hg::Scalar<> value,
                                              const hg::python::PythonScalarConversions &) {
    const auto &family_type = static_cast<const TestScalarFamilyType &>(value.type());
    const auto value_data = hg::details::scalar_data(value);
    if (family_type.representation() == TestScalarFamilyRepresentation::integer) {
        const auto number = hg::details::scalar_data_value<std::int64_t>(value_data);
        return nanobind::make_tuple("integer", value.runtime_type().size(), number);
    }
    const auto number = hg::details::scalar_data_value<double>(value_data);
    return nanobind::make_tuple("floating", value.runtime_type().size(), number);
}

nanobind::object test_scalar_family_to_python_view(
    hg::Scalar<> value, const hg::python::PythonScalarConversions &conversions,
    const std::shared_ptr<hg::python::CallbackLifetime> &lifetime, std::uint64_t generation) {
    if (!lifetime->active(generation)) {
        throw std::logic_error{"the scalar family view callback requires an active callback lifetime"};
    }
    return nanobind::make_tuple("view", test_scalar_family_to_python(value, conversions), true);
}

bool test_scalar_family_from_tuple_infer(hg::Scalar<> source, const hg::ScalarType &target,
                                         hg::TypeMap &type_map) {
    auto gil = nanobind::gil_scoped_acquire{};
    auto &conversions = hg::python::scalar_conversions();
    auto value = conversions.to_python(source);
    if (PyTuple_Check(value.ptr()) == 0 || PyTuple_Size(value.ptr()) != 1) {
        return false;
    }

    auto item = nanobind::borrow<nanobind::tuple>(value)[0];
    auto memory = hg::allocator{};
    try {
        auto converted = test_scalar_family_from_python(target, item, memory, conversions);
        return target.resolve(type_map).accepts(converted.type());
    } catch (const nanobind::python_error &) {
        PyErr_Clear();
        return false;
    } catch (const std::invalid_argument &) {
        return false;
    } catch (const std::out_of_range &) {
        return false;
    }
}

std::atomic<std::size_t> test_scalar_family_type_inference_calls{};

std::optional<bool> test_scalar_family_from_tuple_infer_type(const hg::ScalarType &source,
                                                             const hg::ScalarType &, hg::TypeMap &) {
    const auto *collection = hg::python::python_collection_source(source);
    if (collection == nullptr) {
        return std::nullopt;
    }
    ++test_scalar_family_type_inference_calls;
    auto &conversions = hg::python::scalar_conversions();
    const auto tuple_type = &conversions.type_from_python(
        nanobind::handle{reinterpret_cast<PyObject *>(&PyTuple_Type)});
    auto item_type = static_cast<const hg::ScalarType *>(nullptr);
    auto sampled = false;
    collection->visit(
        [&](const hg::python::PythonSequenceSource *sequence) {
            if (sequence->items.size() == 1) {
                item_type = sequence->items.front();
            }
        },
        [&](const hg::python::PythonHomogeneousSequenceSource *) { sampled = true; },
        ddv::noop);
    if (sampled) {
        return std::nullopt;
    }
    if (collection->python_type != tuple_type || item_type == nullptr) {
        return false;
    }
    if (hg::python::python_collection_source(*item_type) != nullptr) {
        return false;
    }
    return std::nullopt;
}

hg::ScalarValue<> test_scalar_family_from_tuple_convert(hg::Scalar<> source, const hg::ScalarType &target,
                                                        hg::allocator &memory) {
    auto gil = nanobind::gil_scoped_acquire{};
    if (!target.is_resolved()) {
        throw std::logic_error{"the test scalar family converter requires a resolved destination"};
    }

    auto &conversions = hg::python::scalar_conversions();
    auto value = conversions.to_python(source);
    if (PyTuple_Check(value.ptr()) == 0 || PyTuple_Size(value.ptr()) != 1) {
        throw std::invalid_argument{"a test scalar family tuple requires one item"};
    }

    auto item = nanobind::borrow<nanobind::tuple>(value)[0];
    return test_scalar_family_from_python(target, item, memory, conversions);
}

const hg::ScalarInferenceOperations &test_scalar_family_tuple_inference() {
    static const auto operations = hg::ScalarInferenceOperations{
        .infer = &test_scalar_family_from_tuple_infer,
        .convert = &test_scalar_family_from_tuple_convert,
        .infer_type = &test_scalar_family_from_tuple_infer_type,
    };
    return operations;
}

void register_test_scalar_family_inference() {
    auto &conversions = hg::python::scalar_conversions();
    const auto family_operations = hg::python::PythonScalarOperations{
        .to_python = &test_scalar_family_to_python,
        .to_python_view = &test_scalar_family_to_python_view,
    };
    if (!conversions.add<TestScalarFamilyType>(family_operations)) {
        throw std::logic_error{"test scalar family Python conversion was registered twice"};
    }

    auto builtins = nanobind::module_::import_("builtins");
    const auto &tuple_type = conversions.type_from_python(builtins.attr("tuple"));
    const auto &tuple_runtime = hg::resolve_default_scalar_runtime_type(tuple_type);
    if (!hg::ScalarInferenceDispatch::instance().add<TestScalarFamilyType>(
            tuple_runtime, test_scalar_family_tuple_inference())) {
        throw std::logic_error{"test scalar family tuple conversion was registered twice"};
    }
}

struct test_scalar_family_name_node {
    hg::In<hg::TS<TEST_FAMILY>> value;
    hg::Out<hg::TS<hg::string>> output;

    void evaluate() const { output.set(value.value_view().concrete_type().format_name()); }
};

hg::Operator &test_scalar_family_name_operator() {
    static auto operation = hg::operator_<auto(hg::TS<TEST_FAMILY>) -> hg::string>{
        "test_scalar_family_name", {"value"}};
    static const auto &implementation = operation.overload(hg::node<test_scalar_family_name_node>());
    (void)implementation;
    return operation;
}

struct test_scalar_family_list_size_node {
    hg::In<hg::TS<hg::List<TEST_FAMILY>>> values;
    hg::Out<hg::TS<hg::i64>> output;

    void evaluate() const { output.set(static_cast<hg::i64>(values.value_view().size())); }
};

hg::Operator &test_scalar_family_list_size_operator() {
    static auto operation = hg::operator_<auto(hg::TS<hg::List<TEST_FAMILY>>) -> hg::i64>{
        "test_scalar_family_list_size", {"values"}};
    static const auto &implementation = operation.overload(hg::node<test_scalar_family_list_size_node>());
    (void)implementation;
    return operation;
}

struct ConflictingNativeSchemaIdentity {};

template <template <typename, auto...> typename Field> struct NativePairSchema {
    Field<hg::i64> value;
};

template <template <typename, auto...> typename Field> struct NativeDuplicateTsbSchema {
    Field<hg::i64> value;
};

template <template <typename, auto...> typename Field, typename PAYLOAD> struct NativeGenericTsbSchema {
    Field<hg::TS<PAYLOAD>> payload;
    Field<hg::TS<hg::i64>> value;
};

template <typename PAYLOAD> struct NativeGenericTsbSchemaFamily {
    template <template <typename, auto...> typename Field> using schema = NativeGenericTsbSchema<Field, PAYLOAD>;
};

template <template <typename, auto...> typename Field> struct NativeOptionalSchema {
    Field<hg::i64, hg::optional> value;
};

const hg::Schema &native_pair_scalar_schema() {
    return hg::details::hierarchical_scalar_type<NativePairSchema>().schema();
}

const hg::Schema &native_pair_time_series_schema() {
    return static_cast<const hg::TimeSeriesBundleType &>(hg::TSB<NativePairSchema>::type()).schema();
}

const hg::Schema &native_duplicate_tsb_time_series_schema() {
    return static_cast<const hg::TimeSeriesBundleType &>(hg::TSB<NativeDuplicateTsbSchema>::type()).schema();
}

const hg::Schema &native_generic_tsb_time_series_schema() {
    return static_cast<const hg::TimeSeriesBundleType &>(
               hg::TSB<NativeGenericTsbSchemaFamily<hg::SCALAR>::template schema>::type())
        .schema();
}

const hg::Schema &native_optional_scalar_schema() {
    return hg::details::hierarchical_scalar_type<NativeOptionalSchema>().schema();
}

const hg::Schema &native_optional_time_series_schema() {
    return static_cast<const hg::TimeSeriesBundleType &>(hg::TSB<NativeOptionalSchema>::type()).schema();
}

const hg::Schema &conflicting_native_time_series_schema() {
    static const auto fields = std::array{hg::SchemaField{
        hg::util::symbol{"other"}, &hg::TS<hg::string>::type(), false}};
    return hg::schema(hg::util::symbol{"native.Other"},
                      hg::SchemaIdentity{std::type_index{typeid(ConflictingNativeSchemaIdentity)}}, nullptr, fields);
}

const auto native_python_service =
    hg::service<auto(hg::TS<hg::i64> value) -> hg::TS<hg::i64>>{"native_python_service", {"value"}};
const auto alternate_native_python_service =
    hg::service<auto(hg::TS<hg::i64> value) -> hg::TS<hg::i64>>{"alternate_native_python_service", {"value"}};
const auto native_generic_python_service =
    hg::service<auto(hg::TS<hg::SCALAR> value) -> hg::TS<hg::SCALAR>>{"native_generic_python_service", {"value"}};
const auto native_generic_tsb_python_service = hg::service<
    auto(hg::TSB<NativeGenericTsbSchemaFamily<hg::SCALAR>::template schema> value) ->
        hg::TSB<NativeGenericTsbSchemaFamily<hg::SCALAR>::template schema>>{"native_generic_tsb_python_service",
                                                                           {"value"}};

std::array<std::atomic<int>, 4> native_node_lifecycle{};
std::array<std::atomic<std::uint64_t>, 2> native_interruption_lifecycle{};

struct custom_labeled_source_definition {
    hg::Out<hg::TS<hg::i64>> output;

    void evaluate() const { output.set(1); }
};

const auto custom_labeled_source = hg::node<custom_labeled_source_definition>([] { return "native-custom"; });

struct native_continuous_timer_node {
    static constexpr bool uses_timed_scheduling = true;

    hg::In<hg::TS<bool>> repeat;
    hg::Out<hg::TS<hg::i64>> output;

    void start(hg::EvaluationContext *context) const { context->schedule_now(); }

    void evaluate(hg::EvaluationContext *context) const {
        const auto evaluations = ++native_interruption_lifecycle[0];
        output.set(static_cast<hg::i64>(evaluations));
        if (*repeat) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        }
    }

    void stop() const noexcept { ++native_interruption_lifecycle[1]; }
};

struct native_gil_node {
    hg::In<hg::TS<hg::i64>> input;
    hg::State<int> state;
    hg::Out<hg::TS<hg::i64>> output;

    void start() const { native_node_lifecycle[0] = hg::python::GilScope::is_held(); }
    void evaluate() const { output.set(input.value() + hg::python::GilScope::is_held()); }
    void on_invalidation() const {
        native_node_lifecycle[1] = hg::python::GilScope::is_held();
        output.invalidate();
    }
    void stop() const noexcept { native_node_lifecycle[2] = hg::python::GilScope::is_held(); }
    void finalize() const noexcept { native_node_lifecycle[3] = hg::python::GilScope::is_held(); }
};

struct native_callable_gil_node {
    hg::In<hg::TS<hg::i64>> input;
    hg::Out<hg::TS<hg::i64>> output;

    void evaluate() const { output.set(input.value() + hg::python::GilScope::is_held()); }
};

struct native_python_exception_node {
    hg::In<hg::TS<hg::i64>> input;
    hg::Out<hg::TS<hg::i64>> output;

    void evaluate() const {
        PyErr_SetString(PyExc_ValueError, "native node Python failure");
        output.set(input.value());
    }
};

struct native_stop_exception_node {
    hg::In<hg::TS<hg::i64>> input;
    hg::State<int> state;

    void evaluate() const {}
    void stop() const noexcept {
        native_node_lifecycle[2] = 1;
        PyErr_SetString(PyExc_ValueError, "native stop Python failure");
    }
    void finalize() const noexcept { native_node_lifecycle[3] = 1; }
};

struct native_start_only_source_definition {
    native_start_only_source_definition()
        : signature_{hg::util::symbol{"native_start_only_source"}, {}, hg::TS<hg::i64>::type()} {}

    const hg::Signature &signature() const { return signature_; }

    static void start(hg::NodeInvocation<> invocation) {
        native_node_lifecycle[0] = hg::python::GilScope::is_held();
        invocation.output().visit([](hg::Out<hg::TS<hg::SCALAR>> *output) {
            const auto value = hg::i64{42};
            output->set_value(hg::Scalar<hg::i64>::from(value));
        }, ddv::noop);
    }

    hg::Signature signature_;
};

using PYOBJECT = hg::ScalarVariable<"PYOBJECT", hg::python::PythonObject>;

struct native_python_object_property_node {
    hg::In<hg::TS<PYOBJECT>> input;
    hg::Out<hg::TS<PYOBJECT>> output;

    void evaluate(hg::EvaluationContext *context) const {
        if (!hg::python::GilScope::is_held()) {
            throw std::logic_error{"native Python-object node evaluated without the GIL"};
        }

        auto &conversions = hg::python::scalar_conversions();
        const auto input_value = input.value_view();
        const auto object = conversions.to_python(hg::Scalar<>::from(input_value));
        auto result = nanobind::steal<nanobind::object>(PyObject_GetAttrString(object.ptr(), "native_result"));
        if (!result) {
            nanobind::raise_python_error();
        }

        const auto &runtime_type = static_cast<const hg::TimeSeriesValueRuntimeType &>(output.runtime_type());
        auto value = conversions.from_python(runtime_type.scalar_runtime_type().type(), result,
                                             context->runtime_graph().allocation());
        output.set_value(std::move(value));
    }
};

struct native_concrete_type_name_node {
    hg::In<hg::TS<hg::SCALAR>> input;
    hg::Out<hg::TS<hg::string>> output;

    void evaluate() const {
        auto gil = nanobind::gil_scoped_acquire{};
        const auto value = input.value_view();
        const auto &type = value.concrete_type();
        auto &conversions = hg::python::scalar_conversions();
        auto python_class = nanobind::object{};
        if (const auto *hierarchical_type = hg::type_cast<hg::HierarchicalScalarType>(&type)) {
            python_class = conversions.python_schema_class(
                static_cast<const hg::Schema &>(hierarchical_type->schema_type()));
        } else {
            python_class = conversions.python_object_class(type);
        }

        if (!python_class) {
            output.set(std::string_view{"Python class missing"});
            return;
        }

        auto class_name = nanobind::steal<nanobind::object>(PyObject_GetAttrString(python_class.ptr(), "__name__"));
        if (!class_name) {
            nanobind::raise_python_error();
        }

        auto name_size = Py_ssize_t{};
        const auto *name = PyUnicode_AsUTF8AndSize(class_name.ptr(), &name_size);
        if (name == nullptr) {
            nanobind::raise_python_error();
        }

        output.set(std::string_view{name, static_cast<std::size_t>(name_size)});
    }
};

hg::Operator &native_concrete_type_name_operator() {
    static auto operation =
        hg::operator_<auto(hg::TS<hg::SCALAR>) -> hg::string>{"native_concrete_type_name", {"value"}};
    static const auto &implementation = operation.overload(hg::python::node<native_concrete_type_name_node>());
    (void)implementation;
    return operation;
}

class ForwardIntegerGraphNode {
  public:
    using compiled_data_type = hg::CompiledNestedGraph;
    using state_type = hg::details::NestedGraphExecution;
    using Invocation = hg::NodeInvocation<compiled_data_type, state_type>;

    static constexpr bool uses_cycle_callbacks = true;
    static constexpr bool schedule_on_start = true;

    explicit ForwardIntegerGraphNode(const hg::details::NestedGraphPreparation &prepared)
        : wiring_{prepared.wiring}, signature_{[&] {
              if (prepared.signature.output == nullptr ||
                  !hg::TS<hg::i64>::type().accepts(prepared.signature.output->target_type())) {
                  throw hg::WiringError{"native_apply_graph requires an integer graph result"};
              }
              auto parameters = std::vector<hg::Parameter>{};
              const auto inherited_start = prepared.signature.parameters.size() -
                                           prepared.wiring.wiring->inherited_requirements().size();
              for (auto index = std::size_t{}; index < prepared.signature.parameters.size(); ++index) {
                  const auto &parameter = prepared.signature.parameters[index];
                  parameters.push_back({.name = parameter.name,
                                        .type = parameter.type,
                                        .activity = index >= inherited_start ? hg::passive : hg::active,
                                        .validity = hg::optional,
                                        .accepts_absent_scalar = parameter.accepts_absent_scalar,
                                        .dynamic_activity = parameter.type->is_time_series(),
                                        .valid_items = parameter.valid_items});
              }
              return hg::Signature{prepared.signature.name, std::move(parameters), hg::TS<hg::i64>::type()};
          }()}, identity_{hg::NodeTemplateIdentity::from_value(Identity{*prepared.structure})} {}

    const hg::Signature &signature() const noexcept { return signature_; }
    hg::NodeTemplateIdentity definition_identity() const { return identity_; }
    compiled_data_type compile(const hg::ResolvedSignature &, hg::allocator &memory) const {
        return wiring_.compile(memory);
    }

    static bool evaluate(Invocation invocation) {
        auto &execution = invocation.state();
        if (!execution.evaluate(invocation.compiled_data(), invocation)) {
            return false;
        }
        const auto result = execution.result(invocation.compiled_data(), invocation);
        auto output = invocation.output<hg::TS<hg::i64>>();
        if (!result || !result->valid()) {
            output.invalidate();
            return true;
        }
        if (result->modified() || !output.valid()) {
            output.copy(hg::In<hg::TS<hg::i64>>{*result});
        }
        return true;
    }

    static void cancel_evaluation(Invocation invocation) noexcept {
        invocation.state().cancel_evaluation(invocation.context());
    }
    static void stop(Invocation invocation) noexcept { invocation.state().stop(invocation.context()); }
    static void destroy_state(Invocation invocation) noexcept {
        invocation.state().destroy(invocation.compiled_data(), invocation.context());
    }

  private:
    struct Identity {
        hg::details::GraphWiringStructure graph;

        std::size_t hash() const { return graph.hash(); }
        bool cacheable() const { return graph.cacheable(); }
        bool operator==(const Identity &) const = default;
    };

    hg::details::NestedGraphWiring wiring_;
    hg::Signature signature_;
    hg::NodeTemplateIdentity identity_;
};

hg::Operator &native_apply_graph_operator() {
    using namespace hg::literals;

    static auto operation = hg::operator_<auto(hg::GRAPH_T, hg::TS<hg::i64>) -> hg::TS<hg::i64>>{
        "native_apply_graph", {"function", "value"}};
    static const auto &implementation = operation.overload(hg::graph(
        {"function"_n, "value"_n},
        [](hg::GRAPH_T function, hg::wp<hg::TS<hg::i64>> value) {
            const auto arguments = std::array<hg::WiringArgument, 1>{value};
            const auto prepared = function.graph_argument().prepare(arguments);
            const auto node_template = hg::NodeTemplate{hg::node(ForwardIntegerGraphNode{prepared})};
            auto &outer = hg::WiringContext::current().wiring();
            const auto call = outer.invoke_node(node_template, prepared.arguments);
            outer.register_nested_service_consumers(*prepared.wiring.wiring, call.identity);
            return hg::wp<hg::TS<hg::i64>>{*call.output};
        }));
    (void)implementation;
    return operation;
}

hg::Operator &native_gil_operator() {
    static auto operation = hg::operator_<auto(hg::TS<hg::i64>) -> hg::TS<hg::i64>>{"native_gil", {"value"}};
    static const auto &implementation = operation.overload(hg::python::node<native_gil_node>());
    (void)implementation;
    return operation;
}

hg::Operator &native_callable_gil_operator() {
    static auto operation =
        hg::operator_<auto(hg::TS<hg::i64>) -> hg::TS<hg::i64>>{"native_callable_gil", {"value"}};
    static const auto &implementation = operation.overload(hg::python::node([](hg::In<hg::TS<hg::i64>> input,
                                                                                hg::Out<hg::TS<hg::i64>> output) {
        output.set(input.value() + hg::python::GilScope::is_held());
    }));
    (void)implementation;
    return operation;
}

hg::Operator &native_python_exception_operator() {
    static auto operation =
        hg::operator_<auto(hg::TS<hg::i64>) -> hg::TS<hg::i64>>{"native_python_exception", {"value"}};
    static const auto &implementation = operation.overload(hg::python::node<native_python_exception_node>());
    (void)implementation;
    return operation;
}

hg::Operator &native_stop_exception_operator() {
    static auto operation = hg::operator_<void(hg::TS<hg::i64>)>{"native_stop_exception", {"value"}};
    static const auto &implementation = operation.overload(hg::python::node<native_stop_exception_node>());
    (void)implementation;
    return operation;
}

hg::Operator &native_pair_consumer_operator() {
    static auto operation = hg::operator_<auto(hg::TSB<NativePairSchema>) -> hg::TS<hg::i64>>{
        "native_pair_consumer", {"value"}};
    static const auto &implementation = operation.overload(hg::node([](hg::In<hg::TSB<NativePairSchema>> input) {
        return *input->value;
    }));
    (void)implementation;
    return operation;
}

hg::Operator &native_generic_tsb_consumer_operator() {
    static auto operation = hg::operator_<
        auto(hg::TSB<NativeGenericTsbSchemaFamily<hg::SCALAR>::template schema>) -> hg::TS<hg::i64>>{
        "native_generic_tsb_consumer", {"value"}};
    static const auto &implementation = operation.overload(
        hg::node([](hg::In<hg::TSB<NativeGenericTsbSchemaFamily<hg::SCALAR>::template schema>> input) {
            return *input->value;
        }));
    (void)implementation;
    return operation;
}

hg::Operator &native_start_only_source_operator() {
    static auto operation = hg::operator_<auto() -> hg::TS<hg::i64>>{"native_start_only_source"};
    static const auto &implementation = operation.overload(
        hg::python::node(native_start_only_source_definition{}));
    (void)implementation;
    return operation;
}

hg::Operator &native_continuous_timer_operator() {
    static auto operation = hg::operator_<auto(hg::TS<bool>) -> hg::TS<hg::i64>>{"native_continuous_timer",
                                                                                 {"repeat"}};
    static const auto &implementation = operation.overload(hg::node<native_continuous_timer_node>());
    (void)implementation;
    return operation;
}

hg::Operator &native_python_object_property_operator() {
    static auto operation = hg::operator_<auto(hg::TS_T) -> hg::TS_T>{"native_python_object_property", {"value"}};
    static const auto &implementation = operation.overload(hg::python::node<native_python_object_property_node>());
    (void)implementation;
    return operation;
}

struct list_source_definition {
    hg::Out<hg::TSL<hg::TS<hg::i64>, 2>> output;

    void start() const {
        output[0].set(10);
        output[1].set(20);
    }

    void evaluate() const {}
};

hg::Operator &discard_operator() {
    static auto operation = hg::operator_<void(hg::TS_T)>{"discard", {"value"}};
    static const auto &implementation = operation.overload(hg::node([](hg::In<hg::TS_T>) {}));
    (void)implementation;

    return operation;
}

hg::Operator &invalidate_on_zero_operator() {
    static auto operation = hg::operator_<auto(hg::TS_T) -> hg::TS_T>{"invalidate_on_zero", {"value"}};
    static const auto &implementation = operation.overload(hg::node([](hg::In<hg::TS<hg::i64>> input,
                                                                       hg::Out<hg::TS<hg::i64>> output) {
        if (input.value() == 0) {
            output.invalidate();
            return;
        }

        output.set(input.value());
    }));
    (void)implementation;

    return operation;
}

hg::Operator &optional_choice_operator() {
    static auto operation = hg::operator_<auto(hg::TS_T) -> hg::TS_T>{"optional_choice", {"value"}};
    static const auto &required = operation.overload(hg::node([](hg::In<hg::TS<hg::i64>> input,
                                                                 hg::Out<hg::TS<hg::i64>> output) {
        output.set(input.value() + 10);
    }));
    static const auto &optional = operation.overload(hg::node([](hg::In<hg::TS<hg::i64>, hg::optional> input,
                                                                 hg::Out<hg::TS<hg::i64>> output) {
        output.set((input.valid() ? input.value() : 0) + 20);
    }));
    (void)required;
    (void)optional;

    return operation;
}

template <typename T> bool python_collection_reuses_storage(nanobind::handle input) {
    auto memory = hg::allocator{};
    auto &conversions = hg::python::scalar_conversions();
    const auto &type = hg::cpp_scalar_type<T>();
    auto original = conversions.from_python(type, input, memory);
    auto normalized = conversions.to_python(original.view());
    auto round_trip = conversions.from_python(type, normalized, memory);
    const auto original_storage = original.runtime_type().shared_storage(hg::details::scalar_data(original));
    const auto round_trip_storage =
        round_trip.runtime_type().shared_storage(hg::details::scalar_data(round_trip));
    return original_storage.identity == round_trip_storage.identity;
}

template <typename T> bool python_collection_cache_preserves_copy_on_write(nanobind::handle input) {
    auto memory = hg::allocator{};
    auto &conversions = hg::python::scalar_conversions();
    auto value = conversions.from_python(hg::cpp_scalar_type<T>(), input, memory);
    (void)conversions.to_python(value.view());
    const auto storage = value.runtime_type().shared_storage(hg::details::scalar_data(value));
    return !storage.lifetime->is_unique();
}

} // namespace

NB_MODULE(_hg_test_extension, module) {
    register_test_scalar_family_inference();

    module.def("python_dataclass_schema_info",
               [](const hg::python::TypeDescriptor &descriptor) -> nanobind::object {
        const auto *scalar_type = hg::type_cast<hg::ScalarType>(&descriptor.type());
        if (scalar_type == nullptr) {
            throw std::invalid_argument{"a Python dataclass schema query requires a scalar type"};
        }

        auto type_map = hg::TypeMap{};
        const auto *schema = hg::python::scalar_conversions().python_dataclass_schema(*scalar_type, type_map);
        if (schema == nullptr) {
            return nanobind::none();
        }

        auto fields = nanobind::list{};
        for (const auto &field : schema->fields()) {
            fields.append(nanobind::make_tuple(std::string{field.name.text()}, field.optional));
        }
        const auto python_object_type = hg::python::scalar_conversions().python_object_class(*scalar_type);
        const auto uses_python_object_storage = python_object_type.ptr() != nullptr;
        const auto uses_hierarchical_storage =
            hg::type_cast<hg::HierarchicalScalarType>(scalar_type) != nullptr;
        return nanobind::make_tuple(uses_python_object_storage, uses_hierarchical_storage, fields);
    });
    module.def("materialize_python_schema", [](const hg::python::TypeDescriptor &schema_descriptor,
                                                const std::vector<hg::python::TypeDescriptor> &arguments) {
        const auto *schema = schema_descriptor.schema();
        const auto *identity = schema == nullptr
                                   ? nullptr
                                   : std::get_if<hg::TemplateSchemaIdentity>(&schema->identity());
        if (identity == nullptr || identity->arguments.size() != arguments.size()) {
            throw std::invalid_argument{"generic schema specialization arguments do not match the declaration"};
        }

        auto type_map = hg::TypeMap{};
        for (auto index = std::size_t{}; index < arguments.size(); ++index) {
            if (!identity->arguments[index]->match(arguments[index].type(), type_map)) {
                throw std::invalid_argument{"generic schema specialization argument is incompatible"};
            }
        }
        return hg::python::scalar_conversions().python_schema_class(schema->resolve(type_map));
    });
    module.def("compiled_wiring_paths", [](const hg::python::PythonGraphDefinition &definition) {
        auto wiring = hg::GraphWiring{};
        auto context = hg::WiringContext{wiring};
        auto scope = hg::python::PythonWiringScope{wiring};
        (void)static_cast<const hg::WiringTemplate &>(definition)(std::span<const hg::WiringArgument>{});
        wiring.finalize();

        auto compiled = hg::CompiledGraph{wiring};
        auto paths = std::vector<std::string>{};
        paths.reserve(compiled.node_count());
        for (auto index = std::size_t{}; index < compiled.node_count(); ++index) {
            paths.push_back(compiled.wiring_path(index).text());
        }
        return paths;
    });
    module.def("custom_labeled_source", [] {
        const auto point = custom_labeled_source();
        return nanobind::cast(hg::python::PythonWiringPoint{
            point, hg::python::PythonWiringScope::current()});
    });
    module.def("export_native_pair_schema", [](nanobind::handle python_type) {
        hg::python::export_schema(python_type, native_pair_time_series_schema(), &native_pair_scalar_schema());
    });
    module.def("export_native_enum", [](nanobind::handle python_type) {
        hg::python::export_enum(python_type, hg::details::enum_scalar_type<NativeDirection>());
    });
    module.def("export_native_tsb_schema", [](nanobind::handle python_type) {
        hg::python::export_schema(python_type, native_pair_time_series_schema());
    });
    module.def("export_duplicate_native_tsb_schema", [](nanobind::handle python_type) {
        hg::python::export_schema(python_type, native_duplicate_tsb_time_series_schema());
    });
    module.def("export_native_generic_tsb_schema", [](nanobind::handle python_type) {
        hg::python::export_schema(python_type, native_generic_tsb_time_series_schema());
    });
    module.def("export_native_optional_schema", [](nanobind::handle python_type) {
        hg::python::export_schema(python_type, native_optional_time_series_schema(), &native_optional_scalar_schema());
    });
    module.def("export_native_optional_tsb_schema", [](nanobind::handle python_type) {
        hg::python::export_schema(python_type, native_optional_time_series_schema());
    });
    module.def("export_conflicting_tsb_schema", [](nanobind::handle python_type) {
        hg::python::export_schema(python_type, conflicting_native_time_series_schema());
    });
    module.def("export_native_service", [](nanobind::handle python_service) {
        hg::python::export_service(python_service, native_python_service);
    });
    module.def("export_alternate_native_service", [](nanobind::handle python_service) {
        hg::python::export_service(python_service, alternate_native_python_service);
    });
    module.def("export_native_generic_service", [](nanobind::handle python_service) {
        hg::python::export_service(python_service, native_generic_python_service);
    });
    module.def("export_native_generic_tsb_service", [](nanobind::handle python_service) {
        hg::python::export_service(python_service, native_generic_tsb_python_service);
    });
    hg::python::export_operator(module, "const_", hg::operators::const_);
    hg::python::export_operator(module, "discard", discard_operator());
    hg::python::export_operator(module, "invalidate_on_zero", invalidate_on_zero_operator());
    hg::python::export_operator(module, "optional_choice", optional_choice_operator());
    hg::python::export_operator(module, "native_gil", native_gil_operator());
    hg::python::export_operator(module, "native_callable_gil", native_callable_gil_operator());
    hg::python::export_operator(module, "native_python_exception", native_python_exception_operator());
    hg::python::export_operator(module, "native_stop_exception", native_stop_exception_operator());
    hg::python::export_operator(module, "native_pair_consumer", native_pair_consumer_operator());
    hg::python::export_operator(module, "native_generic_tsb_consumer", native_generic_tsb_consumer_operator());
    hg::python::export_operator(module, "native_start_only_source", native_start_only_source_operator());
    hg::python::export_operator(module, "native_continuous_timer", native_continuous_timer_operator());
    hg::python::export_operator(module, "native_python_object_property", native_python_object_property_operator());
    hg::python::export_operator(module, "native_concrete_type_name", native_concrete_type_name_operator());
    hg::python::export_operator(module, "test_scalar_family_name", test_scalar_family_name_operator());
    hg::python::export_operator(module, "test_scalar_family_list_size", test_scalar_family_list_size_operator());
    hg::python::export_operator(module, "native_apply_graph", native_apply_graph_operator());
    hg::python::register_wiring_method(hg::TS<hg::SCALAR>::type(), "plus", hg::operators::add);
    hg::python::register_wiring_method(hg::TS<hg::i64>::type(), "plus", hg::operators::add);
    hg::python::register_wiring_method(hg::TS<hg::SCALAR>::type(), "plus", hg::operators::add);
    hg::python::register_wiring_method(hg::TS<hg::SCALAR>::type(), "type_name", hg::operators::add);
    module.def("register_conflicting_wiring_method", [] {
        hg::python::register_wiring_method(hg::TS<hg::i64>::type(), "plus", hg::operators::sub);
    });
    module.def("native_node_lifecycle", [] {
        return nanobind::make_tuple(native_node_lifecycle[0].load(), native_node_lifecycle[1].load(),
                                    native_node_lifecycle[2].load(), native_node_lifecycle[3].load());
    });
    module.def("reset_native_node_lifecycle", [] {
        for (auto &value : native_node_lifecycle) {
            value = 0;
        }
    });
    module.def("native_interruption_lifecycle", [] {
        return nanobind::make_tuple(native_interruption_lifecycle[0].load(),
                                    native_interruption_lifecycle[1].load());
    });
    module.def("reset_native_interruption_lifecycle", [] {
        for (auto &value : native_interruption_lifecycle) {
            value = 0;
        }
    });

    module.def("make_list", [] {
        static const auto source = hg::node<list_source_definition>();
        const auto point = source();
        return nanobind::cast(hg::python::PythonWiringPoint{point, hg::python::PythonWiringScope::current()});
    });
    module.def("register_double_type", [](nanobind::handle python_type) {
        return hg::python::scalar_conversions().add_python_type(python_type, hg::double_type());
    });
    module.def("register_python_type_alias", [](nanobind::handle python_type, nanobind::handle target_type) {
        auto &conversions = hg::python::scalar_conversions();
        return conversions.add_python_type(python_type, conversions.type_from_python(target_type));
    });
    module.def("can_convert_python_type", [](nanobind::handle python_type) {
        auto &conversions = hg::python::scalar_conversions();
        return conversions.can_from_python(conversions.type_from_python(python_type));
    });
    module.def("python_type_supports_value_covariance", [](nanobind::handle python_type) {
        return hg::python::scalar_conversions().type_from_python(python_type).supports_value_covariance();
    });
    module.def("native_symbol", [](const std::string &text) {
        return hg::python::scalar_conversions().symbol_to_python(hg::symbol{text});
    });
    module.def("native_null_symbol", [] { return hg::python::scalar_conversions().symbol_to_python(hg::symbol{}); });
    module.def("python_list_reuses_storage", [](nanobind::handle value) {
        return python_collection_reuses_storage<hg::List<hg::i64>>(value);
    });
    module.def("python_set_reuses_storage", [](nanobind::handle value) {
        return python_collection_reuses_storage<hg::Set<hg::i64>>(value);
    });
    module.def("python_tuple_reuses_storage", [](nanobind::handle value) {
        return python_collection_reuses_storage<hg::Tuple<hg::i64, hg::i64>>(value);
    });
    module.def("copy_release_python_scalar_without_gil", [](nanobind::handle value) {
        auto memory = hg::allocator{};
        auto original = std::optional<hg::ScalarValue<>>{};
        original.emplace(hg::python::scalar_conversions().from_python(value, memory));
        {
            auto release_gil = nanobind::gil_scoped_release{};
            {
                auto copy = hg::ScalarValue<>{original->view()};
                original.reset();
            }
        }
        hg::python::Object::drain_deferred_releases();
        return true;
    });
    module.def("python_dict_reuses_storage", [](nanobind::handle value) {
        return python_collection_reuses_storage<hg::Dict<hg::i64, hg::i64>>(value);
    });
    module.def("python_list_cache_preserves_copy_on_write", [](nanobind::handle value) {
        return python_collection_cache_preserves_copy_on_write<hg::List<hg::i64>>(value);
    });
    module.def("release_cached_python_scalar", [](nanobind::handle factory, nanobind::handle checkpoint) {
        auto value = nanobind::steal<nanobind::object>(PyObject_CallNoArgs(factory.ptr()));
        if (!value) {
            nanobind::raise_python_error();
        }

        auto memory = hg::allocator{};
        auto &conversions = hg::python::scalar_conversions();
        auto native = std::optional<hg::ScalarValue<>>{};
        native.emplace(conversions.from_python(value, memory));
        value = {};

        auto checkpoint_result = nanobind::steal<nanobind::object>(PyObject_CallNoArgs(checkpoint.ptr()));
        if (!checkpoint_result) {
            nanobind::raise_python_error();
        }

        native.reset();
    });
    module.def("race_python_string_cache_release", [](nanobind::handle value) {
        auto memory = hg::allocator{};
        auto &conversions = hg::python::scalar_conversions();
        const auto &type = hg::cpp_scalar_type<hg::string>();
        const auto references = Py_REFCNT(value.ptr());
        auto cache_consistent = true;
        for (auto iteration = 0; iteration != 128; ++iteration) {
            auto original = std::optional<hg::ScalarValue<>>{};
            original.emplace(conversions.from_python(type, value, memory));
            auto worker_value = std::optional<hg::ScalarValue<>>{};
            worker_value.emplace(original->view());
            original.reset();

            auto gate = std::barrier{2};
            auto worker = std::thread([native = std::move(worker_value), &gate]() mutable {
                gate.arrive_and_wait();
                native.reset();
            });
            auto join_worker = [&worker]() noexcept {
                if (worker.joinable()) {
                    auto release_gil = nanobind::gil_scoped_release{};
                    worker.join();
                }
            };
            auto join_on_exit = hg::util::scope_exit{join_worker};
            gate.arrive_and_wait();

            auto concurrent = std::optional<hg::ScalarValue<>>{};
            concurrent.emplace(conversions.from_python(type, value, memory));
            join_worker();
            join_on_exit.release();
            auto repeated = conversions.from_python(type, value, memory);
            const auto concurrent_storage =
                concurrent->runtime_type().shared_storage(hg::details::scalar_data(*concurrent));
            const auto repeated_storage = repeated.runtime_type().shared_storage(hg::details::scalar_data(repeated));
            cache_consistent &= concurrent_storage.identity == repeated_storage.identity;
        }

        hg::python::Object::drain_deferred_releases();
        return cache_consistent && Py_REFCNT(value.ptr()) == references;
    });
    module.def("copy_release_python_dict_without_gil", [](nanobind::handle value) {
        auto memory = hg::allocator{};
        const auto &type = hg::cpp_scalar_type<hg::Dict<hg::i64, hg::i64>>();
        auto &conversions = hg::python::scalar_conversions();
        auto original = std::optional<hg::ScalarValue<>>{};
        original.emplace(conversions.from_python(type, value, memory));
        auto materialized = conversions.to_python(original->view());
        const auto references_before_release = Py_REFCNT(materialized.ptr());
        {
            auto release_gil = nanobind::gil_scoped_release{};
            {
                auto copy = hg::ScalarValue<>{original->view()};
                original.reset();
            }
        }
        hg::python::Object::drain_deferred_releases();
        return Py_REFCNT(materialized.ptr()) == references_before_release - 1;
    });
    module.def("normalize_nested_dict_snapshot", [](nanobind::handle value) {
        auto memory = hg::allocator{};
        const auto &type = hg::cpp_scalar_type<hg::Dict<hg::i64, hg::List<hg::i64>>>();
        auto &conversions = hg::python::scalar_conversions();
        auto converted = conversions.from_python(type, value, memory);
        return conversions.to_python(converted.view());
    });
    module.def("scalar_identity_cache_conversions", [](const hg::python::TypeDescriptor &descriptor,
                                                       nanobind::handle value) {
        const auto *type = hg::type_cast<hg::ScalarType>(&descriptor.type());
        if (type == nullptr) {
            throw nanobind::type_error("scalar conversion requires a scalar descriptor");
        }
        auto memory = hg::allocator{};
        const auto &conversions = hg::python::scalar_conversions();
        auto original = conversions.from_python(*type, value, memory);
        auto cached = conversions.to_python(original.view());
        auto repeated = conversions.to_python(original.view());
        const auto uncached = conversions.with_identity_cache(false).with_context({});
        auto first = uncached.to_python(original.view());
        auto second = uncached.to_python(original.view());
        auto independent = uncached.from_python(*type, cached, memory);
        auto normalized = conversions.to_python(independent.view());
        return nanobind::make_tuple(cached, repeated, first, second, normalized);
    });
    module.def("with_cached_python_scalar", [](const hg::python::TypeDescriptor &descriptor,
                                               nanobind::handle value, nanobind::callable callback) {
        const auto *type = hg::type_cast<hg::ScalarType>(&descriptor.type());
        if (type == nullptr) {
            throw nanobind::type_error("scalar conversion requires a scalar descriptor");
        }
        auto memory = hg::allocator{};
        const auto &conversions = hg::python::scalar_conversions();
        auto original = conversions.from_python(*type, value, memory);
        callback(conversions.to_python(original.view()));
    });
    module.def("read_python_schema_fields", [](nanobind::handle value) {
        auto &conversions = hg::python::scalar_conversions();
        auto memory = hg::allocator{};
        auto converted = conversions.from_python(value, memory);
        auto converted_view = converted.view();
        auto bundle = hg::Scalar<hg::HIERARCHICAL>::from(converted_view);
        auto fields = nanobind::dict{};
        for (auto index = std::size_t{}; index < bundle.field_count(); ++index) {
            const auto field_name = bundle.field_name(index);
            auto key = nanobind::steal<nanobind::object>(
                PyUnicode_FromStringAndSize(field_name.data(), static_cast<Py_ssize_t>(field_name.size())));
            if (!key) {
                nanobind::raise_python_error();
            }
            if (!bundle.present(index)) {
                fields[key] = nanobind::none();
                continue;
            }
            const auto field = bundle[index];
            const auto scalar_field = hg::Scalar<>::from(field);
            fields[key] = conversions.to_python(scalar_field);
        }
        return fields;
    });
    module.def("test_scalar_family_tuple_from_python", [](nanobind::handle value) {
        auto memory = hg::allocator{};
        auto converted = hg::python::scalar_conversions().from_python(test_scalar_family_unresolved_type(), value,
                                                                       memory);
        return hg::python::scalar_conversions().to_python(converted.view());
    });
    module.def("scalar_conversion_context_rejections", [] {
        const auto rejects = [](hg::python::PythonScalarOperations operations) {
            auto context = hg::python::PythonScalarConversionContext{};
            try {
                context.add<TestScalarFamilyType>(operations);
            } catch (const std::invalid_argument &) {
                return true;
            }
            return false;
        };
        const auto from_python_rejected = rejects({.from_python = &test_scalar_family_from_python});
        const auto input_recognition_rejected = rejects({
            .accepts_python_value = [](const hg::ScalarType &, nanobind::handle) { return true; },
        });
        return nanobind::make_tuple(from_python_rejected, input_recognition_rejected);
    });
    module.def("test_scalar_family_type_inference_calls", [] {
        return test_scalar_family_type_inference_calls.exchange(0);
    });
    module.def("python_sequence_source_info", [](nanobind::handle value) -> nanobind::object {
        auto &conversions = hg::python::scalar_conversions();
        const auto &source_type = conversions.concrete_source_type(value);
        const auto *source = hg::python::python_collection_source(source_type);
        if (source == nullptr) {
            return nanobind::none();
        }

        auto homogeneous = false;
        auto item_count = std::size_t{};
        auto item_type = static_cast<const hg::ScalarType *>(nullptr);
        source->visit(
            [&](const hg::python::PythonSequenceSource *sequence) {
                item_count = sequence->items.size();
                if (!sequence->items.empty()) {
                    item_type = sequence->items.front();
                }
            },
            [&](const hg::python::PythonHomogeneousSequenceSource *sequence) {
                homogeneous = true;
                item_count = 1;
                item_type = sequence->item_type;
            },
            ddv::noop);
        if (item_type == nullptr) {
            return nanobind::none();
        }
        return nanobind::make_tuple(hg::python::TypeDescriptor{source_type}, homogeneous, item_count,
                                    hg::python::TypeDescriptor{*item_type});
    });
    module.def("scalar_family_conversions", [] {
        auto conversions = hg::python::PythonScalarConversions{};
        const auto &integer_type = test_scalar_family_integer_type();
        const auto &floating_type = test_scalar_family_floating_type();
        const auto operations = hg::python::PythonScalarOperations{
            .from_python = &test_scalar_family_from_python,
            .to_python = &test_scalar_family_to_python,
            .to_python_view = &test_scalar_family_to_python_view,
        };
        const auto registered = conversions.add<TestScalarFamilyType>(operations);
        const auto duplicate_registered = conversions.add<TestScalarFamilyType>(operations);
        const auto from_python_handler_matches_class =
            conversions.from_python_handler(integer_type) == &test_scalar_family_from_python;
        const auto family_can_convert_integer = conversions.can_from_python(integer_type);
        const auto family_can_convert_floating = conversions.can_from_python(floating_type);

        auto memory = hg::allocator{};
        auto owned_integer = std::optional<hg::ScalarValue<>>{};
        {
            const auto source = nanobind::int_{7};
            auto value = conversions.from_python(integer_type, source, memory);
            owned_integer.emplace(value.view());
        }
        auto boxed_integer_source = nanobind::int_{8};
        auto boxed_integer = conversions.from_python(integer_type, boxed_integer_source, memory);
        auto floating_source = nanobind::float_{2.5};
        auto floating_value = conversions.from_python(floating_type, floating_source, memory);
        const auto integer_python = conversions.to_python(owned_integer->view());
        const auto boxed_integer_python = conversions.to_python(boxed_integer.view());
        const auto floating_python = conversions.to_python(floating_value.view());
        const auto expected_types_preserved = &owned_integer->type() == &integer_type &&
                                              &boxed_integer.type() == &integer_type &&
                                              &floating_value.type() == &floating_type;
        const auto runtime_sizes_differ = owned_integer->runtime_type().size() != boxed_integer.runtime_type().size();
        const auto &unresolved_type = test_scalar_family_unresolved_type();
        auto unresolved_source = nanobind::int_{5};
        auto unresolved_value = conversions.from_python(unresolved_type, unresolved_source, memory);
        const auto unresolved_expected_reached_family = &unresolved_value.type() == &integer_type &&
                                                        &unresolved_value.type() != &unresolved_type;
        const auto unresolved_handler = conversions.from_python_handler(unresolved_type);
        if (unresolved_handler == nullptr) {
            throw std::logic_error{"a registered descriptor class has no cached Python-to-scalar handler"};
        }
        auto cached_unresolved_value =
            unresolved_handler(unresolved_type, unresolved_source, memory, conversions);
        const auto cached_unresolved_expected_reached_family = &cached_unresolved_value.type() == &integer_type;

        auto lifetime = std::make_shared<hg::python::CallbackLifetime>();
        auto borrowed_view = nanobind::object{};
        auto generation = std::uint64_t{};
        {
            const auto callback = hg::python::CallbackScope{*lifetime};
            generation = callback.generation();
            borrowed_view = conversions.to_python_view(floating_value.view(), lifetime, generation);
        }

        const auto &nested_type = hg::list_scalar_type(floating_type);
        const auto nested_source = nanobind::make_tuple(3.5, 4.5);
        auto nested = conversions.from_python(nested_type, nested_source, memory);
        const auto nested_python = conversions.to_python(nested.view());

        const auto tuple_item_types = std::array<const hg::ScalarType *, 2>{&floating_type, &hg::int64_type()};
        const auto &tuple_type = hg::tuple_scalar_type(tuple_item_types);
        const auto tuple_source = nanobind::make_tuple(6.5, 7);
        auto tuple = conversions.from_python(tuple_type, tuple_source, memory);
        const auto tuple_python = conversions.to_python(tuple.view());

        const auto &dictionary_type = hg::dict_scalar_type(integer_type, hg::double_type());
        auto dictionary_source = nanobind::dict{};
        dictionary_source[nanobind::int_{8}] = nanobind::float_{2.75};
        auto dictionary_value = conversions.from_python(dictionary_type, dictionary_source, memory);
        auto dictionary_lifetime = std::make_shared<hg::python::CallbackLifetime>();
        auto dictionary_value_from_view = nanobind::object{};
        {
            const auto callback = hg::python::CallbackScope{*dictionary_lifetime};
            auto dictionary_view = conversions.to_python_view(dictionary_value.view(), dictionary_lifetime,
                                                               callback.generation());
            auto key = nanobind::int_{8};
            dictionary_value_from_view = nanobind::steal<nanobind::object>(PyObject_GetItem(dictionary_view.ptr(),
                                                                                             key.ptr()));
            if (!dictionary_value_from_view) {
                nanobind::raise_python_error();
            }
        }

        auto copy_conversions = hg::python::PythonScalarConversions{};
        const auto copy_operations = hg::python::PythonScalarOperations{
            .to_python = &test_scalar_family_to_python,
        };
        const auto copy_family_added = copy_conversions.add<TestScalarFamilyType>(copy_operations);
        const auto view_without_callback = copy_conversions.to_python_view(floating_value.view(), lifetime, generation);

        auto result = nanobind::dict{};
        result["registered"] = registered;
        result["duplicate_rejected"] = !duplicate_registered;
        result["from_python_handler_matches_class"] = from_python_handler_matches_class;
        result["family_can_convert_integer"] = family_can_convert_integer;
        result["family_can_convert_floating"] = family_can_convert_floating;
        result["expected_types_preserved"] = expected_types_preserved;
        result["runtime_sizes_differ"] = runtime_sizes_differ;
        result["integer_python"] = integer_python;
        result["boxed_integer_python"] = boxed_integer_python;
        result["floating_python"] = floating_python;
        result["unresolved_expected_reached_family"] = unresolved_expected_reached_family;
        result["cached_unresolved_expected_reached_family"] = cached_unresolved_expected_reached_family;
        result["borrowed_view"] = borrowed_view;
        result["borrowed_lifetime_active_after"] = lifetime->active(generation);
        result["copy_family_added"] = copy_family_added;
        result["view_without_callback"] = view_without_callback;
        result["nested_python"] = nested_python;
        result["tuple_python"] = tuple_python;
        result["dictionary_view_key_lookup"] = dictionary_value_from_view;
        return result;
    });
    module.def("evaluation_time_microseconds", [](hg::EvaluationTime value) {
        return value.time_since_epoch().count();
    });
    module.def("evaluation_time_from_microseconds", [](std::int64_t value) {
        return hg::EvaluationTime{std::chrono::microseconds{value}};
    });
    module.def("convert_timedelta", [](nanobind::handle value) {
        auto memory = hg::allocator{};
        auto &conversions = hg::python::scalar_conversions();
        const auto converted = conversions.from_python(hg::timedelta_type(), value, memory);
        const auto view = converted.view();
        return conversions.to_python(hg::Scalar<>::from(view));
    });
    module.def("bytes_conversion_addresses", [](nanobind::handle value) {
        auto memory = hg::allocator{};
        auto &conversions = hg::python::scalar_conversions();

        Py_buffer input_buffer{};
        if (PyObject_GetBuffer(value.ptr(), &input_buffer, PyBUF_CONTIG_RO) < 0) {
            nanobind::raise_python_error();
        }
        auto release_input = hg::util::scope_exit{[&]() noexcept { PyBuffer_Release(&input_buffer); }};

        const auto converted = conversions.from_python(hg::bytes_type(), value, memory);
        const auto native = hg::unchecked_scalar_cast<hg::bytes>(converted).value();
        const auto input_shares = input_buffer.buf == native.data() &&
                                  static_cast<std::size_t>(input_buffer.len) == native.size();

        auto exported = conversions.to_python(converted.view());
        Py_buffer output_buffer{};
        if (PyObject_GetBuffer(exported.ptr(), &output_buffer, PyBUF_CONTIG_RO) < 0) {
            nanobind::raise_python_error();
        }
        auto release_output = hg::util::scope_exit{[&]() noexcept { PyBuffer_Release(&output_buffer); }};
        const auto export_shares = output_buffer.buf == native.data() &&
                                   static_cast<std::size_t>(output_buffer.len) == native.size();

        const auto round_trip = conversions.from_python(hg::bytes_type(), exported, memory);
        const auto round_trip_native = hg::unchecked_scalar_cast<hg::bytes>(round_trip).value();
        const auto import_shares = round_trip_native.data() == native.data() &&
                                   round_trip_native.size() == native.size();
        return nanobind::make_tuple(input_shares, export_shares, import_shares);
    });
    module.def("round_trip_bytes", [](nanobind::handle value) {
        auto memory = hg::allocator{};
        auto &conversions = hg::python::scalar_conversions();
        const auto converted = conversions.from_python(hg::bytes_type(), value, memory);
        return conversions.to_python(converted.view());
    });
    module.def("native_buffer_chain", [] {
        constexpr auto payload = std::string_view{"native chained buffer payload"};
        auto value = hg::buffer::chain(8);
        auto writer = hg::util::buffer_writer{value};
        writer.write_bytes(std::span<const std::byte>{reinterpret_cast<const std::byte *>(payload.data()),
                                                      payload.size()});
        writer.commit();
        const auto scalar = hg::ScalarValue<hg::buffer>{std::move(value)};
        return hg::python::scalar_conversions().to_python(hg::Scalar<>::from(scalar));
    });
    module.def("scalar_conversions_address",
               [] { return reinterpret_cast<std::uintptr_t>(&hg::python::scalar_conversions()); });
    module.def("decode_invalid_string", [] {
        const auto invalid_utf8 = std::string_view{"\xFF", 1};
        const auto value = hg::ScalarValue<hg::string>{invalid_utf8};
        return hg::python::scalar_conversions().to_python(hg::Scalar<>::from(value));
    });
}
