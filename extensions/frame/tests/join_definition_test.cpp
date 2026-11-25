#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "join_definition.hpp"

#include <array>
#include <string>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;
using namespace hg::frame::details;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;

TEST_CASE("join column resolution keeps sparse matching components separate from output routes",
          "[feature:wiring][schema:unnamed][declaration:runtime]") {
    const auto position_fields = std::array{
        SchemaField{symbol{"account_id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"quantity"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"unselected"}, &cpp_scalar_type<double>()}};
    const auto quote_fields = std::array{
        SchemaField{symbol{"account"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"venue"}, &cpp_scalar_type<symbol>()},
        SchemaField{symbol{"bid"}, &cpp_scalar_type<double>()}};
    const auto order_fields = std::array{
        SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"market"}, &cpp_scalar_type<symbol>()},
        SchemaField{symbol{"active"}, &cpp_scalar_type<bool>()}};
    const auto schemas = std::array{
        &anonymous_schema(position_fields, key_metadata<"account_id">()),
        &anonymous_schema(quote_fields, key_metadata<"account", "venue">()),
        &anonymous_schema(order_fields, key_metadata<"id">())};
    const auto matching = std::array{
        JoinColumnMapping{symbol{"account"}, {{0, symbol{"account_id"}}, {1, symbol{"account"}}}},
        JoinColumnMapping{symbol{"venue"}, {{1, symbol{"venue"}}, {2, symbol{"market"}}}}};
    const auto columns = std::array{
        JoinColumnMapping{symbol{"position"}, {{0, symbol{"quantity"}}}},
        JoinColumnMapping{symbol{"position_copy"}, {{0, symbol{"quantity"}}}},
        JoinColumnMapping{symbol{"bid"}, {{1, symbol{"bid"}}}},
        JoinColumnMapping{symbol{"active"}, {{2, symbol{"active"}}}}};
    const auto keys = std::array{symbol{"venue"}, symbol{"account"}};

    const auto result = resolve_join_columns(schemas, matching, columns, keys);
    REQUIRE(result.inputs.size() == 3);
    REQUIRE(result.matching.size() == 2);
    REQUIRE(result.inputs[0].matching.size() == 1);
    CHECK(result.inputs[0].matching[0].component == 0);
    CHECK(result.inputs[0].matching[0].column == 0);
    REQUIRE(result.inputs[1].matching.size() == 2);
    CHECK(result.inputs[1].matching[1].component == 1);
    CHECK(result.inputs[1].matching[1].column == 1);
    REQUIRE(result.inputs[2].matching.size() == 1);
    CHECK(result.inputs[2].matching[0].component == 1);
    CHECK(result.inputs[2].matching[0].column == 1);
    CHECK(result.inputs[0].matching_unique);
    CHECK(result.inputs[1].matching_unique);
    CHECK_FALSE(result.inputs[2].matching_unique);
    REQUIRE(result.columns.size() == 6);
    CHECK(result.key_columns == std::vector<std::size_t>{0, 1});
    CHECK(result.columns[0].matching_component == 1);
    CHECK(result.columns[1].matching_component == 0);
    CHECK(result.columns[0].sources.empty());
    CHECK(result.columns[1].sources.empty());
    for (const auto column : {2, 3}) {
        REQUIRE(result.columns[column].sources.size() == 1);
        CHECK(result.columns[column].sources[0].input == 0);
        CHECK(result.columns[column].sources[0].column == 1);
        CHECK_FALSE(result.columns[column].matching_component);
    }
    const auto &schema = result.resolve_schema(key_metadata<"venue", "account">());
    const auto names = std::array{"venue", "account", "position", "position_copy", "bid", "active"};
    REQUIRE(schema.field_count() == names.size());
    for (auto index = std::size_t{}; index != names.size(); ++index)
        CHECK(schema.field(index).name == symbol{names[index]});
    CHECK(schema.field(0).type == &cpp_scalar_type<symbol>());
    CHECK(schema.field(1).type == &cpp_scalar_type<i64>());
    CHECK(schema.find(symbol{"unselected"}) == nullptr);
}

TEST_CASE("join column resolution supports each matching and payload scalar type",
          "[feature:wiring][schema:unnamed][declaration:runtime][scalar:generic]") {
    const auto matching = std::array{
        JoinColumnMapping{symbol{"key"}, {{0, symbol{"key"}}, {1, symbol{"key"}}}}};
    const auto columns = std::array{
        JoinColumnMapping{symbol{"flag"}, {{0, symbol{"flag"}}}},
        JoinColumnMapping{symbol{"number"}, {{0, symbol{"number"}}}},
        JoinColumnMapping{symbol{"price"}, {{1, symbol{"price"}}}},
        JoinColumnMapping{symbol{"text"}, {{1, symbol{"text"}}}},
        JoinColumnMapping{symbol{"code"}, {{1, symbol{"code"}}}}};
    const auto keys = std::array{symbol{"key"}};
    for (const auto *key_type : {&cpp_scalar_type<i64>(), &cpp_scalar_type<string>(), &cpp_scalar_type<symbol>()}) {
        const auto fields = std::array{
            SchemaField{symbol{"key"}, key_type},
            SchemaField{symbol{"flag"}, &cpp_scalar_type<bool>()},
            SchemaField{symbol{"number"}, &cpp_scalar_type<i64>()},
            SchemaField{symbol{"price"}, &cpp_scalar_type<double>()},
            SchemaField{symbol{"text"}, &cpp_scalar_type<string>()},
            SchemaField{symbol{"code"}, &cpp_scalar_type<symbol>()}};
        const auto &schema = anonymous_schema(fields, key_metadata<"key">());
        const auto schemas = std::array{&schema, &schema};
        const auto result = resolve_join_columns(schemas, matching, columns, keys);
        const auto &output = result.resolve_schema(key_metadata<"key">());
        REQUIRE(output.field_count() == fields.size());
        for (auto index = std::size_t{}; index != fields.size(); ++index)
            CHECK(output.field(index).type == fields[index].type);
    }
}

TEST_CASE("join column resolution reports invalid matching types and column mappings",
          "[feature:wiring][schema:unnamed][declaration:runtime]") {
    const auto fields = std::array{
        SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"venue"}, &cpp_scalar_type<symbol>()},
        SchemaField{symbol{"price"}, &cpp_scalar_type<double>()},
        SchemaField{symbol{"active"}, &cpp_scalar_type<bool>()}};
    const auto &schema = anonymous_schema(fields);
    const auto schemas = std::array{&schema, &schema};
    const auto check_matching = [&](std::vector<JoinColumnMapping> matching, std::string_view message) {
        CHECK_THROWS_MATCHES(resolve_join_columns(schemas, matching, {}, {}), WiringError,
                             MessageMatches(ContainsSubstring(std::string{message})));
    };
    check_matching({{symbol{"account"}, {{0, symbol{"id"}}, {1, symbol{"venue"}}}}},
                   "must have the same scalar type (matching component 'account', source 'venue' in input 1)");
    for (const auto column : {"price", "active"}) {
        const auto message = "must be i64, date_t, date_time_t, string, or symbol (matching component 'account', source '" +
                             std::string{column} + "' in input 0)";
        check_matching({{symbol{"account"}, {{0, symbol{column}}}}}, message);
    }
    check_matching({{symbol{"account"}, {{0, symbol{"missing"}}}}}, "unknown source column 'missing'");
    check_matching({{symbol{"account"}, {}}}, "matching component 'account' has no source");
    check_matching({{symbol{"account"}, {{0, symbol{"id"}}, {0, symbol{"id"}}}}},
                   "matching component 'account' has more than one source in input 0");
    check_matching({{symbol{"account"}, {{0, symbol{"id"}}}}, {symbol{"account"}, {{1, symbol{"id"}}}}},
                   "repeats matching component 'account'");

    const auto matching = std::array{JoinColumnMapping{symbol{"account"}, {{0, symbol{"id"}}}}};
    const auto keys = std::array{symbol{"account"}};
    const auto check_columns = [&](std::vector<JoinColumnMapping> columns, std::string_view message) {
        CHECK_THROWS_MATCHES(resolve_join_columns(schemas, matching, columns, keys), WiringError,
                             MessageMatches(ContainsSubstring(std::string{message})));
    };
    check_columns({{symbol{"account"}, {{0, symbol{"price"}}}}}, "duplicate output column name 'account'");
    check_columns({{symbol{"value"}, {{0, symbol{"price"}}}}, {symbol{"value"}, {{1, symbol{"price"}}}}},
                  "duplicate output column name 'value'");
    check_columns({{symbol{"value"}, {{0, symbol{"missing"}}}}}, "output column 'value' names unknown source column");
    check_columns({{symbol{"value"}, {}}}, "output column 'value' has no source");
    check_columns({{symbol{"value"}, {{0, symbol{"price"}}, {1, symbol{"id"}}}}},
                  "output column 'value' sources must have the same scalar type");
    const auto unknown_key = std::array{symbol{"missing"}};
    CHECK_THROWS_MATCHES(resolve_join_columns(schemas, matching, {}, unknown_key), WiringError,
                         MessageMatches(ContainsSubstring("output key names unknown matching component 'missing'")));
}

