#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/schema/reflection.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/time_series/ts/ts_output.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/type/details/time_series_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/scalar_variable.hpp>
#include <hg/type/signature.hpp>
#include <hg/service.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/variable.hpp>
#include <hg/type/schema_metadata_values.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <array>
#include <stdexcept>
#include <typeindex>

using namespace hg;

namespace bundle_projection_test {
template <template <typename, auto...> typename Field> struct Base {
    Field<TS<i64>> first;
};
template <template <typename, auto...> typename Field> struct Source : schema_extends<Base, Field> {
    Field<TS<double>> second;
};
template <template <typename, auto...> typename Field> struct Projected : Source<Field> {
    explicit Projected(Source<Field> fields) : Source<Field>{std::move(fields)} {}
};
struct Reflection : hg::details::schema_reflection<Source, hg::details::bundle_schema_field> {
    template <template <typename, auto...> typename Field, typename Factory>
    static auto make(Factory &factory) {
        return Projected<Field>{hg::details::schema_reflection<Source, hg::details::bundle_schema_field>
                                    ::template make<Field>(factory)};
    }
};
template <typename, auto...> using IndexField = std::size_t;
struct IndexFactory {
    template <typename> auto make(std::size_t index) { return index; }
};
}

namespace hg::details {
template <> struct bundle_schema_provider<bundle_projection_test::Projected<schema_identity_field>> {
    using reflection = bundle_projection_test::Reflection;
    template <typename Scope, TimeSeriesTypeRole Role> static const Schema &schema(GuaranteeParameter guarantee) {
        return cpp_bundle_schema<Scope, Role, bundle_projection_test::Source>(guarantee);
    }
};
}

TEST_CASE("bundle schema providers retain normal field construction and inheritance",
          "[feature:type-system][series:tsb][schema:named][declaration:concrete]") {
    using namespace bundle_projection_test;
    const auto &source = TSB<Source>::type();
    const auto &projected = TSB<Projected>::type();
    CHECK(&source == &projected);
    CHECK(projected.schema().base() == &TSB<Base>::type().schema());
    using Reflection = hg::details::bundle_schema_reflection<Projected>;
    STATIC_CHECK(Reflection::field_count == 2);
    STATIC_CHECK(Reflection::template field_name<0>() == "first");
    STATIC_CHECK(Reflection::template field_name<1>() == "second");
    auto factory = IndexFactory{};
    const auto fields = hg::details::make_bundle_fields<Projected, IndexField>(factory);
    CHECK(fields.first == 0);
    CHECK(fields.second == 1);
}

namespace {

template <template <typename, auto...> typename Field> struct BaseBundle {
    Field<TS<i64>> count;
};

template <template <typename, auto...> typename Field> struct DerivedBundle : bundle_extends<BaseBundle, Field> {
    Field<TS<float>> value;
};

template <template <typename, auto...> typename Field> using BaseBundleAlias = BaseBundle<Field>;
template <template <typename, auto...> typename Field> using DerivedBundleAlias = DerivedBundle<Field>;

template <template <typename, auto...> typename Field> struct SharedBundle {
    Field<i64> count;
    Field<double, hg::optional> value;
};

template <template <typename, auto...> typename Field> using SharedBundleAlias = SharedBundle<Field>;

template <template <typename, auto...> typename Field> struct ScalarBaseBundle {
    Field<i64> count;
};

template <template <typename, auto...> typename Field>
struct ScalarDerivedBundle : bundle_extends<ScalarBaseBundle, Field> {
    Field<double> value;
};

template <template <typename, auto...> typename Field> using ScalarDerivedBundleAlias = ScalarDerivedBundle<Field>;

template <template <typename, auto...> typename Field> struct OtherSharedBundle {
    Field<i64> count;
    Field<double, hg::optional> value;
};

template <template <typename, auto...> typename Field> struct InvalidBundle {
    Field<int *> value;
};

template <template <typename, auto...> typename Field> struct UnresolvedFieldBundle {
    Field<TS<i64, guarantee_variable<"G1">>> value;
};

template <template <typename, auto...> typename Field, typename VALUE> struct PayloadBundle {
    static constexpr auto schema_name = "tests.PayloadBundle";
    Field<TS<i64>> value;
};

template <typename VALUE> struct PayloadBundleFamily {
    template <template <typename, auto...> typename Field> using schema = PayloadBundle<Field, VALUE>;
};

template <template <typename, auto...> typename Field, typename VALUE> struct RequestBundle {
    static constexpr auto schema_name = "tests.RequestBundle";
    Field<TS<VALUE>> payload;
};

template <typename VALUE> struct RequestBundleFamily {
    template <template <typename, auto...> typename Field> using schema = RequestBundle<Field, VALUE>;
};

template <template <typename, auto...> typename Field, typename VALUE> struct ReplyBundle {
    static constexpr auto schema_name = "tests.ReplyBundle";
    Field<TS<List<VALUE>>> payloads;
};

template <typename VALUE> struct ReplyBundleFamily {
    template <template <typename, auto...> typename Field> using schema = ReplyBundle<Field, VALUE>;
};

template <template <typename, auto...> typename Field, typename VALUE> struct OtherRequestBundle {
    Field<TS<VALUE>> payload;
};

template <typename VALUE> struct OtherRequestBundleFamily {
    template <template <typename, auto...> typename Field> using schema = OtherRequestBundle<Field, VALUE>;
};

template <template <typename, auto...> typename Field, typename VALUE> struct LimitedBundle {
    Field<TS<i64, guarantee_variable<"FIELD_GUARANTEE">>> value;
};

template <template <typename, auto...> typename Field> struct LimitedBundle<Field, hg::bytes> {
    Field<TS<i64, TimeSeriesGuarantee::const_>> value;
};

template <typename VALUE> struct LimitedBundleFamily {
    template <template <typename, auto...> typename Field> using schema = LimitedBundle<Field, VALUE>;
};

struct BundleTypeScope {};

template <typename> struct TestField {
    int value;
};

} // namespace

