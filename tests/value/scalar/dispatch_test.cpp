#include "test_scalar_provider.hpp"
#include "../../utils/counting_memory_resource.hpp"

#include <hg/scalar/dispatch.hpp>
#include <hg/scalar/value.hpp>
#include <hg/type/type_registry.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <vector>

using namespace hg;

namespace {

class RecordingVisitor {
  public:
    struct Handler {
        std::function<void(RecordingVisitor &, Scalar<>)> visit;
    };

    template <typename ScalarType, typename Function> void add_type_handler(Function handler) {
        const auto added = handlers_.add(cpp_scalar_type<ScalarType>(), typed_handler<ScalarType>(std::move(handler)));
        if (!added) {
            throw std::logic_error{"duplicate test handler"};
        }
    }

    template <typename ScalarType, typename Function> void add_runtime_handler(Function handler) {
        const auto added =
            handlers_.add(cpp_scalar_runtime_type<ScalarType>(), typed_handler<ScalarType>(std::move(handler)));
        if (!added) {
            throw std::logic_error{"duplicate test handler"};
        }
    }

    void visit(Scalar<> value) {
        value.visit(
            [&](const Scalar<List<SCALAR>> *list) {
                ++structural_collections_;
                for (auto index = std::size_t{}; index < list->size(); ++index) {
                    const auto item = (*list)[index];
                    visit(Scalar<>::from(item));
                }
            },
            [&](const Scalar<Set<SCALAR>> *) { ++structural_collections_; },
            [&](const Scalar<Dict<SCALAR, SCALAR>> *) { ++structural_collections_; },
            [&](const Scalar<i64> *scalar) { record(scalar->value()); },
            [&](const Scalar<> *scalar) {
                ++extension_lookups_;
                const auto *handler = handlers_.find(scalar->runtime_type());
                if (handler == nullptr) {
                    throw std::logic_error{"test scalar has no handler"};
                }
                handler->visit(*this, *scalar);
            },
            ddv::noop);
    }

    void record(int value) { values_.push_back(value); }

    const std::vector<int> &values() const noexcept { return values_; }
    std::size_t structural_collections() const noexcept { return structural_collections_; }
    std::size_t extension_lookups() const noexcept { return extension_lookups_; }

  private:
    template <typename ScalarType, typename Function> static Handler typed_handler(Function handler) {
        return {[handler = std::move(handler)](RecordingVisitor &visitor, Scalar<> value) {
            std::invoke(handler, visitor, scalar_cast<ScalarType>(value));
        }};
    }

    ScalarDispatch<Handler> handlers_;
    std::vector<int> values_;
    std::size_t structural_collections_{};
    std::size_t extension_lookups_{};
};

void visit_external_type(RecordingVisitor &visitor, Scalar<test_scalar_provider::value> value) {
    visitor.record(-1);
    const auto nested = ScalarValue{static_cast<i64>(value.value().get())};
    const auto nested_view = nested.view();
    visitor.visit(Scalar<>::from(nested_view));
}

void visit_external_runtime(RecordingVisitor &visitor, Scalar<test_scalar_provider::value> value) {
    visitor.record(-2);
    visitor.record(value.value().get());
}

void reject_structural_collection(RecordingVisitor &, Scalar<List<test_scalar_provider::value>>) {
    throw std::logic_error{"a structural collection reached extension dispatch"};
}

} // namespace

TEST_CASE("scalar dispatch prefers an exact runtime type handler",
          "[feature:visitor][scalar:generic][declaration:runtime]") {
    auto visitor = RecordingVisitor{};
    visitor.add_type_handler<test_scalar_provider::value>(visit_external_type);
    visitor.add_runtime_handler<test_scalar_provider::value>(visit_external_runtime);
    const auto value = ScalarValue<test_scalar_provider::value>{test_scalar_provider::value{42}};

    const auto view = value.view();
    visitor.visit(Scalar<>::from(view));

    CHECK(visitor.values() == std::vector<int>{-2, 42});
}

TEST_CASE("an external scalar provider exports stable type identities", "[feature:type-system][declaration:concrete]") {
    CHECK(&cpp_scalar_type<test_scalar_provider::value>() == &test_scalar_provider::semantic_type_from_provider());
    CHECK(&cpp_scalar_runtime_type<test_scalar_provider::value>() ==
          &test_scalar_provider::runtime_type_from_provider());
}

TEST_CASE("an operation adapter delivers the concrete scalar view to an extension handler",
          "[feature:visitor][scalar:generic][declaration:runtime]") {
    auto visitor = RecordingVisitor{};
    visitor.add_type_handler<test_scalar_provider::value>(
        [](RecordingVisitor &target, Scalar<test_scalar_provider::value> value) {
            target.record(value.value().get());
        });
    const auto value = ScalarValue<test_scalar_provider::value>{test_scalar_provider::value{42}};

    visitor.visit(Scalar<>::from(value));

    CHECK(visitor.values() == std::vector<int>{42});
}

