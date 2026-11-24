#include <hg/graph/graph_argument.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/size_variable.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/time_series_variable.hpp>
#include <hg/type/type_of.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/util/static_storage.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace hg;

namespace {

class FallbackScalarType final : public ScalarType {
  public:
    VISITOR_SUPPORT()

    bool is_resolved() const noexcept override { return true; }
    const hg::Type &resolve(const TypeMap &) const override { return *this; }
};

class FallbackType final : public hg::Type {
  public:
    VISITOR_SUPPORT()

    bool is_resolved() const noexcept override { return true; }
    const hg::Type &resolve(const TypeMap &) const override { return *this; }
};

class CountingScalarType final : public ScalarType {
  public:
    VISITOR_SUPPORT()

    bool is_resolved() const noexcept override { return true; }
    const hg::Type &resolve(const TypeMap &) const override { return *this; }
    void append_name(std::string &result) const override {
        append_count_.fetch_add(1, std::memory_order_relaxed);
        result += "counted";
    }
    int append_count() const noexcept { return append_count_.load(std::memory_order_relaxed); }

  private:
    mutable std::atomic<int> append_count_{};
};

} // namespace

TEST_CASE("semantic types append their formal names", "[feature:type-system]") {
    const hg::Type &scalar = float_type();
    CHECK(scalar.format_name() == "float");

    static const auto generic_scalar = util::static_storage<FallbackScalarType>{};
    [[maybe_unused]] static const auto &generic_scalar_registration =
        TypeRegistry::register_static(generic_scalar.get());
    CHECK(generic_scalar.get().format_name() == "scalar");

    static const auto generic_type = util::static_storage<FallbackType>{};
    [[maybe_unused]] static const auto &generic_type_registration = TypeRegistry::register_static(generic_type.get());
    CHECK(generic_type.get().format_name() == "type");

    static const auto variable = util::static_storage<TypeVariableType<hg::Type>>{util::symbol{"VALUE"}};
    [[maybe_unused]] static const auto &variable_registration = TypeRegistry::register_static(variable.get());
    const hg::Type &variable_type = variable.get();
    CHECK(variable_type.format_name() == "VALUE");
}