TEST_CASE("bundle schemas include inherited fields",
          "[type_system][tsb][series:tsb][feature:type-system][schema:named]") {
    const auto &type = TSB<DerivedBundle>::type();

    REQUIRE(type.item_count() == 2);
    CHECK(type.item_name(0).text() == "count");
    CHECK(type.item_name(1).text() == "value");
    CHECK(&type.item_type(0) == &TS<i64>::type());
    CHECK(&type.item_type(1) == &TS<float>::type());
    CHECK(type.schema().base() != nullptr);
}

TEST_CASE("TSB schema template arguments participate in identity, matching, and signature resolution",
          "[feature:type-system][series:tsb][schema:named][declaration:generic]") {
    using VALUE = ScalarVariable<"PAYLOAD">;
    const auto &generic = TSB<PayloadBundleFamily<VALUE>::template schema>::type();
    const auto &bytes = TSB<PayloadBundleFamily<hg::bytes>::template schema>::type();
    const auto &buffer = TSB<PayloadBundleFamily<hg::buffer>::template schema>::type();

    auto declared_payloads = 0;
    details::for_each_declaration_variable<TSB<PayloadBundleFamily<VALUE>::template schema>>(
        [&]<typename Declaration>(const Variable &variable) {
            if constexpr (std::same_as<Declaration, VALUE>) {
                CHECK(&variable == &VALUE::type());
                ++declared_payloads;
            }
        });
    CHECK(declared_payloads == 1);

    const auto signature = Signature{util::symbol{"request_reply"},
                                     {{util::symbol{"request"}, &generic}},
                                     TS<VALUE>::type()};
    const auto arguments = std::array<const Type *, 1>{&bytes};
    const auto resolved = signature.resolve(arguments);

    CHECK(resolved.parameters[0].type == &bytes);
    CHECK(resolved.output == &TS<hg::bytes>::type());
    CHECK(static_cast<const TimeSeriesBundleType &>(*resolved.parameters[0].type)
              .schema()
              .qualified_name() == util::symbol{"tests.PayloadBundle<bytes>"});

    const auto &generic_request = TSB<RequestBundleFamily<VALUE>::template schema>::type();
    const auto &bytes_request = TSB<RequestBundleFamily<hg::bytes>::template schema>::type();
    const auto &unrelated_request = TSB<OtherRequestBundleFamily<hg::bytes>::template schema>::type();
    const auto request_signature = Signature{util::symbol{"typed_request_reply"},
                                             {{util::symbol{"request"}, &generic_request}},
                                             TS<VALUE>::type()};
    const auto request_arguments = std::array<const Type *, 1>{&bytes_request};
    const auto resolved_request = request_signature.resolve(request_arguments);
    CHECK(resolved_request.parameters[0].type == &bytes_request);
    CHECK(resolved_request.output == &TS<hg::bytes>::type());
    CHECK(static_cast<const TimeSeriesBundleType &>(bytes_request).schema().qualified_name() ==
          util::symbol{"tests.RequestBundle<bytes>"});

    const auto generic_service = service<
        auto(TSB<RequestBundleFamily<VALUE>::template schema>) -> TSB<ReplyBundleFamily<VALUE>::template schema>>{
        "generic_websocket", {"request"}};
    const auto request_types = std::array<const Type *, 1>{&bytes_request};
    const auto service_signature = generic_service.signature().resolve(request_types);
    CHECK(service_signature.parameters[0].type == &bytes_request);
    CHECK(service_signature.output == &TSB<ReplyBundleFamily<hg::bytes>::template schema>::type());

    auto unrelated_map = TypeMap{};
    CHECK_FALSE(generic_request.match(unrelated_request, unrelated_map));

    auto type_map = TypeMap{};
    CHECK_FALSE(bytes.match(buffer, type_map));

    const auto &base_argument = TSB<PayloadBundleFamily<Bundle<ScalarBaseBundle>>::template schema>::type();
    const auto &derived_argument =
        TSB<PayloadBundleFamily<Bundle<ScalarDerivedBundle>>::template schema>::type();
    CHECK(cpp_scalar_type<Bundle<ScalarBaseBundle>>().accepts(cpp_scalar_type<Bundle<ScalarDerivedBundle>>()));
    auto covariance_map = TypeMap{};
    CHECK_FALSE(base_argument.match(derived_argument, covariance_map));

    using FIELD_VALUE = ScalarVariable<"FIELD_VALUE">;
    const auto &limited = TSB<LimitedBundleFamily<FIELD_VALUE>::template schema>::type();
    const auto &constant_reference =
        REF<TSB<LimitedBundleFamily<hg::bytes>::template schema>, TimeSeriesGuarantee::deduplicated>::type();
    auto limited_map = TypeMap{};
    CHECK(limited.match(constant_reference, limited_map));
    const auto &limited_resolution = static_cast<const TimeSeriesBundleType &>(limited.resolve(limited_map));
    CHECK(limited_resolution.item_type(0).guarantee().value() == TimeSeriesGuarantee::ordinary);
}

