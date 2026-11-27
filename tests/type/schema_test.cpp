#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/data.hpp>
#include <hg/scalar/details/data.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>
#include <hg/type/scalar_variable.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/type/schema.hpp>
#include <hg/schema/name.hpp>
#include <hg/type/schema_metadata_values.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/guarantee_variable.hpp>
#include <hg/type/size_variable.hpp>
#include <hg/type/signature.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/time_series/tsb/schema_field.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/compile_time_string.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace hg;

namespace schema_name_test {

template <util::compile_time_string LABEL> struct Outer {
    template <template <typename, auto...> typename Field> struct Schema {
        Field<i64> value;
    };
};

template <template <typename, auto...> typename Field>
using AnonymousNamespaceText = Outer<"anonymous-namespace">::template Schema<Field>;

template <template <typename, auto...> typename Field> struct Base {
    static constexpr auto schema_name = "tests.Base";
    Field<i64> value;
};

template <template <typename, auto...> typename Field>
struct Derived : schema_extends<Base, Field> {
    Field<double> extra;
};

template <template <typename, auto...> typename Field>
struct ExplicitDerived : schema_extends<Base, Field> {
    static constexpr auto schema_name = "tests.ExplicitDerived";
    Field<double> extra;
};

template <typename T> struct Message {
    template <template <typename, auto...> typename Field> struct schema {
        Field<T> payload;
    };
};

template <template <typename, auto...> typename Field>
using IntegerMessage = Message<i64>::template schema<Field>;

template <template <typename, auto...> typename Field>
using DoubleMessage = Message<double>::template schema<Field>;

template <template <typename, auto...> typename Field>
using BaseAlias = Base<Field>;

template <typename T> struct NativeRecord {
    T value;
};

template <template <typename, auto...> typename> struct EmptySchema {};

template <template <typename, auto...> typename Field> struct ResolverSchema {
    static constexpr auto schema_name = "tests.ResolverSchema";
    Field<TS<ScalarVariable<"RESOLVER_VALUE">>> value;
};

struct InputGuaranteeScope {};

} // namespace schema_name_test

namespace schema_template_identity_test {

template <template <typename, auto...> typename Field, typename VALUE> struct ScalarTemplateSchema {
    static constexpr auto schema_name = "tests.ScalarTemplateSchema";
    Field<i64> value;
};

template <typename VALUE> struct ScalarTemplate {
    template <template <typename, auto...> typename Field>
    using schema = ScalarTemplateSchema<Field, VALUE>;
};

} // namespace schema_template_identity_test

namespace {

template <template <typename, auto...> typename Field> struct LocalGenericSchema {
    static constexpr auto schema_name = "tests.LocalGenericSchema";
    Field<TS<ScalarVariable<"LOCAL_SCHEMA_VALUE">>> value;
};

SchemaMetadata shutdown_schema_metadata() {
    const auto labels = ScalarValue<List<string>>{std::vector<std::string_view>{"shutdown", "probe"}};
    return make_schema_metadata({schema_metadata_entry("extension.labels", labels)});
}

struct ShutdownProbe {
    std::optional<RuntimeSchemaId> identity;
    const Schema *canonical_schema{};

    ~ShutdownProbe() noexcept {
        if (!identity || canonical_schema == nullptr) {
            return;
        }

        const auto &list_type = cpp_scalar_type<List<string>>();
        const auto list_name = list_type.format_name();
        if (list_name != "List<string>" || &list_type != &list_scalar_type(string_type())) {
            std::abort();
        }
        if (!TypeRegistry::instance().contains(list_type)) {
            std::abort();
        }

        const auto metadata = shutdown_schema_metadata();
        const auto fields = std::array{SchemaField{util::symbol{"items"}, &list_type}};
        const auto &descriptor = hg::schema(util::symbol{"ShutdownSchema"}, *identity, nullptr, fields, metadata);
        if (&descriptor != canonical_schema || descriptor.field_count() != 1 ||
            descriptor.field(0).type != &list_type || descriptor.metadata() != metadata ||
            !TypeRegistry::instance().contains(descriptor)) {
            std::abort();
        }

        const auto *stored_labels = descriptor.metadata().find("extension.labels");
        if (stored_labels == nullptr || &stored_labels->runtime_type().type() != &list_type) {
            std::abort();
        }
        const auto labels = Scalar<List<string>>::from(stored_labels->runtime_type(), stored_labels->data());
        if (&labels.runtime_type() != &cpp_scalar_runtime_type<List<string>>() || labels.size() != 2 ||
            labels[0].value() != "shutdown" || labels[1].value() != "probe") {
            std::abort();
        }

        const auto first_item = labels[0];
        const auto &data = details::scalar_data(first_item);
        alignas(std::string_view) auto storage = std::array<std::byte, sizeof(std::string_view)>{};
        data.runtime_type().read_value(data.mode(), data.data_word(), storage.data());
        auto *text = std::launder(reinterpret_cast<std::string_view *>(storage.data()));
        if (*text != "shutdown") {
            std::abort();
        }
        std::destroy_at(text);
    }
};

ShutdownProbe shutdown_probe;

} // namespace

TEST_CASE("runtime schema identities and field metadata key canonical descriptors",
          "[feature:type-system][schema:named][declaration:runtime]") {
    const auto identity = new_runtime_schema_id();
    const auto other_identity = new_runtime_schema_id();
    const auto fields = std::array{
        SchemaField{util::symbol{"bid"}, &double_type()},
        SchemaField{util::symbol{"ask"}, &double_type()},
    };
    const auto &canonical = hg::schema(util::symbol{"Quote"}, identity, nullptr, fields);

    CHECK(identity != other_identity);
    CHECK(&hg::schema(util::symbol{"Quote"}, identity, nullptr, fields) == &canonical);
    CHECK(&hg::schema(util::symbol{"OtherQuote"}, identity, nullptr, fields) != &canonical);
    CHECK(&hg::schema(util::symbol{"Quote"}, other_identity, nullptr, fields) != &canonical);

    const auto reversed_fields = std::array{fields[1], fields[0]};
    CHECK(&hg::schema(util::symbol{"Quote"}, identity, nullptr, reversed_fields) != &canonical);

    const auto optional_fields = std::array{
        SchemaField{util::symbol{"bid"}, &double_type()},
        SchemaField{util::symbol{"ask"}, &double_type(), true},
    };
    CHECK(&hg::schema(util::symbol{"Quote"}, identity, nullptr, optional_fields) != &canonical);

    const auto different_type_fields = std::array{
        SchemaField{util::symbol{"bid"}, &float_type()},
        SchemaField{util::symbol{"ask"}, &double_type()},
    };
    CHECK(&hg::schema(util::symbol{"Quote"}, identity, nullptr, different_type_fields) != &canonical);
}