TEST_CASE("join schema resolution preserves requested identity and checks fields and key metadata",
          "[feature:wiring][schema:named][schema:unnamed][declaration:runtime]") {
    const auto fields = std::array{
        SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &source_schema = anonymous_schema(fields);
    const auto schemas = std::array{&source_schema};
    const auto matching = std::array{JoinColumnMapping{symbol{"id"}, {{0, symbol{"id"}}}}};
    const auto columns = std::array{JoinColumnMapping{symbol{"price"}, {{0, symbol{"price"}}}}};
    const auto keys = std::array{symbol{"id"}};
    const auto definition = resolve_join_columns(schemas, matching, columns, keys);
    const auto metadata = key_metadata<"id">();
    const auto &requested = schema(symbol{"RequestedJoinOutput"}, new_runtime_schema_id(), nullptr, fields, metadata);
    CHECK(&definition.resolve_schema(metadata, &requested) == &requested);

    const auto check_schema = [&](std::vector<SchemaField> requested_fields, SchemaMetadata requested_metadata,
                                  std::string_view message) {
        const auto &candidate = anonymous_schema(requested_fields, requested_metadata);
        CHECK_THROWS_MATCHES(definition.resolve_schema(metadata, &candidate), WiringError,
                             MessageMatches(ContainsSubstring(std::string{message})));
    };
    check_schema({fields[1], fields[0]}, metadata, "output schema fields do not match");
    check_schema({fields[0], {symbol{"price"}, &cpp_scalar_type<i64>()}}, metadata,
                 "output schema fields do not match");
    check_schema({fields[0], {symbol{"price"}, &cpp_scalar_type<double>(), true}}, metadata,
                 "output schema fields do not match");
    check_schema({fields[0]}, metadata, "different number of columns");
    check_schema({fields[0], fields[1]}, {}, "incompatible key metadata");
}

TEST_CASE("multi join view resolution proves ordered domain keys and borrows domain aliases",
          "[feature:wiring][feature:time-series-view][schema:unnamed][declaration:runtime]") {
    const auto &integer = cpp_scalar_type<i64>();
    const auto &partial = anonymous_schema(std::array{SchemaField{symbol{"account"}, &integer},
        SchemaField{symbol{"value"}, &integer}}, key_metadata<"account">());
    const auto &domain = anonymous_schema(std::array{SchemaField{symbol{"market"}, &integer},
        SchemaField{symbol{"value"}, &integer}, SchemaField{symbol{"account_id"}, &integer}},
        key_metadata<"account_id", "market">());
    const auto &other = anonymous_schema(std::array{SchemaField{symbol{"venue"}, &integer},
        SchemaField{symbol{"value"}, &integer}}, key_metadata<"venue">());
    auto definition = resolve_join_columns(std::array{&partial, &domain, &other},
        std::array{JoinColumnMapping{symbol{"account"}, {{0, symbol{"account"}}, {1, symbol{"account_id"}}}},
                   JoinColumnMapping{symbol{"venue"}, {{1, symbol{"market"}}, {2, symbol{"venue"}}}}},
        std::array{JoinColumnMapping{symbol{"partial"}, {{0, symbol{"value"}}}},
                   JoinColumnMapping{symbol{"domain"}, {{1, symbol{"value"}}}},
                   JoinColumnMapping{symbol{"alias"}, {{1, symbol{"value"}}}},
                   JoinColumnMapping{symbol{"other"}, {{2, symbol{"value"}}}}},
        std::array{symbol{"account"}, symbol{"venue"}});
    CHECK_FALSE(definition.view);
    definition.resolve_view(std::array{JoinInputMode::outer, JoinInputMode::inner, JoinInputMode::outer});
    REQUIRE(definition.view);
    CHECK(definition.view->domain_input == 1);
    CHECK_FALSE(definition.view->filtering);
    CHECK(definition.view->projection == std::vector<std::size_t>{2, 0, 0, 1, 1, 0});
    CHECK(definition.view->computed_columns == std::vector<std::size_t>{2, 5});
    definition.resolve_view(std::array{JoinInputMode::inner, JoinInputMode::inner, JoinInputMode::outer});
    REQUIRE(definition.view);
    CHECK(definition.view->domain_input == 1);
    CHECK(definition.view->filtering);
    definition.resolve_view(std::array{JoinInputMode::outer, JoinInputMode::outer, JoinInputMode::outer});
    CHECK_FALSE(definition.view);
}

TEST_CASE("multi join view resolution rejects incomplete reordered and unproven source keys",
          "[feature:wiring][feature:time-series-view][schema:unnamed][declaration:runtime]") {
    const auto &integer = cpp_scalar_type<i64>();
    const auto fields = std::array{SchemaField{symbol{"account"}, &integer},
        SchemaField{symbol{"venue"}, &integer}, SchemaField{symbol{"extra"}, &integer}};
    const auto matching = std::array{
        JoinColumnMapping{symbol{"account"}, {{0, symbol{"account"}}, {1, symbol{"account"}}}},
        JoinColumnMapping{symbol{"venue"}, {{0, symbol{"venue"}}, {1, symbol{"venue"}}}}};
    const auto &unique = anonymous_schema(fields, key_metadata<"account", "venue">());
    for (const auto metadata : {SchemaMetadata{}, key_metadata<"account">(),
                               key_metadata<"account", "venue", "extra">(), key_metadata<"venue", "account">()}) {
        const auto &candidate = anonymous_schema(fields, metadata);
        auto definition = resolve_join_columns(std::array{&candidate, &unique}, matching, {},
            std::array{symbol{"account"}, symbol{"venue"}});
        definition.resolve_view(std::array{JoinInputMode::inner, JoinInputMode::outer});
        CHECK_FALSE(definition.view);
    }
    const auto &unproven = anonymous_schema(fields, key_metadata<"extra">());
    auto definition = resolve_join_columns(std::array{&unique, &unproven}, matching, {},
        std::array{symbol{"account"}, symbol{"venue"}});
    definition.resolve_view(std::array{JoinInputMode::inner, JoinInputMode::outer});
    CHECK_FALSE(definition.view);

    const auto &partial = anonymous_schema(fields, key_metadata<"account">());
    definition = resolve_join_columns(std::array{&partial, &unique},
        std::array{JoinColumnMapping{symbol{"account"}, {{0, symbol{"account"}}, {1, symbol{"account"}}}},
                   JoinColumnMapping{symbol{"venue"}, {{1, symbol{"venue"}}}}}, {},
        std::array{symbol{"account"}});
    definition.resolve_view(std::array{JoinInputMode::inner, JoinInputMode::outer});
    CHECK_FALSE(definition.view);
}

} // namespace