TEST_CASE("generic TSB schemas match supplied generic type arguments",
          "[feature:type-system][series:tsb][schema:generic][declaration:generic]") {
    using PARAMETER = ScalarVariable<"GENERIC_BUNDLE_PARAMETER">;
    using SUPPLIED = ScalarVariable<"GENERIC_BUNDLE_SUPPLIED">;

    const auto &parameter = TSB<RequestBundleFamily<PARAMETER>::template schema>::type();
    const auto &supplied = TSB<RequestBundleFamily<SUPPLIED>::template schema>::type();
    auto type_map = TypeMap{};

    REQUIRE(parameter.match(supplied, type_map));
    CHECK(std::get<const Type *>(*type_map.find(PARAMETER::type())) == &SUPPLIED::type());

    const auto &partial = parameter.resolve(type_map);
    CHECK_FALSE(partial.is_resolved());
    CHECK(&partial == &parameter.resolve(type_map));
}

TEST_CASE("common bundles preserve schema identity and combine nested field guarantees",
          "[feature:type-system][series:tsb][schema:unnamed][guarantee:ordinary][guarantee:final]"
          "[guarantee:const]") {
    const auto left_fields = std::array{
        SchemaField{util::symbol{"value"}, &TS<i64, TimeSeriesGuarantee::final>::type()},
        SchemaField{util::symbol{"items"}, &TSL<TS<float, TimeSeriesGuarantee::final>, 2>::type()},
    };
    const auto right_fields = std::array{
        SchemaField{util::symbol{"value"}, &TS<i64, TimeSeriesGuarantee::const_>::type()},
        SchemaField{util::symbol{"items"}, &TSL<TS<float, TimeSeriesGuarantee::const_>, 2>::type()},
    };
    const auto &left_schema = anonymous_schema(left_fields);
    const auto &right_schema = anonymous_schema(right_fields);
    const auto &left = time_series_bundle_type(left_schema, TimeSeriesGuarantee::final);
    const auto &right = time_series_bundle_type(right_schema, TimeSeriesGuarantee::ordinary);
    const auto *common = left.common_type(right);

    REQUIRE(common != nullptr);
    const auto &bundle = type_cast<TimeSeriesBundleType>(*common);
    CHECK(bundle.guarantee().value() == TimeSeriesGuarantee::ordinary);
    CHECK(bundle.schema().identity() == left.schema().identity());
    CHECK(bundle.item_name(0) == left.item_name(0));
    CHECK(bundle.item_name(1) == left.item_name(1));
    CHECK(bundle.item_type(0).guarantee().value() == TimeSeriesGuarantee::final);
    const auto &items = type_cast<TimeSeriesListType>(bundle.item_type(1));
    CHECK(items.item_type().guarantee().value() == TimeSeriesGuarantee::final);
    CHECK(right.common_type(left) == common);
}