TEST_CASE("schema bounds match derived schemas by compatible fields",
          "[feature:type-system][schema:named][inheritance]") {
    const auto base_identity = new_runtime_schema_id();
    const auto base_fields = std::array{SchemaField{util::symbol{"value"}, &TS<i64>::type()}};
    const auto &base = hg::schema(util::symbol{"Base"}, base_identity, nullptr, base_fields);
    const auto derived_fields = std::array{SchemaField{util::symbol{"extra"}, &int64_type()}};
    const auto &derived = hg::schema(util::symbol{"Derived"}, new_runtime_schema_id(), &base, derived_fields);
    const auto variable = TypeVariableType<SchemaType>{util::symbol{"SCHEMA"}, {&base}};

    auto type_map = TypeMap{};
    REQUIRE(variable.match(derived, type_map));
    CHECK(std::get<const Type *>(*type_map.find(variable)) == &derived);

    const auto projection_identity = new_runtime_schema_id();
    const auto scalar_fields = std::array{SchemaField{util::symbol{"value"}, &int64_type()}};
    const auto &scalar_base = hg::schema(util::symbol{"Projection"}, projection_identity, nullptr, scalar_fields);
    const auto series_fields = std::array{SchemaField{util::symbol{"value"}, &TS<i64>::type()}};
    const auto &series_base = hg::schema(util::symbol{"Projection"}, projection_identity, nullptr, series_fields);
    const auto &series_derived = hg::schema(util::symbol{"SeriesDerived"}, new_runtime_schema_id(), &series_base,
                                            derived_fields);
    const auto scalar_variable = TypeVariableType<SchemaType>{util::symbol{"SCHEMA"}, {&scalar_base}};

    auto projection_type_map = TypeMap{};
    CHECK_FALSE(scalar_variable.match(series_derived, projection_type_map));

    const auto guarantee_identity = new_runtime_schema_id();
    const auto final_fields = std::array{
        SchemaField{util::symbol{"value"}, &TS<i64, TimeSeriesGuarantee::final>::type()}};
    const auto &final_base = hg::schema(util::symbol{"Guaranteed"}, guarantee_identity, nullptr, final_fields);
    const auto ordinary_fields = std::array{SchemaField{util::symbol{"value"}, &TS<i64>::type()}};
    const auto &ordinary_base = hg::schema(util::symbol{"Guaranteed"}, guarantee_identity, nullptr, ordinary_fields);
    const auto &ordinary_derived = hg::schema(util::symbol{"OrdinaryDerived"}, new_runtime_schema_id(),
                                              &ordinary_base, derived_fields);
    const auto final_variable = TypeVariableType<SchemaType>{util::symbol{"SCHEMA"}, {&final_base}};

    auto guarantee_type_map = TypeMap{};
    CHECK_FALSE(final_variable.match(ordinary_derived, guarantee_type_map));
}

TEST_CASE("schema canonicalization binds one qualified declaration name",
          "[feature:type-system][schema:named][declaration:runtime]") {
    const auto identity = new_runtime_schema_id();
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &int64_type()}};
    const auto &unqualified = hg::schema(util::symbol{"CanonicalName"}, identity, nullptr, fields);
    const auto qualified_name = util::symbol{"tests.CanonicalName"};
    const auto &qualified = hg::schema(util::symbol{"CanonicalName"}, identity, nullptr, fields, {}, qualified_name);

    CHECK(&qualified == &unqualified);
    CHECK(unqualified.qualified_name() == qualified_name);
    CHECK_THROWS_WITH(hg::schema(util::symbol{"CanonicalName"}, identity, nullptr, fields, {},
                                 util::symbol{"other.CanonicalName"}),
                      "a canonical schema has conflicting qualified names");

    const auto &anonymous = anonymous_schema(fields);
    CHECK_THROWS_WITH(anonymous.bind_qualified_name(qualified_name),
                      "an anonymous schema cannot have a qualified name");
}

TEST_CASE("schema canonicalization includes typed generic bindings",
          "[feature:type-system][schema:generic][declaration:runtime]") {
    const auto identity = new_runtime_schema_id();
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &int64_type()}};
    const auto name = util::symbol{"tests.Parameterized"};
    using VALUE = ScalarVariable<"VALUE">;
    static const auto size_variable = util::static_storage<SizeVariable>{util::symbol{"SIZE"}};
    const auto declared_variables = std::vector<const Variable *>{&details::scalar_variable_instance<VALUE>(),
                                                                  &size_variable.get()};
    const auto reverse_declared_variables = std::vector<const Variable *>{&size_variable.get(),
                                                                          &details::scalar_variable_instance<VALUE>()};
    const auto forward_bindings = std::array{SchemaBinding{util::symbol{"VALUE"}, &int64_type()},
                                            SchemaBinding{util::symbol{"SIZE"}, Size{4}}};
    const auto reverse_bindings = std::array{forward_bindings[1], forward_bindings[0]};
    const auto different_bindings = std::array{SchemaBinding{util::symbol{"VALUE"}, &double_type()},
                                               SchemaBinding{util::symbol{"SIZE"}, Size{4}}};

    const auto &canonical = hg::schema(util::symbol{"Parameterized"}, identity, nullptr, fields, {}, name,
                                       declared_variables, forward_bindings);
    const auto &same = hg::schema(util::symbol{"Parameterized"}, identity, nullptr, fields, {}, name,
                                  reverse_declared_variables, reverse_bindings);
    const auto &different = hg::schema(util::symbol{"Parameterized"}, identity, nullptr, fields, {}, name,
                                       declared_variables, different_bindings);

    CHECK(&same == &canonical);
    CHECK(&different != &canonical);
    CHECK(canonical.qualified_name() == util::symbol{"tests.Parameterized[SIZE=4, VALUE=i64]"});
    CHECK(different.qualified_name() == util::symbol{"tests.Parameterized[SIZE=4, VALUE=double]"});
}

TEST_CASE("schema metadata owns scalar values and ignores entry order in canonical identity",
          "[feature:type-system][schema:named][declaration:runtime]") {
    const auto identity = new_runtime_schema_id();
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &int64_type()}};
    const auto metadata = [] {
        return make_schema_metadata({
            schema_metadata_entry("extension.version", ScalarValue<i64>{7}),
            schema_metadata_entry("extension.enabled", ScalarValue<bool>{true}),
        });
    }();
    const auto reordered = make_schema_metadata({
        schema_metadata_entry("extension.enabled", ScalarValue<bool>{true}),
        schema_metadata_entry("extension.version", ScalarValue<i64>{7}),
    });
    const auto &first = hg::schema(util::symbol{"MetadataSchema"}, identity, nullptr, fields, metadata);
    const auto &same = hg::schema(util::symbol{"MetadataSchema"}, identity, nullptr, fields, reordered);

    CHECK(metadata == reordered);
    CHECK(&first == &same);
    REQUIRE(first.metadata().find("extension.version") != nullptr);
    CHECK(Scalar<>::from(*first.metadata().find("extension.version")).equals(ScalarValue<i64>{7}));
    CHECK(first.metadata().find("missing") == nullptr);

    const auto different = make_schema_metadata({
        schema_metadata_entry("extension.version", ScalarValue<i64>{8}),
        schema_metadata_entry("extension.enabled", ScalarValue<bool>{true}),
    });
    CHECK(&hg::schema(util::symbol{"MetadataSchema"}, identity, nullptr, fields, different) != &first);
}

TEST_CASE("C++ schemas derive stable qualified names from declarations",
          "[feature:type-system][schema:named][declaration:concrete]") {
    using namespace schema_name_test;
    using hg::details::bundle_schema_field;

    CHECK(hg::details::cpp_schema_qualified_name<Base, bundle_schema_field>() == "tests.Base");
    CHECK(hg::details::cpp_schema_qualified_name<BaseAlias, bundle_schema_field>() == "tests.Base");
    CHECK(hg::details::cpp_schema_qualified_name<Derived, bundle_schema_field>() ==
          "schema_name_test::Derived");
    CHECK(hg::details::cpp_schema_qualified_name<ExplicitDerived, bundle_schema_field>() ==
          "tests.ExplicitDerived");
    CHECK(hg::details::cpp_schema_qualified_name<IntegerMessage, bundle_schema_field>() !=
          hg::details::cpp_schema_qualified_name<DoubleMessage, bundle_schema_field>());
    CHECK(details::hierarchical_scalar_type<Derived>().schema().qualified_name() ==
          util::symbol{"schema_name_test::Derived"});
}

