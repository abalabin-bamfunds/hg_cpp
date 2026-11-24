#include <hg/hg.hpp>
#include <hg/run_graph.hpp>

#include "../utils/counting_memory_resource.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace hg;

namespace mutable_dict_exception_test {

struct Value {
    i64 number;
};

struct Storage {
    explicit Storage(i64 number) noexcept : number{number} {}
    Storage(const Storage &) = default;
    ~Storage() { ++destructor_count; }

    inline static int destructor_count{};
    i64 number;
};

inline bool throw_on_construct{};

} // namespace mutable_dict_exception_test

namespace hg {

template <> struct scalar_storage_traits<mutable_dict_exception_test::Value> {
    using stored_type = mutable_dict_exception_test::Storage;
    using value_type = mutable_dict_exception_test::Value;

    static constexpr bool supports_equality = true;
    static constexpr bool supports_hash = true;
    static constexpr bool supports_alternative_layouts = false;
    static constexpr bool uses_shared_handle = false;
    static constexpr bool uses_variable_memory = false;
    static constexpr bool requires_finalization = true;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &stored) noexcept { return {stored.number}; }
    static std::size_t hash(value_type value) noexcept { return std::hash<i64>{}(value.number); }
    static bool equals(value_type left, value_type right) noexcept { return left.number == right.number; }

    static void construct(stored_type *destination, value_type value, allocator &) {
        if (mutable_dict_exception_test::throw_on_construct) {
            throw std::runtime_error{"mapped-value construction failed"};
        }
        std::construct_at(destination, value.number);
    }

    static void destroy(stored_type *stored, allocator &) noexcept { std::destroy_at(stored); }
};

} // namespace hg

namespace {

template <template <typename, auto...> typename Field> struct ListStateBaseBundle {
    Field<i64> base_value;
};

template <template <typename, auto...> typename Field>
struct ListStateDerivedBundle : schema_extends<ListStateBaseBundle, Field> {
    Field<i64> derived_value;
};

struct collection_state_node {
    State<List<i64>> list;
    State<Set<i64>> set;
    State<Dict<i64, i64>> dict;
    Out<TS<i64>> output;