TEST_CASE("TSB schema transformations preserve metadata and common types require matching metadata",
          "[feature:type-system][series:tsb][schema:named][guarantee:ordinary][guarantee:final]") {
    const auto metadata = make_schema_metadata({schema_metadata_entry("extension.owner", ScalarValue<i64>{7})});
    const auto reference_fields = std::array{SchemaField{util::symbol{"value"}, &REF<TS<i64>>::type()}};
    const auto &reference_schema = hg::schema(util::symbol{"MetadataBundle"}, std::type_index{typeid(BundleTypeScope)},
                                              nullptr, reference_fields, metadata);
    const auto &source = time_series_bundle_type(reference_schema, TimeSeriesGuarantee::ordinary);

    CHECK(source.schema().direct_metadata() == metadata);

    const auto &limited =
        static_cast<const TimeSeriesBundleType &>(source.with_guarantee_limit(TimeSeriesGuarantee::final));
    CHECK(limited.schema().direct_metadata() == metadata);

    const auto &reference_free = static_cast<const TimeSeriesBundleType &>(source.reference_free_type());
    CHECK(reference_free.schema().direct_metadata() == metadata);

    const auto fields = std::array{SchemaField{util::symbol{"value"}, &TS<i64>::type()}};
    const auto &left_schema = anonymous_schema(fields, metadata);
    const auto &right_schema = anonymous_schema(fields, metadata);
    const auto &left = time_series_bundle_type(left_schema, TimeSeriesGuarantee::final);
    const auto &right = time_series_bundle_type(right_schema, TimeSeriesGuarantee::ordinary);
    const auto *common = left.common_type(right);

    REQUIRE(common != nullptr);
    CHECK(type_cast<TimeSeriesBundleType>(*common).schema().direct_metadata() == metadata);

    const auto different_metadata =
        make_schema_metadata({schema_metadata_entry("extension.owner", ScalarValue<i64>{8})});
    const auto identity = std::type_index{typeid(TestField<double>)};
    const auto &different_left_schema = hg::schema(util::symbol{"MetadataBundle"}, identity, nullptr, fields, metadata);
    const auto &different_right_schema =
        hg::schema(util::symbol{"MetadataBundle"}, identity, nullptr, fields, different_metadata);
    const auto &different_left = time_series_bundle_type(different_left_schema, TimeSeriesGuarantee::ordinary);
    const auto &different_right = time_series_bundle_type(different_right_schema, TimeSeriesGuarantee::ordinary);

    CHECK(different_left.common_type(different_right) == nullptr);
}

TEST_CASE("common named bundles retain their base and combine a narrowed inherited field",
          "[feature:type-system][series:tsb][schema:named][guarantee:ordinary][guarantee:final]"
          "[guarantee:const]") {
    const auto base_identity = std::type_index{typeid(BundleTypeScope)};
    const auto derived_identity = std::type_index{typeid(TestField<int>)};
    const auto base_left_fields =
        std::array{SchemaField{util::symbol{"value"}, &TS<i64, TimeSeriesGuarantee::final>::type()}};
    const auto base_right_fields =
        std::array{SchemaField{util::symbol{"value"}, &TS<i64, TimeSeriesGuarantee::ordinary>::type()}};
    const auto &base_left = hg::schema(util::symbol{"CommonBase"}, base_identity, nullptr, base_left_fields);
    const auto &base_right = hg::schema(util::symbol{"CommonBase"}, base_identity, nullptr, base_right_fields);
    const auto derived_left_fields = std::array{
        SchemaField{util::symbol{"value"}, &TS<i64, TimeSeriesGuarantee::const_>::type()},
        SchemaField{util::symbol{"extra"}, &TS<float, TimeSeriesGuarantee::final>::type()},
    };
    const auto derived_right_fields = std::array{
        SchemaField{util::symbol{"value"}, &TS<i64, TimeSeriesGuarantee::final>::type()},
        SchemaField{util::symbol{"extra"}, &TS<float, TimeSeriesGuarantee::ordinary>::type()},
    };
    const auto &derived_left =
        hg::schema(util::symbol{"CommonDerived"}, derived_identity, &base_left, derived_left_fields);
    const auto &derived_right =
        hg::schema(util::symbol{"CommonDerived"}, derived_identity, &base_right, derived_right_fields);
    const auto &left = time_series_bundle_type(derived_left, TimeSeriesGuarantee::final);
    const auto &right = time_series_bundle_type(derived_right, TimeSeriesGuarantee::ordinary);
    const auto *common = left.common_type(right);

    REQUIRE(common != nullptr);
    const auto &bundle = type_cast<TimeSeriesBundleType>(*common);
    REQUIRE(bundle.schema().base() != nullptr);
    CHECK(bundle.schema().identity() == SchemaIdentity{derived_identity});
    CHECK(bundle.schema().base()->identity() == SchemaIdentity{base_identity});
    CHECK(bundle.item_name(0).text() == "value");
    CHECK(bundle.item_type(0).guarantee().value() == TimeSeriesGuarantee::final);
    CHECK(bundle.item_type(1).guarantee().value() == TimeSeriesGuarantee::ordinary);
}