TEST_CASE("schema template scalar projections retain unused arguments in identity",
          "[feature:type-system][schema:named][declaration:concrete]") {
    using namespace schema_template_identity_test;

    const auto &bytes_type = cpp_scalar_type<Bundle<ScalarTemplate<hg::bytes>::template schema>>();
    const auto &buffer_type = cpp_scalar_type<Bundle<ScalarTemplate<hg::buffer>::template schema>>();
    const auto &bytes_schema =
        static_cast<const Schema &>(type_cast<HierarchicalScalarType>(bytes_type).schema_type());
    const auto &buffer_schema =
        static_cast<const Schema &>(type_cast<HierarchicalScalarType>(buffer_type).schema_type());

    REQUIRE(std::holds_alternative<TemplateSchemaIdentity>(bytes_schema.identity()));
    CHECK(bytes_schema.identity() != buffer_schema.identity());
    CHECK(bytes_schema.qualified_name() == util::symbol{"tests.ScalarTemplateSchema<bytes>"});
    CHECK(buffer_schema.qualified_name() == util::symbol{"tests.ScalarTemplateSchema<buffer>"});
    CHECK(bytes_schema.declared_variables().empty());
    CHECK(buffer_schema.declared_variables().empty());
}

TEST_CASE("C++ TSB schema adapter resolves generic template arguments to canonical descriptors",
          "[feature:type-system][schema:named][declaration:generic]") {
    using namespace schema_template_identity_test;
    using VALUE = ScalarVariable<"CPP_TEMPLATE_SCHEMA_VALUE">;

    auto type_map = TypeMap{};
    type_map.set(VALUE::type(), &cpp_scalar_type<bytes>());

    using GenericTimeSeries = TSB<ScalarTemplate<VALUE>::template schema>;
    using ConcreteTimeSeries = TSB<ScalarTemplate<bytes>::template schema>;
    const auto &generic_bundle = static_cast<const GenericTimeSeriesBundleType &>(GenericTimeSeries::type());
    const auto &generic_bundle_schema = static_cast<const Schema &>(generic_bundle.schema_type());
    CHECK(generic_bundle_schema.declared_variables().empty());
    CHECK(&generic_bundle.resolve(type_map) == &ConcreteTimeSeries::type());
}

TEST_CASE("C++ schema name parsing excludes local declarations",
          "[feature:type-system][schema:local][declaration:concrete]") {
    CHECK(details::is_local_cpp_type_name("{anonymous}::Hidden"));
    CHECK(details::is_local_cpp_type_name("(anonymous namespace)::Hidden"));
    CHECK(details::is_local_cpp_type_name("struct `anonymous-namespace'::Hidden"));
    CHECK(details::is_local_cpp_type_name("main()::Local"));
    CHECK(details::is_local_cpp_type_name("external::Holder<main()::Local>"));
    CHECK(details::is_local_cpp_type_name("const main()::<lambda()>"));
    CHECK(details::is_local_cpp_type_name("external::Holder<{lambda()#1}>"));
    CHECK(details::is_local_cpp_type_name("external::Holder<class <lambda_12>>"));
    CHECK(details::is_local_cpp_type_name("external::Wrapper<(lambda at source.cpp:12)>"));
    CHECK(details::is_local_cpp_type_name("struct `function'::Local"));

    CHECK_FALSE(details::is_local_cpp_type_name("external::Widget"));
    CHECK_FALSE(details::is_local_cpp_type_name("external::Wrapper<lambda_traits>"));
    CHECK_FALSE(details::is_local_cpp_type_name("external::Wrapper<lambda_thing>"));
    CHECK_FALSE(details::is_local_cpp_type_name("external::Wrapper<lambda_12>"));
    CHECK_FALSE(details::is_local_cpp_type_name("external::Holder<void (*)(external::Item)>"));
    CHECK_FALSE(details::is_local_cpp_type_name("ns::Message<'x'>::schema"));
    CHECK_FALSE(details::is_local_cpp_type_name("external::Message<\"anonymous-namespace\">"));
    CHECK_FALSE(details::is_local_cpp_type_name("external::Message<\"escaped \\\" anonymous-namespace\">"));
    CHECK_FALSE(details::is_local_cpp_type_name("external::Message<'`'>::schema"));
    CHECK_FALSE(details::is_local_cpp_type_name("external::Message<'\\''>::schema"));

    const auto external_schema_name = util::type_name<schema_name_test::AnonymousNamespaceText<
        details::schema_identity_field>>();
    CHECK(external_schema_name.find("anonymous-namespace") != std::string_view::npos);
    CHECK_FALSE(details::cpp_schema_is_local<schema_name_test::AnonymousNamespaceText>());
}

TEST_CASE("resolved local C++ schemas retain their declaration status and diagnostic name",
          "[feature:type-system][schema:local][declaration:generic]") {
    using VALUE = ScalarVariable<"LOCAL_SCHEMA_VALUE">;
    const auto &generic = static_cast<const GenericTimeSeriesBundleType &>(TSB<LocalGenericSchema>::type());
    const auto &declared = static_cast<const Schema &>(generic.schema_type());
    CHECK(declared.is_local_cpp_type());
    CHECK(declared.qualified_name() == util::symbol{"tests.LocalGenericSchema"});

    auto type_map = TypeMap{};
    type_map.set(VALUE::type(), &int64_type());
    const auto &resolved = static_cast<const TimeSeriesBundleType &>(generic.resolve(type_map));
    CHECK(resolved.schema().is_local_cpp_type());
    CHECK(resolved.schema().qualified_name() == util::symbol{"tests.LocalGenericSchema[LOCAL_SCHEMA_VALUE=i64]"});
}

TEST_CASE("C++ bundle names exclude inherited input guarantees",
          "[feature:type-system][schema:named][declaration:concrete]") {
    static const auto guarantee = util::static_storage<GuaranteeVariable>{util::symbol{"INPUT_GUARANTEE"}};
    const auto &input = details::time_series_type_for<schema_name_test::InputGuaranteeScope, 0,
                                                     TimeSeriesTypeRole::input,
                                                     TSB<schema_name_test::Base>>(guarantee.get());
    const auto &generic = static_cast<const GenericTimeSeriesBundleType &>(input);
    const auto &declared = static_cast<const Schema &>(generic.schema_type());

    CHECK(declared.qualified_name() == util::symbol{"tests.Base"});

    auto type_map = TypeMap{};
    type_map.set(guarantee.get(), TimeSeriesGuarantee::final);
    const auto &resolved = static_cast<const TimeSeriesBundleType &>(generic.resolve(type_map));
    CHECK(resolved.schema().qualified_name() == util::symbol{"tests.Base"});
    CHECK(resolved.schema().bindings().empty());
}