    void start() const {
        list->append(1);
        list->append(3);
        list->set(1, 2);

        (void)set->insert(4);
        (void)set->insert(4);
        (void)set->insert(5);

        dict->insert_or_assign(6, 7);
        dict->insert_or_assign(6, 8);

        output.set(static_cast<i64>(list->size() + set->size() + dict->at(6)));
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("collection state is mutable during a node invocation", "[node][state][scalar][feature:state]") {
    const auto collection_state = node<collection_state_node>();

    const auto graph = [&] { return collection_state(); };

    CHECK(hg::run_graph(graph).equals<i64>({12}));
}

namespace {

struct failed_dictionary_update_node {
    State<Dict<i64, mutable_dict_exception_test::Value>> values;
    Out<TS<i64>> output;

    static constexpr bool schedule_on_start = true;

    void start() const {
        using mutable_dict_exception_test::Value;
        using mutable_dict_exception_test::Storage;

        Storage::destructor_count = 0;
        values->insert_or_assign(1, Value{5});
        mutable_dict_exception_test::throw_on_construct = true;
        try {
            values->insert_or_assign(1, Value{6});
        } catch (const std::runtime_error &) {
        }
        mutable_dict_exception_test::throw_on_construct = false;

        output.set(static_cast<i64>(values->size()));
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("a failed dictionary value replacement leaves storage valid",
          "[node][state][scalar][dict][feature:scalar-storage][exception:construction]") {
    const auto source = node<failed_dictionary_update_node>();

    CHECK(hg::run_graph([&] { return source(); }).equals<i64>({0}));
    CHECK(mutable_dict_exception_test::Storage::destructor_count == 1);
}

namespace {

struct collection_copy_node {
    Scalar<List<string>> list;
    Scalar<Set<string>> set;
    Scalar<Dict<string, string>> dict;
    Scalar<Dict<string, List<string>>> nested_dict;
    Scalar<Opaque<const char *>> list_item_data;
    Scalar<Opaque<const char *>> set_item_data;
    Scalar<Opaque<const char *>> dict_key_data;
    Scalar<Opaque<const char *>> dict_value_data;
    Scalar<Opaque<const char *>> nested_item_data;

    void start(EvaluationContext *context) const {
        auto set_item_matches = false;
        set.for_each([&](const auto item) { set_item_matches = item.value().data() == set_item_data.value(); });

        auto dict_key_matches = false;
        auto dict_value_matches = false;
        dict.for_each([&](const auto key, const auto value) {
            dict_key_matches = key.value().data() == dict_key_data.value();
            dict_value_matches = value.value().data() == dict_value_data.value();
        });

        const auto nested_item_matches = nested_dict.at("nested")[0].value().data() == nested_item_data.value();

        context->global_state().write([&](auto &values) {
            values.set(util::symbol{"list_item_matches"},
                       ScalarValue{list[0].value().data() == list_item_data.value()});
            values.set(util::symbol{"set_item_matches"}, ScalarValue{set_item_matches});
            values.set(util::symbol{"dict_key_matches"}, ScalarValue{dict_key_matches});
            values.set(util::symbol{"dict_value_matches"}, ScalarValue{dict_value_matches});
            values.set(util::symbol{"nested_item_matches"}, ScalarValue{nested_item_matches});
        });
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("compiled graph collection copies retain their string items",
          "[node][scalar][scalar:list][scalar:set][scalar:dict][scalar:string]"
          "[feature:scalar-storage][feature:graph-compilation][feature:global-state][storage:variable]") {
    const auto collection_copy = node<collection_copy_node>();

    const auto list = ScalarValue<List<string>>{std::array<std::string_view, 1>{"list item"}};
    const auto set = ScalarValue<Set<string>>{std::array<std::string_view, 1>{"set item"}};
    const auto dict = ScalarValue<Dict<string, string>>{
        std::array{std::pair{std::string_view{"dict key"}, std::string_view{"dict value"}}}};
    const auto nested_items = ScalarValue<List<string>>{
        std::array<std::string_view, 1>{"nested item"}};
    const auto nested_dict = ScalarValue<Dict<string, List<string>>>{
        std::array{std::pair{std::string_view{"nested"}, nested_items.view()}}};
    const auto list_item_data = ScalarValue<Opaque<const char *>>{list.view()[0].value().data()};
    auto set_item_text = static_cast<const char *>(nullptr);
    set.view().for_each([&](const auto item) { set_item_text = item.value().data(); });
    auto dict_key_text = static_cast<const char *>(nullptr);
    auto dict_value_text = static_cast<const char *>(nullptr);
    dict.view().for_each([&](const auto key, const auto value) {
        dict_key_text = key.value().data();
        dict_value_text = value.value().data();
    });
    const auto nested_item_text = nested_dict.view().at("nested")[0].value().data();
    const auto set_item_data = ScalarValue<Opaque<const char *>>{set_item_text};
    const auto dict_key_data = ScalarValue<Opaque<const char *>>{dict_key_text};
    const auto dict_value_data = ScalarValue<Opaque<const char *>>{dict_value_text};
    const auto nested_item_data = ScalarValue<Opaque<const char *>>{nested_item_text};
    auto global_state = GlobalState{};

    run_graph(
        [&] {
            collection_copy(list, set, dict, nested_dict, list_item_data, set_item_data, dict_key_data,
                            dict_value_data, nested_item_data);
        },
        GraphRunOptions{.global_state = &global_state});

    global_state.read([](const auto &values) {
        CHECK(*scalar_cast<bool>(values.at("list_item_matches")));
        CHECK(*scalar_cast<bool>(values.at("set_item_matches")));
        CHECK(*scalar_cast<bool>(values.at("dict_key_matches")));
        CHECK(*scalar_cast<bool>(values.at("dict_value_matches")));
        CHECK(*scalar_cast<bool>(values.at("nested_item_matches")));
    });
}

TEST_CASE("a runtime graph releases collection state storage", "[node][state][scalar][allocation][feature:state]") {
    const auto collection_state = node<collection_state_node>();

    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        (void)collection_state();
    }

    wiring.finalize();
    const auto graph = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    auto global_state = GlobalState{};
    {
        auto runtime = RuntimeGraph{graph, allocator{memory}, global_state};
        SimulationEvaluationEngine{}.run(runtime, MIN_DT + std::chrono::microseconds{1});
    }

    CHECK(memory.allocations() == 0);
}

namespace {

struct generic_list_state_node {
    Scalar<List<SCALAR>> values;
    State<List<SCALAR>> state;
    Out<TS<SCALAR>> output;

    void start() const {
        state->append(values[0]);
        state->append(values[1]);
        state->set(0, values[1]);
        state->erase(1);

        CHECK(state->size() == 1);
        CHECK(state.value().size() == 1);
        output.set_value(state[0]);
    }

    void evaluate() const {}
};

using K = ScalarVariable<"K", Hashable>;
using V = ScalarVariable<"V">;
using TEXT = ScalarVariable<"TEXT", string, EqualityComparable>;
using OPAQUE = ScalarVariable<"OPAQUE", Opaque<std::string>>;

struct generic_scalar_state_node {
    In<TS<TEXT>, optional> input;
    State<TEXT> state;
    Out<TS<TEXT>> output;

    void evaluate() const {
        if (!input.valid()) {
            state.reset();
            output.invalidate();
            return;
        }

        state.set(input.value_view());
        output.set_value(state.value());
    }
};

struct generic_set_state_value_node {
    Scalar<Set<SCALAR>> values;
    State<Set<SCALAR>> state;
    Out<TS<SCALAR>> output;

    void start() const {
        values.for_each([&](const auto &value) {
            (void)state->insert(value);
            output.set_value(value);
        });
        CHECK(state.value().size() == values.size());
    }

    void evaluate() const {}
};

struct generic_dict_state_value_node {
    Scalar<Dict<SCALAR, SCALAR>> values;
    State<Dict<SCALAR, SCALAR>> state;
    Out<TS<SCALAR>> output;

    void start() const {
        values.for_each([&](auto key, auto mapped) {
            state.insert_or_assign(key, mapped);
            output.set_value(mapped);
        });
        CHECK(state.value().size() == values.size());
    }

    void evaluate() const {}
};

struct unsupported_scalar_state_node {
    Scalar<OPAQUE> input;
    State<OPAQUE> state;

    void start() const { state.set(input); }
    void evaluate() const {}
};

} // namespace

TEST_CASE("generic collection state uses its resolved storage",
          "[node][state][scalar][generic][declaration:generic][feature:state][scalar:generic]") {
    const auto generic_list_state = node<generic_list_state_node>();

    const auto input = ScalarValue<List<i64>>{std::array<i64, 2>{3, 4}};

    const auto graph = [&] { return generic_list_state(input); };

    CHECK(hg::run_graph(graph).equals<i64>({4}));
}

TEST_CASE("generic set state exposes a borrowed scalar value",
          "[node][state][scalar][generic][collection][feature:state]") {
    const auto state_node = node<generic_set_state_value_node>();
    const auto input = ScalarValue<Set<i64>>{std::array<i64, 1>{7}};
    const auto graph = [&] { return state_node(input); };

    CHECK(hg::run_graph(graph).equals<i64>({7}));
}

TEST_CASE("generic dictionary state exposes a borrowed scalar value",
          "[node][state][scalar][generic][collection][feature:state]") {
    const auto state_node = node<generic_dict_state_value_node>();
    const auto input = ScalarValue<Dict<i64, i64>>{std::array{std::pair<i64, i64>{1, 7}}};
    const auto graph = [&] { return state_node(input); };

    CHECK(hg::run_graph(graph).equals<i64>({7}));
}

TEST_CASE("generic scalar state resolves constrained types and owns its value",
          "[node][state][scalar][generic][declaration:generic][feature:state][scalar:generic]") {
    const auto state_node = node<generic_scalar_state_node>();

    const auto retain = [&](wp<TS<string>> value) { return state_node(value); };

    CHECK(hg::run_graph(retain, {"first", "second", "third"}).equals<string>({"first", "second", "third"}));
}

TEST_CASE("runtime-resolved scalar state reset releases its owned storage",
          "[node][state][scalar][generic][allocation][feature:state][scalar:generic]") {
    auto memory = counting_memory_resource{};
    {
        auto allocation = allocator{memory};
        auto state = GlobalState{allocation};
        const auto &runtime_type = cpp_scalar_runtime_type<string>();
        using Stored = details::scalar_stored_t<string>;
        auto input = std::optional{ScalarValue<string>{std::string(256, 'x'), allocation}};
        auto before = std::size_t{};
        auto after_set = std::size_t{};
        auto after_input_release = std::size_t{};
        auto after_reset = std::size_t{};

        state.write([&](auto &) {
            alignas(Stored) std::byte storage[sizeof(Stored)];
            runtime_type.construct_initial_value(storage);
            const auto cleanup = util::scope_exit{[&]() noexcept {
                auto allocation = details::current_scalar_allocator();
                runtime_type.destroy(storage, allocation);
            }};
            auto value = State<SCALAR>{runtime_type, storage};
            before = memory.allocations();
            value.set(input->view());
            after_set = memory.allocations();
            input.reset();
            after_input_release = memory.allocations();
            CHECK(scalar_cast<string>(value.value()).value() == std::string(256, 'x'));
            value.reset();
            after_reset = memory.allocations();
        });

        CHECK(after_set == before);
        CHECK(after_input_release == before);
        CHECK(after_reset < after_input_release);
    }

    CHECK(memory.allocations() == 0);
}

TEST_CASE("runtime-resolved scalar state rejects types without initial-state support",
          "[node][state][scalar][generic][feature:state][scalar:generic]") {
    const auto state_node = node<unsupported_scalar_state_node>();
    const auto input = ScalarValue<Opaque<std::string>>{std::string{"unsupported"}};
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        state_node(input);
    }

    wiring.finalize();
    CHECK_THROWS_AS(static_cast<void>(CompiledGraph{wiring}), std::invalid_argument);
}

namespace {

struct generic_set_dict_state_node {
    Scalar<Set<K>> set_type;
    Scalar<Dict<K, V>> dict_type;
    Scalar<K> key;
    Scalar<V> value;
    State<Set<K>> set_state;
    State<Dict<K, V>> dict_state;

    void start(EvaluationContext *context) const {
        if (!set_type.contains(key)) {
            throw std::logic_error{"generic set input does not contain its test key"};
        }

        (void)set_state->insert(key);
        (void)set_state->erase(key);
        (void)set_state->insert(key);
        dict_state->insert_or_assign(key, value);
        (void)dict_state->erase(key);
        dict_state->insert_or_assign(key, value);

        context->global_state().write([&](auto &global_state) {
            global_state.set(util::symbol{"dict_input"}, dict_type.at(key));
            global_state.set(util::symbol{"dict_result"}, dict_state->at(key));
            global_state.set(util::symbol{"set_result"},
                             ScalarValue{static_cast<i64>(set_state->size())});
        });
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("generic set and dictionary state use resolved storage",
          "[node][state][scalar][generic][declaration:generic][feature:state][scalar:set][scalar:dict]"
          "[scalar:generic]") {
    const auto generic_set_dict_state = node<generic_set_dict_state_node>();

    const auto set_type = ScalarValue<Set<i64>>{std::array<i64, 1>{2}};
    const auto dict_type = ScalarValue<Dict<i64, string>>{
        std::array{std::pair{i64{2}, std::string_view{"one"}}}};
    const auto key = ScalarValue{i64{2}};
    const auto value = ScalarValue{"two"};
    auto state = GlobalState{};

    run_graph([&] { generic_set_dict_state(set_type, dict_type, key, value); }, GraphRunOptions{.global_state = &state});

    state.read([](const auto &values) {
        CHECK(*scalar_cast<string>(values.at("dict_input")) == "one");
        CHECK(*scalar_cast<string>(values.at("dict_result")) == "two");
        CHECK(*scalar_cast<i64>(values.at("set_result")) == 1);
    });
}

namespace {

struct composed_dict_state_node {
    Scalar<K> key;
    Scalar<V> value;
    State<Dict<K, V>> state;
    Out<TS<V>> output;

    void start() const {
        state->insert_or_assign(key, value);
        output.set_value(state->at(key));
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("generic dictionary state composes storage from separate resolved types",
          "[node][state][scalar][generic][declaration:generic][feature:state][scalar:dict]"
          "[scalar:generic]") {
    const auto composed_dict_state = node<composed_dict_state_node>();

    const auto key = ScalarValue{i64{2}};
    const auto value = ScalarValue{"two"};

    const auto graph = [&] { return composed_dict_state(key, value); };

    CHECK(hg::run_graph(graph).equals<string>({"two"}));
}

namespace {

struct composed_list_set_state_node {
    Scalar<K> value;
    State<List<K>> list;
    State<Set<K>> set;
    Out<TS<K>> output;

    void start() const {
        list->append(value);
        (void)set->insert(value);

        if (!set->contains(value)) {
            throw std::logic_error{"composed set does not contain its inserted value"};
        }

        output.set_value(list[0]);
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("generic list and set state compose storage from their resolved item type",
          "[node][state][scalar][generic][declaration:generic][feature:state][scalar:list][scalar:set]"
          "[scalar:generic]") {
    const auto composed_list_set_state = node<composed_list_set_state_node>();

    const auto value = ScalarValue{i64{3}};

    const auto graph = [&] { return composed_list_set_state(value); };

    CHECK(hg::run_graph(graph).equals<i64>({3}));
}

TEST_CASE("a runtime graph releases composed collection state storage",
          "[node][state][scalar][generic][declaration:generic][allocation][feature:state]") {
    const auto composed_dict_state = node<composed_dict_state_node>();

    const auto key = ScalarValue{i64{2}};
    const auto value = ScalarValue{"two"};
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        (void)composed_dict_state(key, value);
    }

    wiring.finalize();
    const auto graph = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    auto state = GlobalState{};
    {
        auto runtime = RuntimeGraph{graph, allocator{memory}, state};
        SimulationEvaluationEngine{}.run(runtime, MIN_DT + std::chrono::microseconds{1});
    }

    CHECK(memory.allocations() == 0);
}

namespace {

struct generic_nested_state_node {
    Scalar<K> key;
    Scalar<List<V>> values;
    State<Dict<K, List<V>>> state;
    Out<TS<V>> output;

    void start() const {
        state->insert_or_assign(key, values);
        state->insert_or_assign(key, values);
        auto stored = state->at(key);
        stored->append(values[0]);

        output.set_value(stored[2]);
    }

    void evaluate() const {}
};

struct generic_nested_snapshot_state_node {
    Scalar<K> key;
    Scalar<List<V>> initial;
    In<TS<V>> action;
    State<Dict<K, List<V>>> state;
    Out<TS<Dict<K, List<V>>>> output;

    void start() const { state->insert_or_assign(key, initial); }

    void evaluate() const {
        const auto snapshot = ScalarValue<>{state->value()};
        state->at(key)->append(action.value_view());
        output.set_value(snapshot.view());
    }
};

struct generic_key_list_child_snapshot_state_node {
    Scalar<K> key;
    Scalar<List<i64>> initial;
    In<TS<i64>> action;
    State<Dict<K, List<i64>>> state;
    Out<TS<Dict<K, List<i64>>>> output;

    void start() const { state->insert_or_assign(key, initial); }

    void evaluate() const {
        const auto snapshot = ScalarValue<>{state->value()};
        state->at(key).append(*action);
        output.set_value(snapshot.view());
    }
};

struct generic_key_set_child_snapshot_state_node {
    Scalar<K> key;
    Scalar<Set<i64>> initial;
    In<TS<i64>> action;
    State<Dict<K, Set<i64>>> state;
    Out<TS<Dict<K, Set<i64>>>> output;

    void start() const { state->insert_or_assign(key, initial); }

    void evaluate() const {
        const auto snapshot = ScalarValue<>{state->value()};
        (void)state->at(key).insert(*action);
        output.set_value(snapshot.view());
    }
};

struct generic_key_dict_child_snapshot_state_node {
    Scalar<K> key;
    Scalar<Dict<i64, i64>> initial;
    In<TS<i64>> action;
    State<Dict<K, Dict<i64, i64>>> state;
    Out<TS<Dict<K, Dict<i64, i64>>>> output;

    void start() const { state->insert_or_assign(key, initial); }

    void evaluate() const {
        const auto snapshot = ScalarValue<>{state->value()};
        state->at(key).insert_or_assign(*action, *action + 100);
        output.set_value(snapshot.view());
    }
};

} // namespace

TEST_CASE("generic nested collection state returns mutable resolved items",
          "[node][state][scalar][generic][declaration:generic][collection][feature:state]"
          "[scalar:generic]") {
    const auto generic_nested_state = node<generic_nested_state_node>();

    const auto key = ScalarValue{i64{2}};
    const auto items = ScalarValue<List<string>>{std::array<std::string_view, 2>{"one", "two"}};

    const auto graph = [&] { return generic_nested_state(key, items); };

    CHECK(hg::run_graph(graph).equals<string>({"one"}));
}

TEST_CASE("generic nested collection snapshots retain their child values",
          "[node][state][scalar][generic][declaration:generic][collection][feature:state]"
          "[scalar:generic][storage:variable]") {
    const auto generic_nested_snapshot_state = node<generic_nested_snapshot_state_node>();
    const auto key = ScalarValue{i64{2}};
    const auto initial = ScalarValue<List<string>>{std::array<std::string_view, 2>{"one", "two"}};
    const auto graph = [&](wp<TS<string>> action) {
        return generic_nested_snapshot_state(key.view(), initial.view(), action);
    };

    const auto values = hg::run_graph(graph, {"three", "four"});
    REQUIRE(values.size() == 2);
    const auto first_value = values[0];
    const auto second_value = values[1];
    const auto first = scalar_cast<Dict<i64, List<string>>>(first_value->view());
    const auto second = scalar_cast<Dict<i64, List<string>>>(second_value->view());
    REQUIRE(first.at(2).size() == 2);
    CHECK(first.at(2)[0].value() == "one");
    REQUIRE(second.at(2).size() == 3);
    CHECK(second.at(2)[2].value() == "three");
}

TEST_CASE("generic-key dictionary snapshots retain a concrete List child",
          "[node][state][scalar][generic][declaration:generic][collection][feature:state]"
          "[scalar:generic][storage:variable]") {
    const auto generic_key_list_child = node<generic_key_list_child_snapshot_state_node>();
    const auto key = ScalarValue{i64{2}};
    const auto initial = ScalarValue<List<i64>>{std::array<i64, 1>{10}};
    const auto graph = [&](wp<TS<i64>> action) {
        return generic_key_list_child(key.view(), initial.view(), action);
    };

    const auto values = hg::run_graph(graph, {20, 30});
    REQUIRE(values.size() == 2);
    const auto first = scalar_cast<Dict<i64, List<i64>>>(values[0]->view());
    const auto second = scalar_cast<Dict<i64, List<i64>>>(values[1]->view());
    REQUIRE(first.at(2).size() == 1);
    CHECK(first.at(2)[0].value() == 10);
    REQUIRE(second.at(2).size() == 2);
    CHECK(second.at(2)[1].value() == 20);
}

TEST_CASE("generic-key dictionary snapshots retain a concrete Set child",
          "[node][state][scalar][generic][declaration:generic][collection][feature:state]"
          "[scalar:generic][storage:variable]") {
    const auto generic_key_set_child = node<generic_key_set_child_snapshot_state_node>();
    const auto key = ScalarValue{i64{2}};
    const auto initial = ScalarValue<Set<i64>>{std::array<i64, 1>{10}};
    const auto graph = [&](wp<TS<i64>> action) {
        return generic_key_set_child(key.view(), initial.view(), action);
    };

    const auto values = hg::run_graph(graph, {20, 30});
    REQUIRE(values.size() == 2);
    const auto first = scalar_cast<Dict<i64, Set<i64>>>(values[0]->view());
    const auto second = scalar_cast<Dict<i64, Set<i64>>>(values[1]->view());
    CHECK(first.at(2).contains(10));
    CHECK_FALSE(first.at(2).contains(20));
    CHECK(second.at(2).contains(20));
    CHECK_FALSE(second.at(2).contains(30));
}

TEST_CASE("generic-key dictionary snapshots retain a concrete Dict child",
          "[node][state][scalar][generic][declaration:generic][collection][feature:state]"
          "[scalar:generic][storage:variable]") {
    const auto generic_key_dict_child = node<generic_key_dict_child_snapshot_state_node>();
    const auto key = ScalarValue{i64{2}};
    const auto initial = ScalarValue<Dict<i64, i64>>{std::array{std::pair{i64{10}, i64{100}}}};
    const auto graph = [&](wp<TS<i64>> action) {
        return generic_key_dict_child(key.view(), initial.view(), action);
    };

    const auto values = hg::run_graph(graph, {20, 30});
    REQUIRE(values.size() == 2);
    const auto first = scalar_cast<Dict<i64, Dict<i64, i64>>>(values[0]->view());
    const auto second = scalar_cast<Dict<i64, Dict<i64, i64>>>(values[1]->view());
    CHECK(first.at(2).at(10).value() == 100);
    CHECK_FALSE(first.at(2).contains(20));
    CHECK(second.at(2).at(20).value() == 120);
    CHECK_FALSE(second.at(2).contains(30));
}

namespace {

struct nested_collection_state_node {
    Scalar<List<i64>> initial;
    State<Dict<i64, List<i64>>> state;
    Out<TS<i64>> output;

    void start() const {
        state->insert_or_assign(1, initial);
        state->at(1).append(9);
        state->insert_or_assign(1, initial);

        output.set(static_cast<i64>(state->at(1).size()));
    }

    void evaluate() const {}
};

struct nested_bundle_list_state_node {
    Scalar<List<Bundle<ListStateBaseBundle>>> initial;
    State<Dict<i64, List<Bundle<ListStateBaseBundle>>>> values;
    Out<TS<List<Bundle<ListStateBaseBundle>>>> output;

    void start() const {
        values->insert_or_assign(1, initial);
        output.set(static_cast<List<Bundle<ListStateBaseBundle>>>(values->at(1)));
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("nested collection state returns mutable child views", "[node][state][scalar][collection][feature:state]") {
    const auto nested_collection_state = node<nested_collection_state_node>();

    const auto initial = ScalarValue<List<i64>>{std::array<i64, 1>{7}};

    const auto graph = [&] { return nested_collection_state(initial); };

    CHECK(hg::run_graph(graph).equals<i64>({1}));
}

TEST_CASE("nested mutable List reads preserve derived bundle runtime types",
          "[node][state][scalar][collection][bundle][binding:covariant][feature:state][storage:variable]") {
    const auto nested_bundle_list_state = node<nested_bundle_list_state_node>();
    auto memory = allocator{};
    const auto derived = bundle<ListStateDerivedBundle>(memory, i64{2}, i64{3});
    const auto *derived_runtime_type = &derived.runtime_type();
    const auto base = scalar_cast<Bundle<ListStateBaseBundle>>(derived);
    const auto initial = ScalarValue<List<Bundle<ListStateBaseBundle>>>{std::array{base}};
    const auto graph = [&] { return nested_bundle_list_state(initial.view()); };

    const auto values = hg::run_graph(graph);
    REQUIRE(values.size() == 1);
    const auto result_value = values[0];
    const auto result = scalar_cast<List<Bundle<ListStateBaseBundle>>>(result_value->view());
    REQUIRE(result.size() == 1);
    CHECK(&result[0].runtime_type() == derived_runtime_type);
}

namespace {

struct dict_list_state_snapshot_node {
    Scalar<List<i64>> initial;
    In<TS<i64>> action;
    State<Dict<i64, List<i64>>> values;
    Out<TS<List<i64>>> output;

    void start() const { values->insert_or_assign(1, initial); }

    void evaluate() const {
        const auto items = values->at(1);
        items.append(*action);
        output.set(static_cast<List<i64>>(items));
    }
};

struct list_dict_list_state_snapshot_node {
    Scalar<Dict<i64, List<i64>>> initial;
    In<TS<i64>> action;
    State<List<Dict<i64, List<i64>>>> values;
    Out<TS<List<i64>>> output;

    void start() const { values->append(initial.value()); }

    void evaluate() const {
        const auto items = (*values)[0].at(1);
        items.append(*action);
        output.set(static_cast<List<i64>>(items));
    }
};

struct retained_list_child_state_snapshot_node {
    Scalar<List<i64>> initial;
    In<TS<i64>> action;
    State<List<List<i64>>> values;
    Out<TS<List<List<i64>>>> output;

    void start() const { values->append(initial.value()); }

    void evaluate() const {
        const auto child = (*values)[0];
        const auto snapshot = ScalarValue<List<List<i64>>>{static_cast<List<List<i64>>>(*values)};
        child.append(*action);
        output.set(snapshot.view().value());
    }
};

struct retained_dict_child_state_snapshot_node {
    Scalar<List<i64>> initial;
    In<TS<i64>> action;
    State<Dict<i64, List<i64>>> values;
    Out<TS<Dict<i64, List<i64>>>> output;

    void start() const { values->insert_or_assign(1, initial); }

    void evaluate() const {
        const auto child = values->at(1);
        const auto snapshot = ScalarValue<Dict<i64, List<i64>>>{static_cast<Dict<i64, List<i64>>>(*values)};
        REQUIRE(values->size() == 1);
        REQUIRE(snapshot.view().size() == 1);
        child.append(*action);
        output.set(snapshot.view().value());
    }
};

struct retained_list_dict_child_state_snapshot_node {
    Scalar<Dict<i64, List<i64>>> initial;
    In<TS<i64>> action;
    State<List<Dict<i64, List<i64>>>> values;
    Out<TS<List<Dict<i64, List<i64>>>>> output;

    void start() const { values->append(initial.value()); }

    void evaluate() const {
        const auto child = (*values)[0].at(1);
        const auto snapshot =
            ScalarValue<List<Dict<i64, List<i64>>>>{static_cast<List<Dict<i64, List<i64>>>>(*values)};
        child.append(*action);
        output.set(snapshot.view().value());
    }
};

struct retained_nested_dict_child_state_snapshot_node {
    Scalar<Dict<i64, Dict<i64, List<i64>>>> initial;
    In<TS<i64>> action;
    State<Dict<i64, Dict<i64, List<i64>>>> values;
    Out<TS<Dict<i64, Dict<i64, List<i64>>>>> output;

    void start() const { values->insert_or_assign(1, initial.at(1)); }

    void evaluate() const {
        const auto child = values->at(1).at(2);
        const auto snapshot =
            ScalarValue<Dict<i64, Dict<i64, List<i64>>>>{static_cast<Dict<i64, Dict<i64, List<i64>>>>(*values)};
        child.append(*action);
        output.set(snapshot.view().value());
    }
};

} // namespace

TEST_CASE("a mutable dictionary list publishes independent time-series values",
          "[node][state][time_series][scalar][dict][list][feature:scalar-storage][storage:variable]") {
    const auto source = node<dict_list_state_snapshot_node>();
    const auto initial = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};
    const auto graph = [&](wp<TS<i64>> action) { return source(initial.view(), action); };

    const auto values = hg::run_graph(graph, {3, 4});
    REQUIRE(values.size() == 2);
    const auto first_value = values[0];
    const auto second_value = values[1];
    const auto first = scalar_cast<List<i64>>(first_value->view());
    const auto second = scalar_cast<List<i64>>(second_value->view());
    REQUIRE(first.size() == 3);
    REQUIRE(second.size() == 4);
    CHECK(first[2].value() == 3);
    CHECK(second[2].value() == 3);
    CHECK(second[3].value() == 4);
}

TEST_CASE("a mutable list of dictionaries publishes independent time-series values",
          "[node][state][time_series][scalar][list][dict][feature:scalar-storage][storage:variable]") {
    const auto source = node<list_dict_list_state_snapshot_node>();
    const auto initial_items = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};
    const auto initial_entries = std::array{std::pair{i64{1}, initial_items.view()}};
    const auto initial = ScalarValue<Dict<i64, List<i64>>>{initial_entries};
    const auto graph = [&](wp<TS<i64>> action) { return source(initial.view(), action); };

    const auto values = hg::run_graph(graph, {3, 4});
    REQUIRE(values.size() == 2);
    const auto first_value = values[0];
    const auto second_value = values[1];
    const auto first = scalar_cast<List<i64>>(first_value->view());
    const auto second = scalar_cast<List<i64>>(second_value->view());
    REQUIRE(first.size() == 3);
    REQUIRE(second.size() == 4);
    CHECK(first[2].value() == 3);
    CHECK(second[2].value() == 3);
    CHECK(second[3].value() == 4);
}

TEST_CASE("a retained nested list view cannot mutate a later snapshot",
          "[node][state][time_series][scalar][list][feature:scalar-storage][storage:variable]") {
    const auto source = node<retained_list_child_state_snapshot_node>();
    const auto initial = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};
    const auto graph = [&](wp<TS<i64>> action) { return source(initial.view(), action); };

    const auto values = hg::run_graph(graph, {3, 4});
    REQUIRE(values.size() == 2);
    const auto first_value = values[0];
    const auto second_value = values[1];
    const auto first = scalar_cast<List<List<i64>>>(first_value->view());
    const auto second = scalar_cast<List<List<i64>>>(second_value->view());
    REQUIRE(first[0].size() == 2);
    CHECK(first[0][0].value() == 1);
    CHECK(first[0][1].value() == 2);
    REQUIRE(second[0].size() == 3);
    CHECK(second[0][2].value() == 3);
}

TEST_CASE("a retained dictionary child view cannot mutate a later snapshot",
          "[node][state][time_series][scalar][dict][list][feature:scalar-storage][storage:variable]") {
    const auto source = node<retained_dict_child_state_snapshot_node>();
    const auto initial = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};
    const auto graph = [&](wp<TS<i64>> action) { return source(initial.view(), action); };

    const auto values = hg::run_graph(graph, {3, 4});
    REQUIRE(values.size() == 2);
    const auto first_value = values[0];
    const auto second_value = values[1];
    const auto first = scalar_cast<Dict<i64, List<i64>>>(first_value->view());
    const auto second = scalar_cast<Dict<i64, List<i64>>>(second_value->view());
    REQUIRE(first.at(1).size() == 2);
    CHECK(first.at(1)[0].value() == 1);
    CHECK(first.at(1)[1].value() == 2);
    REQUIRE(second.at(1).size() == 3);
    CHECK(second.at(1)[2].value() == 3);
}

TEST_CASE("a retained list and dictionary child view preserves nested runtime storage",
          "[node][state][time_series][scalar][list][dict][feature:scalar-storage][storage:variable]") {
    const auto source = node<retained_list_dict_child_state_snapshot_node>();
    const auto initial_items = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};
    const auto initial_entries = std::array{std::pair{i64{1}, initial_items.view()}};
    const auto initial = ScalarValue<Dict<i64, List<i64>>>{initial_entries};
    const auto graph = [&](wp<TS<i64>> action) { return source(initial.view(), action); };

    const auto values = hg::run_graph(graph, {3, 4});
    REQUIRE(values.size() == 2);
    const auto first_value = values[0];
    const auto second_value = values[1];
    const auto first = scalar_cast<List<Dict<i64, List<i64>>>>(first_value->view());
    const auto second = scalar_cast<List<Dict<i64, List<i64>>>>(second_value->view());
    REQUIRE(first[0].at(1).size() == 2);
    CHECK(first[0].at(1)[0].value() == 1);
    CHECK(first[0].at(1)[1].value() == 2);
    REQUIRE(second[0].at(1).size() == 3);
    CHECK(second[0].at(1)[2].value() == 3);
}

TEST_CASE("a retained nested dictionary child view cannot mutate a later snapshot",
          "[node][state][time_series][scalar][dict][list][feature:scalar-storage][storage:variable]") {
    const auto source = node<retained_nested_dict_child_state_snapshot_node>();
    const auto initial_items = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};
    const auto inner_entries = std::array{std::pair{i64{2}, initial_items.view()}};
    const auto inner = ScalarValue<Dict<i64, List<i64>>>{inner_entries};
    const auto outer_entries = std::array{std::pair{i64{1}, inner.view()}};
    const auto initial = ScalarValue<Dict<i64, Dict<i64, List<i64>>>>{outer_entries};
    const auto graph = [&](wp<TS<i64>> action) { return source(initial.view(), action); };

    const auto values = hg::run_graph(graph, {3, 4});
    REQUIRE(values.size() == 2);
    const auto first_value = values[0];
    const auto second_value = values[1];
    const auto first = scalar_cast<Dict<i64, Dict<i64, List<i64>>>>(first_value->view());
    const auto second = scalar_cast<Dict<i64, Dict<i64, List<i64>>>>(second_value->view());
    REQUIRE(first.at(1).at(2).size() == 2);
    CHECK(first.at(1).at(2)[0].value() == 1);
    CHECK(first.at(1).at(2)[1].value() == 2);
    REQUIRE(second.at(1).at(2).size() == 3);
    CHECK(second.at(1).at(2)[2].value() == 3);
}

TEST_CASE("runtime graphs have independent generic collection state",
          "[node][state][scalar][generic][declaration:generic][runtime][feature:state][scalar:generic]") {
    const auto generic_list_state = node<generic_list_state_node>();

    auto results = std::vector<i64>{};

    const auto observe = node([&](In<TS<i64>> input) {
        results.push_back(*input);
    });

    const auto input = ScalarValue<List<i64>>{std::array<i64, 2>{3, 4}};
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        observe(generic_list_state(input));
    }

    wiring.finalize();
    const auto graph = CompiledGraph{wiring};
    for (auto run = 0; run < 2; ++run) {
        auto state = GlobalState{};
        auto runtime = RuntimeGraph{graph, state};
        SimulationEvaluationEngine{}.run(runtime, MIN_DT + std::chrono::microseconds{1});
        CHECK(results.size() == static_cast<std::size_t>(run + 1));
        CHECK(results.back() == 4);
    }
}

static_assert(std::derived_from<MutableList<i64>, List<i64>>);
static_assert(std::derived_from<MutableSet<i64>, Set<i64>>);
static_assert(std::derived_from<MutableDict<i64, i64>, Dict<i64, i64>>);
static_assert(sizeof(State<Dict<SCALAR, List<SCALAR>>>) == 2 * sizeof(void *));