TEST_CASE("common named and free bundles retain the named declaration",
          "[feature:type-system][series:tsb][schema:named][representation:free]"
          "[guarantee:ordinary][guarantee:final][guarantee:const]") {
    const auto base_metadata =
        make_schema_metadata({schema_metadata_entry("extension.base", ScalarValue<i64>{1})});
    const auto derived_metadata =
        make_schema_metadata({schema_metadata_entry("extension.derived", ScalarValue<i64>{2})});
    const auto base_identity = std::type_index{typeid(BundleTypeScope)};
    const auto derived_identity = std::type_index{typeid(TestField<double>)};
    const auto base_fields =
        std::array{SchemaField{util::symbol{"count"}, &TS<i64, TimeSeriesGuarantee::final>::type()}};
    const auto &base_schema =
        hg::schema(util::symbol{"CommonBase"}, base_identity, nullptr, base_fields, base_metadata);
    const auto derived_fields =
        std::array{SchemaField{util::symbol{"value"}, &TS<float, TimeSeriesGuarantee::final>::type()}};
    const auto &derived_schema = hg::schema(util::symbol{"CommonDerived"}, derived_identity, &base_schema,
                                            derived_fields, derived_metadata);
    const auto &named = time_series_bundle_type(derived_schema, TimeSeriesGuarantee::final);

    const auto free_fields = std::array{
        SchemaField{util::symbol{"count"}, &TS<i64, TimeSeriesGuarantee::const_>::type()},
        SchemaField{util::symbol{"value"}, &TS<float>::type()},
    };
    const auto &free = time_series_bundle_type(anonymous_schema(free_fields), TimeSeriesGuarantee::ordinary);
    const auto *common = named.common_type(free);

    REQUIRE(common != nullptr);
    CHECK(free.common_type(named) == common);
    CHECK(common->accepts(named));
    CHECK(common->accepts(free));

    const auto &bundle = type_cast<TimeSeriesBundleType>(*common);
    CHECK(bundle.guarantee().value() == TimeSeriesGuarantee::ordinary);
    CHECK(bundle.schema().name().text() == "CommonDerived");
    CHECK(bundle.schema().identity() == SchemaIdentity{derived_identity});
    CHECK(bundle.schema().direct_metadata() == derived_metadata);
    REQUIRE(bundle.schema().base() != nullptr);
    CHECK(bundle.schema().base()->identity() == SchemaIdentity{base_identity});
    CHECK(bundle.schema().base()->direct_metadata() == base_metadata);
    CHECK(bundle.item_name(0).text() == "count");
    CHECK(bundle.item_name(1).text() == "value");
    CHECK(bundle.item_type(0).guarantee().value() == TimeSeriesGuarantee::final);
    CHECK(bundle.item_type(1).guarantee().value() == TimeSeriesGuarantee::ordinary);

    const auto reordered_fields = std::array{
        SchemaField{util::symbol{"value"}, &TS<float>::type()},
        SchemaField{util::symbol{"count"}, &TS<i64>::type()},
    };
    const auto &reordered = time_series_bundle_type(anonymous_schema(reordered_fields), TimeSeriesGuarantee::ordinary);
    CHECK(named.common_type(reordered) == nullptr);

    const auto incompatible_fields = std::array{
        SchemaField{util::symbol{"count"}, &TS<float>::type()},
        SchemaField{util::symbol{"value"}, &TS<float>::type()},
    };
    const auto &incompatible =
        time_series_bundle_type(anonymous_schema(incompatible_fields), TimeSeriesGuarantee::ordinary);
    CHECK(named.common_type(incompatible) == nullptr);

    const auto missing_fields = std::array{SchemaField{util::symbol{"count"}, &TS<i64>::type()}};
    const auto &missing = time_series_bundle_type(anonymous_schema(missing_fields), TimeSeriesGuarantee::ordinary);
    CHECK(named.common_type(missing) == nullptr);
}

TEST_CASE("common bundles require matching schema and field structures",
          "[feature:type-system][series:tsb][schema:named]") {
    const auto identity = std::type_index{typeid(BundleTypeScope)};
    const auto value_field = std::array{SchemaField{util::symbol{"value"}, &TS<i64>::type()}};
    const auto other_field = std::array{SchemaField{util::symbol{"value"}, &TS<float>::type()}};
    const auto &left_schema = hg::schema(util::symbol{"Common"}, identity, nullptr, value_field);
    const auto &other_identity =
        hg::schema(util::symbol{"Common"}, std::type_index{typeid(TestField<double>)}, nullptr, value_field);
    const auto &wrong_field = hg::schema(util::symbol{"Common"}, identity, nullptr, other_field);
    const auto &left = time_series_bundle_type(left_schema, TimeSeriesGuarantee::ordinary);

    CHECK(left.common_type(time_series_bundle_type(other_identity, TimeSeriesGuarantee::ordinary)) == nullptr);
    CHECK(left.common_type(time_series_bundle_type(wrong_field, TimeSeriesGuarantee::ordinary)) == nullptr);
    CHECK(time_series_bundle_type(wrong_field, TimeSeriesGuarantee::ordinary).common_type(left) == nullptr);

    const auto &unresolved = TSB<UnresolvedFieldBundle>::type();
    const auto &resolved = TSB<BaseBundle>::type();
    CHECK(unresolved.common_type(resolved) == nullptr);
    CHECK(resolved.common_type(unresolved) == nullptr);
}