TEST_CASE("C++ schema name normalization matches complete scalar types",
          "[feature:type-system][schema:named][declaration:concrete]") {
    const auto integer_name = cpp_scalar_type<int>().format_name();
    CHECK(details::normalize_schema_qualified_name(util::type_name<int>()) == integer_name);

    const auto int64_name = cpp_scalar_type<i64>().format_name();
    CHECK(details::normalize_schema_qualified_name(util::type_name<i64>()) == int64_name);

    const auto string_name = cpp_scalar_type<string>().format_name();
    CHECK(details::normalize_schema_qualified_name(util::type_name<std::string>()) == string_name);
    const auto string_spelling = std::string{util::type_name<std::string>()};
    CHECK(details::normalize_schema_qualified_name("class std::vector< class " + string_spelling + " >") ==
          "std::vector<" + std::string{string_name} + ">");

    const auto int_spelling = std::string{util::type_name<int>()};
    const auto integer_spelling = std::string{util::type_name<i64>()};
    CHECK(details::normalize_schema_qualified_name("unsigned " + int_spelling) == "unsigned " + int_spelling);
    CHECK(details::normalize_schema_qualified_name("unsigned " + integer_spelling) ==
          "unsigned " + integer_spelling);

    auto nested_expected = std::string{"Holder<"};
    nested_expected += int64_name;
    nested_expected += '>';
    CHECK(details::normalize_schema_qualified_name("Holder< " + integer_spelling + " >") == nested_expected);
}

TEST_CASE("schema names include generic bindings and qualified native struct names",
          "[feature:type-system][schema:named][declaration:concrete]") {
    using VALUE = ScalarVariable<"VALUE">;
    using Record = schema_name_test::NativeRecord<i64>;
    const auto &variable = VALUE::type();
    const auto fields = std::array{SchemaField{util::symbol{"record"}, &variable}};
    const auto &schema = hg::schema(util::symbol{"StructFieldSchema"}, new_runtime_schema_id(), nullptr, fields, {},
                                    util::symbol{"tests.StructFieldSchema"});
    auto type_map = TypeMap{};
    type_map.set(variable, &cpp_scalar_type<List<Record>>());
    using UNUSED = ScalarVariable<"UNUSED">;
    type_map.set(UNUSED::type(), &float_type());

    CHECK(schema.qualified_name() == util::symbol{"tests.StructFieldSchema"});
    const auto &resolved = schema.resolve(type_map);
    CHECK(resolved.qualified_name() ==
          util::symbol{"tests.StructFieldSchema[VALUE=List<schema_name_test::NativeRecord<i64>>]"});
    REQUIRE(resolved.bindings().size() == 1);
    CHECK(resolved.bindings().front().name == util::symbol{"VALUE"});
    auto error_code = std::optional<TypeResolutionErrorCode>{};
    try {
        static_cast<void>(schema.resolve(TypeMap{}));
    } catch (const TypeResolutionError &error) {
        error_code = error.code();
    }
    REQUIRE(error_code.has_value());
    CHECK(*error_code == TypeResolutionErrorCode::unmapped_variable);
}

TEST_CASE("schema resolution carries type aliases through a later mapping",
          "[feature:type-system][schema:named][declaration:runtime]") {
    using SOURCE = ScalarVariable<"STAGED_SCHEMA_SOURCE">;
    using TARGET = ScalarVariable<"STAGED_SCHEMA_TARGET">;

    const auto &source = SOURCE::type();
    const auto &target = TARGET::type();
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &source}};
    const auto &declaration = hg::schema(util::symbol{"StagedSchema"}, new_runtime_schema_id(), nullptr, fields, {},
                                         util::symbol{"tests.StagedSchema"});

    auto alias_map = TypeMap{};
    alias_map.set(source, static_cast<const Type *>(&target));
    const auto &partial = declaration.resolve(alias_map);
    REQUIRE(partial.field(0).type == &target);
    REQUIRE(partial.bindings().size() == 1);
    CHECK(partial.bindings().front().name == util::symbol{"STAGED_SCHEMA_SOURCE"});
    CHECK(std::get<const Type *>(partial.bindings().front().value) == &target);
    CHECK(partial.qualified_name() ==
          util::symbol{"tests.StagedSchema[STAGED_SCHEMA_SOURCE=STAGED_SCHEMA_TARGET]"});
    REQUIRE(std::ranges::contains(partial.declared_variables(), static_cast<const Variable *>(&source)));

    auto concrete_map = TypeMap{};
    concrete_map.set(target, &int64_type());
    const auto &resolved = partial.resolve(concrete_map);
    CHECK(resolved.field(0).type == &int64_type());
    REQUIRE(resolved.bindings().size() == 1);
    CHECK(resolved.bindings().front().name == util::symbol{"STAGED_SCHEMA_SOURCE"});
    CHECK(std::get<const Type *>(resolved.bindings().front().value) == &int64_type());
    CHECK(resolved.qualified_name() == util::symbol{"tests.StagedSchema[STAGED_SCHEMA_SOURCE=i64]"});
    auto direct_map = TypeMap{};
    direct_map.set(source, &int64_type());
    CHECK(&resolved == &declaration.resolve(direct_map));
}

TEST_CASE("partial schemas retain independent variables through staged resolution",
          "[feature:type-system][schema:named][declaration:runtime]") {
    using VALUE = ScalarVariable<"PARTIAL_SCHEMA_VALUE">;
    using OTHER = ScalarVariable<"PARTIAL_SCHEMA_OTHER">;
    const auto &value = VALUE::type();
    const auto &other = OTHER::type();
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &value},
                                   SchemaField{util::symbol{"other"}, &other}};
    const auto &declaration = hg::schema(util::symbol{"PartialSchema"}, new_runtime_schema_id(), nullptr, fields, {},
                                         util::symbol{"tests.PartialSchema"});

    auto partial_map = TypeMap{};
    partial_map.set(value, &int64_type());
    partial_map.set(other, static_cast<const Type *>(&other));
    const auto &partial = declaration.resolve(partial_map);
    CHECK(partial.qualified_name() == util::symbol{"tests.PartialSchema[PARTIAL_SCHEMA_VALUE=i64]"});
    CHECK(partial.field(0).type == &int64_type());
    CHECK(partial.field(1).type == &other);
    CHECK(std::ranges::contains(partial.declared_variables(), static_cast<const Variable *>(&value)));
    CHECK(std::ranges::contains(partial.declared_variables(), static_cast<const Variable *>(&other)));

    auto final_map = TypeMap{};
    final_map.set(other, &float_type());
    const auto &resolved = partial.resolve(final_map);
    CHECK(resolved.field(0).type == &int64_type());
    CHECK(resolved.field(1).type == &float_type());
    CHECK(resolved.declared_variables().empty());
}

TEST_CASE("partially resolved template schemas retain only non-template declarations",
          "[feature:type-system][schema:named][declaration:runtime]") {
    using TEMPLATE_VALUE = ScalarVariable<"TEMPLATE_SCHEMA_VALUE">;
    using OTHER = ScalarVariable<"TEMPLATE_SCHEMA_OTHER">;
    const auto &value = TEMPLATE_VALUE::type();
    const auto &other = OTHER::type();
    const auto identity = TemplateSchemaIdentity{new_runtime_schema_id(), {&value}};
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &value}};
    const auto &declaration = hg::schema(util::symbol{"TemplateSchema"}, identity, nullptr, fields, {},
                                         util::symbol{"tests.TemplateSchema"});

    auto partial_map = TypeMap{};
    partial_map.set(value, static_cast<const Type *>(&other));
    const auto &partial = declaration.resolve(partial_map);
    CHECK(partial.declared_variables().empty());
    const auto *partial_identity = std::get_if<TemplateSchemaIdentity>(&partial.identity());
    REQUIRE(partial_identity != nullptr);
    REQUIRE(partial_identity->arguments.size() == 1);
    CHECK(partial_identity->arguments.front() == &other);

    auto final_map = TypeMap{};
    final_map.set(other, &int64_type());
    const auto &resolved = partial.resolve(final_map);
    CHECK(resolved.is_resolved());
    CHECK(resolved.declared_variables().empty());
    CHECK(resolved.field(0).type == &int64_type());

    auto direct_map = TypeMap{};
    direct_map.set(value, &int64_type());
    CHECK(&resolved == &declaration.resolve(direct_map));
}