TEST_CASE("type names are interned and cached for concurrent reads", "[feature:type-system]") {
    static const auto type = util::static_storage<CountingScalarType>{};
    [[maybe_unused]] static const auto &registration = TypeRegistry::register_static(type.get());

    CHECK(type.get().format_name() == "counted");
    CHECK(type.get().format_name() == "counted");
    CHECK(type.get().append_count() == 1);

    auto names_match = std::atomic_bool{true};
    auto readers = std::vector<std::thread>{};
    for (auto index = 0; index < 8; ++index) {
        readers.emplace_back([&] {
            for (auto read = 0; read < 100; ++read) {
                if (type.get().format_name() != "counted") {
                    names_match.store(false, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto &reader : readers) {
        reader.join();
    }

    CHECK(names_match.load(std::memory_order_relaxed));
    CHECK(type.get().append_count() == 1);
}

TEST_CASE("qualified-name caches follow late schema names", "[feature:type-system][schema:named]") {
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &int64_type(), false}};
    const auto &schema = hg::schema(util::symbol{"LateBoundSchema"}, new_runtime_schema_id(), nullptr, fields);
    const auto &scalar = hierarchical_scalar_type(schema);
    const auto &list = list_scalar_type(scalar);

    CHECK(list.format_qualified_name() == "List<Bundle<LateBoundSchema>>");
    schema.bind_qualified_name(util::symbol{"tests.LateBoundSchema"});
    CHECK(list.format_qualified_name() == "List<Bundle<tests.LateBoundSchema>>");
}

TEST_CASE("built-in composite types format their arguments and guarantees", "[feature:type-system]") {
    const auto &value = TS<float>::type();
    const auto &reference = generic_time_series_reference_type(value, TimeSeriesGuarantee::deduplicated);
    const auto &list = time_series_list_type(value, 3, TimeSeriesGuarantee::final);
    const auto &set = time_series_set_type(float_type(), TimeSeriesGuarantee::ordinary);
    const auto &dictionary = time_series_dictionary_type(string_type(), value, TimeSeriesGuarantee::const_);

    CHECK(reference.format_name() == "REF<TS<float>, deduplicated>");

    CHECK(list.format_name() == "TSL<TS<float, final>, 3, final>");

    CHECK(set.format_name() == "TSS<float>");

    CHECK(dictionary.format_name() == "TSD<string, TS<float, const>, const>");

    const auto fields = std::array{SchemaField{util::symbol{"value"}, &value, false}};
    const auto &schema = hg::schema(util::symbol{"Quote"}, std::monostate{}, nullptr, fields);
    const auto &bundle = time_series_bundle_type(schema, TimeSeriesGuarantee::ordinary);
    CHECK(bundle.format_name() == "TSB<Quote>");

    CHECK(type_of(value).format_name() == "Type<TS<float>>");

    static const auto series_variable = util::static_storage<TypeVariableType<TimeSeriesType>>{util::symbol{"SERIES"}};
    [[maybe_unused]] static const auto &series_variable_registration =
        TypeRegistry::register_static(series_variable.get());
    static const auto generic_time_series =
        util::static_storage<GenericTimeSeriesVariableType>{series_variable.get(), TimeSeriesGuarantee::final};
    [[maybe_unused]] static const auto &generic_time_series_registration =
        TypeRegistry::register_static(generic_time_series.get());
    CHECK(generic_time_series.get().format_name() == "SERIES, final");
}

namespace {

class ExtensionScalarType final : public ScalarType {
  public:
    VISITOR_SUPPORT()

    bool is_resolved() const noexcept override { return true; }
    const hg::Type &resolve(const TypeMap &) const override { return *this; }
    void append_name(std::string &result) const override { result += "extension_scalar"; }
    void append_qualified_name(std::string &result) const override { result += "extension.QualifiedScalar"; }
    bool supports_equality() const noexcept override { return true; }
    bool supports_hash() const noexcept override { return true; }
};

const ExtensionScalarType &extension_scalar_type() {
    static const auto type = util::static_storage<ExtensionScalarType>{};
    [[maybe_unused]] static const auto &registration = TypeRegistry::register_static(type.get());
    return type.get();
}

} // namespace

TEST_CASE("extension types format through Type inside built-in composites",
          "[feature:type-system][declaration:runtime][scalar:generic][series:value]") {
    const auto &extension = extension_scalar_type();
    const hg::Type &extension_type = extension;
    CHECK(extension_type.format_name() == "extension_scalar");

    const auto &list = list_scalar_type(extension);
    const hg::Type &list_type = list;
    CHECK(list_type.format_name() == "List<extension_scalar>");

    const auto &time_series = time_series_value_type(list, TimeSeriesGuarantee::ordinary);
    const hg::Type &time_series_type = time_series;
    CHECK(time_series_type.format_name() == "TS<List<extension_scalar>>");

    CHECK(extension_type.format_qualified_name() == "extension.QualifiedScalar");

    CHECK(list_type.format_qualified_name() == "List<extension.QualifiedScalar>");

    CHECK(time_series_type.format_qualified_name() == "TS<List<extension.QualifiedScalar>>");

    static const auto size_variable = util::static_storage<SizeVariable>{util::symbol{"SIZE"}};
    const auto &variable_size_list = TypeRegistry::instance().register_owned(
        std::make_unique<GenericTimeSeriesListType>(time_series, SizeParameter{size_variable.get()},
                                                    TimeSeriesGuarantee::ordinary));
    CHECK(variable_size_list.format_qualified_name() == "TSL<TS<List<extension.QualifiedScalar>>, SIZE>");

    const auto &sparse_list = time_series_list_type(time_series, std::dynamic_extent, TimeSeriesGuarantee::ordinary);
    CHECK(sparse_list.format_name() == "TSL<TS<List<extension_scalar>>>");
    CHECK(sparse_list.format_qualified_name() == "TSL<TS<List<extension.QualifiedScalar>>>");

    static const auto fallback_scalar = util::static_storage<FallbackScalarType>{};
    [[maybe_unused]] static const auto &fallback_scalar_registration =
        TypeRegistry::register_static(fallback_scalar.get());
    const auto &fallback_list = list_scalar_type(fallback_scalar.get());
    CHECK(fallback_list.format_qualified_name() == "List<scalar>");
}