TEST_CASE("one schema can describe a hierarchical scalar and a time series bundle",
          "[feature:type-system][scalar:hierarchical][series:tsb][schema:named][declaration:concrete]") {
    const auto &scalar = cpp_scalar_type<Bundle<SharedBundle>>();
    const auto &time_series = TSB<SharedBundle>::type();

    STATIC_CHECK(details::hierarchical_scalar_schema_supported<SharedBundle>);
    STATIC_CHECK(details::supported_time_series<TSB<SharedBundle>>);
    CHECK(scalar.is_scalar());
    REQUIRE(time_series.item_count() == 2);
    CHECK(&time_series.item_type(0) == &TS<i64>::type());
    CHECK(&time_series.item_type(1) == &TS<double>::type());

    const auto &hierarchical = type_cast<HierarchicalScalarType>(scalar);
    const auto &scalar_schema = static_cast<const ResolvedHierarchicalScalarType &>(hierarchical).schema();
    const auto &time_series_schema = time_series.schema();
    CHECK(scalar_schema.identity() == time_series_schema.identity());
    CHECK(&scalar_schema != &time_series_schema);
}

TEST_CASE("schema aliases share scalar and time series identities",
          "[feature:type-system][scalar:hierarchical][series:tsb][schema:named]") {
    const auto &scalar = cpp_scalar_type<Bundle<SharedBundle>>();
    const auto &scalar_alias = cpp_scalar_type<Bundle<SharedBundleAlias>>();
    const auto &time_series = TSB<SharedBundle>::type();
    const auto &time_series_alias = TSB<SharedBundleAlias>::type();
    const auto &scalar_schema = static_cast<const ResolvedHierarchicalScalarType &>(scalar).schema();
    const auto &scalar_alias_schema = static_cast<const ResolvedHierarchicalScalarType &>(scalar_alias).schema();

    CHECK(&scalar == &scalar_alias);
    CHECK(scalar_schema.identity() == scalar_alias_schema.identity());
    CHECK(time_series.schema().identity() == time_series_alias.schema().identity());
    CHECK(time_series.schema().identity() == scalar_schema.identity());
    CHECK(&scalar != &cpp_scalar_type<Bundle<OtherSharedBundle>>());

    const auto &scalar_derived = cpp_scalar_type<Bundle<ScalarDerivedBundle>>();
    const auto &scalar_derived_alias = cpp_scalar_type<Bundle<ScalarDerivedBundleAlias>>();
    const auto &scalar_derived_schema =
        static_cast<const ResolvedHierarchicalScalarType &>(scalar_derived).schema();
    const auto &scalar_derived_alias_schema =
        static_cast<const ResolvedHierarchicalScalarType &>(scalar_derived_alias).schema();
    CHECK(&scalar_derived == &scalar_derived_alias);
    CHECK(scalar_derived_schema.identity() == scalar_derived_alias_schema.identity());
    REQUIRE(scalar_derived_schema.base() != nullptr);
    REQUIRE(scalar_derived_alias_schema.base() != nullptr);
    CHECK(scalar_derived_schema.base()->identity() == scalar_derived_alias_schema.base()->identity());

    const auto &derived = TSB<DerivedBundle>::type();
    const auto &derived_alias = TSB<DerivedBundleAlias>::type();
    const auto &base = TSB<BaseBundle>::type();
    const auto &base_alias = TSB<BaseBundleAlias>::type();
    REQUIRE(derived.schema().base() != nullptr);
    REQUIRE(derived_alias.schema().base() != nullptr);
    CHECK(derived.schema().identity() == derived_alias.schema().identity());
    CHECK(derived.schema().base()->identity() == derived_alias.schema().base()->identity());
    CHECK(base.schema().identity() == base_alias.schema().identity());
}

TEST_CASE("explicit time series fields remain time series fields",
          "[feature:type-system][series:tsb][schema:named][declaration:concrete]") {
    STATIC_CHECK_FALSE(details::hierarchical_scalar_schema_supported<BaseBundle>);
    STATIC_CHECK_FALSE(scalar_declaration_traits<Bundle<BaseBundle>>::supports_time_series);
    STATIC_CHECK(details::supported_time_series<TSB<BaseBundle>>);
    CHECK(&TSB<BaseBundle>::type().item_type(0) == &TS<i64>::type());
}

TEST_CASE("invalid shared-schema fields are rejected without instantiating a projection",
          "[feature:type-system][series:tsb][schema:named][declaration:concrete]") {
    STATIC_CHECK_FALSE(details::hierarchical_scalar_schema_supported<InvalidBundle>);
    STATIC_CHECK_FALSE(details::supported_time_series<TSB<InvalidBundle>>);
}

TEST_CASE("a time series bundle type derives an unnamed schema from resolved fields",
          "[type_system][tsb][series:tsb][feature:type-system][schema:unnamed][guarantee:final]") {
    const auto fields = std::array{
        SchemaField{util::symbol{"count"}, &TS<i64>::type()},
        SchemaField{util::symbol{"value"}, &TS<float>::type()},
        SchemaField{util::symbol{"reference"}, &REF<TS<float>>::type()},
    };

    const auto &type = TimeSeriesBundleType::from_fields(fields, TimeSeriesGuarantee::final);

    CHECK(type.item_count() == 3);
    CHECK(type.guarantee().value() == TimeSeriesGuarantee::final);
    CHECK(type.item_type(0).guarantee().value() == TimeSeriesGuarantee::final);
    CHECK(&type.item_type(2) == &REF<TS<float>, TimeSeriesGuarantee::final>::type());
}