TEST_CASE("recursive template schemas resolve to canonical specializations",
          "[feature:type-system][schema:generic][declaration:generic]") {
    using VALUE = ScalarVariable<"RECURSIVE_SCHEMA_VALUE">;
    using OTHER = ScalarVariable<"RECURSIVE_SCHEMA_UNUSED">;
    const auto &value = VALUE::type();
    const auto &other = OTHER::type();
    const auto identity = TemplateSchemaIdentity{new_runtime_schema_id(), {&value}};

    auto registration = SchemaRegistration{};
    auto &node = registration.reserve_schema(util::symbol{"RecursiveNode"}, identity, nullptr, {},
                                              util::symbol{"tests.RecursiveNode"});
    const auto node_fields = std::array{SchemaField{util::symbol{"value"}, &value},
                                        SchemaField{util::symbol{"next"}, &node}};
    node.finalize(node_fields);

    auto partial_map = TypeMap{};
    partial_map.set(value, static_cast<const Type *>(&other));
    const auto &partial = registration.resolve(node, partial_map);
    CHECK(&registration.resolve(node, partial_map) == &partial);

    auto final_map = TypeMap{};
    final_map.set(other, &int64_type());
    const auto &staged = partial.resolve(final_map);

    auto type_map = TypeMap{};
    type_map.set(value, &int64_type());
    const auto &resolved = node.resolve(type_map);
    CHECK(&staged == &resolved);
    REQUIRE(resolved.is_resolved());
    CHECK(resolved.field(0).type == &int64_type());
    CHECK(resolved.field(1).type == &resolved);

    auto unrelated_map = TypeMap{};
    unrelated_map.set(value, &int64_type());
    unrelated_map.set(other, &double_type());
    CHECK(&node.resolve(unrelated_map) == &resolved);
    auto aliased_map = TypeMap{};
    aliased_map.set(value, &float_type());
    aliased_map.set(other, &int64_type());
    CHECK(&partial.resolve(aliased_map) == &resolved);
    CHECK(&node.resolve(type_map) == &resolved);
    registration.commit();
    CHECK(&node.resolve(type_map) == &resolved);
}

TEST_CASE("mutually recursive template schemas resolve and reuse their canonical descriptors",
          "[feature:type-system][schema:generic][declaration:generic]") {
    using VALUE = ScalarVariable<"MUTUAL_RECURSIVE_SCHEMA_VALUE">;
    const auto &value = VALUE::type();
    const auto left_identity = TemplateSchemaIdentity{new_runtime_schema_id(), {&value}};
    const auto right_identity = TemplateSchemaIdentity{new_runtime_schema_id(), {&value}};

    auto registration = SchemaRegistration{};
    auto &left = registration.reserve_schema(util::symbol{"RecursiveLeft"}, left_identity, nullptr);
    auto &right = registration.reserve_schema(util::symbol{"RecursiveRight"}, right_identity, nullptr);
    const auto left_fields = std::array{SchemaField{util::symbol{"value"}, &value},
                                        SchemaField{util::symbol{"right"}, &right}};
    const auto right_fields = std::array{SchemaField{util::symbol{"value"}, &value},
                                         SchemaField{util::symbol{"left"}, &left}};
    left.finalize(left_fields);
    right.finalize(right_fields);
    registration.commit();

    auto type_map = TypeMap{};
    type_map.set(value, &int64_type());
    const auto &resolved_left = left.resolve(type_map);
    const auto &resolved_right = static_cast<const Schema &>(*resolved_left.field(1).type);
    CHECK(resolved_right.field(0).type == &int64_type());
    CHECK(resolved_right.field(1).type == &resolved_left);
    CHECK(&left.resolve(type_map) == &resolved_left);
    CHECK(&right.resolve(type_map) == &resolved_right);
}

TEST_CASE("schema resolution reuses a concrete specialization registered first",
          "[feature:type-system][schema:generic][declaration:generic]") {
    using VALUE = ScalarVariable<"PREEXISTING_SCHEMA_VALUE">;
    const auto &value = VALUE::type();
    const auto primary = new_runtime_schema_id();
    const auto name = util::symbol{"PreexistingSpecialization"};
    const auto qualified_name = util::symbol{"tests.PreexistingSpecialization"};
    const auto concrete_identity = TemplateSchemaIdentity{primary, {&int64_type()}};
    const auto concrete_fields = std::array{SchemaField{util::symbol{"value"}, &int64_type()}};
    const auto &concrete = hg::schema(name, concrete_identity, nullptr, concrete_fields, {}, qualified_name);

    const auto generic_identity = TemplateSchemaIdentity{primary, {&value}};
    auto registration = SchemaRegistration{};
    auto &declaration = registration.reserve_schema(name, generic_identity, nullptr, {}, qualified_name);
    const auto generic_fields = std::array{SchemaField{util::symbol{"value"}, &value}};
    declaration.finalize(generic_fields);
    registration.commit();

    auto type_map = TypeMap{};
    type_map.set(value, &int64_type());
    CHECK(&declaration.resolve(type_map) == &concrete);
}

TEST_CASE("recursive generic hierarchical scalars retain their resolved base",
          "[feature:type-system][scalar:hierarchical][schema:generic]") {
    using VALUE = ScalarVariable<"RECURSIVE_DERIVED_VALUE">;
    const auto &value = VALUE::type();
    const auto base_identity = TemplateSchemaIdentity{new_runtime_schema_id(), {&value}};
    const auto derived_identity = TemplateSchemaIdentity{new_runtime_schema_id(), {&value}};
    auto registration = SchemaRegistration{};
    auto &base = registration.reserve_schema(util::symbol{"RecursiveBase"}, base_identity, nullptr,
                                             {}, util::symbol{"tests.RecursiveBase"});
    auto &derived = registration.reserve_schema(util::symbol{"RecursiveDerived"}, derived_identity, &base,
                                                {}, util::symbol{"tests.RecursiveDerived"});
    const auto &derived_scalar = hierarchical_scalar_type(static_cast<const SchemaType &>(derived));
    const auto base_fields = std::array{SchemaField{util::symbol{"child"}, &derived_scalar, true}};
    const auto derived_fields = std::array{SchemaField{util::symbol{"value"}, &value}};
    base.finalize(base_fields);
    derived.finalize(derived_fields);
    registration.commit();

    auto type_map = TypeMap{};
    type_map.set(value, &int64_type());
    const auto &resolved = static_cast<const ResolvedHierarchicalScalarType &>(derived_scalar.resolve(type_map));
    REQUIRE(resolved.base() != nullptr);
    const auto &resolved_base = static_cast<const ResolvedHierarchicalScalarType &>(
        hierarchical_scalar_type(*resolved.schema().base()));
    CHECK(resolved.base() == &resolved_base);
    CHECK(resolved.derives_from(resolved_base));
}

