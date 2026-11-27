#include <hg/frame/frame.hpp>
#include <hg/hg.hpp>
#include <hg/scalar/value.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/format.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

using namespace hg;
using namespace hg::frame;

namespace {
template <template <typename, auto...> typename Field> struct Measures {
    Field<i64> total;
    Field<double> average;
};
template <template <typename, auto...> typename Field> struct ExtendedMeasures : schema_extends<Measures, Field> {
    Field<i64> count;
};
template <template <typename, auto...> typename Field> struct Accounts {
    Field<i64> account;
    Field<Dict<symbol, Bundle<Measures>>> venues;
};
template <template <typename, auto...> typename Field> struct DerivedAccounts {
    Field<Dict<symbol, Bundle<ExtendedMeasures>>> venues;
};
template <template <typename, auto...> typename Field> struct GenericLeaf {
    Field<SCALAR> venues;
};
template <template <typename, auto...> typename Field> struct GenericMeasures {
    Field<SCALAR> total;
    Field<double> average;
};
template <template <typename, auto...> typename Field> struct GenericGroups {
    Field<Dict<symbol, Bundle<GenericMeasures>>> venues;
};
}

TEST_CASE("frame dictionary groups project ordinary collection types", "[feature:type-system][declaration:concrete]") {
    const auto &frame = static_cast<const FrameSeriesType &>(TSF<Accounts>::type());
    const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(frame.item_type(1));
    const auto &bundle = static_cast<const TimeSeriesBundleType &>(dictionary.value_type());
    CHECK(&dictionary.key_type() == &cpp_scalar_type<symbol>());
    CHECK(bundle.schema().identity() == static_cast<const Schema &>(static_cast<const HierarchicalScalarType &>(
        cpp_scalar_type<Bundle<Measures>>()).schema_type()).identity());
    using Projected = typename frame::details::FrameFieldDeclaration<Dict<symbol, Bundle<Measures>>>::series_type;
    auto types = TypeMap{};
    CHECK(Projected::type().match(dictionary, types));
    using Derived = typename frame::details::FrameFieldDeclaration<Dict<symbol, Bundle<ExtendedMeasures>>>::series_type;
    const auto &derived_frame = static_cast<const FrameSeriesType &>(TSF<DerivedAccounts>::type());
    CHECK(Derived::type().match(derived_frame.item_type(0), types));
}

TEST_CASE("dictionary frame leaves share row membership", "[feature:time-series-storage][scalar:dict][transition:addition]") {
    auto memory = allocator{};
    auto frame = NativeFrame<Accounts>{};
    auto release = util::scope_exit{[&]() noexcept { frame.release(memory); }};
    const auto time = MIN_DT + std::chrono::microseconds{1};
    const auto first = frame.add(Row<Accounts>{.account = i64{1}, .venues = std::nullopt}, time, memory);
    const auto measures = bundle<Measures>(memory, i64{12}, 2.5);
    const auto venues = ScalarValue<Dict<symbol, Bundle<Measures>>>{
        std::array{std::pair{symbol{"X"}, measures.view()}}};
    const auto second = frame.add(Row<Accounts>{.account = i64{2}, .venues = venues.view().value()}, time, memory);
    auto storage = frame::details::frame_read_storage(frame.core(), nullptr, nullptr);
    const auto group = storage.field(1).at(symbol{"X"});
    const auto total = group.field("total").column<i64>();
    CHECK(total.size() == 2);
    CHECK_FALSE(total.cell(0).has_value());
    CHECK(total.cell(1) == i64{12});
    CHECK_THROWS_AS(group.field("total").size(), std::invalid_argument);
    CHECK_THROWS_AS(frame.core().add_batch(std::span<const ColumnBatch<>>{}, std::span<row_id_t>{}, time, memory),
                    std::invalid_argument);
    CHECK_THROWS_AS(FrameView<Accounts>{}.field(0), std::logic_error);
    const auto child = storage.field(1);
    CHECK_THROWS_AS(child.at(i64{0}), std::invalid_argument);
    auto key_count = std::size_t{};
    const auto count_key = [&](const ScalarData &) { ++key_count; };
    child.for_each_key(count_key);
    CHECK(key_count == 1);
    auto input = TimeSeriesInputData{*frame.core().layout().fields[1].column_runtime,
                                     child.last_updated(), frame.core().column_storage(1), true};
    using Projected = typename frame::details::FrameFieldDeclaration<Dict<symbol, Bundle<Measures>>>::series_type;
    auto typed = In<Projected>{input};
    CHECK(typed.size() == 1);
    CHECK(frame.erase(first, time + std::chrono::microseconds{1}, memory));
    CHECK(frame.contains(second));
}

namespace {
template <template <typename, auto...> typename Field> struct Detail {
    Field<i64> total;
    Field<string> text;
};
template <template <typename, auto...> typename Field> struct Region {
    Field<double> value;
    Field<Dict<symbol, Bundle<Detail>>> venues;
};
template <template <typename, auto...> typename Field> struct DeepAccounts {
    Field<i64> account;
    Field<Dict<symbol, Bundle<Region>>> regions;
    Field<Dict<symbol, i64>> flags;
    Field<Bundle<Measures>> totals;
};
template <template <typename, auto...> typename Field> struct StringAccounts {
    Field<string> text;
    Field<Dict<string, Bundle<Detail>>> venues;
};
template <template <typename, auto...> typename Field> struct UnrelatedMeasures {
    Field<i64> total;
    Field<double> average;
};
template <template <typename, auto...> typename Field> struct Recursive {
    Field<Dict<symbol, Bundle<Recursive>>> children;
};
struct DeepState {
    std::array<row_id_t, 2> rows{};
};
struct DeepSource {
    In<TS<i64>> cycle;
    State<DeepState> state;
    Out<TSF<DeepAccounts>> output;