TEST_CASE("a recursive scalar visitor dispatches extension values from a structural list",
          "[feature:visitor][feature:scalar-collection][scalar:list][declaration:runtime]") {
    auto visitor = RecordingVisitor{};
    visitor.add_type_handler<test_scalar_provider::value>(visit_external_type);
    visitor.add_type_handler<List<test_scalar_provider::value>>(reject_structural_collection);
    const auto value =
        ScalarValue<List<test_scalar_provider::value>>{std::vector<test_scalar_provider::value>{{1}, {2}}};

    const auto view = value.view();
    visitor.visit(Scalar<>::from(view));

    CHECK(visitor.values() == std::vector<int>{-1, 1, -1, 2});
    CHECK(visitor.structural_collections() == 1);
    CHECK(visitor.extension_lookups() == 2);
}

TEST_CASE("scalar dispatch matches the exact descriptor class across schemas",
          "[feature:type-system][scalar:hierarchical][schema:named][declaration:runtime]") {
    auto dispatch = ScalarDispatch<int>{};
    const auto &base = cpp_scalar_type<test_scalar_provider::bundle_provider_base_type>();
    const auto &derived = cpp_scalar_type<test_scalar_provider::bundle_provider_derived_type>();
    REQUIRE(&base != &derived);
    REQUIRE(typeid(base) == typeid(derived));

    REQUIRE(dispatch.add<HierarchicalScalarType>(1));
    CHECK(dispatch.find(base) == nullptr);
    CHECK(dispatch.find(derived) == nullptr);

    REQUIRE(dispatch.add<ResolvedHierarchicalScalarType>(2));
    CHECK_FALSE(dispatch.add<ResolvedHierarchicalScalarType>(3));
    const auto *class_operations = dispatch.find(base);
    REQUIRE(class_operations != nullptr);
    CHECK(*class_operations == 2);
    CHECK(dispatch.find(derived) == class_operations);
    const auto &runtime = cpp_scalar_runtime_type<test_scalar_provider::bundle_provider_base_type>();
    CHECK(dispatch.find(runtime) == class_operations);
    CHECK(dispatch.find_exact(base) == nullptr);

    REQUIRE(dispatch.add(base, 4));
    CHECK_FALSE(dispatch.add(base, 5));
    CHECK(*dispatch.find(base) == 4);
    CHECK(dispatch.find(derived) == class_operations);
}

namespace {

class DispatchScalarType : public ScalarType {
  public:
    bool is_resolved() const noexcept override { return true; }
    const Type &resolve(const TypeMap &) const override { return *this; }
};

struct DispatchOperations {
    int (*read)(){};
    int (*write)(){};
    int (*copy)(){};
    int (*destroy)(){};
    int (*unsupported)(){};

    bool has_write() const noexcept { return write != nullptr; }
};

} // namespace