TEST_CASE("template alias resolution preserves independent field bindings",
          "[feature:type-system][schema:named][declaration:runtime]") {
    using TEMPLATE_VALUE = ScalarVariable<"TEMPLATE_ALIAS_VALUE">;
    using FIELD_VALUE = ScalarVariable<"TEMPLATE_ALIAS_FIELD">;
    const auto &template_value = TEMPLATE_VALUE::type();
    const auto &field_value = FIELD_VALUE::type();
    const auto identity = TemplateSchemaIdentity{new_runtime_schema_id(), {&template_value}};
    const auto name = util::symbol{"TemplateAliasSchema"};
    const auto qualified_name = util::symbol{"tests.TemplateAliasSchema"};
    const auto fields = std::array{SchemaField{util::symbol{"template_field"}, &template_value},
                                   SchemaField{util::symbol{"independent_field"}, &field_value}};
    auto registration = SchemaRegistration{};
    auto &reserved = registration.reserve_schema(name, identity, nullptr, {}, qualified_name);
    reserved.finalize(fields);
    registration.commit();
    const auto &declaration = hg::schema(name, identity, nullptr, fields, {}, qualified_name);
    CHECK(&declaration == &reserved);
    REQUIRE(declaration.declared_variables().size() == 1);
    CHECK(declaration.declared_variables().front() == &field_value);

    auto partial_map = TypeMap{};
    partial_map.set(template_value, static_cast<const Type *>(&field_value));
    partial_map.set(field_value, static_cast<const Type *>(&field_value));
    const auto &partial = declaration.resolve(partial_map);
    REQUIRE(partial.declared_variables().size() == 1);
    CHECK(partial.declared_variables().front() == &field_value);

    auto final_map = TypeMap{};
    final_map.set(field_value, &int64_type());
    const auto &resolved = partial.resolve(final_map);
    auto direct_map = TypeMap{};
    direct_map.set(template_value, &int64_type());
    direct_map.set(field_value, &int64_type());
    const auto &direct = declaration.resolve(direct_map);

    CHECK(&resolved == &direct);
    CHECK(resolved.qualified_name() == util::symbol{"tests.TemplateAliasSchema<i64>[TEMPLATE_ALIAS_FIELD=i64]"});
}

TEST_CASE("derived schemas name unresolved template arguments from their base",
          "[feature:type-system][schema:named][declaration:runtime]") {
    using VALUE = ScalarVariable<"GENERIC_BASE_VALUE">;
    const auto &value = VALUE::type();
    const auto base_identity = TemplateSchemaIdentity{new_runtime_schema_id(), {&value}};
    const auto base_fields = std::array{SchemaField{util::symbol{"inherited"}, &value, true}};
    const auto base_metadata = make_schema_metadata({schema_metadata_entry("extension.base", ScalarValue<i64>{1})});
    const auto &base = hg::schema(util::symbol{"GenericBase"}, base_identity, nullptr, base_fields, base_metadata,
                                  util::symbol{"tests.GenericBase"});
    const auto child_fields = std::array{SchemaField{util::symbol{"child"}, &int64_type()}};
    const auto &child = hg::schema(util::symbol{"Child"}, new_runtime_schema_id(), &base, child_fields, {},
                                   util::symbol{"tests.Child"});

    REQUIRE(child.declared_variables().size() == 1);
    CHECK(child.declared_variables().front() == &value);
    REQUIRE(child.find(util::symbol{"inherited"}) != nullptr);
    CHECK(child.find(util::symbol{"inherited"})->optional);
    REQUIRE(child.metadata().find("extension.base") != nullptr);

    auto integer_map = TypeMap{};
    integer_map.set(value, &int64_type());
    auto double_map = TypeMap{};
    double_map.set(value, &double_type());
    const auto &integer_child = child.resolve(integer_map);
    const auto &double_child = child.resolve(double_map);
    CHECK(integer_child.qualified_name() == util::symbol{"tests.Child[GENERIC_BASE_VALUE=i64]"});
    CHECK(double_child.qualified_name() == util::symbol{"tests.Child[GENERIC_BASE_VALUE=double]"});
    CHECK(&integer_child != &double_child);
}

TEST_CASE("schema names include schema-valued generic bindings",
          "[feature:type-system][schema:named][declaration:runtime]") {
    const auto &schema_variable = dynamic_cast<const Variable &>(schema_type<SCHEMA>::type());
    const auto &target = details::hierarchical_scalar_type<schema_name_test::EmptySchema>().schema();
    const auto &bundle_type = TSB<SCHEMA>::type();
    const auto fields = std::array{SchemaField{util::symbol{"child"}, &bundle_type}};
    const auto &schema = hg::schema(util::symbol{"SchemaHolder"}, new_runtime_schema_id(), nullptr, fields, {},
                                    util::symbol{"tests.SchemaHolder"});
    auto type_map = TypeMap{};
    type_map.set(schema_variable, &target);

    const auto &resolved = schema.resolve(type_map);
    CHECK(resolved.qualified_name() ==
          util::symbol{"tests.SchemaHolder[SCHEMA=schema_name_test::EmptySchema]"});
}

TEST_CASE("schema names include guarantee and size bindings",
          "[feature:type-system][schema:named][declaration:runtime]") {
    static const auto guarantee = util::static_storage<GuaranteeVariable>{util::symbol{"GUARANTEE"}};
    static const auto size = util::static_storage<SizeVariable>{util::symbol{"SIZE"}};
    const auto &generic_value = TypeRegistry::instance().register_owned(
        std::make_unique<GenericTimeSeriesValueType>(int64_type(), guarantee.get()));
    const auto &generic_list = TypeRegistry::instance().register_owned(std::make_unique<GenericTimeSeriesListType>(
        TS<i64>::type(), SizeParameter{size.get()}, TimeSeriesGuarantee::ordinary));
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &generic_value},
                                  SchemaField{util::symbol{"items"}, &generic_list}};
    const auto &schema = hg::schema(util::symbol{"ParameterizedSchema"}, new_runtime_schema_id(), nullptr, fields, {},
                                    util::symbol{"tests.ParameterizedSchema"});
    auto type_map = TypeMap{};
    type_map.set(guarantee.get(), TimeSeriesGuarantee::final);
    type_map.set(size.get(), Size{4});

    const auto &reference = TypeRegistry::instance().register_owned(
        std::make_unique<GenericTimeSeriesReferenceType>(TS<i64>::type(), TimeSeriesGuarantee::ordinary));
    const auto reference_field = SchemaField{util::symbol{"reference"}, &reference};
    const auto fields_with_reference = std::array{fields[0], fields[1], reference_field};
    const auto &schema_with_reference = hg::schema(util::symbol{"ParameterizedSchemaWithReference"},
                                                   new_runtime_schema_id(), nullptr, fields_with_reference, {},
                                                   util::symbol{"tests.ParameterizedSchema"});

    const auto &resolved = schema_with_reference.resolve(type_map);
    CHECK(resolved.qualified_name() ==
          util::symbol{"tests.ParameterizedSchema[GUARANTEE=final, SIZE=4]"});
    const auto &bundle = time_series_bundle_type(resolved, TimeSeriesGuarantee::ordinary);
    const auto &reference_free = static_cast<const TimeSeriesBundleType &>(bundle.reference_free_type()).schema();
    CHECK(reference_free.qualified_name() == resolved.qualified_name());
    CHECK(std::ranges::equal(reference_free.bindings(), resolved.bindings()));
}