    void evaluate() const {
        const auto leaf = [&] {
            return output.field("regions").insert(symbol{"EU"}).field("venues").insert(symbol{"X"});
        };
        switch (*cycle) {
        case 0:
            state->rows[0] = output.add(Row<DeepAccounts>{.account = 1, .regions = std::nullopt, .flags = std::nullopt, .totals = std::nullopt});
            state->rows[1] = output.add(Row<DeepAccounts>{.account = 2, .regions = std::nullopt, .flags = std::nullopt, .totals = std::nullopt});
            return;
        case 1: {
            const auto group = leaf();
            group.field("total").set<i64>(state->rows[0], 12);
            const auto text = std::string(128, 'a');
            const auto source = ColumnBatchSource<string>{&text,
                [](const void *context, std::size_t) noexcept {
                    return std::string_view{*static_cast<const std::string *>(context)};
                }, 0};
            group.field("text").set_batch<string>(state->rows,
                ColumnBatch<string>{0, 2, source, ColumnBatchValidity::all_valid()});
            output.field("flags").insert(symbol{"active"}).set<i64>(state->rows[1], 7);
            output.field("totals").field("total").set<i64>(state->rows[0], 100);
            return;
        }
        case 2:
            output.set(state->rows[0], RowPatch<DeepAccounts>{.account = 3});
            leaf().field("total").set<i64>(state->rows[0], std::nullopt);
            leaf().field("total").set<i64>(state->rows[1], 22);
            return;
        case 3: {
            const auto venues = output.field("regions").insert(symbol{"EU"}).field("venues");
            static_cast<void>(venues.erase(symbol{"X"}));
            venues.insert(symbol{"X"}).field("total").set<i64>(state->rows[0], 31);
            return;
        }
        case 4:
            static_cast<void>(output.erase(state->rows[0]));
            state->rows[0] = output.add(Row<DeepAccounts>{.account = 4, .regions = std::nullopt, .flags = std::nullopt, .totals = std::nullopt});
            leaf().field("total").set<i64>(state->rows[0], 41);
            return;
        case 5:
            output.clear();
            return;
        case 6:
            state->rows[0] = output.add(Row<DeepAccounts>{.account = 6, .regions = std::nullopt, .flags = std::nullopt, .totals = std::nullopt});
            leaf().field("total").set<i64>(state->rows[0], 61);
            return;
        case 7:
            output.invalidate();
            return;
        case 8:
            state->rows[0] = output.add(Row<DeepAccounts>{.account = 8, .regions = std::nullopt, .flags = std::nullopt, .totals = std::nullopt});
            leaf().field("total").set<i64>(state->rows[0], 81);
            return;
        case 9:
            static_cast<void>(leaf());
            return;
        case 10: {
            const auto key = symbol{"X"};
            const auto borrowed = Scalar<symbol>::from(key);
            const auto venues = output.field("regions").insert(symbol{"EU"}).field("venues");
            CHECK(venues.erase(borrowed));
            CHECK_FALSE(venues.erase(Scalar<>::from(borrowed)));
            return;
        }
        default:
            return;
        }
    }
};
}

TEST_CASE("frame structural schemas preserve names and reject recursive groups", "[feature:type-system][schema:named]") {
    STATIC_CHECK_FALSE(frame::details::FrameFieldSupported<Bundle<Recursive>>::value);
    STATIC_CHECK_FALSE(frame::details::FrameFieldSupported<Bundle<SCHEMA>>::value);
    using First = typename frame::details::FrameFieldDeclaration<Bundle<Measures>>::series_type;
    using Other = typename frame::details::FrameFieldDeclaration<Bundle<UnrelatedMeasures>>::series_type;
    auto types = TypeMap{};
    CHECK_FALSE(First::type().match(Other::type(), types));
}

TEST_CASE("frame generic fields preserve their projected collection shape", "[feature:type-system][schema:generic]") {
    const auto &groups = anonymous_schema(std::array{
        SchemaField{symbol{"venues"}, &cpp_scalar_type<Dict<symbol, Bundle<Measures>>>()}});
    auto rejected = TypeMap{};
    CHECK_FALSE(TSF<GenericLeaf>::type().match(frame_series_type(groups, TimeSeriesGuarantee::ordinary), rejected));
    CHECK(rejected.find(hg::details::scalar_variable_instance<SCALAR>()) == nullptr);
    const auto &measures = anonymous_schema(std::array{
        SchemaField{symbol{"total"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"average"}, &cpp_scalar_type<double>()}});
    const auto &dictionary = dict_scalar_type(cpp_scalar_type<symbol>(), hierarchical_scalar_type(measures));
    const auto &concrete = anonymous_schema(std::array{SchemaField{symbol{"venues"}, &dictionary}});
    auto accepted = TypeMap{};
    CHECK(TSF<GenericGroups>::type().match(frame_series_type(concrete, TimeSeriesGuarantee::ordinary), accepted));
    CHECK(&hg::details::scalar_variable_instance<SCALAR>().resolve(accepted) == &cpp_scalar_type<i64>());
}

TEST_CASE("restored frame groups follow row slot reuse and compaction",
          "[feature:time-series-storage][series:tsd][transition:removal][transition:resurrection]") {
    auto memory = allocator{};
    auto frame = NativeFrame<DeepAccounts>{};
    auto release = util::scope_exit{[&]() noexcept { frame.release(memory); }};
    const auto initial = MIN_DT + EvaluationTime::duration{1};
    const auto changed = initial + EvaluationTime::duration{1};
    const auto first = frame.add(Row<DeepAccounts>{.account = 1, .regions = std::nullopt,
                                                  .flags = std::nullopt, .totals = std::nullopt}, initial, memory);
    const auto second = frame.add(Row<DeepAccounts>{.account = 2, .regions = std::nullopt,
                                                   .flags = std::nullopt, .totals = std::nullopt}, initial, memory);
    const auto gap = frame.add(Row<DeepAccounts>{.account = 3, .regions = std::nullopt,
                                                .flags = std::nullopt, .totals = std::nullopt}, initial, memory);
    const auto last = frame.add(Row<DeepAccounts>{.account = 4, .regions = std::nullopt,
                                                 .flags = std::nullopt, .totals = std::nullopt}, initial, memory);
    const auto region_key = symbol{"EU"};
    const auto venue_key = symbol{"X"};
    const auto region_source = hg::details::make_scalar_source<symbol>(region_key);
    const auto venue_source = hg::details::make_scalar_source<symbol>(venue_key);
    auto &storage = frame.core();
    const auto region = storage.insert_field_key(1, {}, region_source, initial, memory).first;
    const auto dictionary_path = std::array<item_id_t, 2>{region, 1};
    const auto venue = storage.insert_field_key(1, dictionary_path, venue_source, initial, memory).first;
    const auto total_path = std::array<item_id_t, 4>{region, 1, venue, 0};
    const auto text_path = std::array<item_id_t, 4>{region, 1, venue, 1};
    storage.set_field(1, total_path, first, hg::details::make_scalar_source<i64>(10), initial, memory);
    storage.set_field(1, total_path, second, hg::details::make_scalar_source<i64>(20), initial, memory);
    storage.set_field(1, total_path, last, hg::details::make_scalar_source<i64>(30), initial, memory);
    const auto first_text = std::string(128, 'a');
    const auto second_text = std::string(128, 'b');
    storage.set_field(1, text_path, first, hg::details::make_scalar_source<string>(first_text), initial, memory);
    storage.set_field(1, text_path, second, hg::details::make_scalar_source<string>(second_text), initial, memory);
    storage.set_field(1, text_path, last, hg::details::make_scalar_source<string>(second_text), initial, memory);
    const auto first_slot = storage.rows().slot_of(first);
    REQUIRE(storage.erase_field_key(1, dictionary_path, venue_source, changed, memory));
    REQUIRE(frame.erase(first, changed, memory));
    REQUIRE(frame.erase(gap, changed, memory));
    auto expected = std::vector<std::pair<row_id_t, std::optional<i64>>>{{second, 20}, {last, 30}};

    SECTION("a new row reuses a cleared slot") {
        const auto added = frame.add(Row<DeepAccounts>{.account = 3, .regions = std::nullopt,
                                                      .flags = std::nullopt, .totals = std::nullopt}, changed, memory);
        REQUIRE(storage.rows().slot_of(added) == first_slot);
        expected.emplace_back(added, std::nullopt);
    }
    SECTION("compaction relocates retained removed columns") {
        const auto previous_slot = storage.rows().slot_of(last);
        storage.compact(memory);
        REQUIRE(storage.rows().slot_of(last) < previous_slot);
    }
    SECTION("grouped batch copying reuses cleared slots") {
        auto source = NativeFrame<DeepAccounts>{};
        auto release_source = util::scope_exit{[&]() noexcept { source.release(memory); }};
        static_cast<void>(source.add(Row<DeepAccounts>{.account = 3, .regions = std::nullopt,
                                                       .flags = std::nullopt, .totals = std::nullopt}, changed, memory));
        const auto input = frame::details::frame_read_storage(source.core(), nullptr, nullptr);
        REQUIRE(storage.copy_structured(input, changed, memory, true));
        expected = {{storage.rows().id_at(0), std::nullopt}};
    }

    const auto restored_region = storage.insert_field_key(1, {}, region_source, changed, memory).first;
    const auto restored_path = std::array<item_id_t, 2>{restored_region, 1};
    static_cast<void>(storage.insert_field_key(1, restored_path, venue_source, changed, memory));
    const auto view = frame::details::frame_read_storage(storage, nullptr, nullptr);
    const auto restored = view.field(symbol{"regions"}).at(region_key).field("venues").at(venue_key);
    const auto total = restored.field("total");
    const auto text = restored.field("text");
    const auto totals = In<TSC<i64>>{TimeSeriesInputData{total.runtime_type(), total.last_updated(), total.data(), true}};
    const auto texts = In<TSC<string>>{TimeSeriesInputData{text.runtime_type(), text.last_updated(), text.data(), true}};
    REQUIRE(totals.size() == expected.size());
    REQUIRE(texts.size() == expected.size());
    for (const auto &[id, value] : expected) {
        CHECK(totals.cell(id) == value);
        if (value)
            CHECK(texts.cell(id) == second_text);
        else
            CHECK_FALSE(texts.cell(id));
    }
}