TEST_CASE("scalar dispatch selects each action through all descriptor fallbacks",
          "[feature:type-system][scalar:generic][declaration:runtime]") {
    using Runtime = details::CppScalarRuntimeTypeBase<i64, ScalarRuntimeType>;
    const auto &type = TypeRegistry::instance().register_owned(std::make_unique<DispatchScalarType>());
    const auto &other_type = TypeRegistry::instance().register_owned(std::make_unique<DispatchScalarType>());
    const auto runtime = Runtime{type};
    const auto other_runtime = Runtime{other_type};
    const auto other_layout = details::CppScalarRuntimeTypeBase<int, ScalarRuntimeType>{type};
    auto dispatch = ScalarDispatch<DispatchOperations>{};
    const auto semantic_action = +[] { return 1; };
    const auto exact_semantic_action = +[] { return 2; };
    const auto runtime_action = +[] { return 3; };
    const auto exact_runtime_action = +[] { return 4; };
    CHECK(dispatch.find(runtime) == nullptr);
    CHECK(dispatch.find(type, &DispatchOperations::read) == nullptr);

    REQUIRE(dispatch.add<DispatchScalarType>(DispatchOperations{
        .read = semantic_action, .write = semantic_action, .copy = semantic_action, .destroy = semantic_action}));
    const auto *semantic_class = dispatch.find(type);
    REQUIRE(semantic_class != nullptr);
    CHECK(dispatch.find(runtime) == semantic_class);
    CHECK(dispatch.find(other_type) == semantic_class);

    REQUIRE(dispatch.add(type, DispatchOperations{
        .read = exact_semantic_action, .write = exact_semantic_action, .copy = exact_semantic_action}));
    const auto *semantic_instance = dispatch.find_exact(type);
    CHECK(dispatch.find(runtime) == semantic_instance);

    REQUIRE(dispatch.add<Runtime>(DispatchOperations{.read = runtime_action, .write = runtime_action}));
    CHECK_FALSE(dispatch.add<Runtime>(DispatchOperations{}));
    const auto *runtime_class = dispatch.find(runtime);
    REQUIRE(runtime_class != nullptr);
    CHECK(runtime_class != semantic_instance);
    CHECK(dispatch.find(other_runtime) == runtime_class);
    CHECK(dispatch.find_exact(other_runtime) == nullptr);

    REQUIRE(dispatch.add(runtime, DispatchOperations{.read = exact_runtime_action}));
    CHECK_FALSE(dispatch.add(runtime, DispatchOperations{}));
    const auto *runtime_instance = dispatch.find_exact(runtime);
    REQUIRE(runtime_instance != nullptr);
    CHECK(dispatch.find(runtime) == runtime_instance);
    CHECK(dispatch.find(runtime, &DispatchOperations::read) == runtime_instance);
    CHECK(dispatch.find(runtime, &DispatchOperations::write) == runtime_class);
    CHECK(dispatch.find(runtime, &DispatchOperations::copy) == semantic_instance);
    CHECK(dispatch.find(runtime, &DispatchOperations::destroy) == semantic_class);
    CHECK(dispatch.find(runtime, &DispatchOperations::unsupported) == nullptr);
    CHECK(dispatch.find(runtime, &DispatchOperations::has_write) == runtime_class);
    CHECK(dispatch.find(other_layout, &DispatchOperations::read) == semantic_instance);
    CHECK(dispatch.find(other_layout, &DispatchOperations::destroy) == semantic_class);
    CHECK(dispatch.find(type, &DispatchOperations::read) == semantic_instance);
    CHECK(dispatch.find(type, &DispatchOperations::destroy) == semantic_class);
    CHECK(dispatch.find(type, &DispatchOperations::has_write) == semantic_instance);
    CHECK(dispatch.find(type, &DispatchOperations::unsupported) == nullptr);
    CHECK(dispatch.find_exact(type) == semantic_instance);
    CHECK(runtime_instance->read() == 4);
    CHECK(runtime_class->write() == 3);
    CHECK(semantic_instance->copy() == 2);
    CHECK(semantic_class->destroy() == 1);
}

namespace {

template <std::size_t Index> class AdditionalDispatchScalarType : public DispatchScalarType {};

} // namespace

TEST_CASE("scalar dispatch records stay stable through growth and release their allocator storage",
          "[feature:type-system][scalar:generic][declaration:runtime]") {
    using Runtime = details::CppScalarRuntimeTypeBase<i64, ScalarRuntimeType>;
    auto resource = counting_memory_resource{};
    {
        const auto &type = TypeRegistry::instance().register_owned(std::make_unique<DispatchScalarType>());
        const auto runtime = Runtime{type};
        auto dispatch = ScalarDispatch<int>{allocator{resource}};
        REQUIRE(dispatch.add<DispatchScalarType>(1));
        const auto *semantic_class = dispatch.find(type);
        REQUIRE(dispatch.add<Runtime>(2));
        const auto *runtime_class = dispatch.find(runtime);
        REQUIRE(dispatch.add(type, 3));
        const auto *semantic_instance = dispatch.find_exact(type);
        REQUIRE(dispatch.add(runtime, 4));
        const auto *runtime_instance = dispatch.find_exact(runtime);

        auto runtimes = std::vector<std::unique_ptr<Runtime>>{};
        for (auto index = 0; index < 160; ++index) {
            const auto &additional_type =
                TypeRegistry::instance().register_owned(std::make_unique<DispatchScalarType>());
            REQUIRE(dispatch.add(additional_type, 5));
            runtimes.push_back(std::make_unique<Runtime>(additional_type));
            REQUIRE(dispatch.add(*runtimes.back(), 6));
        }
        const auto classes_added = [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            return (dispatch.add<AdditionalDispatchScalarType<Index>>(7) && ...);
        }(std::make_index_sequence<64>{});
        REQUIRE(classes_added);

        const auto &other_type = TypeRegistry::instance().register_owned(std::make_unique<DispatchScalarType>());
        const auto other_runtime = Runtime{other_type};
        CHECK(dispatch.find(other_type) == semantic_class);
        CHECK(dispatch.find(other_runtime) == runtime_class);
        CHECK(dispatch.find_exact(type) == semantic_instance);
        CHECK(dispatch.find_exact(runtime) == runtime_instance);
        CHECK(*semantic_class == 1);
        CHECK(*runtime_class == 2);
        CHECK(*semantic_instance == 3);
        CHECK(*runtime_instance == 4);
        CHECK(resource.allocations() > 0);
    }
    CHECK(resource.allocations() == 0);
    CHECK(resource.allocated_bytes() == 0);
}