TEST_CASE("schema bindings distinguish generic schemas after guarantee limiting",
          "[feature:type-system][schema:named][declaration:runtime]") {
    static const auto guarantee = util::static_storage<GuaranteeVariable>{util::symbol{"LIMITED_GUARANTEE"}};
    const auto &generic_value = TypeRegistry::instance().register_owned(
        std::make_unique<GenericTimeSeriesValueType>(int64_type(), guarantee.get()));
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &generic_value}};
    const auto &schema = hg::schema(util::symbol{"GuaranteeLimitSchema"}, new_runtime_schema_id(), nullptr, fields, {},
                                    util::symbol{"tests.GuaranteeLimitSchema"});
    auto final_type_map = TypeMap{};
    final_type_map.set(guarantee.get(), TimeSeriesGuarantee::final);
    auto ordinary_type_map = TypeMap{};
    ordinary_type_map.set(guarantee.get(), TimeSeriesGuarantee::ordinary);

    const auto &final_schema = schema.resolve(final_type_map);
    const auto &bundle = time_series_bundle_type(final_schema, TimeSeriesGuarantee::ordinary);
    const auto &limited_bundle = static_cast<const TimeSeriesBundleType &>(bundle).with_guarantee_limit(
        TimeSeriesGuarantee::ordinary);
    const auto &limited_schema = static_cast<const TimeSeriesBundleType &>(limited_bundle).schema();
    const auto &ordinary_schema = schema.resolve(ordinary_type_map);

    CHECK(&limited_schema != &ordinary_schema);
    CHECK(limited_schema.field(0).type == ordinary_schema.field(0).type);
    CHECK(limited_schema.qualified_name() == util::symbol{"tests.GuaranteeLimitSchema[LIMITED_GUARANTEE=final]"});
    CHECK(ordinary_schema.qualified_name() ==
          util::symbol{"tests.GuaranteeLimitSchema[LIMITED_GUARANTEE=ordinary]"});
    const auto &limited_schema_bundle = time_series_bundle_type(limited_schema, TimeSeriesGuarantee::ordinary);
    const auto &ordinary_schema_bundle = time_series_bundle_type(ordinary_schema, TimeSeriesGuarantee::ordinary);
    CHECK(limited_schema_bundle.common_type(ordinary_schema_bundle) == nullptr);
}

TEST_CASE("schema names use declared variables and exclude resolver dependencies",
          "[feature:type-system][schema:named][declaration:runtime]") {
    using VALUE = ScalarVariable<"RESOLVER_VALUE">;
    using DEPENDENCY = ScalarVariable<"RESOLVER_DEPENDENCY">;
    const auto &value = VALUE::type();
    const auto &dependency = DEPENDENCY::type();
    auto dependency_was_read = false;
    auto resolver = VariableResolver{&value, [&](const TypeMap &type_map) -> TypeMapValue {
                                         dependency_was_read = type_map.find(dependency) != nullptr;
                                         return static_cast<const Type *>(&int64_type());
                                     }};
    auto signature = Signature{util::symbol{"resolve_schema"},
                               {{util::symbol{"value"}, &TSB<schema_name_test::ResolverSchema>::type()}},
                               {std::move(resolver)}};
    auto type_map = TypeMap{};
    type_map.set(dependency, &float_type());

    const auto resolved = signature.complete_resolution(type_map);
    REQUIRE(dependency_was_read);
    const auto &declared_schema = static_cast<const Schema &>(schema_type<schema_name_test::ResolverSchema>::type());
    const auto &resolved_schema = static_cast<const TimeSeriesBundleType &>(*resolved.parameters.front().type).schema();
    CHECK(declared_schema.qualified_name() == util::symbol{"tests.ResolverSchema"});
    CHECK(resolved_schema.qualified_name() == util::symbol{"tests.ResolverSchema[RESOLVER_VALUE=i64]"});
}

TEST_CASE("empty scalar and time-series projections share the schema descriptor",
          "[feature:type-system][schema:named][declaration:concrete]") {
    const auto &scalar_schema = details::hierarchical_scalar_type<schema_name_test::EmptySchema>().schema();
    const auto &time_series_schema = static_cast<const TimeSeriesBundleType &>(
                                         TSB<schema_name_test::EmptySchema>::type())
                                         .schema();

    CHECK(&scalar_schema == &time_series_schema);
    CHECK(scalar_schema.qualified_name() == time_series_schema.qualified_name());
}

TEST_CASE("schema metadata copy_with removes entries and applies overrides",
          "[feature:type-system][schema:named][declaration:runtime]") {
    const auto original = make_schema_metadata({
        schema_metadata_entry("extension.keep", ScalarValue<i64>{1}),
        schema_metadata_entry("extension.remove", ScalarValue<i64>{2}),
        schema_metadata_entry("extension.version", ScalarValue<i64>{3}),
    });
    const auto overrides = make_schema_metadata({
        schema_metadata_entry("extension.add", ScalarValue<i64>{4}),
        schema_metadata_entry("extension.version", ScalarValue<i64>{5}),
    });

    const auto copied = original.copy_with(overrides, {"extension.remove", "extension.version"});

    REQUIRE(copied.size() == 3);
    CHECK(Scalar<>::from(*copied.find("extension.keep")).equals(ScalarValue<i64>{1}));
    CHECK(Scalar<>::from(*copied.find("extension.add")).equals(ScalarValue<i64>{4}));
    CHECK(Scalar<>::from(*copied.find("extension.version")).equals(ScalarValue<i64>{5}));
    CHECK(copied.find("extension.remove") == nullptr);

    REQUIRE(original.size() == 3);
    CHECK(Scalar<>::from(*original.find("extension.remove")).equals(ScalarValue<i64>{2}));
    CHECK(Scalar<>::from(*original.find("extension.version")).equals(ScalarValue<i64>{3}));
    CHECK(original.find("extension.add") == nullptr);
}

TEST_CASE("schema metadata copy_with treats absent and repeated removals as no-ops",
          "[feature:type-system][schema:named][declaration:runtime]") {
    const auto original = make_schema_metadata({
        schema_metadata_entry("extension.keep", ScalarValue<i64>{1}),
    });

    CHECK(original.copy_with() == original);
    CHECK(original.copy_with({}, {"extension.missing", "extension.missing"}) == original);
    CHECK(original.copy_with({}, {"extension.keep"}).empty());
    CHECK(SchemaMetadata{}.copy_with({}, {"extension.missing"}).empty());
}

TEST_CASE("registered schema and List<string> descriptors survive process shutdown",
          "[feature:type-system][schema:named][declaration:runtime]") {
    const auto identity = new_runtime_schema_id();
    const auto fields = std::array{
        SchemaField{util::symbol{"items"}, &cpp_scalar_type<List<string>>()},
    };
    const auto metadata = shutdown_schema_metadata();
    const auto &registered = hg::schema(util::symbol{"ShutdownSchema"}, identity, nullptr, fields, metadata);

    REQUIRE(registered.field_count() == 1);
    CHECK(registered.metadata() == metadata);
    shutdown_probe.identity = identity;
    shutdown_probe.canonical_schema = &registered;
}