TEST_CASE("a time series bundle type requires concrete fields",
          "[type_system][tsb][series:tsb][feature:type-system][schema:unnamed][declaration:generic]") {
    const auto null_field = std::array{SchemaField{util::symbol{"value"}, nullptr}};
    const auto unresolved_field = std::array{SchemaField{util::symbol{"value"}, &TS<SCALAR>::type()}};
    const auto duplicate_fields = std::array{
        SchemaField{util::symbol{"value"}, &TS<i64>::type()},
        SchemaField{util::symbol{"value"}, &TS<float>::type()},
    };

    CHECK_THROWS_WITH(TimeSeriesBundleType::from_fields(null_field),
                      "a time series bundle type requires resolved time-series fields");
    CHECK_THROWS_WITH(TimeSeriesBundleType::from_fields(unresolved_field),
                      "a time series bundle type requires resolved time-series fields");
    CHECK_THROWS_WITH(TimeSeriesBundleType::from_fields(duplicate_fields), "a schema has duplicate field names");
}

namespace {

template <template <typename, auto...> typename Field> struct OrdinaryBundle {
    Field<TS<i64, TimeSeriesGuarantee::ordinary>> value;
};

} // namespace

TEST_CASE("a bundle guarantee strengthens its field guarantees",
          "[type_system][tsb][series:tsb][feature:type-system][schema:named]"
          "[guarantee:ordinary][guarantee:final]") {
    const auto &type = TSB<OrdinaryBundle, TimeSeriesGuarantee::final>::type();

    CHECK(type.item_type(0).guarantee().value() == TimeSeriesGuarantee::final);
}

TEST_CASE("bundle declarations remain generic when a field guarantee is unresolved",
          "[type_system][tsb][reference][series:tsb][feature:type-system][declaration:generic]"
          "[guarantee:ordinary]") {
    const auto &bundle = TSB<UnresolvedFieldBundle>::type();
    const auto &reference = static_cast<const TimeSeriesReferenceType &>(REF<TSB<UnresolvedFieldBundle>>::type());

    CHECK_FALSE(bundle.is_resolved());
    CHECK_FALSE(reference.is_resolved());
    CHECK_FALSE(reference.target_type().is_resolved());

    const auto fields = std::array{SchemaField{util::symbol{"value"}, &TS<i64, TimeSeriesGuarantee::final>::type()}};
    const auto &guarantee = details::guarantee_variable_instance<guarantee_variable<"G1">>();
    const auto declared_variables = std::vector<const Variable *>{};
    const auto bindings = std::array{SchemaBinding{guarantee.name(), TimeSeriesGuarantee::final}};
    const auto &schema =
        hg::schema(util::symbol{"UnresolvedFieldBundle"},
                   std::type_index{typeid(UnresolvedFieldBundle<details::schema_identity_field>)}, nullptr, fields,
                   {}, {}, declared_variables, bindings);
    const auto &concrete = time_series_bundle_type(schema, TimeSeriesGuarantee::ordinary);

    auto bundle_type_map = TypeMap{};
    REQUIRE(bundle.match(concrete, bundle_type_map));
    CHECK(&bundle.resolve(bundle_type_map) == &concrete);

    auto reference_type_map = TypeMap{};
    REQUIRE(reference.match(concrete, reference_type_map));
    const auto &resolved_reference =
        static_cast<const TimeSeriesReferenceType &>(reference.resolve(reference_type_map));
    CHECK(&resolved_reference.target_type() == &concrete);
}

TEST_CASE("an unnamed bundle matches a compatible named schema",
          "[type_system][tsb][series:tsb][feature:type-system][schema:unnamed]") {
    const auto &parameter = static_cast<const TimeSeriesBundleType &>(
        details::time_series_type_for<BundleTypeScope, 0, TimeSeriesTypeRole::input, TSB<BaseBundle>>(
            TimeSeriesGuarantee::ordinary));
    const auto &count = TS<i64>::type();
    const auto fields = std::array{SchemaField{util::symbol{"count"}, &count}};
    const auto &argument = time_series_bundle_type(anonymous_schema(fields), TimeSeriesGuarantee::ordinary);
    auto type_map = TypeMap{};

    CHECK(parameter.match(argument, type_map));
}

TEST_CASE("bundle field policies preserve inherited member access",
          "[type_system][tsb][series:tsb][feature:type-system][schema:named]") {
    auto bundle = DerivedBundle<TestField>{};
    bundle.count.value = 1;
    bundle.value.value = 2;

    CHECK(bundle.count.value == 1);
    CHECK(bundle.value.value == 2);
}