TEST_CASE("frame writers preserve flat and nested string source views",
          "[feature:time-series-storage][scalar:string][transition:update]") {
    const auto key = std::string(128, 'k');
    const auto write = node([&](In<TS<i64>> cycle, Out<TSF<StringAccounts>> output) {
        const auto id = output.add(Row<StringAccounts>{.text = std::nullopt, .venues = std::nullopt});
        const auto text = std::string(128, static_cast<char>('a' + *cycle));
        const auto venues = output.field("venues");
        static_cast<void>(venues.insert(std::string_view{"discarded"}));
        CHECK(venues.erase(std::string{"discarded"}));
        output.field("text").set<string>(id, text);
        venues.insert(key).field("text").set<string>(id, text);
    });
    const auto observe = node([&](In<TSF<StringAccounts>> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        const auto flat = input.field<0>();
        const auto groups = input.field<1>();
        REQUIRE(groups.size() == 1);
        const auto nested = groups[std::string_view{key}]->text;
        const auto dictionary = input.extension_descriptor().field(1);
        const auto keys = dictionary.keys();
        REQUIRE(keys.size() == 1);
        CHECK(scalar_cast<string>(keys.front()).value() == key);
        CHECK(dictionary.at(std::string_view{key}).field("text").column<string>().size() == input.size());
        input.for_each_row([&](row_id_t id, std::size_t position) {
            const auto expected = std::string(128, static_cast<char>('a' + position));
            CHECK(flat.cell(id) == expected);
            CHECK(nested.cell(id) == expected);
        });
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) { return observe(write(cycle), cycle); };
    const auto result = run_graph(graph, std::array<i64, 2>{0, 1});
    CHECK(result.equals<i64>({0, 1}));
}

TEST_CASE("dictionary frame copy and typed inputs preserve shared rows through lifecycle changes",
          "[feature:time-series-storage][series:generic][transition:lifecycle]") {
    struct Observation {
        bool valid{};
        bool modified{};
        bool nested_modified{};
        bool nested_rows_match{true};
        bool sibling_rows_match{true};
        bool regions_valid{};
        bool active_flag{};
        std::size_t rows{};
        std::size_t regions{};
        std::vector<std::optional<i64>> totals;
        std::vector<symbol> removed_groups;
        std::optional<i64> removed_total;
        bool removed_rows{};
    };
    auto source_observations = std::vector<Observation>{};
    auto copy_observations = std::vector<Observation>{};
    auto snapshot_memory = allocator{};
    auto snapshot = std::optional<ScalarValue<Frame<DeepAccounts>>>{};
    const auto source = node<DeepSource>();
    const auto copy = node([](In<TSF<DeepAccounts>, optional> input, Out<TSF<DeepAccounts>> output) {
        output.copy_tick(input);
    });
    const auto capture = [&](In<TSF<DeepAccounts>, optional> input, i64 cycle,
                             std::vector<Observation> &observations) {
        auto result = Observation{.valid = input.valid(), .modified = input.modified(), .rows = input.size()};
        result.regions_valid = input.field<1>().valid();
        if (input.valid()) {
            const auto storage = input.extension_descriptor();
            result.removed_rows = storage.removed != nullptr && !storage.removed->empty();
            const auto regions = input.field<1>();
            const auto average = input.field<3>()->average;
            result.sibling_rows_match = average.valid() && average.size() == input.size() &&
                average.row_domain() == input.row_domain();
            result.regions = regions.size();
            result.active_flag = input.field<2>().contains(symbol{"active"});
            if (regions.contains(symbol{"EU"})) {
                const auto value = regions[symbol{"EU"}]->value;
                result.sibling_rows_match = result.sibling_rows_match && value.valid() &&
                    value.size() == input.size() && value.row_domain() == input.row_domain();
                const auto venues = regions[symbol{"EU"}]->venues;
                venues.for_each_removed_key_value([&](const Scalar<symbol> &key, const auto &removed) {
                    result.removed_groups.push_back(key.value());
                    input.for_each_row([&](row_id_t id, std::size_t) { result.removed_total = removed->total.cell(id); });
                });
                if (venues.contains(symbol{"X"})) {
                    const auto total = venues[symbol{"X"}]->total;
                    result.nested_modified = total.modified();
                    result.nested_rows_match = total.size() == input.size() && total.row_domain() == input.row_domain();
                    input.for_each_row([&](row_id_t id, std::size_t) { result.totals.push_back(total.cell(id)); });
                }
            }
            if (cycle == 1 && !snapshot)
                snapshot.emplace(input.value_view(), snapshot_memory);
        }
        observations.push_back(std::move(result));
    };
    const auto observe = node([&](In<TSF<DeepAccounts>, optional> input, In<TSF<DeepAccounts>, optional> copied,
                                  In<TS<i64>> cycle, Out<TS<i64>> output) {
        capture(input, *cycle, source_observations);
        capture(copied, *cycle, copy_observations);
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) {
        const auto value = source(cycle);
        return observe(value, copy(value), cycle);
    };
    static_cast<void>(run_graph(graph, std::array<i64, 12>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}));
    REQUIRE(source_observations.size() == 12);
    REQUIRE(copy_observations.size() == 12);
    for (auto index = std::size_t{}; index != source_observations.size(); ++index) {
        const auto &left = source_observations[index];
        const auto &right = copy_observations[index];
        INFO(index);
        CHECK(left.valid == right.valid);
        CHECK(left.rows == right.rows);
        CHECK(left.regions == right.regions);
        CHECK(left.totals == right.totals);
        CHECK(left.nested_rows_match);
        CHECK(right.nested_rows_match);
        CHECK(left.sibling_rows_match);
        CHECK(right.sibling_rows_match);
    }
    CHECK(source_observations[1].totals == std::vector<std::optional<i64>>{12, std::nullopt});
    CHECK(source_observations[2].totals == std::vector<std::optional<i64>>{std::nullopt, 22});
    CHECK(source_observations[5].rows == 0);
    CHECK(source_observations[5].regions == 1);
    CHECK_FALSE(source_observations[7].valid);
    CHECK_FALSE(copy_observations[7].valid);
    CHECK_FALSE(source_observations[7].regions_valid);
    CHECK_FALSE(copy_observations[7].regions_valid);
    CHECK_FALSE(source_observations[8].active_flag);
    CHECK_FALSE(copy_observations[8].active_flag);
    CHECK_FALSE(source_observations[9].modified);
    CHECK_FALSE(copy_observations[9].modified);
    CHECK_FALSE(source_observations[9].nested_modified);
    CHECK_FALSE(copy_observations[9].nested_modified);
    for (const auto *observations : {&source_observations, &copy_observations}) {
        CHECK((*observations)[10].rows == 1);
        CHECK_FALSE((*observations)[10].removed_rows);
        CHECK((*observations)[10].removed_groups == std::vector{symbol{"X"}});
        CHECK((*observations)[10].removed_total == 81);
        CHECK_FALSE((*observations)[11].modified);
        CHECK((*observations)[11].removed_groups.empty());
    }
    REQUIRE(snapshot);
    const auto saved = snapshot->view().value();
    CHECK(saved.size() == 2);
    const auto leaf = saved.field("regions").at(symbol{"EU"}).field("venues").at(symbol{"X"});
    CHECK(leaf.field("total").column<i64>().cell(0) == 12);
    CHECK(leaf.field("text").column<string>().cell(1) == std::string(128, 'a'));
    auto owned_copy = ScalarValue<Frame<DeepAccounts>>{snapshot->view()};
    CHECK(owned_copy.view().equals(snapshot->view()));
    const auto formatted = fmt::format("{}", snapshot->view());
    CHECK_THAT(formatted, Catch::Matchers::ContainsSubstring("\"regions\": {\"EU\":"));
    CHECK_THAT(formatted, Catch::Matchers::ContainsSubstring("\"total\": [12, NULL_VALUE]"));
    auto memory = allocator{};
    auto destination = NativeFrame<DeepAccounts>{};
    auto release = util::scope_exit{[&]() noexcept { destination.release(memory); }};
    const auto source_data = hg::details::scalar_data(snapshot->view());
    const auto &runtime = static_cast<const FrameScalarRuntimeType &>(source_data.runtime_type());
    const auto input = runtime.read_storage(source_data);
    REQUIRE(input.rows.identity == nullptr);
    CHECK(destination.core().copy_structured(input, MIN_DT + EvaluationTime::duration{1}, memory, true));
    const auto copied = frame::details::frame_read_storage(destination.core(), nullptr, nullptr);
    CHECK(copied.size == 2);
    const auto copied_leaf = copied.field(symbol{"regions"}).at(symbol{"EU"}).field("venues").at(symbol{"X"});
    CHECK(copied_leaf.field("total").column<i64>().cell(0) == 12);
    CHECK(copied_leaf.field("text").column<string>().cell(1) == std::string(128, 'a'));
}

TEST_CASE("compiled dictionary frame storage belongs to each runtime graph",
          "[feature:time-series-storage][feature:graph-compilation][shape:multiple]") {
    const auto produce = node([](Out<TSF<Accounts>> output) {
        const auto id = output.add(Row<Accounts>{.account = 1, .venues = std::nullopt});
        output.field("venues").insert(symbol{"X"}).field("total").set<i64>(id, 42);
    });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        static_cast<void>(produce());
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto first_globals = GlobalState{};
    auto second_globals = GlobalState{};
    auto first = RuntimeGraph{compiled, first_globals};
    auto second = RuntimeGraph{compiled, second_globals};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    first.start(time);
    auto stop_first = util::scope_exit{[&]() noexcept { first.stop(); }};
    second.start(time);
    auto stop_second = util::scope_exit{[&]() noexcept { second.stop(); }};
    const auto read = [](RuntimeGraph &graph) {
        const auto &storage = *static_cast<const NativeFrameStorage *>(graph.node(0).output_value());
        return frame::details::frame_read_storage(storage, nullptr, nullptr);
    };
    first.schedule(0);
    first.evaluate(time);
    CHECK(read(first).size == 1);
    CHECK(read(second).size == 0);
    second.schedule(0);
    second.evaluate(time);
    CHECK(read(second).field(symbol{"venues"}).at(symbol{"X"}).field("total").column<i64>().cell(0) == 42);
    first.schedule(0);
    first.evaluate(time + EvaluationTime::duration{1});
    CHECK(read(first).size == 2);
    CHECK(read(second).size == 1);
}

TEST_CASE("empty structured frames validate every fixed leaf on first publication",
          "[feature:validity][transition:first-tick]") {
    for (const auto insert_first : {false, true}) {
        const auto produce = node([&](Out<TSF<DeepAccounts>> output) {
            if (insert_first)
                static_cast<void>(output.field("regions").insert(symbol{"EU"}));
            else
                output.clear();
        });
        const auto observe = node([](In<TSF<DeepAccounts>> input, Out<TS<bool>> output) {
            const auto account = input.field<0>();
            const auto average = input.field<3>()->average;
            const auto regions = input.field<1>();
            output.set(input.valid() && input.size() == 0 && account.valid() && account.size() == 0 &&
                account.row_domain() == input.row_domain() && regions.valid() &&
                input.field<2>().valid() && average.valid() && average.size() == 0 &&
                average.row_domain() == input.row_domain());
        });
        const auto graph = [&] { return observe(produce()); };
        const auto result = run_graph(graph);
        REQUIRE(result.size() == 1);
        const auto captured = result[0];
        REQUIRE(captured);
        CHECK(captured->view().value());
    }
}

namespace {
template <template <typename, auto...> typename Field> struct BundledRegion {
    Field<Bundle<Region>> region;
};
}

TEST_CASE("empty frame bundle leaves validate after nested key publication and revalidation",
          "[feature:validity][scalar:dict][transition:revalidation]") {
    const auto produce = node([](In<TS<i64>> cycle, Out<TSF<BundledRegion>> output) {
        const auto venues = output.field("region").field("venues");
        if (*cycle == 0) {
            static_cast<void>(venues.insert(symbol{"X"}));
            static_cast<void>(venues.insert(symbol{"Y"}));
        } else if (*cycle == 1) {
            output.invalidate();
        } else {
            CHECK_FALSE(venues.erase(symbol{"X"}));
            static_cast<void>(venues.insert(symbol{"Y"}));
        }
    });
    const auto observe = node([](In<TSF<BundledRegion>, optional> input, In<TS<i64>> cycle, Out<TS<bool>> output) {
        if (*cycle == 1 || !input.valid()) {
            output.set(*cycle == 1 && !input.valid());
            return;
        }
        const auto region = input.field<0>();
        const auto venues = region->venues;
        const auto remaining = venues[symbol{"Y"}];
        output.set(input.size() == 0 && venues.size() == (*cycle == 0 ? 2 : 1) &&
            region.valid() && region->value.valid() &&
            region->value.row_domain() == input.row_domain() && venues.valid() &&
            remaining->total.valid() && remaining->text.valid() &&
            remaining->total.row_domain() == input.row_domain());
    });
    const auto graph = [&](wp<TS<i64>> cycle) { return observe(produce(cycle), cycle); };
    const auto result = run_graph(graph, std::array<i64, 3>{0, 1, 2});
    CHECK(result.equals<bool>({true, true, true}));
}

TEST_CASE("programmatic frame schemas use ordinary dictionary and bundle storage",
          "[feature:time-series-storage][declaration:runtime]") {
    auto memory = allocator{};
    const auto &measures_schema = anonymous_schema(std::array{
        SchemaField{symbol{"total"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"average"}, &cpp_scalar_type<double>()}});
    const auto &dictionary_type = dict_scalar_type(cpp_scalar_type<symbol>(), hierarchical_scalar_type(measures_schema));
    const auto &schema = anonymous_schema(std::array{
        SchemaField{symbol{"account"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"venues"}, &dictionary_type}});
    const auto &type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto &runtime = frame_time_series_runtime_type<SCHEMA>(type);
    auto *value = memory.allocate_bytes(runtime.value_size(), runtime.value_alignment());
    runtime.construct_initial_value(value);
    auto release = util::scope_exit{[&]() noexcept {
        runtime.destroy_value(value, memory);
        memory.deallocate_bytes(value, runtime.value_size(), runtime.value_alignment());
    }};
    auto &storage = *static_cast<NativeFrameStorage *>(value);
    const auto account = std::optional<i64>{7};
    const auto dictionary = ScalarData{};
    const auto row = std::array<const void *, 2>{&account, &dictionary};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto id = storage.add(row, time, memory);
    const auto key = symbol{"X"};
    const auto [group, inserted] = storage.insert_field_key(1, {}, hg::details::make_scalar_source<symbol>(key), time, memory);
    REQUIRE(inserted);
    storage.set_field(1, std::array<item_id_t, 2>{group, 0}, id,
                      hg::details::make_scalar_source<i64>(12), time, memory);
    storage.set_field(1, std::array<item_id_t, 2>{group, 1}, id,
                      hg::details::make_scalar_source<double>(2.5), time, memory);
    const auto child = runtime.item(value, 1);
    using Projected = TSD<symbol, TSB<SCHEMA>>;
    const auto input = In<Projected>{TimeSeriesInputData{child.runtime_type, child.last_updated, child.value, true}};
    REQUIRE(input.contains(symbol{"X"}));
    CHECK(input[symbol{"X"}][0].as<TSC<i64>>().cell(id) == 12);
    CHECK(input[symbol{"X"}][1].as<TSC<double>>().cell(id) == 2.5);
    CHECK(input[symbol{"X"}][0].as<TSC<i64>>().row_domain() == storage.row_domain());

    const auto write = node([](In<TSF<SCHEMA>, optional> schema_input, In<TS<i64>> cycle,
                               Out<TSF<SCHEMA>> output) {
        static_cast<void>(cycle);
        const auto inputs = std::array{schema_input.extension_descriptor()};
        const auto group_source = std::array{FrameColumnSource{0, 1}};
        const auto copy_leaf = FrameColumnCopy{0, group_source};
        if (schema_input.valid())
            CHECK_THROWS_WITH(output.prepare_copy(inputs, std::span{&copy_leaf, 1}),
                              Catch::Matchers::ContainsSubstring("frame field is a column group"));
        else
            CHECK_NOTHROW(output.prepare_copy(inputs, std::span{&copy_leaf, 1}));
        const auto account = i64{9};
        const auto scalar_account = Scalar<i64>::from(account);
        const auto row = std::array<std::optional<Scalar<>>, 2>{
            Scalar<>::from(scalar_account), std::nullopt};
        const auto copy_group = FrameColumnCopy{1, {}};
        CHECK_THROWS_AS(output.prepare_copy({}, std::span{&copy_group, 1}), std::invalid_argument);
        const auto id = output.add(row);
        const auto total = i64{27};
        const auto borrowed = Scalar<i64>::from(total);
        const auto group = output.field("venues").insert(symbol{"Y"});
        group.field("total").set(id, std::optional<Scalar<>>{Scalar<>::from(borrowed)});
        group.field("average").set<double>(id, 2.5);
        group.field("average").set(id, std::nullopt);
    });
    const auto observe = node([](In<TSF<SCHEMA>> input, Out<TS<i64>> output) {
        const auto selected = input.field("venues").as<TSD<symbol, TSB<SCHEMA>>>();
        input.for_each_row([&](row_id_t id, std::size_t) {
            output.set(*selected[symbol{"Y"}][0].as<TSC<i64>>().cell(id));
            CHECK_FALSE(selected[symbol{"Y"}][1].as<TSC<double>>().cell(id));
        });
    });
    const auto graph = [&](wp<TSF<SCHEMA>> seed, wp<TS<i64>> cycle) { return observe(write(write(seed, cycle), cycle)); };
    const auto result = run_graph(graph, hg::input(type, {literal::SKIP}), std::array<i64, 1>{0});
    REQUIRE(result.size() == 1);
    const auto captured = result[0];
    REQUIRE(captured);
    CHECK(captured->view().value() == 27);
}

TEST_CASE("selected frame groups follow reference switches across row and dictionary identities",
          "[feature:reference][series:reference][feature:sampling]") {
    using Projected = typename frame::details::FrameFieldDeclaration<Dict<symbol, Bundle<Measures>>>::series_type;
    struct Observation {
        std::size_t groups{};
        bool previous_key{};
        bool current_key{};
        std::optional<i64> total;
        std::optional<i64> selected_total;
        bool modified{};
        std::vector<symbol> added;
        std::vector<symbol> removed;
    };
    auto observations = std::vector<Observation>{};
    const auto produce = node([](i64 seed, In<TS<i64>> cycle, Out<TSF<Accounts>> output) {
        if (*cycle != 0)
            return;
        auto id = no_row;
        for (auto index = i64{}; index != seed; ++index) {
            const auto next = output.add(Row<Accounts>{.account = seed, .venues = std::nullopt});
            if (id != no_row)
                static_cast<void>(output.erase(id));
            id = next;
        }
        output.field("venues").insert(symbol{seed == 1 ? "X" : "Y"}).field("total").set<i64>(id, seed * 10);
    });
    const auto choose = node([](In<TS<bool>> select, In<REF<TSF<Accounts>>> first,
                                In<REF<TSF<Accounts>>> second, Out<REF<TSF<Accounts>>> output) {
        output.copy(*select ? second : first);
    });
    const auto observe = node([&](In<TSF<Accounts>> input, In<Projected> selected, In<TS<i64>> cycle,
                                  Out<TS<i64>> output) {
        const auto expected = symbol{*cycle == 2 ? "Y" : "X"};
        const auto previous = symbol{*cycle == 2 ? "X" : "Y"};
        const auto venues = input.field<1>();
        auto result = Observation{.groups = venues.size(), .previous_key = venues.contains(previous),
                                  .current_key = venues.contains(expected), .modified = selected.modified()};
        selected.for_each_added([&](const Scalar<symbol> &key) { result.added.push_back(key.value()); });
        selected.for_each_removed([&](const Scalar<symbol> &key) { result.removed.push_back(key.value()); });
        input.for_each_row([&](row_id_t id, std::size_t) {
            if (result.current_key)
                result.total = venues[expected]->total.cell(id);
            if (selected.contains(expected))
                result.selected_total = selected[expected]->total.cell(id);
        });
        observations.push_back(result);
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<bool>> select, wp<TS<i64>> cycle) {
        const auto selected = choose(select, produce(1, cycle), produce(2, cycle));
        return observe(selected, select_column<Dict<symbol, Bundle<Measures>>>(selected, symbol{"venues"}), cycle);
    };
    static_cast<void>(run_graph(graph, std::array{false, false, true, false}, std::array<i64, 4>{0, 1, 2, 3}));
    REQUIRE(observations.size() == 4);
    for (auto index = std::size_t{}; index != observations.size(); ++index) {
        INFO(index);
        CHECK(observations[index].groups == 1);
        CHECK_FALSE(observations[index].previous_key);
        CHECK(observations[index].current_key);
        CHECK(observations[index].total == (index == 2 ? 20 : 10));
        CHECK(observations[index].selected_total == observations[index].total);
    }
    CHECK_FALSE(observations[1].modified);
    CHECK(observations[1].added.empty());
    CHECK(observations[1].removed.empty());
    CHECK(observations[2].added == std::vector{symbol{"Y"}});
    CHECK(observations[2].removed == std::vector{symbol{"X"}});
    CHECK(observations[3].added == std::vector{symbol{"X"}});
    CHECK(observations[3].removed == std::vector{symbol{"Y"}});
}

namespace {
template <template <template <typename, auto...> typename> typename Schema> struct GroupedViewSource {
    In<TS<i64>> cycle;
    State<DeepState> state;
    Out<TSF<Schema>> output;
    void evaluate() const {
        const auto set = [&](symbol key, std::size_t row, i64 value) {
            output.field("venues").insert(key).field("total").template set<i64>(state->rows[row], value);
        };
        switch (*cycle) {
        case 0:
            output.clear();
            return;
        case 1:
            static_cast<void>(output.field("venues").insert(symbol{"X"}));
            return;
        case 2:
            state->rows[0] = output.add(Row<Accounts>{.account = 1, .venues = std::nullopt});
            state->rows[1] = output.add(Row<Accounts>{.account = 2, .venues = std::nullopt});
            set(symbol{"X"}, 0, 10);
            set(symbol{"X"}, 1, 20);
            return;
        case 3:
            set(symbol{"X"}, 0, 11);
            return;
        case 4:
            set(symbol{"X"}, 1, 21);
            return;
        case 5:
            static_cast<void>(output.field("venues").erase(symbol{"X"}));
            set(symbol{"Y"}, 1, 30);
            return;
        case 6:
            static_cast<void>(output.field("venues").erase(symbol{"Y"}));
            set(symbol{"Y"}, 1, 40);
            return;
        case 7:
            static_cast<void>(output.field("venues").erase(symbol{"Y"}));
            set(symbol{"Z"}, 1, 50);
            return;
        case 8:
            static_cast<void>(output.field("venues").erase(symbol{"Z"}));
            return;
        case 9:
            set(symbol{"Z"}, 0, 70);
            set(symbol{"Z"}, 1, 71);
            return;
        case 11:
            output.invalidate();
            return;
        case 12:
            state->rows[0] = output.add(Row<Accounts>{.account = 3, .venues = std::nullopt});
            set(symbol{"R"}, 0, 90);
            return;
        default:
            return;
        }
    }
};
template <template <typename, auto...> typename Field>
using GroupViewRuntimeSchema = SchemaVariableDeclaration<"GROUP_VIEW_RUNTIME_SCHEMA">;
template <template <typename, auto...> typename Field> struct EmptyGroup {};
template <template <typename, auto...> typename Field> struct EmptyGroupedFrame {
    Field<Bundle<EmptyGroup>> empty;
    Field<Dict<symbol, Bundle<EmptyGroup>>> groups;
};
}

TEST_CASE("grouped frame views apply row selection to every borrowed leaf",
          "[feature:operator][declaration:runtime][transition:update]") {
    using namespace hg::literals;
    using Projected = typename frame::details::FrameFieldDeclaration<Dict<symbol, Bundle<Measures>>>::series_type;
    struct Observation {
        bool valid{};
        bool groups_valid{};
        bool modified{};
        std::size_t rows{};
        std::vector<symbol> keys;
        std::vector<std::optional<i64>> values;
        std::vector<row_id_t> modified_rows;
        std::vector<symbol> added;
        std::vector<symbol> removed;
        std::vector<std::optional<i64>> removed_values;
    };
    auto observations = std::vector<Observation>{};
    const auto produce = node<GroupedViewSource<Accounts>>();
    const auto generic_produce = node<GroupedViewSource<GroupViewRuntimeSchema>>();
    const auto observe = node([&](In<TSF<RESULT>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        auto result = Observation{.valid = input.valid(), .modified = input.modified(), .rows = input.size()};
        if (input.valid()) {
            const auto groups = input.field("groups").as<Projected>();
            const auto duplicate = input.field("duplicate").as<Projected>();
            result.groups_valid = groups.valid();
            CHECK(groups.size() == duplicate.size());
            groups.for_each_key([&](const Scalar<symbol> &key) { result.keys.push_back(key.value()); });
            groups.for_each_added([&](const Scalar<symbol> &key) { result.added.push_back(key.value()); });
            groups.for_each_removed([&](const Scalar<symbol> &key) { result.removed.push_back(key.value()); });
            groups.for_each_removed_key_value([&](const Scalar<symbol> &, const auto &item) {
                CHECK(item->total.size() == input.size());
                CHECK(item->total.row_domain() == input.row_domain());
                input.for_each_row([&](row_id_t id, std::size_t) {
                    result.removed_values.push_back(item->total.cell(id));
                });
            });
            groups.for_each_key_value([&](const Scalar<symbol> &key, const auto &item) {
                const auto total = item->total;
                CHECK(total.size() == input.size());
                CHECK(total.row_domain() == input.row_domain());
                CHECK(duplicate[key]->total.size() == input.size());
                if (const auto changes = total.changes(); changes.modified != nullptr)
                    for (const auto id : *changes.modified)
                        result.modified_rows.push_back(id);
                input.for_each_row([&](row_id_t id, std::size_t) { result.values.push_back(total.cell(id)); });
            });
            CHECK_THROWS_AS(input.column("groups"), std::invalid_argument);
            CHECK_THROWS_AS(input.extension_descriptor().column(1), std::invalid_argument);
        }
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    auto runtime_schema = false;
    SECTION("concrete source schema") {}
    SECTION("wiring-time source schema") { runtime_schema = true; }
    const auto graph = [&](wp<TS<i64>> cycle, wp<TS<i64>> minimum) {
        const auto transform = [&](auto input) {
            const auto selected = filter(input, col("account") > param("minimum"), "minimum"_n = minimum);
            const auto assigned = with_columns(selected, "scaled"_n = col("account") * i64{2});
            const auto renamed = rename(assigned, {{"venues", "groups"}});
            const auto projected = select(renamed, "account", "groups", "duplicate"_n = renamed["groups"], "scaled");
            return observe(frame::drop(projected, "scaled"), cycle);
        };
        if (runtime_schema) {
            const auto &schema = anonymous_schema(std::array{
                SchemaField{symbol{"account"}, &cpp_scalar_type<i64>()},
                SchemaField{symbol{"venues"}, &cpp_scalar_type<Dict<symbol, Bundle<Measures>>>()}});
            auto types = TypeMap{};
            types.set(hg::details::schema_variable_instance<GroupViewRuntimeSchema>(), &schema);
            return transform(generic_produce(types, cycle));
        }
        return transform(produce(cycle));
    };
    static_cast<void>(run_graph(graph, std::array<i64, 13>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12},
                               std::array<i64, 13>{1, 1, 1, 1, 1, 1, 1, 5, 5, 5, 0, 0, 0}));
    REQUIRE(observations.size() == 13);
    CHECK(observations[0].valid);
    CHECK(observations[0].groups_valid);
    CHECK(observations[0].keys.empty());
    CHECK(observations[1].groups_valid);
    CHECK(observations[1].keys == std::vector{symbol{"X"}});
    CHECK(observations[1].rows == 0);
    CHECK(observations[2].values == std::vector<std::optional<i64>>{20});
    CHECK_FALSE(observations[3].modified);
    CHECK(observations[3].modified_rows.empty());
    CHECK(observations[4].values == std::vector<std::optional<i64>>{21});
    CHECK(observations[4].modified_rows.size() == 1);
    CHECK(observations[5].keys == std::vector{symbol{"Y"}});
    CHECK(observations[5].removed == std::vector{symbol{"X"}});
    CHECK(observations[5].removed_values == std::vector<std::optional<i64>>{21});
    CHECK(observations[6].added.empty());
    CHECK(observations[6].removed.empty());
    CHECK(observations[6].values == std::vector<std::optional<i64>>{40});
    CHECK(observations[7].rows == 0);
    CHECK(observations[7].keys == std::vector{symbol{"Z"}});
    CHECK(observations[8].keys.empty());
    CHECK(observations[9].keys == std::vector{symbol{"Z"}});
    CHECK(observations[9].values.empty());
    CHECK(observations[10].values == std::vector<std::optional<i64>>{70, 71});
    CHECK_FALSE(observations[11].valid);
    CHECK(observations[12].valid);
    CHECK(observations[12].groups_valid);
    CHECK(std::ranges::find(observations[12].keys, symbol{"R"}) != observations[12].keys.end());
}

TEST_CASE("grouped source leaves retain existing assignment and aggregation semantics",
          "[feature:operator][declaration:runtime][transition:update]") {
    using namespace hg::literals;
    auto aggregate_ticks = std::vector<bool>{};
    auto totals = std::vector<i64>{};
    struct Source {
        In<TS<i64>> cycle;
        State<DeepState> state;
        Out<TSF<Accounts>> output;
        void evaluate() const {
            if (*cycle == 0)
                state->rows[0] = output.add(Row<Accounts>{.account = 1, .venues = std::nullopt});
            if (*cycle == 1)
                output.field("venues").insert(symbol{"X"}).field("total").set<i64>(state->rows[0], 3);
            if (*cycle == 2)
                output.set(state->rows[0], RowPatch<Accounts>{.account = 2});
            if (*cycle == 3)
                static_cast<void>(output.field("venues").erase(symbol{"X"}));
        }
    };
    const auto produce = node<Source>();
    const auto observe = node([&](In<TSF<RESULT>> input, In<TSF<SCHEMA>> replacement,
                                  In<TS<i64>> cycle, Out<TS<i64>> output) {
        aggregate_ticks.push_back(input.modified());
        const auto total = input.column("total").input<i64>();
        input.for_each_row([&](row_id_t id, std::size_t) { totals.push_back(*total.cell(id)); });
        const auto replaced = replacement.column("venues").input<i64>();
        replacement.for_each_row([&](row_id_t id, std::size_t) {
            CHECK(replaced.cell(id) == (*cycle < 2 ? 2 : 4));
        });
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) {
        const auto input = produce(cycle);
        const auto result = frame::group_by(input, "account").agg("total"_n = operators::sum_(col("account")));
        return observe(result, with_columns(input, "venues"_n = col("account") * i64{2}), cycle);
    };
    static_cast<void>(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}));
    CHECK(aggregate_ticks == std::vector<bool>{true, false, true, false});
    CHECK(totals == std::vector<i64>{1, 1, 2, 2});

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto source = node([](Out<TSF<Accounts>>) {});
    const auto input = source();
    CHECK_THROWS_AS(frame::group_by(input, "venues"), WiringError);
    CHECK_THROWS_WITH(bind_expression(input, col("venues") + i64{1}),
                      Catch::Matchers::ContainsSubstring("a column expression binding must be a TSC"));
    CHECK_THROWS_AS(with_columns(input, "venues"_n = input["venues"]), WiringError);
}

TEST_CASE("chained grouped filters preserve nested row domains across storage transitions",
          "[feature:operator][declaration:concrete][transition:update][feature:validity]") {
    using namespace hg::literals;
    using Regions = typename frame::details::FrameFieldDeclaration<Dict<symbol, Bundle<Region>>>::series_type;
    const auto source = node<DeepSource>();
    auto evaluations = std::size_t{};
    const auto observe = node([&](In<TSF<DeepAccounts>, optional> native, In<TSF<RESULT>, optional> filtered,
                                  In<TS<i64>> cycle, Out<TS<i64>> output) {
        ++evaluations;
        CHECK(filtered.valid() == native.valid());
        if (filtered.valid()) {
            CHECK(filtered.all_valid());
            const auto regions = filtered.field("regions").as<Regions>();
            const auto source_regions = native.field<1>();
            CHECK(regions.valid());
            CHECK(regions.size() == source_regions.size());
            regions.for_each_key_value([&](const Scalar<symbol> &key, const auto &region) {
                const auto source_region = source_regions[key];
                CHECK(region->value.size() == filtered.size());
                CHECK(region->value.row_domain() == filtered.row_domain());
                CHECK(region->value.extension_descriptor().storage.native ==
                      source_region->value.extension_descriptor().storage.native);
                CHECK(region->venues.size() == source_region->venues.size());
                region->venues.for_each_key_value([&](const Scalar<symbol> &venue, const auto &item) {
                    CHECK(item->total.size() == filtered.size());
                    CHECK(item->text.size() == filtered.size());
                    CHECK(item->total.row_domain() == filtered.row_domain());
                    CHECK(item->text.row_domain() == filtered.row_domain());
                    CHECK(item->total.extension_descriptor().storage.native ==
                          source_region->venues[venue]->total.extension_descriptor().storage.native);
                    CHECK(item->text.extension_descriptor().storage.native ==
                          source_region->venues[venue]->text.extension_descriptor().storage.native);
                    filtered.for_each_row([&](row_id_t id, std::size_t) {
                        CHECK(item->total.cell(id) == source_region->venues[venue]->total.cell(id));
                        CHECK(item->text.cell(id) == source_region->venues[venue]->text.cell(id));
                        CHECK(native.cell<0>(id) > 1);
                    });
                });
            });
        }
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) {
        const auto native = source(cycle);
        const auto first = filter(native, col("account") > i64{1});
        const auto second = filter(first, col("account") > i64{1});
        return observe(native, with_columns(second, "twice"_n = col("account") * i64{2}), cycle);
    };
    static_cast<void>(run_graph(graph, std::array<i64, 12>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}));
    CHECK(evaluations == 12);
}

TEST_CASE("grouped views rebind dictionary leaves when frame references change domains",
          "[feature:operator][feature:reference][transition:update][feature:sampling]") {
    using namespace hg::literals;
    auto values = std::vector<std::optional<i64>>{};
    auto domains = std::vector<const void *>{};
    auto remappings = std::vector<bool>{};
    const auto produce = node([](i64 seed, In<TS<i64>> cycle, Out<TSF<Accounts>> output) {
        if (*cycle == 1 && seed == 2) {
            static_cast<void>(output.field("venues").erase(symbol{"discard"}));
            return;
        }
        if (*cycle != 0)
            return;
        auto id = no_row;
        for (auto index = i64{}; index != seed + 1; ++index) {
            if (id != no_row)
                static_cast<void>(output.erase(id));
            id = output.add(Row<Accounts>{.account = seed, .venues = std::nullopt});
        }
        if (seed == 2)
            static_cast<void>(output.field("venues").insert(symbol{"discard"}));
        output.field("venues").insert(symbol{"X"}).field("total").set<i64>(id, seed * 10);
    });
    const auto choose = node([](In<TS<bool>> selection, In<REF<TSF<Accounts>>> first,
                                In<REF<TSF<Accounts>>> second, Out<REF<TSF<Accounts>>> output) {
        output.copy(*selection ? second : first);
    });
    const auto observe = node([&](In<TSF<RESULT>> input, In<TSC<i64>> leaf, In<TSF<Accounts>> source,
                                  In<TS<i64>> cycle, Out<TS<i64>> output) {
        REQUIRE(input.size() == 1);
        REQUIRE(leaf.size() == 1);
        CHECK(leaf.row_domain() == input.row_domain());
        input.for_each_row([&](row_id_t id, std::size_t) { values.push_back(leaf.cell(id)); });
        domains.push_back(input.row_domain());
        remappings.push_back(source.field<1>().has_item_id_remapping());
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<bool>> selection, wp<TS<i64>> cycle) {
        const auto selected = choose(selection, produce(i64{1}, cycle), produce(i64{2}, cycle)).as<TSF<Accounts>>();
        const auto filtered = filter(selected, col("account") > i64{0});
        const auto projected = with_columns(filtered, "twice"_n = col("account") * i64{2});
        const auto leaf = operators::getattr(projected["venues"][symbol{"X"}], symbol{"total"}).as<TSC<i64>>();
        return observe(projected, leaf, selected, cycle);
    };
    static_cast<void>(run_graph(graph, std::array{false, false, true, false, true},
                               std::array<i64, 5>{0, 1, 2, 3, 4}));
    CHECK(values == std::vector<std::optional<i64>>{10, 10, 20, 10, 20});
    CHECK(remappings == std::vector<bool>{false, false, true, true, true});
    REQUIRE(domains.size() == 5);
    CHECK(domains[0] == domains[1]);
    CHECK(domains[1] != domains[2]);
    CHECK(domains[0] == domains[3]);
    CHECK(domains[2] == domains[4]);
}

TEST_CASE("group views publish valid empty bundles and dictionaries",
          "[feature:operator][declaration:concrete][transition:first-tick]") {
    const auto source = node([](In<TS<i64>> cycle, Out<TSF<EmptyGroupedFrame>> output) {
        if (*cycle == 0)
            output.clear();
        else
            static_cast<void>(output.field("groups").insert(symbol{"X"}));
    });
    auto evaluations = std::size_t{};
    const auto observe = node([&](In<TSF<RESULT>> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        using Groups = typename frame::details::FrameFieldDeclaration<Dict<symbol, Bundle<EmptyGroup>>>::series_type;
        ++evaluations;
        CHECK(input.valid());
        CHECK(input.all_valid());
        CHECK(input.size() == 0);
        CHECK(input.field("empty").valid());
        CHECK(input.field("empty").all_valid());
        const auto groups = input.field("groups").as<Groups>();
        CHECK(groups.valid());
        CHECK(groups.size() == static_cast<std::size_t>(*cycle));
        if (groups.contains(symbol{"X"}))
            CHECK(groups[symbol{"X"}].valid());
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) { return observe(select(source(cycle), "empty", "groups"), cycle); };
    static_cast<void>(run_graph(graph, std::array<i64, 2>{0, 1}));
    CHECK(evaluations == 2);
}

namespace {
template <template <typename, auto...> typename Field> struct ComputedSourceRow {
    Field<i64> account;
};
struct ComputedSource {
    In<TS<i64>> tick;
    State<row_id_t> row;
    Out<TSF<ComputedSourceRow>> output;
    void evaluate() const {
        if (*tick == 0 || *tick == 3 || *tick == 5)
            *row = output.add(Row<ComputedSourceRow>{.account = *tick});
        if (*tick == 2)
            static_cast<void>(output.erase(*row));
        if (*tick == 4)
            output.invalidate();
    }
};
struct ComputedGroups {
    In<TSF<ComputedSourceRow>> source;
    In<TS<i64>> tick;
    Out<TSF<DeepAccounts>, computed<"regions", "flags", "totals">> output;
    void evaluate() const {
        const auto indices = std::array<std::size_t, 4>{0, 0, 0, 0};
        static_cast<void>(output.bind_projection(source, indices));
        const auto rows = source.extension_descriptor().rows;
        if (rows.count() == 0)
            return;
        const auto leaf = output.field("regions").insert(symbol{"EU"})
                             .field("venues").insert(symbol{"X"});
        const auto id = rows.at(0);
        leaf.field("total").set<i64>(id, *tick + 10);
        if (*tick == 1) {
            const auto dictionary = output.field("regions").insert(symbol{"EU"}).field("venues");
            CHECK(dictionary.erase(symbol{"X"}));
            dictionary.insert(symbol{"X"}).field("text").set<string>(id, "restored");
        }
    }
};
}

TEST_CASE("computed frame groups share source identities and own leaf storage",
          "[feature:time-series-storage][scalar:dict][transition:removal][transition:invalidation]") {
    const auto source_node = node<ComputedSource>();
    const auto groups = node<ComputedGroups>();
    const auto check = node([](In<TSF<DeepAccounts>> result, In<TSF<ComputedSourceRow>> source,
                              In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto frame = result.extension_descriptor();
        const auto input = source.extension_descriptor();
        CHECK(frame.rows.identity == input.rows.identity);
        CHECK(frame.rows.count() == input.rows.count());
        if (frame.rows.count() != 0) {
            const auto id = frame.rows.at(0);
            CHECK(id == input.rows.at(0));
            const auto leaf = frame.field(symbol{"regions"}).at(symbol{"EU"}).field("venues").at(symbol{"X"});
            CHECK(leaf.field("total").column<i64>().size() == 1);
            if (*tick == 1)
                CHECK(leaf.field("text").column<string>().cell(0) == "restored");
            else
                CHECK(leaf.field("total").column<i64>().cell(0) == *tick + 10);
        }
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto source = source_node(tick);
        return check(groups(source, tick), source, tick);
    };
    CHECK(run_graph(graph, std::array<i64, 6>{0, 1, 2, 3, 4, 5}).equals<i64>({0, 1, 2, 3, std::nullopt, 5}));
}