TEST_CASE("derived schema metadata inherits base entries and replaces matching names",
          "[feature:type-system][schema:named][declaration:runtime]") {
    const auto base_metadata = make_schema_metadata({
        schema_metadata_entry("extension.owner", ScalarValue<i64>{1}),
        schema_metadata_entry("extension.version", ScalarValue<i64>{1}),
    });
    const auto derived_metadata = make_schema_metadata({
        schema_metadata_entry("extension.version", ScalarValue<i64>{2}),
        schema_metadata_entry("extension.kind", ScalarValue<i64>{3}),
    });
    const auto base_fields = std::array{SchemaField{util::symbol{"value"}, &int64_type()}};
    const auto &base =
        hg::schema(util::symbol{"MetadataBase"}, new_runtime_schema_id(), nullptr, base_fields, base_metadata);
    const auto derived_fields = std::array{SchemaField{util::symbol{"extra"}, &double_type()}};
    const auto &derived =
        hg::schema(util::symbol{"MetadataDerived"}, new_runtime_schema_id(), &base, derived_fields, derived_metadata);

    REQUIRE(derived.direct_metadata().size() == 2);
    REQUIRE(derived.metadata().size() == 3);
    CHECK(Scalar<>::from(*derived.metadata().find("extension.owner")).equals(ScalarValue<i64>{1}));
    CHECK(Scalar<>::from(*derived.metadata().find("extension.version")).equals(ScalarValue<i64>{2}));
    CHECK(Scalar<>::from(*derived.metadata().find("extension.kind")).equals(ScalarValue<i64>{3}));
}

TEST_CASE("schema metadata rejects values without stable equality",
          "[feature:type-system][schema:named][declaration:runtime]") {
    CHECK_THROWS_WITH(make_schema_metadata({schema_metadata_entry("extension.value", ScalarValue<Opaque<int>>{7})}),
                      "schema metadata values must support equality");
    CHECK_THROWS_WITH(make_schema_metadata({schema_metadata_entry(
                          "extension.value", ScalarValue<double>{std::numeric_limits<double>::quiet_NaN()})}),
                      "schema metadata values must compare equal to themselves");
}

TEST_CASE("schema metadata rejects duplicate names and empty values",
          "[feature:type-system][schema:named][declaration:runtime]") {
    CHECK_THROWS_WITH(make_schema_metadata({
                          schema_metadata_entry("extension.value", ScalarValue<i64>{1}),
                          schema_metadata_entry("extension.value", ScalarValue<i64>{2}),
                      }),
                      "schema metadata has duplicate names");

    CHECK_THROWS_WITH(make_schema_metadata({SchemaMetadataEntry{"extension.value", ScalarData{}}}),
                      "schema metadata values must be present scalar values");
}

TEST_CASE("schema resolution preserves identity and resolves inherited field types",
          "[feature:type-system][schema:named][declaration:runtime]") {
    using VALUE = ScalarVariable<"VALUE">;
    const auto &variable = VALUE::type();
    const auto base_identity = new_runtime_schema_id();
    const auto derived_identity = new_runtime_schema_id();
    const auto base_metadata = make_schema_metadata({schema_metadata_entry("extension.base", ScalarValue<i64>{1})});
    const auto derived_metadata =
        make_schema_metadata({schema_metadata_entry("extension.derived", ScalarValue<i64>{2})});
    const auto base_fields = std::array{SchemaField{util::symbol{"value"}, &variable}};
    const auto &base = hg::schema(util::symbol{"Base"}, base_identity, nullptr, base_fields, base_metadata,
                                  util::symbol{"tests.GenericBase"});
    const auto derived_fields = std::array{SchemaField{util::symbol{"extra"}, &float_type()}};
    const auto &derived =
        hg::schema(util::symbol{"Derived"}, derived_identity, &base, derived_fields, derived_metadata,
                   util::symbol{"tests.GenericDerived"});
    auto int_type_map = TypeMap{};
    int_type_map.set(variable, &int64_type());
    using UNUSED = ScalarVariable<"UNUSED">;
    int_type_map.set(UNUSED::type(), &float_type());

    const auto &resolved = derived.resolve(int_type_map.overlay());
    REQUIRE(resolved.is_resolved());
    REQUIRE(resolved.base() != nullptr);
    CHECK(resolved.identity() == derived.identity());
    CHECK(resolved.base()->identity() == base.identity());
    CHECK(resolved.base()->field(0).type == &int64_type());
    CHECK(resolved.direct_metadata() == derived_metadata);
    CHECK(resolved.metadata() == derived.metadata());
    CHECK(Scalar<>::from(*resolved.metadata().find("extension.base")).equals(ScalarValue<i64>{1}));
    CHECK(derived.qualified_name() == util::symbol{"tests.GenericDerived"});
    CHECK(resolved.qualified_name() == util::symbol{"tests.GenericDerived[VALUE=i64]"});
    CHECK(resolved.base()->qualified_name() == util::symbol{"tests.GenericBase[VALUE=i64]"});
    CHECK(&resolved == &derived.resolve(int_type_map));

    auto double_type_map = TypeMap{};
    double_type_map.set(variable, &double_type());
    const auto &resolved_double = derived.resolve(double_type_map);
    CHECK(resolved_double.qualified_name() == util::symbol{"tests.GenericDerived[VALUE=double]"});
}

TEST_CASE("schema registration publishes completed runtime schemas",
          "[feature:type-system][schema:named][declaration:runtime]") {
    const auto identity = new_runtime_schema_id();
    const auto name = util::symbol{"CompletedSchema"};
    const auto metadata = make_schema_metadata({schema_metadata_entry("extension.version", ScalarValue<i64>{1})});
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &double_type()}};

    auto registration = SchemaRegistration{};
    auto &reserved = registration.reserve_schema(name, identity, nullptr, metadata);
    reserved.finalize(fields);
    registration.commit();

    CHECK(&hg::schema(name, identity, nullptr, fields, metadata) == &reserved);
}

TEST_CASE("schema registration rejects hierarchical schemas with time-series fields",
          "[feature:type-system][schema:named][declaration:runtime]") {
    auto registration = SchemaRegistration{};
    auto &reserved = registration.reserve_schema(util::symbol{"TimeSeriesField"}, new_runtime_schema_id(), nullptr);
    const auto &hierarchical = hierarchical_scalar_type(reserved);
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &TS<i64>::type()}};
    reserved.finalize(fields);

    CHECK(&hierarchical.schema() == &reserved);
    CHECK_THROWS_WITH(registration.commit(), "a hierarchical scalar schema requires resolved scalar fields");
}

TEST_CASE("schema registration rejects unfinalized reserved schemas",
          "[feature:type-system][schema:named][declaration:runtime]") {
    auto registration = SchemaRegistration{};
    static_cast<void>(registration.reserve_schema(util::symbol{"UnfinalizedSchema"}, new_runtime_schema_id(), nullptr));

    CHECK_THROWS_WITH(registration.commit(), "a reserved schema must be finalized before commit");
}

TEST_CASE("time series bundle types reject common schemas with non-time-series fields",
          "[feature:type-system][series:tsb][schema:named][declaration:runtime]") {
    const auto scalar_fields = std::array{SchemaField{util::symbol{"value"}, &int64_type()}};
    const auto &scalar_schema =
        hg::schema(util::symbol{"ScalarField"}, new_runtime_schema_id(), nullptr, scalar_fields);
    CHECK_THROWS_WITH(time_series_bundle_type(scalar_schema, TimeSeriesGuarantee::ordinary),
                      "a time series bundle requires resolved, present time-series fields");

    const auto optional_fields = std::array{
        SchemaField{util::symbol{"value"}, &TS<i64>::type(), true},
    };
    const auto &optional_schema =
        hg::schema(util::symbol{"OptionalField"}, new_runtime_schema_id(), nullptr, optional_fields);
    CHECK_THROWS_WITH(time_series_bundle_type(optional_schema, TimeSeriesGuarantee::ordinary),
                      "a time series bundle requires resolved, present time-series fields");
}