namespace {

template <template <typename, auto...> typename Field> struct RedefinedBundle : bundle_extends<BaseBundle, Field> {
    Field<TS<i64>> count;
    Field<TS<float>> value;
};

} // namespace

TEST_CASE("a redefined bundle field keeps its inherited position",
          "[type_system][tsb][series:tsb][inheritance][feature:type-system][schema:named]") {
    const auto &type = TSB<RedefinedBundle>::type();

    REQUIRE(type.item_count() == 2);
    CHECK(type.item_name(0).text() == "count");
    CHECK(type.item_name(1).text() == "value");
    CHECK(details::bundle_field_index<"count", RedefinedBundle> == 0);
    CHECK(details::bundle_field_index<"value", RedefinedBundle> == 1);
}

namespace {

template <template <typename, auto...> typename Field> struct GenericBundle {
    Field<TS<SCALAR>> value;
};

} // namespace

TEST_CASE("bundle matching resolves generic field types",
          "[type_system][tsb][series:tsb][generic][declaration:generic][feature:type-system]") {
    const auto &parameter = static_cast<const TimeSeriesBundleType &>(
        details::time_series_type_for<BundleTypeScope, 0, TimeSeriesTypeRole::input, TSB<GenericBundle>>(
            TimeSeriesGuarantee::ordinary));
    const auto &value = TS<i64>::type();
    const auto fields = std::array{SchemaField{util::symbol{"value"}, &value}};
    const auto &argument = time_series_bundle_type(anonymous_schema(fields), TimeSeriesGuarantee::ordinary);
    auto type_map = TypeMap{};

    REQUIRE(parameter.match(argument, type_map));
    const auto &resolved = static_cast<const TimeSeriesBundleType &>(parameter.resolve(type_map));
    CHECK(&resolved.item_type(0) == &value);
}

TEST_CASE("a bundle schema variable participates in type resolution",
          "[type_system][tsb][series:tsb][generic][declaration:generic][feature:type-system]"
          "[schema:generic]") {
    const auto &parameter = static_cast<const TimeSeriesBundleType &>(
        details::time_series_type_for<BundleTypeScope, 0, TimeSeriesTypeRole::input, TSB<SCHEMA>>(
            TimeSeriesGuarantee::ordinary));
    const auto &argument = TSB<DerivedBundle>::type();
    auto type_map = TypeMap{};

    CHECK(parameter.item_count() == std::dynamic_extent);
    REQUIRE(parameter.match(argument, type_map));
    const auto &variable = dynamic_cast<const Variable &>(parameter.schema_type());
    const auto *mapping = type_map.find(variable);
    REQUIRE(mapping != nullptr);
    CHECK(std::get<const hg::Type *>(*mapping) == &argument.schema());
    CHECK(&parameter.resolve(type_map) == &argument);
}

TEST_CASE("repeated bundle schema variables require the same schema",
          "[type_system][tsb][series:tsb][generic][declaration:generic][feature:type-system]"
          "[schema:generic]") {
    const auto &first = details::time_series_type_for<BundleTypeScope, 0, TimeSeriesTypeRole::input, TSB<SCHEMA>>(
        TimeSeriesGuarantee::ordinary);
    const auto &second = details::time_series_type_for<BundleTypeScope, 1, TimeSeriesTypeRole::input, TSB<SCHEMA>>(
        TimeSeriesGuarantee::ordinary);
    const auto &derived = TSB<DerivedBundle>::type();
    const auto &base = TSB<BaseBundle>::type();
    auto type_map = TypeMap{};

    REQUIRE(first.match(derived, type_map));
    CHECK(second.match(derived, type_map));
    CHECK_FALSE(second.match(base, type_map));
}

namespace {

template <template <typename, auto...> typename Field> struct UnrelatedBundle {
    Field<TS<i64>> count;
};

} // namespace

TEST_CASE("named bundles with the same fields remain nominally distinct",
          "[type_system][tsb][series:tsb][feature:type-system][schema:named]") {
    const auto &parameter = static_cast<const TimeSeriesBundleType &>(
        details::time_series_type_for<BundleTypeScope, 0, TimeSeriesTypeRole::input, TSB<BaseBundle>>(
            TimeSeriesGuarantee::ordinary));
    const auto &argument = TSB<UnrelatedBundle>::type();
    auto type_map = TypeMap{};

    CHECK_FALSE(parameter.match(argument, type_map));
}

namespace {

template <template <typename, auto...> typename Field>
struct IncompatibleRedefinedBundle : bundle_extends<BaseBundle, Field> {
    Field<TS<float>> count;
};

} // namespace

TEST_CASE("a redefined bundle field must be narrower",
          "[type_system][tsb][series:tsb][inheritance][feature:type-system][schema:named]") {
    CHECK_THROWS_AS(TSB<IncompatibleRedefinedBundle>::type(), std::invalid_argument);
}
