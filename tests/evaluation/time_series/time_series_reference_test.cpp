#include <hg/graph.hpp>
#include <hg/graph/dynamic_node_subscriber_storage.hpp>
#include <hg/graph/dynamic_subscribers.hpp>
#include <hg/literal/sentinel.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/ref/ref_input_sample.hpp>
#include <hg/time_series/ref/ref_notification.hpp>
#include <hg/time_series/ref/ref_provider.hpp>
#include <hg/time_series/ref/ref_storage.hpp>
#include <hg/time_series/tsd/tsd_key_subscription.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_input.hpp>
#include <hg/time_series/tsb/tsb_runtime_type.hpp>
#include <hg/time_series/details/contained_time_series_layout.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/time_series/tsl/tsl_storage.hpp>
#include <hg/time_series/tss/tss_runtime_type.hpp>
#include <hg/time_series/tss/tss_storage.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/time_series/tsd/tsd_key_subscription.hpp>
#include <hg/time_series/tsd/tsd_output.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/time_series/tsd/tsd_storage.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/catch_test_macros.hpp>

#include "../../utils/counting_memory_resource.hpp"
#include "../../value/scalar/test_scalar_provider.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <numeric>
#include <optional>
#include <ranges>
#include <vector>

using namespace hg;

namespace {

using namespace hg::literals;

struct alignas(64) WideProviderKeyStorage {
    int number{};
    std::array<std::byte, 64> padding{};
};

class WideProviderKeyRuntime final : public ScalarRuntimeType {
  public:
    WideProviderKeyRuntime()
        : ScalarRuntimeType{cpp_scalar_type<test_scalar_provider::value>(), sizeof(WideProviderKeyStorage),
                            alignof(WideProviderKeyStorage), false, false, true} {}

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<WideProviderKeyStorage *>(destination));
    }

    void copy_construct(void *destination, const void *source, allocator &) const override {
        std::construct_at(static_cast<WideProviderKeyStorage *>(destination),
                          *static_cast<const WideProviderKeyStorage *>(source));
    }

    std::size_t hash(const void *) const override { return 0; }

    void destroy(void *value, allocator &) const noexcept override {
        std::destroy_at(static_cast<WideProviderKeyStorage *>(value));
    }

  private:
    void do_construct_from_input(void *destination, const details::ScalarData &source, allocator &) const override {
        std::construct_at(static_cast<WideProviderKeyStorage *>(destination),
                          WideProviderKeyStorage{
                              .number = details::scalar_data_value<test_scalar_provider::value>(source).get()});
    }

    void do_assign_from_input(void *destination, const details::ScalarData &source) const override {
        static_cast<WideProviderKeyStorage *>(destination)->number =
            details::scalar_data_value<test_scalar_provider::value>(source).get();
    }

    bool equals_same_type(const void *stored, const details::ScalarData &other) const override {
        return static_cast<const WideProviderKeyStorage *>(stored)->number ==
               details::scalar_data_value<test_scalar_provider::value>(other).get();
    }
};

const ScalarRuntimeType &wide_provider_key_runtime() {
    static const auto runtime = util::static_storage<WideProviderKeyRuntime>{};
    return runtime.get();
}

inline constexpr auto G = guarantee_variable<"G">;

struct changing_reference_target {
    static constexpr bool uses_timed_scheduling = true;

    State<int> step;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output.set(20);
        } else if (*step == 1) {
            output.invalidate();
        } else {
            output.set(30);
            ++*step;
            return;
        }

        ++*step;
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }
};

struct invalidating_then_revalidating_reference_target {
    static constexpr bool uses_timed_scheduling = true;

    State<int> step;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output.invalidate();
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        } else {
            output.set(20);
        }
        ++*step;
    }
};

struct delayed_revalidating_reference_target {
    static constexpr bool uses_timed_scheduling = true;

    State<int> step;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output.invalidate();
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{2});
        } else {
            output.set(20);
        }
        ++*step;
    }
};

struct reference_pass {
    In<REF<TS<i64>>> input;
    Out<REF<TS<i64>>> output;

    void evaluate() const {
        output.copy(input);
        ++evaluation_count;
    }

    inline static int evaluation_count{};
};

struct optional_reference_consumer {
    In<TS<i64>, optional> input;

    void evaluate() const {}
};

struct sampled_left_source {
    Out<TS<i64>> output;
    void start() const { output.set(10); }
    void evaluate() const {}
};

struct sampled_right_source {
    Out<TS<i64>> output;
    void start() const { output.set(20); }
    void evaluate() const {}
};

template <template <typename, auto...> typename Field> struct DictionaryBundle {
    Field<TSD<i64, TS<i64>>> dictionary;
};

template <template <typename, auto...> typename Field> struct NativeReferenceBundle {
    Field<TS<i64>> value;
    Field<REF<TS<i64>>> selected;
};

template <template <typename, auto...> typename Field> struct AdaptedReferenceBundle {
    Field<REF<TS<i64>>> value;
    Field<TS<i64>> selected;
};

template <template <typename, auto...> typename Field> struct NestedReferenceBundle {
    Field<TSL<TS<i64>, 1>> values;
};

template <template <typename, auto...> typename Field> struct CollectionIdentitySourceBundle {
    Field<TS<test_scalar_provider::value>> direct;
    Field<TS<i64>> adapted;
};

template <template <typename, auto...> typename Field> struct CollectionIdentityRequestedBundle {
    Field<TS<test_scalar_provider::value>> direct;
    Field<REF<TS<i64>>> adapted;
};

struct invalidating_sparse_reference_target {
    static constexpr bool uses_timed_scheduling = true;

    Out<TSL<TS<i64>>> output;

    void start(EvaluationContext *context) const {
        output[100].set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const { output.invalidate(); }
};

struct switching_sparse_reference_condition {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<bool>> output;

    void start(EvaluationContext *context) const {
        output.set(false);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const { output.set(true); }
};

struct WideKeyDictionarySource {
    using output_time_series_type = TSD<test_scalar_provider::value, TS<i64>>;

    explicit WideKeyDictionarySource(const TimeSeriesRuntimeType &runtime_type) : runtime_type_{&runtime_type} {}

    const Signature &signature() const {
        static const auto signature = Signature{util::symbol{"wide_key_dictionary_source"}, {},
                                                output_time_series_type::type()};
        return signature;
    }

    const TimeSeriesRuntimeType &output_runtime_type(const WiringArguments &) const noexcept {
        return *runtime_type_;
    }

    static void start(NodeInvocation<> invocation) {
        invocation.output<output_time_series_type>().apply({{test_scalar_provider::value{7}, 10}});
    }

  private:
    const TimeSeriesRuntimeType *runtime_type_;
};

struct ReferenceObservation {
    bool valid;
    bool modified;
    bool became_valid;
    bool became_invalid;
    i64 value;
    EvaluationTime last_updated;

    bool operator==(const ReferenceObservation &) const = default;
};

} // namespace

TEST_CASE("TSD representation runtime types ignore source and requested layouts",
          "[feature:reference][series:tsd][scalar:integer][binding:reference-to-value]"
          "[representation:covariant]") {
    using Key = test_scalar_provider::value;

    const auto &provided_type = static_cast<const TimeSeriesDictionaryType &>(TSD<Key, REF<TS<Key>>>::type());
    const auto &requested_type = static_cast<const TimeSeriesDictionaryType &>(TSD<Key, TS<Key>>::type());
    const auto &reference_item = resolve_time_series_runtime_type(REF<TS<Key>>::type());
    const auto &canonical_item = resolve_time_series_runtime_type(TS<Key>::type());
    const auto &alternate_item = time_series_value_runtime_type(TS<Key>::type(),
                                                                test_scalar_provider::canonicalizing_runtime_type());
    const auto &canonical_key = cpp_scalar_runtime_type<Key>();
    const auto &source_default_layout = details::time_series_dictionary_runtime_type(
        provided_type, canonical_key, reference_item);
    const auto &source_alternate_key_layout = details::time_series_dictionary_runtime_type(
        provided_type, wide_provider_key_runtime(), reference_item);
    const auto &requested_default_layout = details::time_series_dictionary_runtime_type(
        requested_type, canonical_key, canonical_item);
    const auto &requested_alternate_item_layout = details::time_series_dictionary_runtime_type(
        requested_type, canonical_key, alternate_item);

    const auto &first = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(
        details::ReferenceProvider::representation_runtime_type(source_default_layout, requested_default_layout));
    const auto &alternate_source = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(
        details::ReferenceProvider::representation_runtime_type(source_alternate_key_layout, requested_default_layout));
    const auto &alternate_request = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(
        details::ReferenceProvider::representation_runtime_type(source_default_layout,
                                                                requested_alternate_item_layout));

    CHECK(&first == &alternate_source);
    CHECK(&first == &alternate_request);
    CHECK(&first.key_runtime_type() == &canonical_key);
    CHECK(&first.item_runtime_type() == &canonical_item);
    CHECK(requested_default_layout.try_item_layout(key_set_item_id));
    CHECK_FALSE(first.try_item_layout(key_set_item_id));

    const auto &requested_reference =
        static_cast<const TimeSeriesReferenceType &>(REF<TS<Key>, TimeSeriesGuarantee::final>::type());
    const auto &value_dictionary = details::time_series_dictionary_runtime_type(
        requested_type, canonical_key, canonical_item);
    const auto &reference_dictionary = details::time_series_dictionary_runtime_type(
        static_cast<const TimeSeriesDictionaryType &>(TSD<Key, REF<TS<Key>>>::type()), canonical_key,
        resolve_time_series_runtime_type(REF<TS<Key>>::type()));
    const auto &routed = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(
        details::ReferenceProvider::representation_runtime_type(value_dictionary, reference_dictionary));
    CHECK(&routed.item_runtime_type() == &details::routed_time_series_reference_runtime_type(requested_reference));
}

TEST_CASE("fixed collection representation plans ignore direct field layouts",
          "[feature:reference][series:tsb][scalar:integer][binding:value-to-reference]"
          "[representation:covariant]") {
    using SourceBundle = TSB<CollectionIdentitySourceBundle>;
    using RequestedBundle = TSB<CollectionIdentityRequestedBundle>;

    const auto &source_type = static_cast<const TimeSeriesBundleType &>(SourceBundle::type());
    const auto &requested_type = resolve_time_series_runtime_type(RequestedBundle::type());
    const auto &canonical_direct = resolve_time_series_runtime_type(TS<test_scalar_provider::value>::type());
    const auto &alternate_direct = time_series_value_runtime_type(
        TS<test_scalar_provider::value>::type(), test_scalar_provider::canonicalizing_runtime_type());
    const auto &adapted = resolve_time_series_runtime_type(TS<i64>::type());
    const auto canonical_items = std::array<const TimeSeriesRuntimeType *, 2>{&canonical_direct, &adapted};
    const auto alternate_items = std::array<const TimeSeriesRuntimeType *, 2>{&alternate_direct, &adapted};
    const auto &canonical_source = details::time_series_bundle_runtime_type(source_type, canonical_items);
    const auto &alternate_source = details::time_series_bundle_runtime_type(source_type, alternate_items);

    const auto &first = details::ReferenceProvider::representation_runtime_type(canonical_source, requested_type);
    const auto &alternate = details::ReferenceProvider::representation_runtime_type(alternate_source, requested_type);

    CHECK(&first == &alternate);
    CHECK(&first.item_runtime_type(0) == &canonical_direct);
    const auto &reference_type = static_cast<const TimeSeriesReferenceType &>(REF<TS<i64>>::type());
    CHECK(&first.item_runtime_type(1) == &details::routed_time_series_reference_runtime_type(reference_type));
}

TEST_CASE("a TSD reference representation reads keys and items with their actual runtimes",
          "[feature:reference][series:tsd][scalar:integer][binding:value-to-reference]"
          "[representation:covariant]") {
    using Key = test_scalar_provider::value;

    const auto &source_type = static_cast<const TimeSeriesDictionaryType &>(TSD<Key, TS<i64>>::type());
    const auto &source_item = resolve_time_series_runtime_type(TS<i64>::type());
    const auto &source_runtime = details::time_series_dictionary_runtime_type(
        source_type, wide_provider_key_runtime(), source_item);
    const auto &reference_type =
        static_cast<const TimeSeriesReferenceType &>(REF<TS<i64>, TimeSeriesGuarantee::final>::type());
    auto observed_key_runtime = static_cast<const ScalarRuntimeType *>(nullptr);
    auto observed_item_runtime = static_cast<const TimeSeriesRuntimeType *>(nullptr);
    auto observed_key = 0;

    const auto observe = node([&](In<TSD<Key, REF<TS<i64>>>> input, Out<TS<i64>> output) {
        const auto id = input.next_item_id(0);
        const auto key = input.key_at(id);
        const auto item = input.item_at(id);
        observed_key_runtime = &key.runtime_type();
        observed_item_runtime = &item.runtime_type();
        observed_key = key.value().get();
        const auto resolved_item = details::ResolvedTimeSeries::resolve(item.value());
        const In<TS<i64>> value{resolved_item.last_updated, resolved_item.storage, *resolved_item.runtime_type};
        output.set(static_cast<i64>(observed_key + *value));
    });
    const auto source = RuntimeSignatureNodeTemplate<WideKeyDictionarySource>{WideKeyDictionarySource{source_runtime}};
    const auto graph = [&] { return observe(source()); };

    const auto actual = run_graph(graph);

    CHECK(actual.equals<i64>({17}));
    CHECK(observed_key == 7);
    CHECK(observed_key_runtime == &wide_provider_key_runtime());
    CHECK(observed_item_runtime == &details::routed_time_series_reference_runtime_type(reference_type));
}

TEST_CASE("a dereferenced input subscribes directly to a fixed target",
          "[evaluation][reference][feature:reference][series:value][scalar:integer]"
          "[binding:value-to-reference][binding:reference-to-value]") {
    const auto source = node<changing_reference_target>();

    const auto pass = node<reference_pass>();
    reference_pass::evaluation_count = 0;
    const auto graph = [&] { return pass(source()); };

    const auto actual = hg::run_graph(graph);

    CHECK(reference_pass::evaluation_count == 1);
    CHECK(actual.equals({10, 20, std::nullopt, 30}));
}

TEST_CASE("a missing TSD root converts to and from item references before becoming valid",
          "[evaluation][reference][tsd][validity][series:tsd][series:value][transition:invalidation]"
          "[transition:revalidation][binding:value-to-reference][binding:reference-to-value]"
          "[feature:reference]") {
    struct select_dictionary {
        In<TS<bool>> select_live;
        In<REF<TSD<i64, REF<TS<i64>>>>, optional> live;
        In<REF<TSD<i64, REF<TS<i64>>>>, optional> missing;
        Out<REF<TSD<i64, REF<TS<i64>>>>> output;

        void evaluate() const { output.copy(*select_live ? live : missing); }
    };

    const auto observe_value = node([](In<TSD<i64, TS<i64>>> dictionary, Out<TS<i64>> output) {
        output.set(dictionary.contains(1) ? *dictionary[1] : -1);
    });
    const auto select = node<select_dictionary>();
    const auto graph = [&](wp<TS<bool>> select_live, wp<TSD<i64, TS<i64>>> live) {
        const auto missing = operators::nothing[type<TSD<i64, TS<i64>>>]();
        return observe_value(select(select_live, live, missing));
    };

    CHECK(hg::run_graph(graph, hg::input<TS<bool>>({false, true, false}),
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, literal::SKIP, literal::SKIP}))
              .equals<i64>({std::nullopt, 10, std::nullopt}));
}

TEST_CASE("a generated reference value stays stable while its target changes",
          "[evaluation][reference][tsl][series:fixed-tsl][feature:reference][transition:update]"
          "[transition:invalidation][transition:revalidation][binding:value-to-reference]"
          "[binding:reference-to-value][guarantee:ordinary][representation:native]") {
    const auto source = node<changing_reference_target>();
    auto reference_evaluations = 0;
    auto target_evaluations = 0;
    const auto forward = node([&](In<TSL<REF<TS<i64>>, 1>> input, Out<REF<TS<i64>>> output) {
        ++reference_evaluations;
        output.copy(input[0]);
    });
    const auto read = node([&](In<TS<i64>, optional> input, Out<TS<i64>> output) {
        ++target_evaluations;
        if (input.valid()) {
            output.set(*input);
        } else {
            output.invalidate();
        }
    });
    const auto graph = [&] {
        return read(forward(tsl(source())));
    };

    CHECK(hg::run_graph(graph).equals({10, 20, std::nullopt, 30}));
    CHECK(reference_evaluations == 1);
    CHECK(target_evaluations == 4);
}

TEST_CASE("an ordinary reference can retarget a value input between stronger targets",
          "[feature:reference][feature:type-system][feature:test-graph][series:value][scalar:floating-point]"
          "[guarantee:ordinary][guarantee:final][guarantee:const][binding:reference-to-value]"
          "[shape:chain][transition:update][definition:function]") {
    const auto final_value = node([](Out<TS<double, TimeSeriesGuarantee::final>> output) {
        output.set(1.0);
    });

    const auto select = node(
        [](In<TS<bool>> use_constant,
           In<REF<TS<double, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::ordinary>> first,
           In<REF<TS<double, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::ordinary>> second,
           Out<REF<TS<double, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::ordinary>> output) {
            output.copy(*use_constant ? second : first);
        });

    const auto copy = node(
        [](In<TS<double, guarantee_variable<"G">>> input,
           Out<TS<double, guarantee_variable<"G">>> output) {
            output.set(*input);
        });

    const auto graph = [&](wp<TS<bool>> use_constant) {
        const auto constant_value = operators::const_(2.0);
        const auto selected = select(use_constant, final_value(), constant_value);
        const auto output = copy(selected);

        CHECK(&output.type() == &TS<double>::type());
        return output;
    };

    const auto actual = hg::run_graph(graph, std::array{false, true, false, true});

    CHECK(actual.equals<double>({1.0, 2.0, 1.0, 2.0}));
}

TEST_CASE("a deduplicated reference retarget samples equal constant values",
          "[feature:reference][feature:type-system][feature:test-graph][series:value][scalar:floating-point]"
          "[guarantee:deduplicated][guarantee:const][binding:reference-to-value]"
          "[shape:chain][transition:update][definition:function]") {
    const auto select = node(
        [](In<TS<bool>> use_second,
           In<REF<TS<double, TimeSeriesGuarantee::const_>,
                          TimeSeriesGuarantee::deduplicated>> first,
           In<REF<TS<double, TimeSeriesGuarantee::const_>,
                          TimeSeriesGuarantee::deduplicated>> second,
           Out<REF<TS<double, TimeSeriesGuarantee::const_>,
                           TimeSeriesGuarantee::deduplicated>> output) {
            output.copy(*use_second ? second : first);
        });

    const auto first = node(
        [](Out<TS<double, TimeSeriesGuarantee::const_>> output) { output.set(4.0); });

    const auto second = node(
        [](Out<TS<double, TimeSeriesGuarantee::const_>> output) { output.set(4.0); });

    const auto read = node([](In<TS<double, guarantee_variable<"G">>> input) { return *input; });

    const auto graph = [&](wp<TS<bool>> use_second) {
        return read(select(use_second, first(), second()));
    };

    const auto actual = hg::run_graph(graph, std::array{false, true, false, true});

    CHECK(actual.equals<double>({4.0, 4.0, 4.0, 4.0}));
}

TEST_CASE("a dereferenced list uses the requested runtime type when guarantees differ",
          "[evaluation][reference][tsl][feature:reference][series:fixed-tsl][guarantee:ordinary]"
          "[guarantee:final][binding:reference-to-value]") {
    const auto first = node(
        [](Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(1); });

    const auto second = node(
        [](Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(2); });

    const auto pass = node(
        [](In<REF<TSL<TS<i64, TimeSeriesGuarantee::final>, 2>>> input,
           Out<REF<TSL<TS<i64, TimeSeriesGuarantee::final>, 2>>> output) {
            output.copy(input);
        });
    auto target_type = static_cast<const TimeSeriesType *>(nullptr);
    auto received_type = static_cast<const TimeSeriesType *>(nullptr);

    const auto read = node([&](In<TSL<TS<i64>, 2>> input) {
        received_type = &input.runtime_type().type();
        return *input[0] + *input[1];
    });

    const auto graph = [&] {
        const auto values = tsl(first(), second());
        target_type = &values.type();
        return read(pass(values));
    };

    const auto actual = hg::run_graph(graph);

    CHECK(actual.equals<i64>({3}));
    const auto &target_list_type = dynamic_cast<const TimeSeriesListType &>(*target_type);
    CHECK(target_list_type.item_type().guarantee().value() == TimeSeriesGuarantee::final);
    CHECK(received_type == &TSL<TS<i64>, 2>::type());
}

TEST_CASE("a sparse list item reference observes insertion and removal after selection",
          "[evaluation][reference][tsl][feature:reference][series:sparse-tsl]"
          "[transition:addition][transition:removal][transition:resurrection]"
          "[binding:reference-to-value]") {
    auto observed = std::vector<std::optional<i64>>{};
    const auto update = node([](In<TS<i64>> action, Out<TSL<TS<i64>>> output) {
        if (*action == 0) {
            output.clear();
        } else if (*action == 1) {
            output[100].set(10);
        } else if (*action == 2) {
            (void)output.erase(100);
        } else {
            output[100].set(20);
        }
    });
    struct Select {
        In<REF<TSL<TS<i64>>>> collection;
        In<REF<TS<i64>>, dynamic_binding, optional> item;
        Out<REF<TS<i64>>> output;

        void evaluate() const {
            item.bind(collection[100]);
            output.copy(item);
        }
    };
    const auto select = node<Select>();
    const auto observe = node([&](In<TS<i64>, optional> input) {
        observed.push_back(input.valid() ? std::optional<i64>{*input} : std::nullopt);
    });
    const auto graph = [&](wp<TS<i64>> action) {
        const auto collection = update(action).as<REF<TSL<TS<i64>>>>();
        observe(select(collection).as<TS<i64>>());
    };

    (void)run_graph(graph, std::array<i64, 4>{0, 1, 2, 3});

    CHECK(observed == std::vector<std::optional<i64>>{10, std::nullopt, 20});
}

TEST_CASE("a sparse list reference samples pre-cycle membership when its previous target invalidates",
          "[evaluation][reference][tsl][feature:sampling][series:sparse-tsl]"
          "[transition:addition][transition:invalidation][transition:removal]"
          "[binding:reference-to-value]") {
    const auto select = node([](In<TS<bool>> use_second, In<REF<TSL<TS<i64>>>, passive> first,
                                In<REF<TSL<TS<i64>>>, passive> second, Out<REF<TSL<TS<i64>>>> output) {
        output.copy(*use_second ? second : first);
    });
    const auto observe = node([](In<TSL<TS<i64>>, optional> input, Out<TS<i64>> output) {
        auto added = item_id_t{};
        auto removed = item_id_t{};
        input.for_each_added([&](item_id_t id) { added += id; });
        input.for_each_removed([&](item_id_t id) { removed += id; });
        output.set(static_cast<i64>(added * 1000 + removed));
    });
    const auto previous = node<invalidating_sparse_reference_target>();
    const auto current = node([](Out<TSL<TS<i64>>>) {});
    const auto condition = node<switching_sparse_reference_condition>();
    const auto graph = [&] {
        return observe(select(condition(), previous(), current()));
    };

    CHECK(hg::run_graph(graph).equals<i64>({100000, 100}));
}

TEST_CASE("a sparse list reference samples membership and common-item validity transitions",
          "[evaluation][reference][tsl][feature:sampling][series:sparse-tsl]"
          "[transition:addition][transition:update][transition:invalidation][transition:revalidation]"
          "[transition:removal][binding:reference-to-value]") {
    const auto select = node([](In<TS<bool>> use_second, In<REF<TSL<TS<i64>>>, passive> first,
                                In<REF<TSL<TS<i64>>>, passive> second, Out<REF<TSL<TS<i64>>>> output) {
        output.copy(*use_second ? second : first);
    });
    const auto observe = node([](In<TSL<TS<i64>>> input, Out<TS<i64>> output) {
        auto added = item_id_t{};
        auto updated = item_id_t{};
        auto removed = item_id_t{};
        input.for_each_added([&](item_id_t id) { added += id; });
        input.for_each_updated([&](item_id_t id) { updated += id; });
        input.for_each_removed([&](item_id_t id) { removed += id; });

        const auto was_invalidated = input[5].became_invalid();
        const auto became_valid = input[20].became_valid();
        const auto flags = static_cast<i64>(was_invalidated) | (static_cast<i64>(became_valid) << 1);
        output.set(static_cast<i64>(added) * 1'000'000 + static_cast<i64>(updated) * 10'000 +
                   static_cast<i64>(removed) * 100 + flags);
    });
    const auto graph = [&](wp<TSL<TS<i64>>> previous, wp<TSL<TS<i64>>> current, wp<TS<bool>> use_second) {
        return observe(select(use_second, previous, current));
    };

    CHECK(hg::run_graph(
              graph,
              input<TSL<TS<i64>>>({{{5, 5}, {100, 100}}, {{30, 30}, {100, literal::REMOVE}}}),
              input<TSL<TS<i64>>>({literal::SKIP, {{5, literal::INVALID}, {20, 20}}}),
              input<TS<bool>>({false, true}))
              .equals<i64>({105'000'000, 20'060'003}));
}

TEST_CASE("a sparse list reference samples a common invalid item becoming valid",
          "[evaluation][reference][tsl][feature:sampling][series:sparse-tsl]"
          "[transition:update][transition:revalidation][binding:reference-to-value]") {
    struct Snapshot {
        std::vector<item_id_t> added;
        std::vector<item_id_t> updated;
        bool became_valid;
        bool modified;

        bool operator==(const Snapshot &) const = default;
    };
    auto snapshots = std::vector<Snapshot>{};
    const auto select = node([](In<TS<bool>> use_second, In<REF<TSL<TS<i64>>>, passive> first,
                                In<REF<TSL<TS<i64>>>, passive> second, Out<REF<TSL<TS<i64>>>> output) {
        output.copy(*use_second ? second : first);
    });
    const auto observe = node([&](In<TSL<TS<i64>>> input, Out<TS<i64>> output) {
        auto snapshot = Snapshot{};
        input.for_each_added([&](item_id_t id) { snapshot.added.push_back(id); });
        input.for_each_updated([&](item_id_t id) { snapshot.updated.push_back(id); });
        const auto child = input[5];
        snapshot.became_valid = child.became_valid();
        snapshot.modified = child.modified();
        snapshots.push_back(snapshot);
        const auto added = std::accumulate(snapshot.added.begin(), snapshot.added.end(), item_id_t{});
        const auto updated = std::accumulate(snapshot.updated.begin(), snapshot.updated.end(), item_id_t{});
        const auto flags = static_cast<i64>(snapshot.became_valid) | (static_cast<i64>(snapshot.modified) << 1);
        output.set(static_cast<i64>(added) * 100 + static_cast<i64>(updated) * 10 + flags);
    });
    const auto graph = [&](wp<TSL<TS<i64>>> previous, wp<TSL<TS<i64>>> current, wp<TS<bool>> use_second) {
        return observe(select(use_second, previous, current));
    };

    CHECK(hg::run_graph(graph, input<TSL<TS<i64>>>({{{5, literal::INVALID}}}),
                        input<TSL<TS<i64>>>({literal::SKIP, {{5, 10}}}), input<TS<bool>>({false, true}))
              .equals<i64>({502, 53}));
    CHECK(snapshots == std::vector<Snapshot>{{{5}, {}, false, true}, {{}, {5}, true, true}});
}

TEST_CASE("a sparse list reference recursively samples nested dictionary changes",
          "[evaluation][reference][tsl][feature:sampling][series:sparse-tsl][series:tsd]"
          "[transition:addition][transition:removal][shape:nested][binding:reference-to-value]") {
    const auto select =
        node([](In<TS<bool>> use_second, In<REF<TSL<TSD<i64, TS<i64>>>>, passive> first,
                In<REF<TSL<TSD<i64, TS<i64>>>>, passive> second,
                Out<REF<TSL<TSD<i64, TS<i64>>>>> output) {
            output.copy(*use_second ? second : first);
        });
    const auto observe = node([](In<TSL<TSD<i64, TS<i64>>>> input, Out<TS<i64>> output) {
        auto added = i64{};
        auto removed = i64{};
        input[5].for_each_added([&](const auto &key) { added += *key; });
        input[5].for_each_removed([&](const auto &key) { removed += *key; });
        output.set(added * 100 + removed);
    });
    const auto graph = [&](wp<TSL<TSD<i64, TS<i64>>>> previous,
                           wp<TSL<TSD<i64, TS<i64>>>> current, wp<TS<bool>> use_second) {
        return observe(select(use_second, previous, current));
    };

    CHECK(hg::run_graph(
              graph, input<TSL<TSD<i64, TS<i64>>>>({{{5, {{1, 10}}}}}),
              input<TSL<TSD<i64, TS<i64>>>>({literal::SKIP, {{5, {{2, 20}}}},
                                             {{5, {{2, literal::REMOVE}, {3, 30}}}}}),
              input<TS<bool>>({false, true, true}))
              .equals<i64>({100, 201, 302}));
}

TEST_CASE("a dereferenced sparse list publishes insertion, removal, and reinsertion",
          "[evaluation][reference][tsl][series:sparse-tsl][feature:reference]"
          "[transition:addition][transition:removal][transition:resurrection]"
          "[binding:value-to-reference][binding:reference-to-value]") {
    const auto make_list = node([](In<TS<i64>> action, In<REF<TS<i64>>> item,
                                   Out<TSL<REF<TS<i64>>>> output) {
        if (*action == 1) {
            (void)output.erase(5);
        } else {
            output[5].copy(item);
        }
    });
    const auto observe = node([](In<TSL<TS<i64>>> input, Out<TS<i64>> output) {
        auto added = false;
        auto removed = false;
        auto removed_value = i64{};
        input.for_each_added([&](item_id_t id) { added = added || id == 5; });
        input.for_each_removed([&](item_id_t id) { removed = removed || id == 5; });
        input.for_each_removed_value([&](const auto &item) {
            if (item.valid()) {
                removed_value += *item;
            }
        });
        const auto item = input[5];
        output.set(static_cast<i64>(added) * 1000 + static_cast<i64>(removed) * 100 +
                   removed_value + (item.valid() ? *item : 0));
    });
    const auto graph = [&](wp<TS<i64>> action, wp<TS<i64>> value) {
        return observe(make_list(action, value.as<REF<TS<i64>>>()));
    };

    CHECK(hg::run_graph(graph, input<TS<i64>>({0, 1, 2}), input<TS<i64>>({10, 20, 30}))
              .equals<i64>({1010, 120, 1030}));
}

TEST_CASE("a sparse-list sample keeps the earliest target across same-cycle retargets",
          "[evaluation][reference][tsl][series:sparse-tsl][series:tss][feature:sampling]"
          "[binding:reference-to-value][transition:invalidation][transition:addition][transition:removal]") {
    const auto retarget = node([](In<TSS<i64>, optional> previous,
                                  In<REF<TSS<i64>>, optional> previous_reference,
                                  In<REF<TSS<i64>>> replacement,
                                  Out<TSL<REF<TSS<i64>>>> output) {
        if (previous.valid()) {
            output[100].copy(previous_reference);
            return;
        }
        output[100].copy(replacement);
    });
    const auto observe = node([](In<TSL<TSS<i64>>> input) {
        auto changes = i64{};
        input[100].for_each_added([&](const auto &item) { changes += *item * 100; });
        input[100].for_each_removed([&](const auto &item) { changes += *item; });
        return changes;
    });
    const auto graph = [&](wp<TSS<i64>> previous, wp<TSS<i64>> replacement) {
        return observe(retarget(previous, previous.as<REF<TSS<i64>>>(), replacement.as<REF<TSS<i64>>>()));
    };

    CHECK(hg::run_graph(graph, input<TSS<i64>>({{1}, literal::INVALID}),
                        input<TSS<i64>>({{3}, literal::SKIP}))
              .equals<i64>({100, 301}));
}

TEST_CASE("a sparse-list sample survives same-cycle removal and reuse of its item ID",
          "[evaluation][reference][tsl][series:sparse-tsl][series:tss][feature:sampling]"
          "[binding:reference-to-value][transition:invalidation][transition:addition]"
          "[transition:removal][transition:resurrection]") {
    const auto retarget = node([](In<TSS<i64>, optional> previous,
                                  In<REF<TSS<i64>>, optional> previous_reference,
                                  In<REF<TSS<i64>>> replacement,
                                  Out<TSL<REF<TSS<i64>>>> output) {
        if (previous.valid()) {
            output[100].copy(previous_reference);
            return;
        }
        (void)output.erase(100);
        output[100].copy(replacement);
    });
    const auto observe = node([](In<TSL<TSS<i64>>> input) {
        auto changes = i64{};
        input[100].for_each_added([&](const auto &item) { changes += *item * 100; });
        input[100].for_each_removed([&](const auto &item) { changes += *item; });
        return changes;
    });
    const auto graph = [&](wp<TSS<i64>> previous, wp<TSS<i64>> replacement) {
        return observe(retarget(previous, previous.as<REF<TSS<i64>>>(), replacement.as<REF<TSS<i64>>>()));
    };

    CHECK(hg::run_graph(graph, input<TSS<i64>>({{1}, literal::INVALID}),
                        input<TSS<i64>>({{3}, literal::SKIP}))
              .equals<i64>({100, 301}));
}

TEST_CASE("a sparse-list dereference samples child-set invalidation and revalidation",
          "[evaluation][reference][tsl][series:sparse-tsl][series:tss][feature:sampling]"
          "[transition:addition][transition:invalidation][transition:revalidation]"
          "[binding:reference-to-value]") {
    const auto make_list = node([](In<REF<TSS<i64>>> target, Out<TSL<REF<TSS<i64>>>> output) {
        output[100].copy(target);
    });
    const auto observe = node([](In<TSL<TSS<i64>>> input) {
        auto changes = i64{};
        input[100].for_each_added([&](const auto &key) { changes += *key * 100; });
        input[100].for_each_removed([&](const auto &key) { changes += *key; });
        return changes;
    });
    const auto graph = [&](wp<TSS<i64>> target) {
        return observe(make_list(target.as<REF<TSS<i64>>>()));
    };

    CHECK(hg::run_graph(graph, input<TSS<i64>>({{1}, literal::INVALID, {2}})).equals<i64>({100, 1, 200}));
}

TEST_CASE("a sparse-list item reference follows removal and reinsertion",
          "[evaluation][reference][tsl][series:sparse-tsl][feature:reference]"
          "[transition:addition][transition:removal][transition:resurrection]"
          "[binding:value-to-reference][binding:reference-to-value]") {
    const auto select_item = node([](In<TSL<REF<TS<i64>>>> collection, Out<REF<TS<i64>>> output) {
        output.copy(collection[100]);
    });
    auto observed = std::vector<std::optional<i64>>{};
    auto absent_items_valid = std::vector<bool>{};
    const auto update = node([](In<TS<i64>> action, Out<TSL<TS<i64>>> output) {
        if (*action == 1) {
            (void)output.erase(100);
        } else {
            output[100].set(*action == 0 ? 10 : 20);
        }
    });
    const auto observe = node([&](In<TS<i64>, optional> input, In<TSL<REF<TS<i64>>>> collection) {
        observed.push_back(input.valid() ? std::optional<i64>{*input} : std::nullopt);
        absent_items_valid.push_back(collection[99].valid());
    });
    const auto graph = [&](wp<TS<i64>> action) {
        const auto collection = update(action);
        observe(select_item(collection), collection);
    };

    (void)hg::run_graph(graph, input<TS<i64>>({0, 1, 2}));

    REQUIRE(observed.size() == 3);
    CHECK(observed[0].has_value());
    CHECK(observed[0].value_or(-1) == 10);
    CHECK_FALSE(observed[1].has_value());
    CHECK(observed[1].value_or(-1) == -1);
    CHECK(observed[2].has_value());
    CHECK(observed[2].value_or(-1) == 20);
    CHECK(absent_items_valid == std::vector<bool>{false, false, false});
}

TEST_CASE("a nested sparse list adapts references and publishes empty and invalid members",
          "[evaluation][reference][tsl][series:sparse-tsl][shape:nested][feature:reference]"
          "[transition:addition][transition:removal][transition:resurrection]"
          "[validity:optional][binding:reference-to-value]") {
    const auto make_list = node([](In<TS<i64>> action, In<REF<TS<i64>>> item,
                                   Out<TSL<TSL<REF<TS<i64>>>>> output) {
        if (*action == 0) {
            output[5][2].copy(item);
        } else if (*action == 1) {
            output[20].invalidate();
            output[30].clear();
        } else if (*action == 2) {
            (void)output.erase(20);
            (void)output.erase(30);
        } else if (*action == 3) {
            (void)output.erase(5);
        } else {
            output[5][2].copy(item);
        }
    });
    const auto observe = node([](In<TSL<TSL<TS<i64>>>> input, Out<TS<i64>> output) {
        auto added = item_id_t{};
        auto removed = item_id_t{};
        input.for_each_added([&](item_id_t id) { added += id; });
        input.for_each_removed([&](item_id_t id) { removed += id; });
        const auto value = input.contains(5) && input[5].contains(2) ? *input[5][2] : 0;
        output.set(static_cast<i64>(added) * 100'000 + static_cast<i64>(removed) * 100 + value);
    });
    const auto source = node<sampled_right_source>();
    const auto graph = [&](wp<TS<i64>> action) { return observe(make_list(action, source())); };

    CHECK(hg::run_graph(graph, input<TS<i64>>({0, 1, 2, 3, 4}))
              .equals<i64>({500'020, 5'000'020, 5'020, 500, 500'020}));
}

TEST_CASE("a sparse list reference rejects reserved and out-of-range item IDs",
          "[evaluation][reference][tsl][series:sparse-tsl][feature:getitem][transition:invalidation]") {
    const auto make_list = node([](Out<TSL<TS<i64>>> output) { output[100].set(10); });
    const auto inspect = node([](In<REF<TSL<TS<i64>>>> collection, Out<TS<bool>> output) {
        const auto reserved = collection[key_set_item_id];
        const auto out_of_range = collection[std::numeric_limits<std::size_t>::max()];
        output.set(!reserved.valid() && !out_of_range.valid());
    });
    const auto graph = [&] { return inspect(make_list().as<REF<TSL<TS<i64>>>>()); };

    CHECK(hg::run_graph(graph).equals({true}));
}

TEST_CASE("a materialized free TSL samples retargeted ordinary references",
          "[evaluation][reference][tsl][feature:reference][feature:test-graph][series:fixed-tsl]"
          "[guarantee:ordinary][guarantee:const][binding:reference-to-value][transition:update]") {
    const auto read = node([](In<TSL<TS<i64, G>, 1>> input) { return *input[0]; });

    const auto select = node(
        [](In<TS<bool>> use_second,
           In<REF<TS<i64, TimeSeriesGuarantee::const_>, TimeSeriesGuarantee::ordinary>,
                  passive> first,
           In<REF<TS<i64, TimeSeriesGuarantee::const_>, TimeSeriesGuarantee::ordinary>,
                  passive> second,
           Out<REF<TS<i64, TimeSeriesGuarantee::const_>, TimeSeriesGuarantee::ordinary>>
               output) { output.copy(*use_second ? second : first); });

    const auto graph = [&](wp<TS<bool>> use_second) {
        const auto first = operators::const_(i64{4});
        const auto second = operators::const_(i64{7});
        const auto values = tsl(select(use_second, first, second));
        const auto &type = dynamic_cast<const TimeSeriesListType &>(values.type());
        CHECK(type.item_type().guarantee().value() == TimeSeriesGuarantee::ordinary);
        return read(values);
    };

    const auto actual = hg::run_graph(graph, std::array{false, true, false, true});

    CHECK(actual.equals({4, 7, 4, 7}));
}

TEST_CASE("an ordinary list reference samples the selected list with final items",
          "[evaluation][reference][feature:reference][series:fixed-tsl][guarantee:ordinary]"
          "[guarantee:final][binding:reference-to-value][activity:active][transition:update][shape:chain]") {
    const auto first_item = node(
        [](Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(10); });

    const auto first_other_item = node(
        [](Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(11); });

    const auto second_item = node(
        [](Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(20); });

    const auto second_other_item = node(
        [](Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(21); });

    const auto select = node(
        [](In<TS<bool>> use_second,
           In<REF<TSL<TS<i64, TimeSeriesGuarantee::final>, 2>,
                          TimeSeriesGuarantee::ordinary>> first,
           In<REF<TSL<TS<i64, TimeSeriesGuarantee::final>, 2>,
                          TimeSeriesGuarantee::ordinary>> second,
           Out<REF<TSL<TS<i64, TimeSeriesGuarantee::final>, 2>,
                           TimeSeriesGuarantee::ordinary>> output) {
            output.copy(*use_second ? second : first);
        });

    const auto read = node([](In<TSL<TS<i64>, 2>> input) { return *input[0]; });

    const auto graph = [&](wp<TS<bool>> use_second) {
        const auto first = tsl(first_item(), first_other_item());
        const auto second = tsl(second_item(), second_other_item());
        return read(select(use_second, first, second));
    };

    const auto actual = hg::run_graph(graph, std::array{false, true, false, true});

    CHECK(actual.equals<i64>({10, 20, 10, 20}));
}

TEST_CASE("plain and notifying inputs share one sampled dictionary",
          "[evaluation][reference][series:tsd][series:tsb][feature:sampling][transition:update]"
          "[binding:reference-to-value]") {
    auto sampled_key_set_has_packed_layout = true;

    const auto select = node(
        [](In<TS<bool>> use_second, In<REF<TSD<i64, TS<i64>>>> first,
           In<REF<TSD<i64, TS<i64>>>> second,
           Out<REF<TSD<i64, TS<i64>>>> output) {
            output.copy(*use_second ? second : first);
        });

    const auto store_reference = node(
        [](In<REF<TSD<i64, TS<i64>>>> input,
           Out<TSD<i64, REF<TSD<i64, TS<i64>>>>> output) {
            output[0].copy(input);
        });

    const auto compare = node(
        [&](In<TSD<i64, TS<i64>>> direct,
            In<TSB<DictionaryBundle>> packaged, Out<TS<bool>> output) {
            sampled_key_set_has_packed_layout = direct.runtime_type().try_item_layout(key_set_item_id).has_value();
            output.set(direct.data() == packaged->dictionary.data());
        });

    const auto graph = [&](wp<TSD<i64, TS<i64>>> first,
                           wp<TSD<i64, TS<i64>>> second,
                           wp<TS<bool>> use_second) {
        const auto selected = store_reference(select(use_second, first, second));
        const auto item = selected[i64{0}];
        return compare(item, bundle<DictionaryBundle>(item));
    };

    const auto actual = hg::run_graph(graph, {{{1, 10}}, {{1, 10}}}, {{{2, 20}}, {{2, 20}}},
                                                {false, true});

    CHECK(actual.equals({true, true}));
    CHECK_FALSE(sampled_key_set_has_packed_layout);
}

TEST_CASE("a nested graph releases its sampled reference change when it stops",
          "[evaluation][nested][reference][series:tsd][feature:sampling][feature:nested-graph]"
          "[transition:update][transition:stop][transition:restart][binding:reference-to-value]") {
    const auto select = node(
        [](In<TS<bool>> use_second, In<REF<TSD<i64, TS<i64>>>> first,
           In<REF<TSD<i64, TS<i64>>>> second,
           Out<REF<TSD<i64, TS<i64>>>> output) {
            output.copy(*use_second ? second : first);
        });

    const auto inspect = node(
        [](In<TSD<i64, TS<i64>>> input, Out<TS<i64>> output) {
            auto added = 0;
            auto removed = 0;
            input.for_each_added([&](const auto &key) { added |= 1 << *key; });
            input.for_each_removed([&](const auto &key) { removed |= 1 << *key; });
            output.set(added * 100 + removed * 10);
        });

    const auto combine = node(
        [](In<TS<i64>, optional> inner, In<TS<i64>> direct,
           Out<TS<i64>> output) {
            output.set((inner.valid() ? *inner : 0) + *direct);
        });

    const auto inner = graph(
        "name"_n = "inspect_sampled_dictionary",
        [&](wp<TSD<i64, TS<i64>>> input) -> wp<TS<i64>> {
            return inspect(input);
        });

    const auto outer = [&](wp<TSD<i64, TS<i64>>> first,
                           wp<TSD<i64, TS<i64>>> second,
                           wp<TS<bool>> use_second, wp<TS<bool>> run) {
        const auto selected = select(use_second, first, second);
        return combine(nested(inner, run, selected), inspect(selected));
    };

    const auto actual = hg::run_graph(
        outer, {{{1, 10}}, literal::SKIP, literal::SKIP, literal::SKIP},
        {{{2, 20}}, literal::SKIP, literal::SKIP, literal::SKIP},
        {false, literal::SKIP, true, false}, {true, true, false, true});

    CHECK(actual.equals({400, std::nullopt, 420, 440}));
}

TEST_CASE("a default reference output does not schedule subscribers for the same reference",
          "[evaluation][reference][feature:reference][transition:update][series:value][scalar:integer]"
          "[guarantee:deduplicated][binding:value-to-reference][binding:reference-to-reference]") {
    const auto forward = node([](In<TS<i64>>, In<REF<TS<i64>>, passive> input,
                                     Out<REF<TS<i64>>> output) { output.copy(input); });
    auto evaluations = 0;

    const auto sink = node([&](In<REF<TS<i64>>>) { ++evaluations; });

    const auto graph = [&](wp<TS<i64>> input) {
        sink(forward(input, input));
        return input;
    };

    const auto actual = hg::run_graph(graph, std::array{1, 2, 3});

    CHECK(actual.equals({1, 2, 3}));
    CHECK(evaluations == 1);
}

TEST_CASE("an ordinary reference republishes ticks without changing its dereferenced target",
          "[evaluation][reference][validity][series:value][transition:first-tick][transition:update]"
          "[guarantee:ordinary][binding:reference-to-value][feature:reference]") {
    struct republish_reference {
        In<TS<i64>> trigger;
        In<REF<TS<i64>>, passive> source;
        Out<REF<TS<i64>, TimeSeriesGuarantee::ordinary>> output;

        void start() const { output.copy(source); }
        void evaluate() const { output.copy(source); }
    };

    auto reference_ticks = 0;
    const auto source = node<sampled_left_source>();

    const auto republish = node<republish_reference>();

    const auto observe_reference = node([&](In<REF<TS<i64>>>) { ++reference_ticks; });

    const auto observe_value = node([](In<TS<i64>, optional> input, In<TS<i64>, optional> trigger) {
        (void)trigger;
        return ReferenceObservation{input.valid(), input.modified(), input.became_valid(), input.became_invalid(),
                                    input.valid() ? *input : i64{}, input.last_updated()};
    });

    const auto graph = [&](wp<TS<i64>> republish_trigger, wp<TS<i64>> observation_trigger) {
        const auto reference = republish(republish_trigger, source());
        observe_reference(reference);
        return observe_value(reference, observation_trigger);
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    const auto actual =
        hg::run_graph(graph, GraphRunOptions{.start_time = start_time}, ticks({literal::SKIP, i64{1}, literal::SKIP}),
                      ticks({literal::SKIP, literal::SKIP, i64{1}}));

    const auto expected = std::initializer_list<std::optional<ReferenceObservation>>{
        ReferenceObservation{true, true, true, false, 10, start_time},
        std::nullopt,
        ReferenceObservation{true, false, false, false, 10, start_time},
    };
    CHECK(actual.equals<ReferenceObservation>(expected));
    CHECK(reference_ticks == 2);
}

namespace {

struct deferred_state_reference_target {
    static constexpr bool uses_timed_scheduling = true;

    State<int> step;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        auto value = i64{40};
        if (*step == 0) {
            value = 20;
        } else if (*step == 1) {
            value = 30;
        }
        output.set(value);
        if (*step == 0) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{3});
        } else if (*step == 1) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{2});
        }
        ++*step;
    }
};

struct deferred_state_reference_republisher {
    static constexpr bool uses_timed_scheduling = true;

    In<REF<TS<i64>>, passive> source;
    State<int> step;
    Out<REF<TS<i64>, TimeSeriesGuarantee::ordinary>> output;

    void start(EvaluationContext *context) const {
        output.copy(source);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{2});
    }

    void evaluate(EvaluationContext *context) const {
        output.copy(source);
        if (*step == 0) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        } else if (*step == 1) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{2});
        }
        ++*step;
    }
};

struct deferred_state_trigger {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(0);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{3});
    }

    void evaluate() const { output.set(1); }
};

struct deferred_rebind_target {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const { output.set(20); }
};

struct deferred_reference_rebinder {
    static constexpr bool uses_timed_scheduling = true;

    In<REF<TS<i64>>, passive> source;
    In<REF<TS<i64>>, passive> replacement;
    State<int> step;
    Out<REF<TS<i64>, TimeSeriesGuarantee::ordinary>> output;

    void start(EvaluationContext *context) const {
        output.copy(source);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{2});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output.copy(source);
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        } else {
            output.copy(replacement);
        }
        ++*step;
    }
};

} // namespace

TEST_CASE("a same-target reference tick retains the target state until input resolution sees a target update",
          "[evaluation][reference][validity][series:value][transition:update][feature:reference]"
          "[binding:reference-to-value][lifecycle]") {
    auto observations = std::vector<ReferenceObservation>{};
    auto passive_observations = std::vector<ReferenceObservation>{};
    const auto source = node<deferred_state_reference_target>();

    const auto republish = node<deferred_state_reference_republisher>();

    const auto trigger = node<deferred_state_trigger>();

    const auto observe = node([&](In<TS<i64>, optional> input) {
        observations.push_back({input.valid(), input.modified(), input.became_valid(), input.became_invalid(),
                                input.valid() ? *input : i64{}, input.last_updated()});
    });
    const auto observe_passive = node([&](In<TS<i64>, passive, optional> input, In<TS<i64>>) {
        passive_observations.push_back({input.valid(), input.modified(), input.became_valid(),
                                        input.became_invalid(), input.valid() ? *input : i64{},
                                        input.last_updated()});
    });
    auto wiring = GraphWiring{};
    auto first_observer_identity = NodeCallIdentity{};
    auto passive_observer_identity = NodeCallIdentity{};
    {
        const auto context = WiringContext{wiring};
        const auto target = source();
        const auto reference = republish(target);
        const auto active_arguments = std::array{WiringArgument{reference}};
        first_observer_identity = wiring.invoke_node(observe, active_arguments).identity;
        const auto passive_arguments = std::array{WiringArgument{reference}, WiringArgument{trigger()}};
        passive_observer_identity = wiring.invoke_node(observe_passive, passive_arguments).identity;
    }
    wiring.finalize();
    const auto first_observer_index = wiring.node_index(first_observer_identity);
    const auto passive_observer_index = wiring.node_index(passive_observer_identity);
    const auto compiled = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    auto global_state = GlobalState{};
    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    const auto target_update_time = start_time + std::chrono::microseconds{1};
    const auto reference_update_time = start_time + std::chrono::microseconds{2};
    const auto next_target_update_time = start_time + std::chrono::microseconds{4};

    for (const auto allowed_allocations : {std::size_t{}, std::size_t{1}}) {
        observations.clear();
        passive_observations.clear();
        {
            auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
            runtime.start(start_time);
            runtime.evaluate(start_time);
            REQUIRE(observations.size() == 1);
            CHECK(observations.front() == ReferenceObservation{true, true, true, false, 10, start_time});
            runtime.evaluate(target_update_time);
            REQUIRE(observations.size() == 2);
            CHECK(observations.back() == ReferenceObservation{true, true, false, false, 20, target_update_time});

            memory.fail_after(allowed_allocations);
            CHECK_THROWS_AS(runtime.evaluate(reference_update_time), std::bad_alloc);
            memory.allow_allocations();
            CHECK(runtime.node(first_observer_index).reference_input(0)->has_deferred_state() ==
                  (allowed_allocations == 1));
            CHECK_FALSE(runtime.node(passive_observer_index).reference_input(0)->has_deferred_state());
        }
        CHECK(memory.allocations() == 0);
    }

    observations.clear();
    passive_observations.clear();
    {
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        runtime.start(start_time);
        runtime.evaluate(start_time);
        REQUIRE(observations.size() == 1);
        CHECK(observations.front() == ReferenceObservation{true, true, true, false, 10, start_time});
        runtime.evaluate(target_update_time);
        REQUIRE(observations.size() == 2);
        CHECK(observations.back() == ReferenceObservation{true, true, false, false, 20, target_update_time});

        const auto bytes_before_reference_update = memory.allocated_bytes();

        runtime.evaluate(reference_update_time);
        CHECK(observations.size() == 2);
        CHECK(runtime.node(first_observer_index)
                  .time_series_input(0, reference_update_time)
                  .last_updated() == target_update_time);
        const auto bytes_after_reference_update = memory.allocated_bytes();
        const auto deferred_count = static_cast<std::size_t>(
                                        runtime.node(first_observer_index).reference_input(0)->has_deferred_state()) +
                                    static_cast<std::size_t>(
                                        runtime.node(passive_observer_index).reference_input(0)->has_deferred_state());
        REQUIRE(deferred_count == 2);
        CHECK(bytes_after_reference_update ==
              bytes_before_reference_update + deferred_count * sizeof(DeferredReferenceInputState));
        CHECK(details::ReferenceProvider::get(
                  runtime.node(first_observer_index).reference_input(0)->reference()) == nullptr);

        const auto retained_reference_update_time = reference_update_time + std::chrono::microseconds{1};
        runtime.evaluate(retained_reference_update_time);
        CHECK(memory.allocated_bytes() == bytes_after_reference_update);
        REQUIRE(passive_observations.size() == 2);
        CHECK(passive_observations.back() ==
              ReferenceObservation{true, false, false, false, 20, target_update_time});

        runtime.evaluate(next_target_update_time);
        REQUIRE(observations.size() == 3);
        CHECK(observations.back() == ReferenceObservation{true, true, false, false, 30, next_target_update_time});
        CHECK_FALSE(runtime.node(first_observer_index).reference_input(0)->has_deferred_state());
        CHECK(runtime.node(passive_observer_index).reference_input(0)->has_deferred_state());
        CHECK(memory.allocated_bytes() ==
              bytes_after_reference_update - sizeof(DeferredReferenceInputState));

        const auto passive_input =
            runtime.node(passive_observer_index).time_series_input(0, next_target_update_time);
        CHECK(passive_input.last_updated() == next_target_update_time);
        CHECK(passive_input.modified());
        CHECK_FALSE(runtime.node(passive_observer_index).reference_input(0)->has_deferred_state());
        CHECK(memory.allocated_bytes() ==
              bytes_after_reference_update - deferred_count * sizeof(DeferredReferenceInputState));
    }

    CHECK(memory.allocations() == 0);

    observations.clear();
    passive_observations.clear();
    {
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        runtime.start(start_time);
        runtime.evaluate(start_time);
        runtime.evaluate(target_update_time);
        runtime.evaluate(reference_update_time);

        auto *passive_input = runtime.node(passive_observer_index).reference_input(0);
        REQUIRE(passive_input->has_deferred_state());

        runtime.evaluate(start_time + std::chrono::microseconds{3});
        runtime.evaluate(next_target_update_time);
        CHECK(passive_input->has_deferred_state());

        const auto newer_reference_update_time = next_target_update_time + std::chrono::microseconds{1};
        runtime.evaluate(newer_reference_update_time);
        const auto before_target_catches_up =
            runtime.node(passive_observer_index).time_series_input(0, newer_reference_update_time);
        CHECK(before_target_catches_up.last_updated() == next_target_update_time);
        CHECK(passive_input->has_deferred_state());

        const auto repeated_read =
            runtime.node(passive_observer_index).time_series_input(0, newer_reference_update_time);
        CHECK(repeated_read.last_updated() == next_target_update_time);
        CHECK(passive_input->has_deferred_state());

        const auto final_target_update_time = newer_reference_update_time + std::chrono::microseconds{1};
        runtime.evaluate(final_target_update_time);
        CHECK(passive_input->has_deferred_state());
        const auto caught_up = runtime.node(passive_observer_index).time_series_input(0, final_target_update_time);
        CHECK(caught_up.last_updated() == final_target_update_time);
        CHECK_FALSE(passive_input->has_deferred_state());
    }
    CHECK(memory.allocations() == 0);

    passive_observations.clear();
    {
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        runtime.start(start_time);
        runtime.evaluate(start_time);
        runtime.evaluate(target_update_time);
        runtime.evaluate(reference_update_time);
        auto *input = runtime.node(first_observer_index).reference_input(0);
        REQUIRE(input->has_deferred_state());
    }
    CHECK(memory.allocations() == 0);
}

TEST_CASE("a failed reference rebind keeps its deferred input and releases the new subscription",
          "[evaluation][reference][validity][feature:reference][lifecycle][allocation-failure]") {
    auto sink_evaluations = std::size_t{};
    auto sink_observations = std::vector<ReferenceObservation>{};
    const auto source = node<deferred_rebind_target>();

    const auto replacement = node<sampled_right_source>();

    const auto pass = node<reference_pass>();

    const auto rebind = node<deferred_reference_rebinder>();

    const auto replacement_sink = node<optional_reference_consumer>();

    const auto sink = node([&](In<TS<i64>, optional> input) {
        ++sink_evaluations;
        sink_observations.push_back({input.valid(), input.modified(), input.became_valid(), input.became_invalid(),
                                    input.valid() ? *input : i64{}, input.last_updated()});
    });
    auto wiring = GraphWiring{};
    auto replacement_sink_identity = NodeCallIdentity{};
    auto sink_identity = NodeCallIdentity{};
    {
        const auto context = WiringContext{wiring};
        const auto source_reference = source();
        const auto replacement_reference = pass(replacement());
        const auto replacement_sink_arguments = std::array{WiringArgument{replacement_reference}};
        replacement_sink_identity = wiring.invoke_node(replacement_sink, replacement_sink_arguments).identity;
        const auto rebind_output = rebind(source_reference, replacement_reference);
        const auto sink_arguments = std::array{WiringArgument{rebind_output}};
        sink_identity = wiring.invoke_node(sink, sink_arguments).identity;
    }

    wiring.finalize();
    const auto replacement_sink_index = wiring.node_index(replacement_sink_identity);
    const auto sink_node_index = wiring.node_index(sink_identity);
    const auto compiled = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    auto global_state = GlobalState{};
    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    const auto target_update_time = start_time + std::chrono::microseconds{1};
    const auto reference_tick_time = start_time + std::chrono::microseconds{2};
    const auto rebind_time = start_time + std::chrono::microseconds{3};

    {
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        runtime.start(start_time);
        runtime.evaluate(start_time);
        REQUIRE(sink_observations.size() == 1);
        CHECK(sink_observations.back() == ReferenceObservation{true, true, true, false, 10, start_time});
        runtime.evaluate(target_update_time);
        REQUIRE(sink_observations.size() == 2);
        CHECK(sink_observations.back() == ReferenceObservation{true, true, false, false, 20, target_update_time});
        runtime.evaluate(reference_tick_time);
        auto *input = runtime.node(sink_node_index).reference_input(0);
        REQUIRE(input->has_deferred_state());
        auto *deferred_state = input->deferred_state();
        const auto original_reference = deferred_state->reference;
        auto *replacement_input = runtime.node(replacement_sink_index).reference_input(0);
        REQUIRE(replacement_input != nullptr);
        auto *replacement_root = replacement_input->reference().get<details::RootReference>();
        REQUIRE(replacement_root != nullptr);
        REQUIRE(replacement_root->has_inline_subscriber());

        memory.fail_after(0);
        CHECK_THROWS_AS(runtime.evaluate(rebind_time), std::bad_alloc);
        memory.allow_allocations();

        CHECK(input->has_deferred_state());
        CHECK(input->deferred_state() == deferred_state);
        CHECK(input->deferred_state()->reference == original_reference);
        CHECK(runtime.node(sink_node_index).time_series_input(0, rebind_time).last_updated() == target_update_time);
        CHECK(replacement_root->has_inline_subscriber());
        CHECK_FALSE(replacement_root->has_dynamic_subscribers());
        CHECK(sink_evaluations == 2);
    }

    CHECK(memory.allocations() == 0);

    sink_evaluations = 0;
    sink_observations.clear();
    {
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        runtime.start(start_time);
        runtime.evaluate(start_time);
        REQUIRE(sink_observations.size() == 1);
        CHECK(sink_observations.back() == ReferenceObservation{true, true, true, false, 10, start_time});
        runtime.evaluate(target_update_time);
        REQUIRE(sink_observations.size() == 2);
        CHECK(sink_observations.back() == ReferenceObservation{true, true, false, false, 20, target_update_time});
        runtime.evaluate(reference_tick_time);

        auto *input = runtime.node(sink_node_index).reference_input(0);
        REQUIRE(input->has_deferred_state());
        auto *replacement_input = runtime.node(replacement_sink_index).reference_input(0);
        REQUIRE(replacement_input != nullptr);
        const auto replacement_reference = replacement_input->reference();
        auto *replacement_root = replacement_reference.get<details::RootReference>();
        REQUIRE(replacement_root != nullptr);

        runtime.evaluate(rebind_time);

        CHECK_FALSE(input->has_deferred_state());
        CHECK(input->reference() == replacement_reference);
        const auto selected = runtime.node(sink_node_index).time_series_input(0, rebind_time);
        CHECK(selected.valid());
        CHECK(selected.as<TS<i64>>().value() == 20);
        CHECK(sink_evaluations == 3);
        CHECK(sink_observations.back().last_updated == rebind_time);
        CHECK(replacement_root->has_dynamic_subscribers());
    }

    CHECK(memory.allocations() == 0);
}

TEST_CASE("reference provider access preserves lazy allocation",
          "[evaluation][reference][feature:reference][series:value][scalar:integer]"
          "[binding:value-to-reference][binding:reference-to-value]") {
    struct optional_reference_consumer {
        In<TS<i64>, optional> input;

        void evaluate() const {}
    };

    const auto source = node<changing_reference_target>();

    const auto pass = node<reference_pass>();

    const auto sink = node<optional_reference_consumer>();
    auto wiring = GraphWiring{};

    {
        const auto context = WiringContext{wiring};
        sink(pass(source()));
    }

    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto runtime_global_state = GlobalState{};
    auto runtime = RuntimeGraph{compiled, runtime_global_state};
    runtime.start(MIN_DT + std::chrono::microseconds{1});
    runtime.evaluate(MIN_DT + std::chrono::microseconds{2});

    auto &root = *static_cast<details::RootReference *>(runtime.node(1).state());
    CHECK(root.has_inline_subscriber());
    CHECK_FALSE(root.has_provider());

    const auto reference = Reference{&root};
    CHECK(details::ReferenceProvider::get({}) == nullptr);
    CHECK(details::ReferenceProvider::get(reference) == nullptr);

    auto &provider = details::ReferenceProvider::require(reference);
    CHECK(details::ReferenceProvider::get(reference) == &provider);
    CHECK(root.has_provider());

    runtime.stop();
}

TEST_CASE("a passive optional TSD item input retains its reference without a subscription",
          "[evaluation][reference][feature:reference][series:tsd][activity:passive]"
          "[validity:optional][binding:reference-to-value][transition:lifecycle]") {
    struct dictionary_source {
        Out<TSD<i64, TS<i64>>> output;

        void start() const { output[1].set(10); }
    };
    struct passive_consumer {
        In<TS<i64>, passive, optional> input;

        void evaluate() const {}
    };

    const auto source = node<dictionary_source>();
    const auto select = node([](In<REF<TSD<i64, TS<i64>>>> collection, Out<REF<TS<i64>>> output) {
        const auto key_value = i64{1};
        output.copy(collection[Scalar<i64>::from(key_value)]);
    });
    const auto consume = node<passive_consumer>();
    auto wiring = GraphWiring{};
    auto consumer_identity = NodeCallIdentity{};
    {
        const auto context = WiringContext{wiring};
        const auto selected_item = select(source());
        const auto arguments = std::array{WiringArgument{selected_item}};
        consumer_identity = wiring.invoke_node(consume, arguments).identity;
    }
    wiring.finalize();
    const auto consumer_index = wiring.node_index(consumer_identity);
    const auto compiled = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    auto global_state = GlobalState{};
    const auto start = MIN_DT + std::chrono::microseconds{1};
    {
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        runtime.start(start);
        runtime.evaluate(start);

        const auto input = runtime.node(consumer_index).reference_input(0);
        REQUIRE(input != nullptr);
        const auto reference = input->reference();
        const auto item = reference.get<details::ItemReference>();
        REQUIRE(item != nullptr);
        auto *provider = details::ReferenceProvider::get(reference);
        REQUIRE(provider != nullptr);

        CHECK_FALSE(provider->item_reference_has_subscribers(*item));
        CHECK_FALSE(provider->release_item_reference(*item));
        runtime.stop();
    }
    CHECK(memory.allocations() == 0);
}

namespace {

// Alternates between adding outer keys that were never used before and removing every live outer key.
struct ReplacedNestedKeys {
    Out<TSD<i64, TSD<i64, TS<i64>>>> output;

    static constexpr auto key_count = i64{16};
    inline static i64 cycle{};

    void evaluate() const {
        const auto base = cycle / 2 * key_count;
        for (auto key = base; key < base + key_count; ++key) {
            if (cycle % 2 == 0) {
                output[key][0].set(key);
            } else {
                output.erase(key);
            }
        }
    }
};

const auto replaced_nested_keys = node<ReplacedNestedKeys>();

} // namespace

TEST_CASE("reference provider memory does not grow while each cycle replaces every per-item representation",
          "[evaluation][reference][feature:reference][feature:lifecycle][series:tsd][shape:nested]"
          "[binding:value-to-reference][transition:addition][transition:removal]") {
    // Each outer item is read as TSD<i64, REF<TS<i64>>>, so every new key creates one item representation.
    const auto count_items = node([](In<TSD<i64, TSD<i64, REF<TS<i64>>>>> input) {
        return static_cast<i64>(input.size());
    });

    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        (void)count_items(replaced_nested_keys());
    }

    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    {
        auto runtime_global_state = GlobalState{allocator{memory}};
        auto runtime = RuntimeGraph{compiled, allocator{memory}, runtime_global_state};
        runtime.start(MIN_DT + std::chrono::microseconds{1});

        // Returns the peak allocated byte count after the evaluated cycles.
        const auto run_cycles = [&](i64 count) {
            auto peak_bytes = std::size_t{};
            for (auto end = ReplacedNestedKeys::cycle + count; ReplacedNestedKeys::cycle < end;
                 ++ReplacedNestedKeys::cycle) {
                runtime.schedule(0);
                runtime.evaluate(MIN_DT + std::chrono::microseconds{ReplacedNestedKeys::cycle + 2});
                peak_bytes = std::max(peak_bytes, memory.allocated_bytes());
            }
            return peak_bytes;
        };

        ReplacedNestedKeys::cycle = 0;
        run_cycles(8);
        // Allocation sizes depend on the key values with some standard libraries, so equal windows compare peaks.
        const auto warmed_peak_bytes = run_cycles(32);

        CHECK(run_cycles(32) <= warmed_peak_bytes);
        runtime.stop();
    }

    CHECK(memory.allocations() == 0);
}

TEST_CASE("a dynamic input callback crosses a graph boundary immediately",
          "[evaluation][reference][feature:reference][shape:multiple][transition:update]") {
    auto wiring = GraphWiring{};
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto source_global_state = GlobalState{};
    auto source = RuntimeGraph{compiled, source_global_state};
    auto receiver_global_state = GlobalState{};
    auto receiver = RuntimeGraph{compiled, receiver_global_state};
    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    const auto update_time = start_time + std::chrono::microseconds{1};
    source.start(start_time);
    receiver.start(start_time);
    source.evaluate(update_time);

    struct CallbackResult {
        RuntimeGraph *graph{};
        EvaluationTime time{MIN_DT};
        OutputChange change{};
        int calls{};
    } result;

    auto *subscribers = static_cast<details::DynamicSubscribers *>(nullptr);
    auto &subscription = details::DynamicSubscribers::ensure(subscribers, source.allocation());
    subscription.add(
        receiver, 0, reinterpret_cast<std::size_t>(&result), 0, false, false,
        [](OutputChangeContext &context, const CompiledNode *, std::size_t, std::size_t data,
           OutputChange change) {
            auto &result = *reinterpret_cast<CallbackResult *>(data);
            result.graph = &context.runtime_graph();
            result.time = context.evaluation_time();
            result.change = change;
            ++result.calls;
        });

    source.notify_dynamic_subscribers(subscription, OutputChange::update);

    CHECK(result.graph == &receiver);
    CHECK(result.time == update_time);
    CHECK(result.change == OutputChange::update);
    CHECK(result.calls == 1);
    details::DynamicSubscribers::release(subscribers);
}

TEST_CASE("reference provider identifies binding clients by callback",
          "[evaluation][reference][feature:reference][shape:multiple][transition:removal]") {
    auto wiring = GraphWiring{};
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto global_state = GlobalState{};
    auto runtime = RuntimeGraph{compiled, global_state};
    auto root = details::RootReference{};
    root.owner_graph = &runtime;

    auto selected_item = details::ItemReference{Reference{&root}, 0};
    auto rebound_item = details::ItemReference{Reference{&root}, 1};
    const auto selected_reference = Reference{&selected_item};
    const auto rebound_reference = Reference{&rebound_item};
    const auto arbitrary_notification = +[](OutputChangeContext &, const CompiledNode *, std::size_t,
                                             std::size_t, OutputChange) {};
    const auto observer = +[](OutputChangeContext &, void *, OutputChange) {};
    auto observer_identity = int{};

    auto &provider = details::ReferenceProvider::require(Reference{&root});
    details::ReferenceProvider::add_subscriber(selected_reference, runtime, 0, 0, 0, false, false,
                                               arbitrary_notification);
    CHECK(provider.item_reference_has_subscribers(selected_item));
    CHECK_FALSE(provider.item_reference_has_input_subscriber(selected_item,
                                                             &details::DynamicReferenceInputStorage::notify));

    details::ReferenceProvider::add_subscriber(selected_reference, runtime, 8, 0, 1, false, false,
                                               &details::DynamicReferenceInputStorage::notify);
    details::ReferenceProvider::add_subscriber(selected_reference, runtime, 16, 0, 2, false, false,
                                               &details::DynamicReferenceInputStorage::notify);
    CHECK(provider.item_reference_has_input_subscriber(selected_item,
                                                       &details::DynamicReferenceInputStorage::notify));

    details::ReferenceProvider::remove_subscriber(selected_reference, runtime, 8);
    CHECK(provider.item_reference_has_input_subscriber(selected_item,
                                                       &details::DynamicReferenceInputStorage::notify));

    details::ReferenceProvider::add_subscriber(rebound_reference, runtime, 8, 0, 1, false, false,
                                               &details::DynamicReferenceInputStorage::notify);
    details::ReferenceProvider::remove_subscriber(selected_reference, runtime, 16);
    CHECK_FALSE(provider.item_reference_has_input_subscriber(selected_item,
                                                             &details::DynamicReferenceInputStorage::notify));
    CHECK(provider.item_reference_has_input_subscriber(rebound_item,
                                                       &details::DynamicReferenceInputStorage::notify));
    CHECK(provider.item_reference_has_subscribers(selected_item));

    provider.add_observer(selected_reference, runtime, &observer_identity, observer);
    CHECK_FALSE(provider.item_reference_has_input_subscriber(selected_item,
                                                             &details::DynamicReferenceInputStorage::notify));
    CHECK_FALSE(provider.release_item_reference(selected_item));

    provider.remove_observer(selected_reference, runtime, &observer_identity);
    details::ReferenceProvider::remove_subscriber(selected_reference, runtime, 0);
    details::ReferenceProvider::remove_subscriber(rebound_reference, runtime, 8);
    CHECK_FALSE(provider.item_reference_has_subscribers(selected_item));
    CHECK(provider.release_item_reference(selected_item));
    CHECK(provider.release_item_reference(rebound_item));
    details::ReferenceProvider::destroy_root(root, runtime.allocation());
}

namespace {

struct NestedDictionaryReferenceSource {
    Out<TSD<i64, TSD<i64, TS<i64>>>> output;

    void start() const {
        output[1][7].set(70);
        output[1][8].set(71);
        output[2][7].set(80);
    }
};

struct ReferenceInputGraph {
    NodeCallIdentity source;
    NodeCallIdentity initial_reference;
    NodeCallIdentity active_consumer;
    NodeCallIdentity passive_consumer;
};

template <typename Source, typename ForwardSource, typename ScalarSource, typename MakeReference,
          typename ActiveConsumer, typename PassiveConsumer>
ReferenceInputGraph reference_input_graph(
    GraphWiring &wiring, const Source &source, const ForwardSource &forward_source,
    const ScalarSource &scalar_source, const MakeReference &make_reference, const ActiveConsumer &active_consumer,
    const PassiveConsumer &passive_consumer) {
    auto source_identity = NodeCallIdentity{};
    auto initial_reference_identity = NodeCallIdentity{};
    auto active_identity = NodeCallIdentity{};
    auto passive_identity = NodeCallIdentity{};
    {
        const auto context = WiringContext{wiring};
        const auto source_output = forward_source(source());
        source_identity = *wiring.node_call_identity(source_output);
        const auto reference_output = make_reference(scalar_source());
        initial_reference_identity = *wiring.node_call_identity(reference_output);
        const auto arguments = std::array{WiringArgument{reference_output}};
        active_identity = wiring.invoke_node(active_consumer, arguments).identity;
        passive_identity = wiring.invoke_node(passive_consumer, arguments).identity;
    }
    return {source_identity, initial_reference_identity, active_identity, passive_identity};
}

void update_reference_input(const CompiledGraph &compiled, RuntimeGraph &runtime, std::size_t node_index,
                            bool active, Reference reference, EvaluationTime time) {
    const auto &compiled_node = compiled.node(node_index);
    const auto &binding = compiled_node.parameters()[0];
    auto samples = details::ReferenceInputSampleLookup{runtime.allocation()};
    auto context = OutputChangeContext{runtime, time};
    const auto &requested_runtime_type = cpp_time_series_runtime_type<TS<i64>>();
    const auto subscriber = details::ReferenceInputSubscriber{
        static_cast<std::uint32_t>(binding.value_offset()), static_cast<std::uint32_t>(node_index), active, false,
        false, requested_runtime_type, false};
    subscriber.update_input(context, samples, reference, 0, nullptr, nullptr);
}

struct DeepNestedDictionaryReferenceSource {
    Out<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> output;

    void start() const { output[1][2][3].set(30); }
};

} // namespace

TEST_CASE("nested dictionary selections retain their representation while a leaf binding is subscribed",
          "[evaluation][reference][feature:reference][feature:lifecycle][series:tsd]"
          "[shape:deeply-nested][transition:lifecycle]") {
    const auto source = node<DeepNestedDictionaryReferenceSource>();

    const auto forward_reference = node([](In<REF<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>>> input,
                                           Out<REF<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>>> output) {
        output.copy(input);
    });
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        (void)forward_reference(source());
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto global_state = GlobalState{};
    auto runtime = RuntimeGraph{compiled, global_state};
    const auto start = MIN_DT + std::chrono::microseconds{1};
    runtime.start(start);
    runtime.evaluate(start);

    const auto collection = Reference{static_cast<details::RootReference *>(runtime.node(1).state())};
    const auto resolved_collection = details::ResolvedTimeSeries::resolve(collection);
    const auto &outer_dictionary =
        static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_collection.runtime_type);
    const auto owner_key_value = i64{1};
    const auto owner_concrete_key = Scalar<i64>::from(owner_key_value);
    const auto owner_key = Scalar<>::from(owner_concrete_key);
    const auto owner_item_id = outer_dictionary.find_item(resolved_collection.storage,
                                                          details::scalar_data(owner_key));
    REQUIRE(owner_item_id != util::occupancy_index::npos);

    auto *owner_item = runtime.allocation().new_object<details::ItemReference>(collection, owner_item_id);
    const auto owner_selection = Reference{owner_item};
    auto &provider = details::ReferenceProvider::require(collection);
    const auto &reference_dictionary_runtime =
        cpp_time_series_runtime_type<TSD<i64, REF<TSD<i64, TS<i64>>>>>();
    const auto owner_reference =
        details::ReferenceProvider::representation(owner_selection, reference_dictionary_runtime);
    auto *owner_representation_reference = owner_reference.get<details::RepresentationReference>();
    REQUIRE(owner_representation_reference != nullptr);
    auto &owner_representation =
        *static_cast<details::ReferenceRepresentation *>(owner_representation_reference);

    const auto intermediate_key_value = i64{2};
    const auto intermediate_concrete_key = Scalar<i64>::from(intermediate_key_value);
    const auto intermediate_key = Scalar<>::from(intermediate_concrete_key);
    const auto intermediate = details::tsd_item_reference_input(owner_reference, intermediate_key);
    const auto intermediate_reference = intermediate.binding.value();
    const auto *intermediate_item = intermediate_reference.get<details::ItemReference>();
    REQUIRE(intermediate_item != nullptr);
    CHECK(intermediate_item->parent() == owner_reference);

    const auto leaf_key_value = i64{3};
    const auto leaf_concrete_key = Scalar<i64>::from(leaf_key_value);
    const auto leaf_key = Scalar<>::from(leaf_concrete_key);
    const auto leaf = details::tsd_item_reference_input(intermediate_reference, leaf_key);
    const auto leaf_reference = leaf.binding.value();
    const auto *leaf_item = leaf_reference.get<details::ItemReference>();
    REQUIRE(leaf_item != nullptr);
    CHECK(leaf_item->parent() == intermediate_reference);

    const auto notify = +[](OutputChangeContext &, const CompiledNode *, std::size_t, std::size_t,
                            OutputChange) {};
    intermediate.binding.subscribe(runtime, 32, 32, 1, notify);
    leaf.binding.subscribe(runtime, 40, 40, 2, notify);
    intermediate.binding.unsubscribe(runtime, 32);
    runtime.schedule(0);
    runtime.evaluate(start + std::chrono::microseconds{1});

    REQUIRE(owner_representation.retained_uses() > 0);
    REQUIRE_FALSE(provider.release_item_reference(*owner_item));

    const auto observer = +[](OutputChangeContext &, void *, OutputChange) {};
    auto observer_identity = int{};
    provider.add_observer(leaf_reference, runtime, &observer_identity, observer);
    leaf.binding.unsubscribe(runtime, 40);
    runtime.schedule(0);
    runtime.evaluate(start + std::chrono::microseconds{2});

    REQUIRE(owner_representation.retained_uses() > 0);
    REQUIRE_FALSE(provider.release_item_reference(*owner_item));

    provider.remove_observer(leaf_reference, runtime, &observer_identity);
    runtime.schedule(0);
    runtime.evaluate(start + std::chrono::microseconds{3});

    REQUIRE(owner_representation.retained_uses() == 0);
    REQUIRE(provider.release_item_reference(*owner_item));
    runtime.allocation().delete_object(owner_item);
    runtime.stop();
}

TEST_CASE("owned reference subscriber accounting distinguishes internal and external destinations",
          "[evaluation][reference][feature:reference][series:tsd][transition:removal]") {
    const auto source = node<NestedDictionaryReferenceSource>();
    const auto forward_reference = node([](In<REF<TSD<i64, TSD<i64, TS<i64>>>>> input,
                                           Out<REF<TSD<i64, TSD<i64, TS<i64>>>>> output) { output.copy(input); });
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        (void)forward_reference(source());
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto global_state = GlobalState{};
    auto runtime = RuntimeGraph{compiled, global_state};
    const auto start = MIN_DT + std::chrono::microseconds{1};
    runtime.start(start);
    runtime.evaluate(start);

    const auto collection = Reference{static_cast<details::RootReference *>(runtime.node(1).state())};
    const auto resolved_collection = details::ResolvedTimeSeries::resolve(collection);
    const auto &outer_dictionary =
        static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_collection.runtime_type);
    const auto item_id_for = [&](i64 key) {
        const auto concrete_key = Scalar<i64>::from(key);
        const auto scalar_key = Scalar<>::from(concrete_key);
        return outer_dictionary.find_item(resolved_collection.storage, details::scalar_data(scalar_key));
    };
    const auto owner_item_id = item_id_for(1);
    const auto sibling_item_id = item_id_for(2);
    REQUIRE(owner_item_id != util::occupancy_index::npos);
    REQUIRE(sibling_item_id != util::occupancy_index::npos);

    auto *owner_item = runtime.allocation().new_object<details::ItemReference>(collection, owner_item_id);
    auto *sibling_item = runtime.allocation().new_object<details::ItemReference>(collection, sibling_item_id);
    const auto owner_selection = Reference{owner_item};
    const auto sibling_selection = Reference{sibling_item};
    auto &provider = details::ReferenceProvider::require(collection);
    const auto &reference_dictionary_runtime = cpp_time_series_runtime_type<TSD<i64, REF<TS<i64>>>>();
    const auto owner_reference =
        details::ReferenceProvider::representation(owner_selection, reference_dictionary_runtime);
    const auto sibling_reference =
        details::ReferenceProvider::representation(sibling_selection, reference_dictionary_runtime);
    auto *owner_representation_reference = owner_reference.get<details::RepresentationReference>();
    auto *sibling_representation_reference = sibling_reference.get<details::RepresentationReference>();
    REQUIRE(owner_representation_reference != nullptr);
    REQUIRE(sibling_representation_reference != nullptr);
    auto &owner_representation =
        *static_cast<details::ReferenceRepresentation *>(owner_representation_reference);
    auto &sibling_representation =
        *static_cast<details::ReferenceRepresentation *>(sibling_representation_reference);

    const auto resolved_owner = details::ResolvedTimeSeries::resolve(owner_reference);
    const auto &owner_dictionary =
        static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_owner.runtime_type);
    const auto child_key_value = i64{7};
    const auto concrete_child_key = Scalar<i64>::from(child_key_value);
    const auto child_key = Scalar<>::from(concrete_child_key);
    const auto child_id = owner_dictionary.find_item(resolved_owner.storage, details::scalar_data(child_key));
    REQUIRE(child_id != util::occupancy_index::npos);
    const auto child = resolved_owner.runtime_type->item(resolved_owner.last_updated, resolved_owner.storage, child_id);
    const auto child_reference = child.runtime_type.reference(child.value);
    const auto *child_item = child_reference.get<details::ItemReference>();
    REQUIRE(child_item != nullptr);
    CHECK(child_item->parent() == owner_reference);
    CHECK(child_item->source_parent() == owner_representation_reference);
    auto ordinary_selection = details::ItemReference{owner_reference, child_id};
    CHECK(ordinary_selection.parent() == owner_reference);
    CHECK(ordinary_selection.source_parent() == nullptr);
    const auto owned_source = details::ResolvedTimeSeries::resolve(child_reference);
    const auto selected_reference_item =
        details::ResolvedTimeSeries::resolve(Reference{&ordinary_selection});
    CHECK_FALSE(owned_source.runtime_type->is_reference());
    CHECK(selected_reference_item.runtime_type->is_reference());

    const auto second_child_key_value = i64{8};
    const auto second_concrete_child_key = Scalar<i64>::from(second_child_key_value);
    const auto second_child_key = Scalar<>::from(second_concrete_child_key);
    const auto second_child_id =
        owner_dictionary.find_item(resolved_owner.storage, details::scalar_data(second_child_key));
    REQUIRE(second_child_id != util::occupancy_index::npos);
    const auto second_child =
        resolved_owner.runtime_type->item(resolved_owner.last_updated, resolved_owner.storage, second_child_id);
    const auto second_child_reference = second_child.runtime_type.reference(second_child.value);
    const auto *second_child_item = second_child_reference.get<details::ItemReference>();
    REQUIRE(second_child_item != nullptr);
    CHECK(second_child_item->parent() == owner_reference);
    CHECK(second_child_item->source_parent() == owner_representation_reference);

    const auto &dereferenced_runtime = cpp_time_series_runtime_type<TSD<i64, TS<i64>>>();
    const auto dependent_reference = details::ReferenceProvider::representation(owner_reference, dereferenced_runtime);
    auto *dependent_representation_reference = dependent_reference.get<details::RepresentationReference>();
    REQUIRE(dependent_representation_reference != nullptr);
    auto &dependent_representation =
        *static_cast<details::ReferenceRepresentation *>(dependent_representation_reference);
    CHECK(dependent_representation.is_dependent_on(owner_reference));
    CHECK(sibling_representation.is_dependent_on(owner_reference) == false);
    CHECK(owner_representation.retained_uses() == 0);

    const auto input_notification = +[](OutputChangeContext &, const CompiledNode *, std::size_t, std::size_t,
                                        OutputChange) {};
    details::ReferenceProvider::add_subscriber(child_reference, runtime, 64, 0, 2, true, false, input_notification);
    CHECK(owner_representation.retained_uses() == 1);
    details::ReferenceProvider::add_subscriber(child_reference, runtime, 64, 0, 2, true, false, input_notification);
    CHECK(owner_representation.retained_uses() == 1);
    CHECK_FALSE(provider.release_item_reference(*owner_item));
    details::ReferenceProvider::remove_subscriber(child_reference, runtime, 64);
    CHECK(owner_representation.retained_uses() == 1);
    CHECK_FALSE(provider.release_item_reference(*owner_item));
    details::ReferenceProvider::remove_subscriber(child_reference, runtime, 64);
    CHECK(owner_representation.retained_uses() == 0);

    details::ReferenceProvider::add_subscriber(child_reference, runtime, 64, 0, 2, true, false, input_notification);
    details::ReferenceProvider::add_subscriber(second_child_reference, runtime, 80, 0, 3, true, false,
                                               input_notification);
    CHECK(owner_representation.retained_uses() == 2);
    CHECK_FALSE(provider.release_item_reference(*owner_item));
    details::ReferenceProvider::remove_subscriber(child_reference, runtime, 64);
    CHECK(owner_representation.retained_uses() == 1);
    CHECK_FALSE(provider.release_item_reference(*owner_item));
    details::ReferenceProvider::remove_subscriber(second_child_reference, runtime, 80);
    CHECK(owner_representation.retained_uses() == 0);

    const auto ordinary_reference = Reference{&ordinary_selection};
    details::ReferenceProvider::add_subscriber(ordinary_reference, runtime, 72, 0, 3, true, false,
                                               input_notification);
    CHECK(owner_representation.retained_uses() == 1);
    CHECK_FALSE(provider.release_item_reference(*owner_item));
    details::ReferenceProvider::remove_subscriber(ordinary_reference, runtime, 72);
    CHECK(owner_representation.retained_uses() == 0);

    const auto observer = +[](OutputChangeContext &, void *, OutputChange) {};
    auto observer_identity = int{};
    provider.add_observer(child_reference, runtime, owner_representation);
    CHECK(owner_representation.retained_uses() == 0);
    provider.remove_observer(child_reference, runtime, owner_representation);
    provider.add_observer(child_reference, runtime, dependent_representation);
    CHECK(owner_representation.retained_uses() == 0);
    provider.remove_observer(child_reference, runtime, dependent_representation);
    CHECK(owner_representation.retained_uses() == 0);
    provider.add_observer(ordinary_reference, runtime, dependent_representation);
    CHECK(owner_representation.retained_uses() == 1);
    provider.remove_observer(ordinary_reference, runtime, dependent_representation);
    CHECK(owner_representation.retained_uses() == 0);
    provider.add_observer(child_reference, runtime, sibling_representation);
    CHECK(owner_representation.retained_uses() == 1);
    provider.remove_observer(child_reference, runtime, sibling_representation);
    CHECK(owner_representation.retained_uses() == 0);

    const auto notify_item = +[](OutputChangeContext &, details::ReferenceRepresentation *, item_id_t,
                                 OutputChange) {};
    const auto publish_item = +[](OutputChangeContext &, details::ReferenceRepresentation *) {};
    details::ReferenceProvider::add_item_notification(child_reference, runtime, owner_representation, child_id,
                                                      notify_item, publish_item);
    details::ReferenceProvider::add_item_notification(child_reference, runtime, dependent_representation, child_id,
                                                      notify_item, publish_item);
    CHECK(owner_representation.retained_uses() == 0);
    details::ReferenceProvider::remove_item_notification(child_reference, runtime, owner_representation, child_id,
                                                         notify_item);
    details::ReferenceProvider::remove_item_notification(child_reference, runtime, dependent_representation, child_id,
                                                         notify_item);
    details::ReferenceProvider::add_item_notification(ordinary_reference, runtime, dependent_representation, child_id,
                                                      notify_item, publish_item);
    CHECK(owner_representation.retained_uses() == 1);
    details::ReferenceProvider::remove_item_notification(ordinary_reference, runtime, dependent_representation,
                                                         child_id, notify_item);
    CHECK(owner_representation.retained_uses() == 0);
    details::ReferenceProvider::add_item_notification(child_reference, runtime, sibling_representation, child_id,
                                                      notify_item, publish_item);
    CHECK(owner_representation.retained_uses() == 1);
    details::ReferenceProvider::add_item_notification(child_reference, runtime, sibling_representation, child_id,
                                                      notify_item, publish_item);
    CHECK(owner_representation.retained_uses() == 1);
    details::ReferenceProvider::remove_item_notification(child_reference, runtime, sibling_representation, child_id,
                                                         notify_item);
    CHECK(owner_representation.retained_uses() == 0);

    provider.add_observer(child_reference, runtime, &observer_identity, observer);
    provider.add_observer(child_reference, runtime, &observer_identity, observer);
    CHECK(owner_representation.retained_uses() == 1);
    CHECK_FALSE(provider.release_item_reference(*owner_item));
    provider.remove_observer(child_reference, runtime, &observer_identity);
    CHECK(owner_representation.retained_uses() == 1);
    CHECK_FALSE(provider.release_item_reference(*owner_item));
    provider.remove_observer(child_reference, runtime, &observer_identity);
    CHECK(owner_representation.retained_uses() == 0);
    CHECK(provider.release_item_reference(*owner_item));
    CHECK(provider.release_item_reference(*sibling_item));
    runtime.allocation().delete_object(owner_item);
    runtime.allocation().delete_object(sibling_item);
    runtime.stop();
}

TEST_CASE("an active item input can release its retention while a passive consumer remains",
          "[evaluation][reference][feature:reference][series:tsd][activity:passive][transition:lifecycle]") {
    const auto source = node<NestedDictionaryReferenceSource>();
    const auto forward_source = node([](In<REF<TSD<i64, TSD<i64, TS<i64>>>>> input,
                                        Out<REF<TSD<i64, TSD<i64, TS<i64>>>>> output) { output.copy(input); });
    const auto scalar_source = node<sampled_left_source>();
    const auto make_reference = node([](In<REF<TS<i64>>> input, Out<REF<TS<i64>>> output) { output.copy(input); });
    const auto active_consumer = node([](In<TS<i64>, optional> input) { (void)input; });
    const auto passive_consumer = node([](In<TS<i64>, passive, optional> input) { (void)input; });
    auto wiring = GraphWiring{};
    const auto fixture = reference_input_graph(wiring, source, forward_source, scalar_source, make_reference,
                                               active_consumer, passive_consumer);
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    const auto source_index = wiring.node_index(fixture.source);
    const auto active_index = wiring.node_index(fixture.active_consumer);
    const auto passive_index = wiring.node_index(fixture.passive_consumer);
    auto memory = counting_memory_resource{};
    {
        auto global_state = GlobalState{allocator{memory}};
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        const auto start = MIN_DT + std::chrono::microseconds{1};
        runtime.start(start);
        runtime.evaluate(start);

        const auto collection = *static_cast<const Reference *>(runtime.node(source_index).output_value());
        const auto resolved_collection = details::ResolvedTimeSeries::resolve(collection);
        const auto &outer_dictionary =
            static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_collection.runtime_type);
        const auto owner_key_value = i64{1};
        const auto owner_key = Scalar<i64>::from(owner_key_value);
        const auto owner_id = outer_dictionary.find_item(resolved_collection.storage, details::scalar_data(owner_key));
        REQUIRE(owner_id != util::occupancy_index::npos);

        auto *owner_item = runtime.allocation().new_object<details::ItemReference>(collection, owner_id);
        const auto owner_reference = details::ReferenceProvider::representation(
            Reference{owner_item}, cpp_time_series_runtime_type<TSD<i64, REF<TS<i64>>>>());
        auto *owner_representation = owner_reference.get<details::RepresentationReference>();
        REQUIRE(owner_representation != nullptr);
        auto &provider = details::ReferenceProvider::require(collection);

        const auto item_key_value = i64{7};
        const auto item_key = Scalar<i64>::from(item_key_value);
        const auto resolved_owner = details::ResolvedTimeSeries::resolve(owner_reference);
        const auto &owner_dictionary =
            static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_owner.runtime_type);
        const auto item_id = owner_dictionary.find_item(resolved_owner.storage, details::scalar_data(item_key));
        REQUIRE(item_id != util::occupancy_index::npos);
        const auto item_value =
            resolved_owner.runtime_type->item(resolved_owner.last_updated, resolved_owner.storage, item_id);
        const auto item_reference = item_value.runtime_type.reference(item_value.value);
        const auto *item = item_reference.get<details::ItemReference>();
        REQUIRE(item != nullptr);

        const auto binding_time = start + std::chrono::microseconds{1};
        update_reference_input(compiled, runtime, active_index, true, item_reference, binding_time);
        update_reference_input(compiled, runtime, passive_index, false, item_reference, binding_time);
        runtime.evaluate(binding_time);
        const auto active_input = runtime.node(active_index).reference_input(0);
        const auto passive_input = runtime.node(passive_index).reference_input(0);
        REQUIRE(active_input != nullptr);
        REQUIRE(passive_input != nullptr);
        CHECK(active_input->reference() == item_reference);
        CHECK(passive_input->reference() == item_reference);
        CHECK(provider.item_reference_has_subscribers(*item));
        CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 1);
        CHECK_FALSE(provider.release_item_reference(*owner_item));

        const auto active_update_time = binding_time + std::chrono::microseconds{1};
        update_reference_input(compiled, runtime, active_index, true, {}, active_update_time);
        runtime.evaluate(active_update_time);

        CHECK_FALSE(active_input->reference());
        CHECK(passive_input->reference() == item_reference);
        CHECK_FALSE(provider.item_reference_has_subscribers(*item));
        CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 1);
        const auto passive_value = details::ResolvedTimeSeries::resolve(passive_input->reference());
        REQUIRE(passive_value.valid());
        CHECK(*static_cast<const i64 *>(passive_value.storage) == 70);

        const auto passive_update_time = active_update_time + std::chrono::microseconds{1};
        update_reference_input(compiled, runtime, passive_index, false, {}, passive_update_time);
        runtime.evaluate(passive_update_time);
        CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 0);
        CHECK(provider.release_item_reference(*owner_item));
        runtime.allocation().delete_object(owner_item);
        runtime.stop();
    }
    CHECK(memory.allocations() == 0);
}

TEST_CASE("failed item retention preserves the old input and rolls back parent use",
          "[evaluation][reference][feature:reference][series:tsd][binding:reference-to-value][transition:update]") {
    const auto source = node<NestedDictionaryReferenceSource>();
    const auto forward_source = node([](In<REF<TSD<i64, TSD<i64, TS<i64>>>>> input,
                                        Out<REF<TSD<i64, TSD<i64, TS<i64>>>>> output) { output.copy(input); });
    const auto scalar_source = node<sampled_left_source>();
    const auto make_reference = node([](In<REF<TS<i64>>> input, Out<REF<TS<i64>>> output) { output.copy(input); });
    const auto active_consumer = node([](In<TS<i64>, optional> input) { (void)input; });
    const auto passive_consumer = node([](In<TS<i64>, passive, optional> input) { (void)input; });
    auto wiring = GraphWiring{};
    const auto fixture = reference_input_graph(wiring, source, forward_source, scalar_source, make_reference,
                                               active_consumer, passive_consumer);
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    const auto source_index = wiring.node_index(fixture.source);
    const auto initial_reference_index = wiring.node_index(fixture.initial_reference);
    const auto active_index = wiring.node_index(fixture.active_consumer);
    auto memory = counting_memory_resource{};
    {
        auto global_state = GlobalState{allocator{memory}};
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        const auto start = MIN_DT + std::chrono::microseconds{1};
        runtime.start(start);
        runtime.evaluate(start);

        const auto collection = *static_cast<const Reference *>(runtime.node(source_index).output_value());
        const auto resolved_collection = details::ResolvedTimeSeries::resolve(collection);
        const auto &outer_dictionary =
            static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_collection.runtime_type);
        const auto owner_key_value = i64{1};
        const auto owner_key = Scalar<i64>::from(owner_key_value);
        const auto owner_id = outer_dictionary.find_item(resolved_collection.storage, details::scalar_data(owner_key));
        REQUIRE(owner_id != util::occupancy_index::npos);

        auto *owner_item = runtime.allocation().new_object<details::ItemReference>(collection, owner_id);
        const auto owner_reference = details::ReferenceProvider::representation(
            Reference{owner_item}, cpp_time_series_runtime_type<TSD<i64, REF<TS<i64>>>>());
        auto *owner_representation = owner_reference.get<details::RepresentationReference>();
        REQUIRE(owner_representation != nullptr);
        auto &provider = details::ReferenceProvider::require(collection);

        const auto resolved_owner = details::ResolvedTimeSeries::resolve(owner_reference);
        const auto &owner_dictionary =
            static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_owner.runtime_type);
        const auto first_key_value = i64{7};
        const auto second_key_value = i64{8};
        const auto first_key = Scalar<i64>::from(first_key_value);
        const auto second_key = Scalar<i64>::from(second_key_value);
        const auto first_id = owner_dictionary.find_item(resolved_owner.storage, details::scalar_data(first_key));
        const auto second_id = owner_dictionary.find_item(resolved_owner.storage, details::scalar_data(second_key));
        REQUIRE(first_id != util::occupancy_index::npos);
        REQUIRE(second_id != util::occupancy_index::npos);
        const auto first_item =
            resolved_owner.runtime_type->item(resolved_owner.last_updated, resolved_owner.storage, first_id);
        const auto second_item =
            resolved_owner.runtime_type->item(resolved_owner.last_updated, resolved_owner.storage, second_id);
        const auto first_reference = first_item.runtime_type.reference(first_item.value);
        const auto second_reference = second_item.runtime_type.reference(second_item.value);
        auto *first_item_reference = first_reference.get<details::ItemReference>();
        auto *second_item_reference = second_reference.get<details::ItemReference>();
        REQUIRE(first_item_reference != nullptr);
        REQUIRE(second_item_reference != nullptr);

        const auto test_failed_update = [&](Reference old_reference, i64 old_value,
                                            std::size_t retained_uses_before_update,
                                            const details::ItemReference *old_item_reference) {
            auto binding_time = start + std::chrono::microseconds{1};
            update_reference_input(compiled, runtime, active_index, true, old_reference, binding_time);
            runtime.evaluate(binding_time);
            auto *active_input = runtime.node(active_index).reference_input(0);
            REQUIRE(active_input != nullptr);
            CHECK(active_input->reference() == old_reference);
            const auto old_value_before = details::ResolvedTimeSeries::resolve(active_input->reference());
            REQUIRE(old_value_before.valid());
            CHECK(*static_cast<const i64 *>(old_value_before.storage) == old_value);
            CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() ==
                  retained_uses_before_update);
            if (old_item_reference != nullptr) {
                CHECK(provider.item_reference_has_subscribers(*old_item_reference));
            }

            binding_time += std::chrono::microseconds{1};
            // First retention creates child subscriber state after retaining its parent representation.
            memory.fail_after(0);
            CHECK_THROWS_AS(update_reference_input(compiled, runtime, active_index, true, second_reference,
                                                   binding_time),
                            std::bad_alloc);
            memory.allow_allocations();

            CHECK(active_input->reference() == old_reference);
            const auto old_value_after = details::ResolvedTimeSeries::resolve(active_input->reference());
            REQUIRE(old_value_after.valid());
            CHECK(*static_cast<const i64 *>(old_value_after.storage) == old_value);
            CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() ==
                  retained_uses_before_update);
            if (old_item_reference != nullptr) {
                CHECK(provider.item_reference_has_subscribers(*old_item_reference));
            }
            CHECK_FALSE(provider.item_reference_has_subscribers(*second_item_reference));

            update_reference_input(compiled, runtime, active_index, true, second_reference, binding_time);
            runtime.evaluate(binding_time);
            CHECK(active_input->reference() == second_reference);
            CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 1);
            if (old_item_reference != nullptr) {
                CHECK_FALSE(provider.item_reference_has_subscribers(*old_item_reference));
            }
            CHECK(provider.item_reference_has_subscribers(*second_item_reference));

            binding_time += std::chrono::microseconds{1};
            update_reference_input(compiled, runtime, active_index, true, {}, binding_time);
            runtime.evaluate(binding_time);
            CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 0);
        };

        SECTION("a failed first retention restores zero parent uses") {
            const auto old_reference =
                *static_cast<const Reference *>(runtime.node(initial_reference_index).output_value());
            CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 0);
            test_failed_update(old_reference, 10, 0, nullptr);
        }

        SECTION("a failed rebind preserves the existing parent use") {
            CHECK_FALSE(provider.item_reference_has_subscribers(*first_item_reference));
            test_failed_update(first_reference, 70, 1, first_item_reference);
        }

        CHECK(provider.release_item_reference(*owner_item));
        runtime.allocation().delete_object(owner_item);
        runtime.stop();
    }
    CHECK(memory.allocations() == 0);
}

TEST_CASE("rebinding an item input between siblings and to the same item keeps one retention",
          "[evaluation][reference][feature:reference][series:tsd][binding:reference-to-value][transition:update]") {
    const auto source = node<NestedDictionaryReferenceSource>();
    const auto forward_source = node([](In<REF<TSD<i64, TSD<i64, TS<i64>>>>> input,
                                        Out<REF<TSD<i64, TSD<i64, TS<i64>>>>> output) { output.copy(input); });
    const auto scalar_source = node<sampled_left_source>();
    const auto make_reference = node([](In<REF<TS<i64>>> input, Out<REF<TS<i64>>> output) { output.copy(input); });
    const auto active_consumer = node([](In<TS<i64>, optional> input) { (void)input; });
    const auto passive_consumer = node([](In<TS<i64>, passive, optional> input) { (void)input; });
    auto wiring = GraphWiring{};
    const auto fixture = reference_input_graph(wiring, source, forward_source, scalar_source, make_reference,
                                               active_consumer, passive_consumer);
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    const auto source_index = wiring.node_index(fixture.source);
    const auto active_index = wiring.node_index(fixture.active_consumer);
    auto memory = counting_memory_resource{};
    {
        auto global_state = GlobalState{allocator{memory}};
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        const auto start = MIN_DT + std::chrono::microseconds{1};
        runtime.start(start);
        runtime.evaluate(start);

        const auto collection = *static_cast<const Reference *>(runtime.node(source_index).output_value());
        const auto resolved_collection = details::ResolvedTimeSeries::resolve(collection);
        const auto &outer_dictionary =
            static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_collection.runtime_type);
        const auto owner_key_value = i64{1};
        const auto owner_key = Scalar<i64>::from(owner_key_value);
        const auto owner_id = outer_dictionary.find_item(resolved_collection.storage, details::scalar_data(owner_key));
        REQUIRE(owner_id != util::occupancy_index::npos);
        auto *owner_item = runtime.allocation().new_object<details::ItemReference>(collection, owner_id);
        const auto owner_reference = details::ReferenceProvider::representation(
            Reference{owner_item}, cpp_time_series_runtime_type<TSD<i64, REF<TS<i64>>>>());
        auto *owner_representation = owner_reference.get<details::RepresentationReference>();
        REQUIRE(owner_representation != nullptr);
        auto &provider = details::ReferenceProvider::require(collection);

        const auto resolved_owner = details::ResolvedTimeSeries::resolve(owner_reference);
        const auto &owner_dictionary =
            static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_owner.runtime_type);
        const auto first_key_value = i64{7};
        const auto second_key_value = i64{8};
        const auto first_key = Scalar<i64>::from(first_key_value);
        const auto second_key = Scalar<i64>::from(second_key_value);
        const auto first_id = owner_dictionary.find_item(resolved_owner.storage, details::scalar_data(first_key));
        const auto second_id = owner_dictionary.find_item(resolved_owner.storage, details::scalar_data(second_key));
        REQUIRE(first_id != util::occupancy_index::npos);
        REQUIRE(second_id != util::occupancy_index::npos);
        const auto first_item =
            resolved_owner.runtime_type->item(resolved_owner.last_updated, resolved_owner.storage, first_id);
        const auto second_item =
            resolved_owner.runtime_type->item(resolved_owner.last_updated, resolved_owner.storage, second_id);
        const auto first_reference = first_item.runtime_type.reference(first_item.value);
        const auto second_reference = second_item.runtime_type.reference(second_item.value);
        auto *first_item_reference = first_reference.get<details::ItemReference>();
        auto *second_item_reference = second_reference.get<details::ItemReference>();
        REQUIRE(first_item_reference != nullptr);
        REQUIRE(second_item_reference != nullptr);

        auto binding_time = start + std::chrono::microseconds{1};
        update_reference_input(compiled, runtime, active_index, true, first_reference, binding_time);
        runtime.evaluate(binding_time);
        auto *active_input = runtime.node(active_index).reference_input(0);
        REQUIRE(active_input != nullptr);
        CHECK(active_input->reference() == first_reference);
        CHECK(provider.item_reference_has_subscribers(*first_item_reference));
        CHECK_FALSE(provider.item_reference_has_subscribers(*second_item_reference));
        CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 1);
        const auto first_value = details::ResolvedTimeSeries::resolve(active_input->reference());
        REQUIRE(first_value.valid());
        CHECK(*static_cast<const i64 *>(first_value.storage) == 70);

        binding_time += std::chrono::microseconds{1};
        update_reference_input(compiled, runtime, active_index, true, second_reference, binding_time);
        runtime.evaluate(binding_time);
        CHECK(active_input->reference() == second_reference);
        CHECK_FALSE(provider.item_reference_has_subscribers(*first_item_reference));
        CHECK(provider.item_reference_has_subscribers(*second_item_reference));
        CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 1);
        const auto second_value = details::ResolvedTimeSeries::resolve(active_input->reference());
        REQUIRE(second_value.valid());
        CHECK(*static_cast<const i64 *>(second_value.storage) == 71);

        binding_time += std::chrono::microseconds{1};
        update_reference_input(compiled, runtime, active_index, true, second_reference, binding_time);
        runtime.evaluate(binding_time);
        CHECK(active_input->reference() == second_reference);
        CHECK(provider.item_reference_has_subscribers(*second_item_reference));
        CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 1);

        binding_time += std::chrono::microseconds{1};
        update_reference_input(compiled, runtime, active_index, true, {}, binding_time);
        runtime.evaluate(binding_time);
        CHECK_FALSE(active_input->reference());
        CHECK_FALSE(provider.item_reference_has_subscribers(*second_item_reference));
        CHECK(static_cast<details::ReferenceRepresentation *>(owner_representation)->retained_uses() == 0);
        CHECK(provider.release_item_reference(*owner_item));
        runtime.allocation().delete_object(owner_item);
        runtime.stop();
    }
    CHECK(memory.allocations() == 0);
}

namespace {
struct CrossProviderReferenceSource {
    Out<TSD<i64, TS<i64>>> output;

    void start() const { output[7].set(70); }
};

struct CrossProviderReferenceDictionary {
    In<REF<TSD<i64, TS<i64>>>> source;
    Out<TSD<i64, TSD<i64, REF<TS<i64>>>>> output;

    void evaluate() const {
        const auto key_value = i64{7};
        const auto key = Scalar<i64>::from(key_value);
        output[1][1].copy(source[key]);
    }
};
} // namespace

TEST_CASE("retiring a representation releases its cross-provider item while another input remains bound",
          "[evaluation][reference][feature:reference][series:tsd][binding:reference-to-value]"
          "[transition:lifecycle]") {
    const auto b_source = node<CrossProviderReferenceSource>();
    const auto forward_b_reference = node([](In<REF<TSD<i64, TS<i64>>>> input,
                                             Out<REF<TSD<i64, TS<i64>>>> output) { output.copy(input); });
    const auto a_source = node<CrossProviderReferenceDictionary>();
    const auto forward_a_reference = node([](In<REF<TSD<i64, TSD<i64, REF<TS<i64>>>>>> input,
                                             Out<REF<TSD<i64, TSD<i64, REF<TS<i64>>>>>> output) {
        output.copy(input);
    });
    const auto scalar_source = node<sampled_left_source>();
    const auto make_scalar_reference =
        node([](In<REF<TS<i64>>> input, Out<REF<TS<i64>>> output) { output.copy(input); });
    const auto consumer = node([](In<TS<i64>, optional> input) { (void)input; });
    auto wiring = GraphWiring{};
    auto b_reference_identity = NodeCallIdentity{};
    auto a_reference_identity = NodeCallIdentity{};
    auto consumer_identity = NodeCallIdentity{};
    {
        const auto context = WiringContext{wiring};
        const auto b_reference = forward_b_reference(b_source());
        b_reference_identity = *wiring.node_call_identity(b_reference);
        const auto a_reference = forward_a_reference(a_source(b_reference));
        a_reference_identity = *wiring.node_call_identity(a_reference);
        const auto scalar_reference = make_scalar_reference(scalar_source());
        consumer_identity = wiring.invoke_node(consumer, std::array{WiringArgument{scalar_reference}}).identity;
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    const auto b_reference_index = wiring.node_index(b_reference_identity);
    const auto a_reference_index = wiring.node_index(a_reference_identity);
    const auto consumer_index = wiring.node_index(consumer_identity);
    auto memory = counting_memory_resource{};
    {
        auto global_state = GlobalState{allocator{memory}};
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        const auto start = MIN_DT + std::chrono::microseconds{1};
        runtime.start(start);
        runtime.evaluate(start);

        const auto b_collection = *static_cast<const Reference *>(runtime.node(b_reference_index).output_value());
        const auto a_collection = *static_cast<const Reference *>(runtime.node(a_reference_index).output_value());
        const auto resolved_a_collection = details::ResolvedTimeSeries::resolve(a_collection);
        const auto &a_outer_dictionary =
            static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_a_collection.runtime_type);
        const auto a_key_value = i64{1};
        const auto a_key = Scalar<i64>::from(a_key_value);
        const auto a_item_id = a_outer_dictionary.find_item(resolved_a_collection.storage, details::scalar_data(a_key));
        REQUIRE(a_item_id != util::occupancy_index::npos);
        const auto a_selection = details::tsd_item_reference_input(a_collection, Scalar<>::from(a_key));
        REQUIRE(a_selection.binding);
        const auto a_item_reference = a_selection.binding.value();
        auto *a_item = a_item_reference.get<details::ItemReference>();
        REQUIRE(a_item != nullptr);
        details::ReferenceProvider::retain(a_item_reference);
        const auto resolved_a_item = details::ResolvedTimeSeries::resolve(a_item_reference);
        const auto &a_inner_dictionary =
            static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved_a_item.runtime_type);
        const auto nested_key_value = i64{1};
        const auto nested_key = Scalar<i64>::from(nested_key_value);
        const auto nested_item_id =
            a_inner_dictionary.find_item(resolved_a_item.storage, details::scalar_data(nested_key));
        REQUIRE(nested_item_id != util::occupancy_index::npos);
        const auto nested_item =
            resolved_a_item.runtime_type->item(resolved_a_item.last_updated, resolved_a_item.storage, nested_item_id);
        const auto b_item_reference = nested_item.runtime_type.reference(nested_item.value);
        auto *b_item = b_item_reference.get<details::ItemReference>();
        REQUIRE(b_item != nullptr);

        auto &a_provider = details::ReferenceProvider::require(a_collection);
        auto &b_provider = details::ReferenceProvider::require(b_collection);
        const auto a_representation = details::ReferenceProvider::representation(
            a_item_reference, cpp_time_series_runtime_type<TSD<i64, TS<i64>>>());
        REQUIRE(a_representation.get<details::RepresentationReference>() != nullptr);
        CHECK_FALSE(b_provider.item_reference_has_subscribers(*b_item));
        REQUIRE_FALSE(b_provider.release_item_reference(*b_item));

        auto *consumer_input = runtime.node(consumer_index).reference_input(0);
        REQUIRE(consumer_input != nullptr);
        const auto binding_time = start + std::chrono::microseconds{1};
        update_reference_input(compiled, runtime, consumer_index, true, b_item_reference, binding_time);
        runtime.evaluate(binding_time);
        CHECK(consumer_input->reference() == b_item_reference);

        const auto value_before_retirement = details::ResolvedTimeSeries::resolve(consumer_input->reference());
        REQUIRE(value_before_retirement.valid());
        CHECK(*static_cast<const i64 *>(value_before_retirement.storage) == 70);

        details::ReferenceProvider::release(a_item_reference);
        CHECK(a_provider.release_item_reference(*a_item));
        CHECK(b_provider.item_reference_has_subscribers(*b_item));
        REQUIRE_FALSE(b_provider.release_item_reference(*b_item));
        const auto value_after_retirement = details::ResolvedTimeSeries::resolve(consumer_input->reference());
        REQUIRE(value_after_retirement.valid());
        CHECK(*static_cast<const i64 *>(value_after_retirement.storage) == 70);

        const auto clear_time = binding_time + std::chrono::microseconds{1};
        update_reference_input(compiled, runtime, consumer_index, true, {}, clear_time);
        CHECK_FALSE(b_provider.item_reference_has_subscribers(*b_item));
        CHECK(b_provider.release_item_reference(*b_item));
        runtime.evaluate(clear_time);
        runtime.stop();
    }
    CHECK(memory.allocations() == 0);
}

namespace {
struct FourNestedDictionaryReferenceSource {
    static constexpr bool uses_timed_scheduling = true;

    Out<TSD<i64, TSD<i64, TS<i64>>>> output;

    void start(EvaluationContext *context) const {
        output[1][7].set(10);
        output[2][7].set(20);
        output[3][7].set(30);
        output[4][7].set(40);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const {
        output[1][7].set(11);
        output[2][7].set(21);
        output[3][7].set(31);
        output[4][7].set(41);
    }
};
} // namespace

TEST_CASE("retiring representations preserves survivors and reuses a freed slot",
          "[evaluation][reference][feature:reference][series:tsd][transition:removal]") {
    const auto source = node<FourNestedDictionaryReferenceSource>();
    const auto forward_reference = node([](In<REF<TSD<i64, TSD<i64, TS<i64>>>>> input,
                                           Out<REF<TSD<i64, TSD<i64, TS<i64>>>>> output) { output.copy(input); });
    auto wiring = GraphWiring{};
    auto source_reference_identity = NodeCallIdentity{};
    {
        const auto context = WiringContext{wiring};
        source_reference_identity = *wiring.node_call_identity(forward_reference(source()));
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    {
        auto global_state = GlobalState{allocator{memory}};
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        const auto source_index = wiring.node_index(source_reference_identity);
        const auto start = MIN_DT + std::chrono::microseconds{1};
        runtime.start(start);
        runtime.evaluate(start);
        const auto update_time = start + std::chrono::microseconds{1};

        const auto collection = *static_cast<const Reference *>(runtime.node(source_index).output_value());
        const auto select_item = [&](i64 key_value) {
            const auto key = Scalar<i64>::from(key_value);
            return details::tsd_item_reference_input(collection, Scalar<>::from(key));
        };
        const auto first_selection = select_item(i64{1});
        const auto middle_selection = select_item(i64{2});
        const auto last_selection = select_item(i64{3});
        const auto replacement_selection = select_item(i64{4});
        REQUIRE(first_selection.binding);
        REQUIRE(middle_selection.binding);
        REQUIRE(last_selection.binding);
        REQUIRE(replacement_selection.binding);
        const auto first_item_reference = first_selection.binding.value();
        const auto middle_item_reference = middle_selection.binding.value();
        const auto last_item_reference = last_selection.binding.value();
        const auto replacement_item_reference = replacement_selection.binding.value();
        auto *first_item = first_item_reference.get<details::ItemReference>();
        auto *middle_item = middle_item_reference.get<details::ItemReference>();
        auto *last_item = last_item_reference.get<details::ItemReference>();
        auto *replacement_item = replacement_item_reference.get<details::ItemReference>();
        REQUIRE(first_item != nullptr);
        REQUIRE(middle_item != nullptr);
        REQUIRE(last_item != nullptr);
        REQUIRE(replacement_item != nullptr);
        details::ReferenceProvider::retain(first_item_reference);
        details::ReferenceProvider::retain(middle_item_reference);
        details::ReferenceProvider::retain(last_item_reference);
        details::ReferenceProvider::retain(replacement_item_reference);
        const auto &reference_dictionary_runtime = cpp_time_series_runtime_type<TSD<i64, REF<TS<i64>>>>();
        auto &provider = details::ReferenceProvider::require(collection);
        const auto first_reference = details::ReferenceProvider::representation(first_item_reference,
                                                                                 reference_dictionary_runtime);
        const auto middle_reference = details::ReferenceProvider::representation(middle_item_reference,
                                                                                 reference_dictionary_runtime);
        const auto last_reference = details::ReferenceProvider::representation(last_item_reference,
                                                                               reference_dictionary_runtime);
        auto *first_representation = first_reference.get<details::RepresentationReference>();
        auto *middle_representation = middle_reference.get<details::RepresentationReference>();
        auto *last_representation = last_reference.get<details::RepresentationReference>();
        REQUIRE(first_representation != nullptr);
        REQUIRE(middle_representation != nullptr);
        REQUIRE(last_representation != nullptr);
        const auto first_index = first_representation->representation_index();
        const auto middle_index = middle_representation->representation_index();
        const auto last_index = last_representation->representation_index();
        CHECK(first_item->item_id() < middle_item->item_id());
        CHECK(middle_item->item_id() < last_item->item_id());

        auto first_notifications = std::size_t{};
        auto last_notifications = std::size_t{};
        const auto observe = +[](OutputChangeContext &, void *state, OutputChange) {
            ++*static_cast<std::size_t *>(state);
        };
        const auto item_reference_for = [](Reference reference) {
            const auto resolved = details::ResolvedTimeSeries::resolve(reference);
            const auto &dictionary =
                static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved.runtime_type);
            const auto key_value = i64{7};
            const auto key = Scalar<i64>::from(key_value);
            const auto id = dictionary.find_item(resolved.storage, details::scalar_data(key));
            REQUIRE(id != util::occupancy_index::npos);
            const auto item = dictionary.item(resolved.last_updated, resolved.storage, id);
            const auto item_reference = item.runtime_type.reference(item.value);
            REQUIRE(item_reference.get<details::ItemReference>() != nullptr);
            return item_reference;
        };
        const auto first_value_reference = item_reference_for(first_reference);
        const auto last_value_reference = item_reference_for(last_reference);
        provider.add_observer(first_value_reference, runtime, &first_notifications, observe);
        provider.add_observer(last_value_reference, runtime, &last_notifications, observe);
        CHECK(first_notifications == 0);
        CHECK(last_notifications == 0);

        details::ReferenceProvider::release(middle_item_reference);
        REQUIRE(provider.release_item_reference(*middle_item));

        const auto replacement_reference =
            details::ReferenceProvider::representation(replacement_item_reference, reference_dictionary_runtime);
        auto *replacement_representation = replacement_reference.get<details::RepresentationReference>();
        REQUIRE(replacement_representation != nullptr);
        CHECK(replacement_representation->representation_index() == middle_index);

        runtime.evaluate(update_time);
        CHECK(first_notifications > 0);
        CHECK(last_notifications > 0);

        const auto value_for = [&](Reference reference) {
            const auto resolved_item = details::ResolvedTimeSeries::resolve(item_reference_for(reference));
            REQUIRE(resolved_item.valid());
            return *static_cast<const i64 *>(resolved_item.storage);
        };
        CHECK(value_for(first_reference) == 11);
        CHECK(value_for(last_reference) == 31);
        CHECK(value_for(replacement_reference) == 41);

        provider.remove_observer(first_value_reference, runtime, &first_notifications);
        provider.remove_observer(last_value_reference, runtime, &last_notifications);
        details::ReferenceProvider::release(last_item_reference);
        CHECK(provider.release_item_reference(*last_item));
        details::ReferenceProvider::release(first_item_reference);
        CHECK(provider.release_item_reference(*first_item));
        details::ReferenceProvider::release(replacement_item_reference);
        CHECK(provider.release_item_reference(*replacement_item));
        runtime.stop();
    }
    CHECK(memory.allocations() == 0);
}

namespace {

struct RetainedKeyDictionary {
    Out<TSD<i64, TS<i64>>> output;
    State<bool> erased;

    void start() const {
        output[1].set(10);
        output[2].set(20);
    }

    void evaluate() const {
        if (*erased) {
            output.clear();
            return;
        }
        output.erase(1);
        output.erase(2);
        *erased = true;
    }
};

} // namespace

TEST_CASE("blocked item reference release preserves retained keys and skips retries in the same cycle",
          "[evaluation][reference][feature:reference][series:tsd][shape:multiple][transition:removal]") {
    const auto source = node<RetainedKeyDictionary>();
    const auto forward_reference = node([](In<REF<TSD<i64, TS<i64>>>> input,
                                           Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(input);
    });
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        (void)forward_reference(source());
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto global_state = GlobalState{};
    auto runtime = RuntimeGraph{compiled, global_state};
    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    runtime.start(start_time);
    runtime.evaluate(start_time);

    const auto collection = Reference{static_cast<details::RootReference *>(runtime.node(1).state())};
    const auto key_one_value = i64{1};
    const auto key_two_value = i64{2};
    const auto concrete_key_one = Scalar<i64>::from(key_one_value);
    const auto concrete_key_two = Scalar<i64>::from(key_two_value);
    const auto key_one = Scalar<>::from(concrete_key_one);
    const auto key_two = Scalar<>::from(concrete_key_two);
    const auto first_client = details::tsd_item_reference_input(collection, key_one);
    const auto first_client_copy = details::tsd_item_reference_input(collection, key_one);
    const auto blocked_client = details::tsd_item_reference_input(collection, key_two);
    const auto first_reference = first_client.binding.value();
    const auto blocked_reference = blocked_client.binding.value();
    const auto unrelated_notification = +[](OutputChangeContext &, const CompiledNode *, std::size_t,
                                              std::size_t, OutputChange) {};

    first_client.binding.subscribe(runtime, 0, 0, 0, &details::DynamicReferenceInputStorage::notify);
    first_client_copy.binding.subscribe(runtime, 8, 8, 1, &details::DynamicReferenceInputStorage::notify);
    blocked_client.binding.subscribe(runtime, 16, 16, 2, &details::DynamicReferenceInputStorage::notify);
    details::ReferenceProvider::add_subscriber(blocked_reference, runtime, 24, 24, 3, false, false,
                                               unrelated_notification);

    first_client.binding.unsubscribe(runtime, 0);
    auto *first_provider = details::ReferenceProvider::get(first_reference);
    REQUIRE(first_provider != nullptr);
    auto *first_item = first_reference.get<details::ItemReference>();
    REQUIRE(first_item != nullptr);
    CHECK(first_provider->item_reference_has_input_subscriber(
        *first_item, &details::DynamicReferenceInputStorage::notify));
    first_client_copy.binding.unsubscribe(runtime, 8);

    const auto rebound_client = details::tsd_item_reference_input(collection, key_one);
    CHECK(rebound_client.binding.value() == first_reference);
    rebound_client.binding.subscribe(runtime, 32, 32, 4, &details::DynamicReferenceInputStorage::notify);
    CHECK(first_provider->item_reference_has_input_subscriber(
        *first_item, &details::DynamicReferenceInputStorage::notify));
    rebound_client.binding.unsubscribe(runtime, 32);

    blocked_client.binding.unsubscribe(runtime, 16);

    auto *provider = details::ReferenceProvider::get(blocked_reference);
    REQUIRE(provider != nullptr);
    auto *blocked_item = blocked_reference.get<details::ItemReference>();
    REQUIRE(blocked_item != nullptr);
    CHECK_FALSE(provider->item_reference_has_input_subscriber(
        *blocked_item, &details::DynamicReferenceInputStorage::notify));
    CHECK(provider->item_reference_has_subscribers(*blocked_item));

    auto resolved = details::ResolvedTimeSeries::resolve(collection);
    const auto &dictionary = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(*resolved.runtime_type);
    const auto first_id = dictionary.find_key(resolved.storage, details::scalar_data(key_one));
    const auto blocked_id = dictionary.find_key(resolved.storage, details::scalar_data(key_two));
    REQUIRE(first_id != util::occupancy_index::npos);
    REQUIRE(blocked_id != util::occupancy_index::npos);
    runtime.schedule(0);
    runtime.evaluate(start_time + std::chrono::microseconds{1});
    resolved = details::ResolvedTimeSeries::resolve(collection);

    CHECK_FALSE(dictionary.key_live(resolved.storage, first_id));
    CHECK_FALSE(dictionary.key_live(resolved.storage, blocked_id));

    runtime.schedule(0);
    runtime.evaluate(start_time + std::chrono::microseconds{2});
    resolved = details::ResolvedTimeSeries::resolve(collection);

    CHECK(dictionary.find_key(resolved.storage, details::scalar_data(key_one)) == util::occupancy_index::npos);
    CHECK(dictionary.find_key(resolved.storage, details::scalar_data(key_two)) == blocked_id);

    details::ReferenceProvider::remove_subscriber(blocked_reference, runtime, 24);
    runtime.schedule(0);
    runtime.evaluate(start_time + std::chrono::microseconds{3});
    resolved = details::ResolvedTimeSeries::resolve(collection);

    CHECK(dictionary.find_key(resolved.storage, details::scalar_data(key_two)) == util::occupancy_index::npos);
    runtime.stop();
}

TEST_CASE("a second root subscriber promotes inline storage",
          "[evaluation][reference][feature:reference][series:value][scalar:integer]"
          "[binding:value-to-reference][binding:reference-to-value][shape:fan-out]") {
    auto wiring = GraphWiring{};
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto runtime_global_state = GlobalState{};
    auto runtime = RuntimeGraph{compiled, runtime_global_state};
    auto root = details::RootReference{};
    root.owner_graph = &runtime;
    const auto reference = Reference{&root};

    details::ReferenceProvider::add_subscriber(reference, runtime, 0, 0, 0, true, false);

    CHECK(root.has_inline_subscriber());

    details::ReferenceProvider::remove_subscriber(reference, runtime, 0);

    CHECK_FALSE(root.has_inline_subscriber());
    CHECK_FALSE(root.has_dynamic_subscribers());

    details::ReferenceProvider::add_subscriber(reference, runtime, 0, 0, 0, true, false);
    details::ReferenceProvider::add_subscriber(reference, runtime, 8, 0, 1, true, false);

    CHECK_FALSE(root.has_inline_subscriber());
    CHECK(root.has_dynamic_subscribers());
    auto subscriber_count = std::size_t{};
    root.dynamic_subscribers()->for_each_node_subscriber([&](const auto &) { ++subscriber_count; });
    CHECK(subscriber_count == 2);

    details::ReferenceProvider::finalize_root(root, runtime.allocation());
}

TEST_CASE("dynamic node subscriber storage promotes transactionally",
          "[evaluation][feature:reference][allocation][shape:multiple]") {
    auto wiring = GraphWiring{};
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto global_state = GlobalState{};
    auto graph = RuntimeGraph{compiled, global_state};
    auto other_global_state = GlobalState{};
    auto other_graph = RuntimeGraph{compiled, other_global_state};
    auto memory = counting_memory_resource{};
    auto subscribers = details::DynamicNodeSubscriberStorage<>{};

    STATIC_CHECK(sizeof(details::DynamicNodeSubscriberStorage<>) == 2 * sizeof(void *));
    subscribers.add(details::DynamicNodeSubscriber{graph, 0, 3, true, false, true}, allocator{memory});
    CHECK(subscribers.has_inline_subscriber());
    CHECK(memory.allocations() == 0);

    subscribers.add(details::DynamicNodeSubscriber{graph, 0, 7, false, true, false}, allocator{memory});
    CHECK(subscribers.has_inline_subscriber());
    CHECK(subscribers.inline_subscriber().node_index() == 3);
    CHECK(subscribers.inline_subscriber().active());
    CHECK(subscribers.inline_subscriber().controlled_activity());
    subscribers.remove(other_graph, 0);
    CHECK(subscribers.has_inline_subscriber());

    subscribers.remove(graph, 0);
    CHECK(subscribers.empty());
    CHECK_FALSE(subscribers.destination);
    subscribers.add(details::DynamicNodeSubscriber{graph, 0, 3, true, false, true}, allocator{memory});

    auto promoted = false;
    for (auto failure_point = std::size_t{}; failure_point < 8; ++failure_point) {
        memory.fail_after(failure_point);
        try {
            subscribers.add(details::DynamicNodeSubscriber{other_graph, 0, 5, true, false, false},
                            allocator{memory});
            promoted = true;
            memory.allow_allocations();
            break;
        } catch (const std::bad_alloc &) {
            memory.allow_allocations();
            CHECK(subscribers.has_inline_subscriber());
            CHECK(subscribers.inline_subscriber().graph == &graph);
            CHECK(subscribers.inline_subscriber().input_offset == 0);
            CHECK(subscribers.inline_subscriber().node_index() == 3);
            CHECK(memory.allocations() == 0);
        }
    }
    CHECK(promoted);
    CHECK(subscribers.has_dynamic_subscribers());

    auto subscriber_count = std::size_t{};
    subscribers.dynamic_subscribers()->for_each_node_subscriber([&](const auto &subscriber) {
        ++subscriber_count;
        if (subscriber.graph == &graph) {
            CHECK(subscriber.node_index() == 3);
            CHECK(subscriber.active());
            CHECK(subscriber.controlled_activity());
        }
    });
    CHECK(subscriber_count == 2);

    subscribers.remove(graph, 0);
    CHECK(subscribers.has_dynamic_subscribers());
    CHECK_FALSE(subscribers.empty());
    subscribers.remove(other_graph, 0);
    CHECK(subscribers.has_dynamic_subscribers());
    CHECK(subscribers.empty());
    subscribers.release();
    CHECK_FALSE(subscribers.destination);
    CHECK(memory.allocations() == 0);
}

namespace {

struct sampled_condition_source {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(0);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const { output.set(1); }
};

struct invalidating_reference_target {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const { output.invalidate(); }
};

struct revalidating_reference_target {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const { output.set(20); }
};

struct reference_selector {
    In<TS<i64>> condition;
    In<REF<TS<i64>>, passive, optional> left;
    In<REF<TS<i64>>, passive, optional> right;
    Out<REF<TS<i64>>> output;

    void evaluate() const { *condition ? output.copy(right) : output.copy(left); }
};

struct dynamic_reference_value {
    In<TS<i64>, optional, dynamic_activity> input;
    In<TS<i64>> trigger;
    Out<TS<i64>> output;

    void evaluate() const {
        if (*trigger == 0) {
            input.make_passive();
        } else {
            input.make_active();
        }
        output.set(*input);
    }
};

struct dynamic_reference_unbinder {
    In<REF<TSL<TS<i64>, 1>>> collection;
    In<REF<TS<i64>>, dynamic_binding, optional> input;
    In<TS<i64>> trigger;
    Out<TS<bool>> output;

    void evaluate() const {
        if (*trigger == 0) {
            input.bind(collection[0]);
        }
        input.unbind();
        output.set(input.became_invalid());
    }
};

} // namespace

TEST_CASE("changing a reference samples its target",
          "[evaluation][reference][sampling][feature:reference][scalar:integer]"
          "[binding:value-to-reference][binding:reference-to-value][series:value]") {
    struct Observation {
        i64 value;
        EvaluationTime sample_time;
        EvaluationTime evaluation_time;

        bool operator==(const Observation &) const = default;
    };

    struct observe_sample {
        In<TS<i64>> input;
        Out<TS<Observation>> output;

        void evaluate(EvaluationContext *context) const {
            output.set(Observation{*input, input.last_updated(), context->evaluation_time()});
        }
    };

    const auto left = node<sampled_left_source>();

    const auto right = node<sampled_right_source>();

    const auto condition = node<sampled_condition_source>();

    const auto select = node<reference_selector>();

    const auto observe = node<observe_sample>();
    const auto graph = [&] { return observe(select(condition(), left(), right())); };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};

    const auto actual = hg::run_graph(graph, GraphRunOptions{.start_time = start_time});

    CHECK(actual.equals<Observation>({
        Observation{10, start_time, start_time},
        Observation{20, start_time + std::chrono::microseconds{1},
                    start_time + std::chrono::microseconds{1}},
    }));
}

TEST_CASE("a dereferenced reference reports the transition of the selected value",
          "[evaluation][reference][sampling][validity][feature:reference][series:value]"
          "[binding:reference-to-value][transition:update][transition:invalidation][transition:revalidation]") {
    auto observations = std::vector<ReferenceObservation>{};
    const auto select = node(
        [](In<TS<i64>> selection, In<REF<TS<i64>>, passive> first,
           In<REF<TS<i64>>, passive> second, In<REF<TS<i64>>, passive> third,
           Out<REF<TS<i64>>> output) {
            output.copy(*selection == 0 ? first : *selection == 1 ? second : third);
        });
    const auto observe = node([&](In<TS<i64>, optional> input) {
        observations.push_back({input.valid(), input.modified(), input.became_valid(), input.became_invalid(),
                                input.valid() ? *input : i64{}, input.last_updated()});
    });
    const auto graph = [&](wp<TS<i64>> first, wp<TS<i64>> second, wp<TS<i64>> third,
                           wp<TS<i64>> selection) {
        observe(select(selection, first, second, third));
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    hg::run_graph(graph, GraphRunOptions{.start_time = start_time},
                  hg::input<TS<i64>>({10, literal::INVALID, literal::SKIP, literal::SKIP, 12, literal::INVALID}),
                  hg::input<TS<i64>>({literal::INVALID, literal::SKIP, literal::SKIP, 20, literal::SKIP,
                                      literal::SKIP}),
                  hg::input<TS<i64>>({40, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP,
                                      literal::SKIP}),
                  hg::input<TS<i64>>({0, 2, 1, 2, 0, 1}));

    const auto time = [&](int cycle) { return start_time + std::chrono::microseconds{cycle - 1}; };
    const auto expected = std::vector<ReferenceObservation>{
        {true, true, true, false, 10, time(1)},
        {true, true, false, false, 40, time(2)},
        {false, true, false, true, 0, time(3)},
        {true, true, true, false, 40, time(4)},
        {true, true, false, false, 12, time(5)},
        {true, true, false, false, 20, time(6)},
    };
    REQUIRE(observations.size() == expected.size());
    for (auto index = std::size_t{}; index < expected.size(); ++index) {
        const auto actual_time = observations[index].last_updated.time_since_epoch().count();
        const auto expected_time = expected[index].last_updated.time_since_epoch().count();
        CAPTURE(index);
        CAPTURE(actual_time, expected_time);
        CHECK(observations[index].valid == expected[index].valid);
        CHECK(observations[index].modified == expected[index].modified);
        CHECK(observations[index].became_valid == expected[index].became_valid);
        CHECK(observations[index].became_invalid == expected[index].became_invalid);
        CHECK(observations[index].value == expected[index].value);
        CHECK(observations[index].last_updated == expected[index].last_updated);
    }
}

TEST_CASE("reference outputs retain independent cycle-start validity across rebinding",
          "[evaluation][reference][sampling][validity][feature:reference][series:value]"
          "[transition:invalidation][transition:revalidation]") {
    struct repeated_reference_route {
        In<TS<i64>> step;
        In<REF<TS<i64>>, passive, optional> initial;
        In<REF<TS<i64>>, passive, optional> invalid;
        In<REF<TS<i64>>, passive, optional> final;
        Out<REF<TS<i64>>> output;

        void evaluate() const {
            if (*step == 0) {
                output.copy(initial);
            } else if (*step == 1) {
                output.copy(invalid);
            } else {
                output.copy(final);
            }
        }
    };
    struct value_target {
        i64 value;
        Out<TS<i64>> output;

        void start() const { output.set(value); }
    };
    struct invalid_target_a {
        Out<TS<i64>> output;

        void evaluate() const {}
    };
    struct invalid_target_b {
        Out<TS<i64>> output;

        void evaluate() const {}
    };

    auto previously_valid = std::vector<ReferenceObservation>{};
    auto previously_invalid = std::vector<ReferenceObservation>{};
    const auto route = node<repeated_reference_route>();
    const auto valid_source = node<value_target>();
    const auto empty_source_a = node<invalid_target_a>();
    const auto empty_source_b = node<invalid_target_b>();
    const auto observe = node([&](In<TS<i64>, optional> was_valid, In<TS<i64>, optional> was_invalid) {
        const auto observation = [](const auto &input) {
            return ReferenceObservation{input.valid(), input.modified(), input.became_valid(), input.became_invalid(),
                                        input.valid() ? *input : i64{}, input.last_updated()};
        };
        previously_valid.push_back(observation(was_valid));
        previously_invalid.push_back(observation(was_invalid));
    });
    const auto graph = [&](wp<TS<i64>> step) {
        const auto valid = valid_source(10);
        const auto invalid_a = empty_source_a();
        const auto invalid_b = empty_source_b();
        const auto final = valid_source(30);
        observe(route(step, valid, invalid_b, final), route(step, invalid_a, invalid_b, final));
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    hg::run_graph(graph, GraphRunOptions{.start_time = start_time}, std::array{i64{0}, i64{1}, i64{2}});

    REQUIRE(previously_valid.size() == 3);
    REQUIRE(previously_invalid.size() == 3);
    CHECK(previously_valid[0].valid);
    CHECK(previously_valid[0].became_valid);
    CHECK_FALSE(previously_invalid[0].valid);
    CHECK_FALSE(previously_invalid[0].became_valid);
    CHECK_FALSE(previously_valid[1].valid);
    CHECK(previously_valid[1].became_invalid);
    CHECK_FALSE(previously_invalid[1].valid);
    CHECK_FALSE(previously_invalid[1].became_valid);
    CHECK_FALSE(previously_invalid[1].became_invalid);
    CHECK(previously_valid[1].modified);
    CHECK(previously_invalid[1].modified);
    CHECK(previously_valid[1].last_updated == start_time + std::chrono::microseconds{1});
    CHECK(previously_invalid[1].last_updated == start_time + std::chrono::microseconds{1});
    CHECK(previously_valid[2].valid);
    CHECK(previously_valid[2].became_valid);
    CHECK(previously_invalid[2].valid);
    CHECK(previously_invalid[2].became_valid);
    CHECK(previously_valid[2].value == 30);
    CHECK(previously_invalid[2].value == 30);
}

TEST_CASE("a newly added reference dictionary item observes the binding time",
          "[evaluation][reference][sampling][tsd][feature:reference][series:tsd][series:value]"
          "[binding:reference-to-value][transition:addition][transition:update]") {
    auto observations = std::vector<ReferenceObservation>{};
    auto source_times = std::vector<EvaluationTime>{};
    auto previous_key = i64{};
    const auto route = node([&](In<TS<i64>> key, In<REF<TS<i64>>, passive> value,
                                Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*key == previous_key) {
            return;
        }
        if (previous_key != 0) {
            output.erase(previous_key);
        }
        output[*key].copy(value);
        previous_key = *key;
    });
    const auto observe = node([&](In<TSD<i64, TS<i64>>> input, In<TS<i64>, passive> source) {
        if (!input.contains(2)) {
            return;
        }
        const auto item = input[2];
        observations.push_back({item.valid(), item.modified(), item.became_valid(), item.became_invalid(),
                                item.valid() ? *item : i64{}, item.last_updated()});
        source_times.push_back(source.last_updated());
    });
    const auto graph = [&](wp<TS<i64>> value, wp<TS<i64>> key) {
        observe(route(key, value), value);
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    hg::run_graph(graph, GraphRunOptions{.start_time = start_time},
                  hg::input<TS<i64>>({10, 11, literal::SKIP}), hg::input<TS<i64>>({1, 1, 2}));

    REQUIRE(observations.size() == 1);
    CHECK(observations[0].valid);
    CHECK(observations[0].modified);
    CHECK(observations[0].became_valid);
    CHECK_FALSE(observations[0].became_invalid);
    CHECK(observations[0].value == 11);
    CHECK(observations[0].last_updated == start_time + std::chrono::microseconds{2});
    CHECK(source_times[0] == start_time + std::chrono::microseconds{1});
}

TEST_CASE("a graph-first dictionary of references propagates target invalidation and revalidation",
          "[evaluation][reference][tsd][validity][series:tsd][series:value][transition:addition]"
          "[transition:invalidation][transition:revalidation][binding:reference-to-value][feature:reference]") {
    struct store_reference {
        In<REF<TS<i64>>> input;
        Out<TSD<i64, REF<TS<i64>>>> output;

        void start() const { output[1].copy(input); }
    };

    auto observations = std::vector<ReferenceObservation>{};
    const auto target = node<invalidating_then_revalidating_reference_target>();
    const auto store = node<store_reference>();
    const auto observe = node([&](In<TSD<i64, TS<i64>>, optional> input) {
        const auto item = input[1];
        observations.push_back({item.valid(), item.modified(), item.became_valid(), item.became_invalid(),
                                item.valid() ? *item : i64{}, item.last_updated()});
    });
    const auto graph = [&] { observe(store(target())); };
    const auto start_time = MIN_DT + std::chrono::microseconds{1};

    hg::run_graph(graph, GraphRunOptions{.start_time = start_time});

    REQUIRE(observations.size() == 3);
    CHECK(observations[0] == ReferenceObservation{true, true, true, false, 10, start_time});
    CHECK(observations[1] == ReferenceObservation{false, true, false, true, 0,
                                                  start_time + std::chrono::microseconds{1}});
    CHECK(observations[2] == ReferenceObservation{true, true, true, false, 20,
                                                  start_time + std::chrono::microseconds{2}});
}

TEST_CASE("a passive dictionary of references reads the latest target state on a later trigger",
          "[evaluation][reference][tsd][validity][activity:passive][series:tsd][series:value]"
          "[transition:invalidation][transition:revalidation][binding:reference-to-value][feature:reference]") {
    struct store_reference {
        In<REF<TS<i64>>> input;
        Out<TSD<i64, REF<TS<i64>>>> output;

        void start() const { output[1].copy(input); }
    };

    auto observations = std::vector<ReferenceObservation>{};
    const auto target = node<delayed_revalidating_reference_target>();
    const auto store = node<store_reference>();
    const auto observe = node([&](In<TSD<i64, TS<i64>>, passive, optional> input, In<TS<i64>> trigger) {
        const auto item = input[1];
        observations.push_back({item.valid(), item.modified(), item.became_valid(), item.became_invalid(),
                                item.valid() ? *item : i64{}, item.last_updated()});
    });
    const auto graph = [&](wp<TS<i64>> trigger) { observe(store(target()), trigger); };
    const auto start_time = MIN_DT + std::chrono::microseconds{1};

    hg::run_graph(graph, GraphRunOptions{.start_time = start_time},
                  hg::input<TS<i64>>({1, literal::SKIP, 2, literal::SKIP, 3}));

    REQUIRE(observations.size() == 3);
    CHECK(observations[0].valid);
    CHECK(observations[0].modified);
    CHECK(observations[0].became_valid);
    CHECK(observations[0].value == 10);
    CHECK(observations[1].valid == false);
    CHECK_FALSE(observations[1].modified);
    CHECK_FALSE(observations[1].became_invalid);
    CHECK(observations[1].last_updated == start_time + std::chrono::microseconds{1});
    CHECK(observations[2].valid);
    CHECK_FALSE(observations[2].modified);
    CHECK(observations[2].value == 20);
    CHECK_FALSE(observations[2].became_valid);
    CHECK(observations[2].last_updated == start_time + std::chrono::microseconds{3});
}

TEST_CASE("a reference dictionary item replacement, removal, and re-addition keep item history current",
          "[evaluation][reference][tsd][validity][series:tsd][series:value]"
          "[transition:update][transition:removal][transition:revalidation][feature:reference]") {
    struct route_reference {
        In<TS<i64>> action;
        In<REF<TS<i64>>, passive> first;
        In<REF<TS<i64>>, passive> second;
        Out<TSD<i64, REF<TS<i64>>>> output;

        void start() const { output[1].copy(first); }

        void evaluate() const {
            if (*action == 1) {
                output[1].copy(second);
            } else if (*action == 2) {
                output.erase(1);
            } else if (*action == 3) {
                output[1].copy(first);
            }
        }
    };
    struct DictionaryObservation {
        bool contains;
        ReferenceObservation item;
    };

    auto observations = std::vector<DictionaryObservation>{};
    const auto first_source = node([](Out<TS<i64>> output) { output.set(10); });
    const auto second_source = node([](Out<TS<i64>> output) { output.set(20); });
    const auto route = node<route_reference>();
    const auto observe = node([&](In<TSD<i64, TS<i64>>, optional> input) {
        if (input.contains(1)) {
            const auto item = input[1];
            observations.push_back({true, {item.valid(), item.modified(), item.became_valid(), item.became_invalid(),
                                           item.valid() ? *item : i64{}, item.last_updated()}});
            return;
        }

        const auto key = i64{1};
        const auto id = input.find_removed_id(Scalar<i64>::from(key));
        REQUIRE(id != util::occupancy_index::npos);
        const auto item = input.item_at(id);
        observations.push_back({false, {item.valid(), item.modified(), item.became_valid(), item.became_invalid(),
                                        item.valid() ? *item : i64{}, item.last_updated()}});
    });
    const auto graph = [&](wp<TS<i64>> action) {
        observe(route(action, first_source(), second_source()));
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    hg::run_graph(graph, GraphRunOptions{.start_time = start_time}, std::array{i64{0}, i64{1}, i64{2}, i64{3}});

    REQUIRE(observations.size() == 4);
    CHECK(observations[0].contains);
    CHECK(observations[0].item == ReferenceObservation{true, true, true, false, 10, start_time});
    CHECK(observations[1].contains);
    CHECK(observations[1].item == ReferenceObservation{true, true, false, false, 20,
                                                       start_time + std::chrono::microseconds{1}});
    CHECK_FALSE(observations[2].contains);
    CHECK(observations[2].item == ReferenceObservation{false, true, false, true, 0,
                                                       start_time + std::chrono::microseconds{2}});
    CHECK(observations[3].contains);
    CHECK(observations[3].item == ReferenceObservation{true, true, true, false, 10,
                                                       start_time + std::chrono::microseconds{3}});
}

TEST_CASE("an adapted reference to a list of references observes the target item state",
          "[evaluation][reference][sampling][tsl][validity][feature:reference]"
          "[series:fixed-tsl][binding:reference-to-value][transition:revalidation]") {
    auto raw_list_states = std::vector<std::pair<bool, bool>>{};
    auto dereferenced_list_states = std::vector<std::pair<bool, bool>>{};
    auto item_observations = std::vector<ReferenceObservation>{};
    const auto invalid_source = node([](Out<TS<i64>>) {});
    const auto valid_source = node<sampled_right_source>();
    const auto make_list = node([](In<REF<TS<i64>>> item, Out<TSL<REF<TS<i64>>, 1>> output) {
        output[0].copy(item);
    });
    const auto select = node(
        [](In<TS<i64>> index, In<REF<TSL<REF<TS<i64>>, 1>>, passive> invalid,
           In<REF<TSL<REF<TS<i64>>, 1>>, passive> valid, Out<REF<TSL<REF<TS<i64>>, 1>>> output) {
            output.copy(*index == 0 ? invalid : valid);
        });
    const auto observe_raw = node([&](In<TSL<REF<TS<i64>>, 1>> input) {
        raw_list_states.emplace_back(input.valid(), input.became_valid());
    });
    const auto observe_item = node([&](In<TSL<TS<i64>, 1>, optional> input) {
        dereferenced_list_states.emplace_back(input.valid(), input.became_valid());
        const auto item = input[0];
        item_observations.push_back({item.valid(), item.modified(), item.became_valid(), item.became_invalid(),
                                     item.valid() ? *item : i64{}, item.last_updated()});
    });
    const auto graph = [&](wp<TS<i64>> index) {
        const auto invalid_list = make_list(invalid_source());
        const auto valid_list = make_list(valid_source());
        const auto selected = select(index, invalid_list, valid_list);
        observe_raw(selected);
        observe_item(selected);
    };

    hg::run_graph(graph, std::array{i64{0}, i64{1}});

    REQUIRE_FALSE(raw_list_states.empty());
    REQUIRE(raw_list_states.size() == 2);
    CHECK(raw_list_states[0] == std::pair{true, true});
    CHECK(raw_list_states[1] == std::pair{true, false});
    REQUIRE(dereferenced_list_states.size() == 2);
    CHECK(dereferenced_list_states[0] == std::pair{false, false});
    CHECK(dereferenced_list_states[1] == std::pair{true, true});
    REQUIRE(item_observations.size() == 2);
    CHECK_FALSE(item_observations[0].valid);
    CHECK_FALSE(item_observations[0].became_valid);
    CHECK(item_observations[1].valid);
    CHECK(item_observations[1].became_valid);
    CHECK_FALSE(item_observations[1].became_invalid);
    CHECK(item_observations[1].value == 20);
}

TEST_CASE("a reference input switches from direct to adapted and back to direct storage",
          "[evaluation][reference][sampling][tsl][validity][feature:reference]"
          "[series:fixed-tsl][transition:invalidation][transition:revalidation]") {
    struct Observation {
        bool valid;
        bool modified;
        bool became_valid;
        bool became_invalid;
        i64 value;
        EvaluationTime last_updated;
        const TimeSeriesRuntimeType *runtime_type;
        EvaluationTime first_source_time;
        EvaluationTime final_source_time;

        bool operator==(const Observation &) const = default;
    };

    auto observations = std::vector<Observation>{};
    auto child_observations = std::vector<ReferenceObservation>{};
    auto reference_item_observations = std::vector<ReferenceObservation>{};
    const auto first_source = node<sampled_left_source>();
    const auto invalid_source = node([](Out<TS<i64>>) {});
    const auto final_source = node([](Out<TS<i64>> output) { output.set(30); });
    const auto make_reference_list = node([](In<REF<TS<i64>>> item,
                                             Out<TSL<REF<TS<i64>>, 1>> output) {
        output[0].copy(item);
    });
    const auto select = node(
        [](In<TS<i64>> selection, In<REF<TSL<TS<i64>, 1>>, passive, optional> first,
           In<REF<TSL<REF<TS<i64>>, 1>>, passive, optional> adapted,
           In<REF<TSL<TS<i64>, 1>>, passive, optional> final,
           Out<REF<TSL<TS<i64>, 1>>> output) {
            if (*selection == 0) {
                output.copy(first);
            } else if (*selection == 1) {
                output.copy(adapted);
            } else {
                output.copy(final);
            }
        });
    const auto observe = node([&](In<TSL<TS<i64>, 1>, optional> input,
                                  In<TS<i64>, passive, optional> first_source,
                                  In<TS<i64>, passive, optional> final_source) {
        const auto item = input[0];
        observations.push_back({input.valid(), input.modified(), input.became_valid(), input.became_invalid(),
                                item.valid() ? *item : i64{}, input.last_updated(), &input.runtime_type(),
                                first_source.last_updated(), final_source.last_updated()});
        child_observations.push_back({item.valid(), item.modified(), item.became_valid(), item.became_invalid(),
                                      item.valid() ? *item : i64{}, item.last_updated()});
    });
    const auto observe_reference_item = node([&](In<TSL<REF<TS<i64>>, 1>, optional> input) {
        const auto item = input[0];
        reference_item_observations.push_back({item.valid(), item.modified(), item.became_valid(),
                                               item.became_invalid(), 0, item.last_updated()});
    });
    const auto graph = [&](wp<TS<i64>> selection) {
        const auto first = first_source();
        const auto first_list = tsl(first);
        const auto adapted_list = make_reference_list(invalid_source());
        const auto final = final_source();
        const auto final_list = tsl(final);
        const auto selected = select(selection, first_list, adapted_list, final_list);
        observe(selected, first, final);
        observe_reference_item(selected);
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    hg::run_graph(graph, GraphRunOptions{.start_time = start_time}, std::array{i64{0}, i64{1}, i64{2}});

    REQUIRE(observations.size() == 3);
    CHECK(observations[0].valid);
    CHECK(observations[0].became_valid);
    CHECK(observations[0].value == 10);
    CHECK(observations[1].became_invalid);
    CHECK_FALSE(observations[1].valid);
    CHECK(observations[2].became_valid);
    CHECK(observations[2].valid);
    CHECK(observations[2].value == 30);
    REQUIRE(child_observations.size() == 3);
    CHECK(child_observations[0].valid);
    CHECK(child_observations[0].value == 10);
    CHECK(child_observations[1].became_invalid);
    CHECK_FALSE(child_observations[1].valid);
    CHECK(child_observations[2].became_valid);
    CHECK(child_observations[2].valid);
    CHECK(child_observations[2].value == 30);
    REQUIRE(reference_item_observations.size() == 3);
    const auto expected_reference_item_time = [&](std::size_t index) {
        return start_time + std::chrono::microseconds{index};
    };
    CHECK(reference_item_observations[0].valid);
    CHECK(reference_item_observations[0].modified);
    CHECK(reference_item_observations[0].became_valid);
    CHECK(reference_item_observations[0].last_updated == expected_reference_item_time(0));
    CHECK(reference_item_observations[1].valid);
    CHECK(reference_item_observations[1].modified);
    CHECK_FALSE(reference_item_observations[1].became_valid);
    CHECK_FALSE(reference_item_observations[1].became_invalid);
    CHECK(reference_item_observations[1].last_updated == expected_reference_item_time(1));
    CHECK(reference_item_observations[2].valid);
    CHECK(reference_item_observations[2].modified);
    CHECK_FALSE(reference_item_observations[2].became_valid);
    CHECK_FALSE(reference_item_observations[2].became_invalid);
    CHECK(reference_item_observations[2].last_updated == expected_reference_item_time(2));
    CHECK(observations[0].runtime_type == observations[1].runtime_type);
    CHECK(observations[1].runtime_type == observations[2].runtime_type);
    CHECK(&observations[1].runtime_type->type() == &TSL<TS<i64>, 1>::type());
    for (auto index = std::size_t{}; index < observations.size(); ++index) {
        const auto expected_time = start_time + std::chrono::microseconds{index};
        const auto observed_time = observations[index].last_updated.time_since_epoch().count();
        const auto expected_time_count = expected_time.time_since_epoch().count();
        CAPTURE(index, observed_time, expected_time_count);
        CHECK(observations[index].modified);
        CHECK(observations[index].last_updated == expected_time);
        CHECK(observations[index].first_source_time == start_time);
        CHECK(observations[index].final_source_time == start_time);
    }
}

TEST_CASE("a passive dereferenced input observes its current target",
          "[evaluation][reference][activity][feature:reference][series:value][scalar:integer]"
          "[binding:value-to-reference][binding:reference-to-value][activity:passive]") {
    const auto left = node<sampled_left_source>();

    const auto right = node<sampled_right_source>();

    const auto select = node<reference_selector>();

    auto observations = std::vector<ReferenceObservation>{};
    const auto value = node([&](In<TS<i64>, passive, optional> input, In<TS<i64>> trigger,
                                Out<TS<i64>> output) {
        (void)trigger;
        observations.push_back({input.valid(), input.modified(), input.became_valid(), input.became_invalid(),
                                input.valid() ? *input : i64{}, input.last_updated()});
        output.set(*input);
    });
    const auto graph = [&](wp<TS<i64>> selection, wp<TS<i64>> trigger) {
        return value(select(selection, left(), right()), trigger);
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    const auto actual = hg::run_graph(graph, GraphRunOptions{.start_time = start_time},
                                      hg::input<TS<i64>>({0, 1, literal::SKIP}),
                                      hg::input<TS<i64>>({0, 1, 2}));

    CHECK(actual.equals({10, 20, 20}));
    REQUIRE(observations.size() == 3);
    CHECK(observations[0].valid);
    CHECK(observations[0].became_valid);
    CHECK(observations[0].value == 10);
    CHECK(observations[1].valid);
    CHECK_FALSE(observations[1].became_valid);
    CHECK_FALSE(observations[1].became_invalid);
    CHECK(observations[1].value == 20);
    CHECK_FALSE(observations[2].modified);
    CHECK_FALSE(observations[2].became_valid);
    CHECK_FALSE(observations[2].became_invalid);
    CHECK(observations[2].value == 20);
    CHECK(observations[2].last_updated == observations[1].last_updated);
}

TEST_CASE("a dynamic dereferenced input rebinds while passive",
          "[feature:input-activity][feature:reference][series:value][binding:reference-to-value]"
          "[definition:aggregate][activity:passive][transition:update]") {
    const auto left = node<sampled_left_source>();

    const auto right = node<sampled_right_source>();

    const auto condition = node<sampled_condition_source>();

    const auto select = node<reference_selector>();

    const auto value = node<dynamic_reference_value>();
    const auto graph = [&] {
        const auto trigger = condition();
        return value(select(trigger, left(), right()), trigger);
    };

    CHECK(hg::run_graph(graph).equals({10, 20}));
}

TEST_CASE("dynamic reference input unbinding reports one invalidation cycle",
          "[evaluation][reference][validity][feature:reference][transition:invalidation]"
          "[binding:reference-to-value][series:value][series:reference][guarantee:ordinary]") {
    const auto unbind = node<dynamic_reference_unbinder>();

    const auto graph = [&](wp<TSL<TS<i64>, 1>> collection,
                           wp<TS<i64>> trigger) {
        return unbind(collection, trigger);
    };

    CHECK(hg::run_graph(graph, ticks({{{0, 10}}, {{0, 20}}}), ticks({0, 1})).equals({true, false}));
}

namespace {

struct invalid_reference_target {
    Out<TS<i64>> output;
    void evaluate() const {}
};

struct required_reference_forward {
    In<TS<i64>> input;
    Out<TS<i64>> output;

    void evaluate() const { output.set(*input); }
};

} // namespace

TEST_CASE("changing a reference to an invalid target invalidates required consumers",
          "[evaluation][reference][validity][feature:reference][validity:required]"
          "[transition:invalidation][scalar:integer][binding:value-to-reference]"
          "[binding:reference-to-value][series:value]") {
    const auto left = node<sampled_left_source>();

    const auto right = node<invalid_reference_target>();

    const auto condition = node<sampled_condition_source>();

    const auto select = node<reference_selector>();

    const auto forward = node<required_reference_forward>();
    const auto graph = [&] { return forward(select(condition(), left(), right())); };

    const auto actual = hg::run_graph(graph);

    CHECK(actual.equals({10, std::nullopt}));
}

namespace {

struct list_reference_pass {
    In<REF<TSL<TS<i64>, 2>>> input;
    Out<REF<TSL<TS<i64>, 2>>> output;

    void evaluate() const { output.copy(input); }
};

struct referenced_list_value {
    In<TSL<TS<i64>, 2>> input;
    Out<TS<i64>> output;

    void evaluate() const { output.set(*input[0]); }
};

struct generic_list_reference_pass {
    In<REF<TSL<TS<SCALAR>, 2>>> input;
    Out<REF<TSL<TS<SCALAR>, 2>>> output;

    void evaluate() const { output.copy(input); }
};

struct generic_referenced_list_value {
    In<TSL<TS<SCALAR>, 2>> input;
    Out<TS<i64>> output;

    void evaluate() const { output.set(*scalar_cast<i64>(input[0].value_view())); }
};

struct reference_list {
    In<REF<TS<i64>>> input;
    Out<TSL<REF<TS<i64>>, 1>> output;

    void evaluate() const { output[0].copy(input); }
};

struct repeated_value_target {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const { output.set(20); }
};

struct delayed_reference_target {
    static constexpr bool uses_timed_scheduling = true;

    State<int> step;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 3) {
            output.set(20);
            return;
        }

        ++*step;
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }
};

struct revalidating_reference_list {
    static constexpr bool uses_timed_scheduling = true;

    In<REF<TS<i64>>, passive, optional> first;
    In<REF<TS<i64>>, passive, optional> second;
    State<int> step;
    Out<TSL<REF<TS<i64>>, 2>> output;

    void start(EvaluationContext *context) const {
        output[0].copy(first);
        output[1].copy(second);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output.invalidate();
        } else if (*step == 1) {
            output[1].copy(second);
        } else {
            output[0].copy(first);
        }

        ++*step;
        if (*step < 3) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        }
    }
};

struct stable_set_target {
    Out<TSS<i64>> output;

    void start() const {
        output.insert(1);
        output.insert(2);
    }

    void evaluate() const {}
};

struct delayed_invalidating_set_target {
    static constexpr bool uses_timed_scheduling = true;

    State<int> step;
    Out<TSS<i64>> output;

    void start(EvaluationContext *context) const {
        output.insert(1);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output.invalidate();
            ++*step;
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
            return;
        }

        output.insert(1);
    }
};

struct revalidating_set_reference_list {
    static constexpr bool uses_timed_scheduling = true;

    In<REF<TSS<i64>>, passive, optional> first;
    In<REF<TSS<i64>>, passive, optional> second;
    State<int> step;
    Out<TSL<REF<TSS<i64>>, 2>> output;

    void start(EvaluationContext *context) const {
        output[0].copy(first);
        output[1].copy(second);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output.invalidate();
        } else if (*step == 1) {
            output[1].copy(second);
        } else {
            output[0].copy(first);
        }

        ++*step;
        if (*step < 3) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        }
    }
};

struct native_reference_bundle_source {
    In<TS<i64>> value;
    In<REF<TS<i64>>> selected;
    Out<TSB<NativeReferenceBundle>> output;

    void evaluate() const {
        output->value.copy(value);
        output->selected.copy(selected);
    }
};

struct reference_list_copy {
    In<TS<i64>> trigger;
    In<REF<TS<i64>>> input;
    Out<TSL<REF<TS<i64>>, 1>> output;

    void evaluate() const {
        (void)trigger;
        output[0].copy(input);
    }
};

struct reference_list_observer {
    In<TSL<REF<TS<i64>>, 1>> input;

    void evaluate() const { ++evaluation_count; }

    inline static int evaluation_count{};
};

} // namespace

TEST_CASE("a native bundle adapts direct and referenced fields through its reference-free schema",
          "[evaluation][reference][tsb][feature:reference][series:tsb][transition:update]"
          "[transition:invalidation][transition:revalidation][representation:native]"
          "[binding:value-to-reference][binding:reference-to-value]") {
    const auto target = node<changing_reference_target>();
    const auto make_bundle = node<native_reference_bundle_source>();
    auto evaluations = 0;
    const auto observe = node([&](In<TS_T> series, Out<TS<i64>> output) {
        ++evaluations;
        const auto input = series.as<TSB<SCHEMA>>();
        const auto value = input[0].as<TS<i64>>();
        const auto selected = input[1].as<TS<i64>>();
        if (!selected.valid()) {
            output.invalidate();
            return;
        }
        output.set(*value * 100 + *selected);
    });
    const auto graph = [&](wp<TS<i64>> value) {
        const auto bundle = make_bundle(value, target());
        return observe(bundle.as<REF<TSB<SCHEMA>>>());
    };

    CHECK(hg::run_graph(graph, {1, 2, 3, 4}).equals({110, 220, std::nullopt, 430}));
    CHECK(evaluations == 4);
}

TEST_CASE("a reference to a bundle keeps the validity of each sampled field",
          "[evaluation][reference][sampling][tsb][validity][feature:reference]"
          "[series:tsb][transition:revalidation][binding:reference-to-value]") {
    struct bundle_reference_selector {
        In<TS<i64>> index;
        In<REF<TSB<SCHEMA>>, passive, optional> first;
        In<REF<TSB<SCHEMA>>, passive, optional> second;
        Out<REF<TSB<SCHEMA>>> output;

        void evaluate() const { output.copy(*index == 0 ? first : second); }
    };
    struct value_target {
        i64 value;
        Out<TS<i64>> output;

        void start() const { output.set(value); }
    };
    struct invalid_target {
        Out<TS<i64>> output;

        void evaluate() const {}
    };

    auto selected_states = std::vector<ReferenceObservation>{};
    auto value_states = std::vector<bool>{};
    const auto make_bundle = node<native_reference_bundle_source>();
    const auto select = node<bundle_reference_selector>();
    const auto value_source = node<value_target>();
    const auto invalid_source = node<invalid_target>();
    const auto observe = node([&](In<TS_T> series, Out<TS<i64>> output) {
        const auto input = series.as<TSB<SCHEMA>>();
        const auto value = input[0].as<TS<i64>>();
        const auto selected = input[1].as<TS<i64>>();
        value_states.push_back(value.valid());
        selected_states.push_back({selected.valid(), selected.modified(), selected.became_valid(),
                                   selected.became_invalid(), selected.valid() ? *selected : i64{},
                                   selected.last_updated()});
        output.set(*value);
    });
    const auto graph = [&](wp<TS<i64>> index) {
        const auto invalid = invalid_source();
        const auto valid = value_source(20);
        const auto first_value = value_source(100);
        const auto second_value = value_source(200);
        const auto first = make_bundle(first_value, invalid).as<REF<TSB<SCHEMA>>>();
        const auto second = make_bundle(second_value, valid).as<REF<TSB<SCHEMA>>>();
        return observe(select(index, first, second));
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    CHECK(hg::run_graph(graph, GraphRunOptions{.start_time = start_time}, std::array{i64{0}, i64{1}})
              .equals({100, 200}));
    const auto expected = std::vector<ReferenceObservation>{
        {false, true, false, false, 0, start_time},
        {true, true, true, false, 20, start_time + std::chrono::microseconds{1}},
    };
    REQUIRE(selected_states.size() == expected.size());
    for (auto index = std::size_t{}; index < expected.size(); ++index) {
        const auto actual_time = selected_states[index].last_updated.time_since_epoch().count();
        const auto expected_time = expected[index].last_updated.time_since_epoch().count();
        CAPTURE(index, actual_time, expected_time);
        CHECK(selected_states[index].valid == expected[index].valid);
        CHECK(selected_states[index].modified == expected[index].modified);
        CHECK(selected_states[index].became_valid == expected[index].became_valid);
        CHECK(selected_states[index].became_invalid == expected[index].became_invalid);
        CHECK(selected_states[index].value == expected[index].value);
        CHECK(selected_states[index].last_updated == expected[index].last_updated);
    }
    CHECK(value_states == std::vector<bool>{true, true});
}

TEST_CASE("sampling invalid bundle references updates a nested fixed-list item",
          "[evaluation][reference][sampling][tsb][tsl][validity][feature:reference]"
          "[series:fixed-tsl][transition:update][binding:reference-to-value]") {
    struct bundle_reference_selector {
        In<TS<i64>> index;
        In<REF<TSB<NestedReferenceBundle>>, passive, optional> first;
        In<REF<TSB<NestedReferenceBundle>>, passive, optional> second;
        Out<REF<TSB<NestedReferenceBundle>>> output;

        void evaluate() const { output.copy(*index == 0 ? first : second); }
    };

    auto observations = std::vector<ReferenceObservation>{};
    const auto first_source = node([](Out<TSB<NestedReferenceBundle>>) {});
    const auto second_source = node([](Out<TSB<NestedReferenceBundle>>) {});
    const auto select = node<bundle_reference_selector>();
    const auto observe = node([&](In<TSB<NestedReferenceBundle>, optional> input) {
        const auto item = input->values[0];
        observations.push_back({item.valid(), item.modified(), item.became_valid(), item.became_invalid(), 0,
                                item.last_updated()});
    });
    const auto graph = [&](wp<TS<i64>> index) {
        const auto first = first_source().as<REF<TSB<NestedReferenceBundle>>>();
        const auto second = second_source().as<REF<TSB<NestedReferenceBundle>>>();
        observe(select(index, first, second));
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    hg::run_graph(graph, GraphRunOptions{.start_time = start_time}, std::array{i64{0}, i64{1}});

    REQUIRE(observations.size() == 2);
    for (auto index = std::size_t{}; index < observations.size(); ++index) {
        const auto expected_time = start_time + std::chrono::microseconds{static_cast<i64>(index)};
        CAPTURE(index);
        CHECK_FALSE(observations[index].valid);
        CHECK(observations[index].modified);
        CHECK_FALSE(observations[index].became_valid);
        CHECK_FALSE(observations[index].became_invalid);
        CHECK(observations[index].last_updated == expected_time);
    }
}

TEST_CASE("a revalidated fixed-list reference resubscribes to the same target",
          "[evaluation][reference][feature:reference][tsl][series:fixed-tsl]"
          "[transition:invalidation]"
          "[transition:revalidation][transition:update][binding:reference-to-value]"
          "[representation:native]") {
    const auto target = node<delayed_reference_target>();
    const auto other = node([](Out<TS<i64>> output) { output.set(99); });
    const auto change = node<revalidating_reference_list>();
    const auto observe = node([](In<TSL<TS<i64>, 2>, optional> input, Out<TS<i64>> output) {
        const auto first = input[0];
        output.set(input.valid() && first.valid() ? *first : -1);
    });
    const auto graph = [&] {
        const auto collection = change(target(), other());
        return observe(collection.as<REF<TSL<TS<i64>, 2>>>());
    };

    CHECK(hg::run_graph(graph).equals({10, -1, -1, 10, 20}));
}

TEST_CASE("a revalidated fixed-list reference samples an unchanged TSS target as a first update",
          "[evaluation][reference][tsl][series:fixed-tsl][series:tss][feature:sampling]"
          "[transition:invalidation][transition:revalidation][binding:reference-to-value]"
          "[representation:native]") {
    const auto target = node<stable_set_target>();
    const auto change = node<revalidating_set_reference_list>();
    const auto observe = node([](In<TSL<TSS<i64>, 2>, optional> input, Out<TS<i64>> output) {
        if (!input.valid() || !input[0].valid()) {
            output.set(-1);
            return;
        }
        const auto key = i64{1};
        output.set(input[0].was_added(Scalar<i64>::from(key)) ? 1 : 0);
    });
    const auto graph = [&] {
        const auto collection = change(target(), target());
        return observe(collection.as<REF<TSL<TSS<i64>, 2>>>());
    };

    CHECK(hg::run_graph(graph).equals({1, -1, -1, 1}));
}

TEST_CASE("a nested fixed-TSL reference propagates delayed TSS invalidation and revalidation",
          "[evaluation][reference][tsl][series:fixed-tsl][series:tss][feature:sampling]"
          "[transition:invalidation][transition:revalidation][binding:value-to-reference]"
          "[binding:reference-to-value][representation:native]") {
    const auto target = node<delayed_invalidating_set_target>();
    const auto make_inner = node([](In<REF<TSS<i64>>> child, Out<TSL<REF<TSS<i64>>, 1>> output) {
        output[0].copy(child);
    });
    const auto observe = node([](In<TSL<TSL<TSS<i64>, 1>, 1>, optional> input, Out<TS<bool>> output) {
        output.set(input.valid() && input[0].valid() && input[0][0].valid());
    });
    const auto graph = [&] {
        const auto inner = make_inner(target());
        const auto nested = tsl(inner).as<REF<TSL<TSL<REF<TSS<i64>>, 1>, 1>>>();
        return observe(nested);
    };

    CHECK(hg::run_graph(graph).equals({true, false, true}));
}

TEST_CASE("a dereferenced input subscribes directly to a fixed collection item",
          "[evaluation][reference][tsl][feature:reference][series:fixed-tsl][scalar:integer]"
          "[binding:value-to-reference][binding:reference-to-value]") {
    const auto pass = node<reference_pass>();

    const auto first = node(
        [](In<TSL<TS<i64>, 2>> input, Out<TS<i64>> output) { output.set(*input[0]); });

    const auto graph = [&](wp<TSL<TS<i64>, 2>> source) { return pass(first(source)); };
    reference_pass::evaluation_count = 0;

    const auto actual = hg::run_graph(graph, {{{0, 10}}, {{0, 20}}});

    CHECK(reference_pass::evaluation_count == 1);
    CHECK(actual.equals({10, 20}));
}

TEST_CASE("a fixed collection can pass through a reference",
          "[evaluation][reference][tsl][series:fixed-tsl][feature:reference][scalar:integer]"
          "[binding:value-to-reference][binding:reference-to-value]") {
    const auto pass = node<list_reference_pass>();

    const auto value = node<referenced_list_value>();

    const auto graph = [&](wp<TSL<TS<i64>, 2>> source) { return value(pass(source)); };

    const auto actual = hg::run_graph(graph, {{{0, 10}}, {{0, 20}}});

    CHECK(actual.equals({10, 20}));
}

TEST_CASE("a generic fixed collection input uses the referenced target runtime_type",
          "[evaluation][reference][tsl][series:fixed-tsl][feature:reference][declaration:generic]"
          "[scalar:integer][binding:value-to-reference][binding:reference-to-value]") {
    const auto pass = node<generic_list_reference_pass>();

    const auto value = node<generic_referenced_list_value>();

    const auto graph = [&](wp<TSL<TS<i64>, 2>> source) { return value(pass(source)); };

    const auto actual = hg::run_graph(graph, {{{0, 10}}, {{0, 20}}});

    CHECK(actual.equals({10, 20}));
}

namespace {

struct owned_pair_definition {
    In<TS<i64>> first;
    In<TS<i64>> second;
    Out<TSL<TS<i64>, 2>> output;

    void evaluate() const {
        output[0].set(*first);
        output[1].set(*second);
    }
};

struct pair_reference_selector_definition {
    In<TS<i64>> condition;
    In<REF<TSL<TS<i64>, 2>>, passive, optional> owned;
    In<REF<TSL<TS<i64>, 2>>, passive, optional> free;
    Out<REF<TSL<TS<i64>, 2>>> output;

    void evaluate() const { *condition == 0 ? output.copy(owned) : output.copy(free); }
};

struct nested_reference_list_selector {
    In<TS<i64>> condition;
    In<REF<TS<i64>>, passive, optional> left;
    In<REF<TS<i64>>, passive, optional> right;
    Out<TSL<TSL<REF<TS<i64>>, 1>, 1>> output;

    void evaluate() const { output[0][0].copy(*condition == 0 ? left : right); }
};

struct invalidating_nested_reference_list {
    static constexpr bool uses_timed_scheduling = true;

    In<REF<TS<i64>>, passive, optional> first;
    In<REF<TS<i64>>, passive, optional> second;
    State<int> step;
    Out<TSL<TSL<REF<TS<i64>>, 2>, 1>> output;

    void start(EvaluationContext *context) const {
        output[0][0].copy(first);
        output[0][1].copy(second);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output[0][0].invalidate();
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        } else {
            output[0][0].copy(first);
        }
        ++*step;
    }
};

struct reference_pair {
    In<REF<TS<i64>>> first;
    In<REF<TS<i64>>> second;
    Out<TSL<REF<TS<i64>>, 2>> output;

    void evaluate() const {
        output[0].copy(first);
        output[1].copy(second);
    }
};

} // namespace

TEST_CASE("a dereferenced list reference selects the current target runtime_type",
          "[evaluation][reference][tsl][free][feature:reference][series:fixed-tsl][representation:free]"
          "[scalar:integer][binding:value-to-reference][binding:reference-to-value]") {
    const auto owned_pair = node<owned_pair_definition>();

    const auto select = node<pair_reference_selector_definition>();

    auto runtime_types = std::vector<const TimeSeriesRuntimeType *>{};
    const auto sum = node([&](In<TSL<TS<i64>, 2>> input, Out<TS<i64>> output) {
        runtime_types.push_back(&input.runtime_type());
        output.set(*input[0] + *input[1]);
    });

    const auto graph = [&](wp<TS<i64>> condition, wp<TS<i64>> first_owned,
                           wp<TS<i64>> second_owned, wp<TS<i64>> first_free_item,
                           wp<TS<i64>> second_free_item) {
        const auto owned = owned_pair(first_owned, second_owned);
        const auto free = tsl(first_free_item, second_free_item);
        return sum(select(condition, owned, free));
    };
    const auto condition = std::vector{0, 1, 0};
    const auto first_owned = std::vector{1, 3, 5};
    const auto second_owned = std::vector{2, 4, 6};
    const auto first_free_item = std::vector{10, 20, 30};
    const auto second_free_item = std::vector{20, 40, 60};

    const auto result =
        hg::run_graph(graph, condition, first_owned, second_owned, first_free_item, second_free_item);

    CHECK(result.equals({3, 60, 11}));
    REQUIRE(runtime_types.size() == 3);
    CHECK(runtime_types[0] == runtime_types[1]);
    CHECK(runtime_types[1] == runtime_types[2]);
}

TEST_CASE("sampled set changes preserve keys from each source runtime layout",
          "[evaluation][reference][sampling][tss][feature:reference][scalar:integer]") {
    using Key = test_scalar_provider::value;
    using KeyStorage = test_scalar_provider::storage;
    using WideStorage = WideProviderKeyStorage;

    const auto &semantic_type = static_cast<const TimeSeriesSetType &>(TSS<Key>::type());
    const auto &previous_key_runtime = cpp_scalar_runtime_type<Key>();
    const auto &current_key_runtime = wide_provider_key_runtime();
    const auto &previous_runtime = static_cast<const details::TimeSeriesSetRuntimeType &>(
        details::time_series_set_runtime_type(semantic_type, previous_key_runtime));
    const auto &current_runtime = static_cast<const details::TimeSeriesSetRuntimeType &>(
        details::time_series_set_runtime_type(semantic_type, current_key_runtime));
    const auto previous_layout =
        util::runtime_item_layout{previous_key_runtime.size(), previous_key_runtime.alignment()};
    const auto current_layout =
        util::runtime_item_layout{current_key_runtime.size(), current_key_runtime.alignment()};

    auto memory = allocator{};
    auto previous_storage = details::time_series_set_storage{};
    auto current_storage = details::time_series_set_storage{};
    const auto previous_one = KeyStorage{1};
    const auto previous_two = KeyStorage{2};
    const auto current_two = WideStorage{.number = 2};
    const auto current_three = WideStorage{.number = 3};
    const auto insert_previous = [&](const KeyStorage &key) {
        const auto data = details::ScalarData{previous_key_runtime, &key};
        (void)previous_storage.insert(data, previous_key_runtime, previous_layout, memory,
                                      [](std::uint32_t) noexcept {}, [](std::uint32_t) noexcept {});
    };
    const auto insert_current = [&](const WideStorage &key) {
        const auto data = details::ScalarData{current_key_runtime, &key};
        (void)current_storage.insert(data, current_key_runtime, current_layout, memory,
                                     [](std::uint32_t) noexcept {}, [](std::uint32_t) noexcept {});
    };
    insert_previous(previous_one);
    insert_previous(previous_two);
    insert_current(current_two);
    insert_current(current_three);

    const auto previous_time = MIN_DT + std::chrono::microseconds{1};
    const auto current_time = previous_time + std::chrono::microseconds{1};
    auto sample_memory = allocator{};
    auto sample = details::SampledReferenceChange{};
    const auto cleanup = util::scope_exit{[&]() noexcept {
        if (sample) {
            sample.release();
        }
        previous_storage.release(previous_key_runtime, previous_layout, memory, [](std::uint32_t) noexcept {});
        current_storage.release(current_key_runtime, current_layout, memory, [](std::uint32_t) noexcept {});
    }};
    sample = details::SampledReferenceChange::create(
        cpp_time_series_runtime_type<TSS<Key>>(),
        {TimeSeriesState{previous_time}, &previous_storage, &previous_runtime},
        {TimeSeriesState{current_time}, &current_storage, &current_runtime}, current_time,
        sample_memory);
    REQUIRE(sample);
    const auto input = sample.input();
    const auto &sampled_runtime = static_cast<const details::TimeSeriesSetRuntimeType &>(input.runtime_type);
    CHECK(&sampled_runtime.key_runtime_type() == &previous_key_runtime);
    CHECK(&sampled_runtime.key_runtime_type() != &current_key_runtime);

    const auto removed_id = sampled_runtime.set_next_item_id(input.last_updated, input.value,
                                                              details::TimeSeriesSetRuntimeType::Range::removed, 0);
    REQUIRE(removed_id != util::occupancy_index::npos);
    const auto removed_key = sampled_runtime.set_key_data(input.value, removed_id);
    CHECK(&removed_key.runtime_type() == &previous_key_runtime);
    CHECK(details::scalar_data_value<Key>(removed_key).get() == 1);
    CHECK(sampled_runtime.set_next_item_id(input.last_updated, input.value,
                                           details::TimeSeriesSetRuntimeType::Range::removed, removed_id + 1) ==
          util::occupancy_index::npos);

    const auto added_id = sampled_runtime.set_next_item_id(input.last_updated, input.value,
                                                            details::TimeSeriesSetRuntimeType::Range::added, 0);
    REQUIRE(added_id != util::occupancy_index::npos);
    const auto added_key = sampled_runtime.set_key_data(input.value, added_id);
    CHECK(&added_key.runtime_type() == &current_key_runtime);
    CHECK(details::scalar_data_value<Key>(added_key).get() == 3);
    CHECK(sampled_runtime.set_next_item_id(input.last_updated, input.value,
                                           details::TimeSeriesSetRuntimeType::Range::added, added_id + 1) ==
          util::occupancy_index::npos);
}

TEST_CASE("invalid set targets do not create a reference sample",
          "[evaluation][reference][sampling][tss][feature:reference][transition:invalidation]") {
    auto memory = allocator{};
    auto storage = details::time_series_set_storage{};
    const auto &runtime_type = cpp_time_series_runtime_type<TSS<i64>>();
    const auto invalid = details::ResolvedTimeSeries{initial_time_series_state, &storage, &runtime_type};

    const auto sample = details::SampledReferenceChange::create(
        runtime_type, invalid, invalid, MIN_DT + std::chrono::microseconds{1}, memory);

    CHECK_FALSE(sample);
}

TEST_CASE("sampled set and dictionary descriptors stay stable through repeated sampling",
          "[evaluation][reference][sampling][tss][tsd][feature:reference]") {
    auto memory = allocator{};
    const auto verify_stable_descriptor = [&](const TimeSeriesRuntimeType &runtime_type, const void *storage) {
        const auto initial_time = MIN_DT + std::chrono::microseconds{1};
        const auto initial = details::ResolvedTimeSeries{TimeSeriesState{initial_time}, storage, &runtime_type};
        auto previous = initial;
        auto samples = std::vector<details::SampledReferenceChange>{};
        const auto release_samples = util::scope_exit{[&]() noexcept {
            for (const auto sample : std::views::reverse(samples)) {
                sample.release();
            }
        }};
        auto *descriptor = static_cast<const TimeSeriesRuntimeType *>(nullptr);

        for (auto index = 0; index < 16; ++index) {
            const auto evaluation_time = initial_time + std::chrono::microseconds{index + 1};
            const auto sample = details::SampledReferenceChange::create(runtime_type, previous, initial,
                                                                         evaluation_time, memory);
            if (!sample) {
                CHECK(sample);
                return;
            }
            samples.push_back(sample);
            const auto input = sample.input();
            if (descriptor == nullptr) {
                descriptor = &input.runtime_type;
            } else {
                CHECK(&input.runtime_type == descriptor);
            }
            previous = {input.last_updated, input.value, &input.runtime_type};
        }
        CHECK(samples.size() == 16);
    };

    auto set_storage = details::time_series_set_storage{};
    verify_stable_descriptor(cpp_time_series_runtime_type<TSS<i64>>(), &set_storage);

    auto dictionary_storage = details::time_series_dict_storage{};
    verify_stable_descriptor(cpp_time_series_runtime_type<TSD<i64, TS<i64>>>(), &dictionary_storage);
}

TEST_CASE("sparse TSL representation keys use the routed output runtime",
          "[evaluation][reference][tsl][feature:reference][representation:covariant]") {
    const auto &source_type = static_cast<const TimeSeriesListType &>(TSL<TS<i64>>::type());
    const auto &source_item = resolve_time_series_runtime_type(TS<i64>::type());
    const auto &source = details::sparse_time_series_list_runtime_type(source_type, source_item);
    const auto &reference_type = static_cast<const TimeSeriesReferenceType &>(REF<TS<i64>>::type());
    const auto &ordinary_reference = resolve_time_series_runtime_type(reference_type);
    const auto &routed_reference = details::routed_time_series_reference_runtime_type(reference_type);
    const auto &requested_type = static_cast<const TimeSeriesListType &>(TSL<REF<TS<i64>>>::type());
    const auto &requested_ordinary = details::sparse_time_series_list_runtime_type(requested_type,
                                                                                    ordinary_reference);
    const auto &requested_routed = details::sparse_time_series_list_runtime_type(requested_type, routed_reference);

    const auto &ordinary_representation =
        details::ReferenceProvider::representation_runtime_type(source, requested_ordinary);
    const auto &routed_representation =
        details::ReferenceProvider::representation_runtime_type(source, requested_routed);

    CHECK(&ordinary_representation == &routed_representation);
    CHECK(&static_cast<const details::SparseTimeSeriesListRuntimeType &>(ordinary_representation).item_runtime_type(0) ==
          &routed_reference);
}

TEST_CASE("sampled sparse TSL descriptors ignore source item layouts",
          "[evaluation][reference][sampling][tsl][feature:reference][representation:covariant]") {
    using Value = test_scalar_provider::value;

    const auto &type = static_cast<const TimeSeriesListType &>(TSL<TS<Value>>::type());
    const auto &canonical_item = resolve_time_series_runtime_type(TS<Value>::type());
    const auto &wide_item = time_series_value_runtime_type(TS<Value>::type(), wide_provider_key_runtime());
    CHECK(&wide_item != &canonical_item);
    const auto &canonical_list = details::sparse_time_series_list_runtime_type(type, canonical_item);
    const auto &wide_list = details::sparse_time_series_list_runtime_type(type, wide_item);
    const auto &reference_list_type = static_cast<const TimeSeriesListType &>(TSL<REF<TS<Value>>>::type());
    const auto &reference_item = resolve_time_series_runtime_type(REF<TS<Value>>::type());
    const auto &requested_ref_list = details::sparse_time_series_list_runtime_type(reference_list_type, reference_item);
    const auto &canonical_representation = details::ReferenceProvider::representation_runtime_type(
        canonical_list, requested_ref_list);
    const auto &wide_representation =
        details::ReferenceProvider::representation_runtime_type(wide_list, requested_ref_list);
    CHECK(&canonical_representation == &wide_representation);
    const auto canonical_layout = details::contained_time_series_layout(canonical_item);
    const auto canonical_offset = details::contained_time_series_value_offset(canonical_item);
    const auto wide_layout = details::contained_time_series_layout(wide_item);
    const auto wide_offset = details::contained_time_series_value_offset(wide_item);

    auto source_memory = allocator{};
    auto canonical_storage = details::sparse_time_series_list_storage{};
    auto wide_storage = details::sparse_time_series_list_storage{};
    const auto release_storage = util::scope_exit{[&]() noexcept {
        canonical_storage.release(canonical_item, canonical_layout, canonical_offset, source_memory);
        wide_storage.release(wide_item, wide_layout, wide_offset, source_memory);
    }};
    const auto first_time = MIN_DT + std::chrono::microseconds{1};
    const auto second_time = first_time + std::chrono::microseconds{1};
    const auto third_time = second_time + std::chrono::microseconds{1};
    const auto add_item = [&](auto &storage, const TimeSeriesRuntimeType &item_runtime_type,
                              const util::runtime_item_layout &layout, std::size_t value_offset,
                              EvaluationTime time) {
        storage.ensure_item(5, item_runtime_type, layout, value_offset, time, source_memory);
        storage.item_last_updated(5, layout).publish(time);
        storage.valid = true;
    };
    add_item(canonical_storage, canonical_item, canonical_layout, canonical_offset, first_time);
    add_item(wide_storage, wide_item, wide_layout, wide_offset, second_time);
    CHECK(&canonical_list.item(&canonical_storage, 5).runtime_type == &canonical_item);
    CHECK(&wide_list.item(&wide_storage, 5).runtime_type == &wide_item);

    auto sample_memory = allocator{};
    auto first_sample = details::SampledReferenceChange::create(
        cpp_time_series_runtime_type<TSL<TS<Value>>>(),
        {TimeSeriesState{first_time}, &canonical_storage, &canonical_list},
        {TimeSeriesState{second_time}, &wide_storage, &wide_list}, second_time, sample_memory);
    auto second_sample = details::SampledReferenceChange::create(
        cpp_time_series_runtime_type<TSL<TS<Value>>>(),
        {TimeSeriesState{second_time}, &wide_storage, &wide_list},
        {TimeSeriesState{third_time}, &canonical_storage, &canonical_list}, third_time, sample_memory);
    const auto release_samples = util::scope_exit{[&]() noexcept {
        if (first_sample) {
            first_sample.release();
        }
        if (second_sample) {
            second_sample.release();
        }
    }};

    REQUIRE(first_sample);
    REQUIRE(second_sample);
    CHECK(&first_sample.input().runtime_type == &second_sample.input().runtime_type);
    CHECK(&first_sample.input().runtime_type.item_runtime_type(5) == &canonical_item);
    CHECK(&second_sample.input().runtime_type.item_runtime_type(5) == &canonical_item);
}

TEST_CASE("a reference stored in a fixed collection item updates its consumer",
          "[evaluation][reference][tsl][series:fixed-tsl][feature:reference][transition:update]"
          "[scalar:integer][binding:value-to-reference][binding:reference-to-value]") {
    const auto source = node<changing_reference_target>();

    const auto list = node<reference_list>();

    const auto first = node([](In<TSL<REF<TS<i64>>, 1>> input,
                                   Out<REF<TS<i64>>> output) { output.copy(input[0]); });
    const auto graph = [&] { return first(list(source())); };

    const auto actual = hg::run_graph(graph);

    CHECK(actual.equals({10, 20, std::nullopt, 30}));
}

TEST_CASE("nested fixed collection adaptation propagates reference updates and validity",
          "[evaluation][reference][tsl][series:fixed-tsl][feature:reference][transition:update]"
          "[transition:invalidation][transition:revalidation][scalar:integer]"
          "[binding:value-to-reference][binding:reference-to-value][representation:free]") {
    const auto first = node<changing_reference_target>();
    const auto second = node<changing_reference_target>();
    const auto make_inner = node([](In<REF<TS<i64>>> first, In<REF<TS<i64>>> second,
                                    Out<TSL<REF<TS<i64>>, 2>> output) {
        output[0].copy(first);
        output[1].copy(second);
    });
    const auto sum = node([](In<TSL<TSL<TS<i64>, 2>, 1>> input, Out<TS<i64>> output) {
        if (!input[0].valid() || !input[0][0].valid() || !input[0][1].valid()) {
            output.invalidate();
            return;
        }
        output.set(*input[0][0] + *input[0][1]);
    });
    const auto graph = [&] {
        const auto inner = make_inner(first(), second());
        const auto outer = tsl(inner).as<REF<TSL<TSL<REF<TS<i64>>, 2>, 1>>>();
        return sum(outer);
    };

    CHECK(hg::run_graph(graph).equals({20, 40, std::nullopt, 60}));
}

TEST_CASE("nested fixed collection adaptation propagates a reference item retarget",
          "[evaluation][reference][tsl][series:fixed-tsl][feature:reference][transition:update]"
          "[binding:value-to-reference][binding:reference-to-value][representation:native]") {
    const auto left = node<sampled_left_source>();
    const auto right = node<sampled_right_source>();
    const auto condition = node<sampled_condition_source>();
    const auto select = node<nested_reference_list_selector>();
    auto observations = std::vector<ReferenceObservation>{};
    auto runtime_types = std::vector<std::pair<const TimeSeriesRuntimeType *, const TimeSeriesRuntimeType *>>{};
    auto evaluations = 0;
    const auto observe = node([&](In<TSL<TSL<TS<i64>, 1>, 1>> input, Out<TS<i64>> output) {
        ++evaluations;
        runtime_types.emplace_back(&input.runtime_type(), &input[0].runtime_type());
        const auto item = input[0][0];
        observations.push_back({item.valid(), item.modified(), item.became_valid(), item.became_invalid(),
                                item.valid() ? *item : i64{}, item.last_updated()});
        output.set(*item);
    });
    const auto graph = [&] {
        const auto collection = select(condition(), left(), right());
        const auto reference = collection.as<REF<TSL<TSL<REF<TS<i64>>, 1>, 1>>>();
        return observe(reference);
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    CHECK(hg::run_graph(graph, GraphRunOptions{.start_time = start_time}).equals({10, 20}));
    CHECK(evaluations == 2);
    REQUIRE(observations.size() == 2);
    CHECK(observations[0].valid);
    CHECK(observations[0].became_valid);
    CHECK(observations[0].value == 10);
    CHECK(observations[0].last_updated == start_time);
    CHECK(observations[1].valid);
    CHECK_FALSE(observations[1].became_valid);
    CHECK_FALSE(observations[1].became_invalid);
    CHECK(observations[1].modified);
    CHECK(observations[1].value == 20);
    CHECK(observations[1].last_updated == start_time + std::chrono::microseconds{1});
    REQUIRE(runtime_types.size() == 2);
    CHECK(runtime_types[0] == runtime_types[1]);
}

TEST_CASE("nested fixed collection adaptation propagates reference item validity",
          "[evaluation][reference][tsl][series:fixed-tsl][feature:reference]"
          "[transition:invalidation][transition:revalidation][binding:value-to-reference]"
          "[binding:reference-to-value][representation:native]") {
    const auto first = node<sampled_left_source>();
    const auto second = node<sampled_right_source>();
    const auto change_validity = node<invalidating_nested_reference_list>();
    auto evaluations = 0;
    const auto observe = node([&](In<TSL<TSL<TS<i64>, 2>, 1>> input, Out<TS<i64>> output) {
        ++evaluations;
        const auto &pair = input[0];
        output.set(pair.all_valid() ? *pair[0] + *pair[1] : -1);
    });
    const auto graph = [&] {
        const auto collection = change_validity(first(), second());
        const auto reference = collection.as<REF<TSL<TSL<REF<TS<i64>>, 2>, 1>>>();
        return observe(reference);
    };

    CHECK(hg::run_graph(graph).equals({30, -1, 30}));
    CHECK(evaluations == 3);
}

TEST_CASE("a reference-adapted fixed collection keeps cycle-start validity during an item swap",
          "[evaluation][reference][tsl][validity][feature:reference][series:fixed-tsl]"
          "[transition:invalidation][transition:revalidation][binding:reference-to-value]") {
    struct reference_pair {
        In<REF<TS<i64>>> first;
        In<REF<TS<i64>>> second;
        Out<TSL<REF<TS<i64>>, 2>> output;

        void start() const {
            output[0].copy(first);
            output[1].copy(second);
        }
    };
    struct Observation {
        ReferenceObservation collection;
        ReferenceObservation first;
        ReferenceObservation second;
    };

    auto observations = std::vector<Observation>{};
    const auto first = node<invalidating_reference_target>();
    const auto second = node<revalidating_reference_target>();
    const auto pair = node<reference_pair>();
    const auto observe = node([&](In<TSL<TS<i64>, 2>, optional> input) {
        const auto first_item = input[0];
        const auto second_item = input[1];
        const auto observe_item = [](const auto &item) {
            return ReferenceObservation{item.valid(), item.modified(), item.became_valid(), item.became_invalid(),
                                        item.valid() ? *item : i64{}, item.last_updated()};
        };
        observations.push_back({
            {input.valid(), input.modified(), input.became_valid(), input.became_invalid(), 0, input.last_updated()},
            observe_item(first_item), observe_item(second_item)});
    });
    const auto graph = [&] { observe(pair(first(), second())); };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    hg::run_graph(graph, GraphRunOptions{.start_time = start_time});

    const auto final_observation = std::ranges::find_if(
        observations | std::views::reverse,
        [&](const auto &observation) {
            return observation.first.last_updated == start_time + std::chrono::microseconds{1};
        });
    REQUIRE(final_observation != observations.rend());
    CHECK(final_observation->collection.valid);
    CHECK(final_observation->collection.modified);
    CHECK_FALSE(final_observation->collection.became_valid);
    CHECK_FALSE(final_observation->collection.became_invalid);
    CHECK_FALSE(final_observation->first.valid);
    CHECK(final_observation->first.became_invalid);
    CHECK(final_observation->second.valid);
    CHECK(final_observation->second.became_valid);
}

TEST_CASE("a free fixed collection publishes one validity transition for same-cycle item changes",
          "[evaluation][tsl][validity][feature:validity][feature:collection-change][series:fixed-tsl]"
          "[representation:free]"
          "[transition:invalidation][transition:revalidation]") {
    auto observations = std::vector<ReferenceObservation>{};
    const auto first = node<invalidating_reference_target>();
    const auto second = node<revalidating_reference_target>();
    const auto observe = node([&](In<TSL<TS<i64>, 2>, optional> input) {
        observations.push_back({input.valid(), input.modified(), input.became_valid(), input.became_invalid(), 0,
                                input.last_updated()});
    });
    const auto graph = [&] { observe(tsl(first(), second())); };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    hg::run_graph(graph, GraphRunOptions{.start_time = start_time});

    const auto final_observation = std::ranges::find_if(
        observations | std::views::reverse, [&](const auto &observation) {
            return observation.last_updated == start_time + std::chrono::microseconds{1};
        });
    REQUIRE(final_observation != observations.rend());
    CHECK(final_observation->valid);
    CHECK(final_observation->modified);
    CHECK_FALSE(final_observation->became_valid);
    CHECK_FALSE(final_observation->became_invalid);
}

TEST_CASE("sampling an outer reference updates each nested fixed-list item",
          "[evaluation][reference][sampling][tsl][validity][feature:reference]"
          "[series:fixed-tsl][transition:invalidation][transition:revalidation]") {
    struct nested_reference_source {
        In<REF<TS<i64>>> first;
        In<REF<TS<i64>>> second;
        Out<TSL<REF<TS<i64>>, 2>> output;

        void start() const {
            output[0].copy(first);
            output[1].copy(second);
        }
    };
    struct invalid_target {
        Out<TS<i64>> output;

        void evaluate() const {}
    };
    struct nested_collection_selector {
        In<TS<i64>> index;
        In<REF<TSL<TSL<REF<TS<i64>>, 2>, 1>>, passive, optional> first;
        In<REF<TSL<TSL<REF<TS<i64>>, 2>, 1>>, passive, optional> second;
        Out<REF<TSL<TSL<REF<TS<i64>>, 2>, 1>>> output;

        void evaluate() const { output.copy(*index == 1 ? second : first); }
    };
    struct Observation {
        ReferenceObservation first;
        ReferenceObservation second;
    };

    auto observations = std::vector<Observation>{};
    const auto make_inner = node<nested_reference_source>();
    const auto select = node<nested_collection_selector>();
    const auto invalid = node<invalid_target>();
    const auto left = node<sampled_left_source>();
    const auto right = node<sampled_right_source>();
    const auto observe = node([&](In<TSL<TSL<TS<i64>, 2>, 1>> input, Out<TS<i64>> output) {
        const auto first = input[0][0];
        const auto second = input[0][1];
        observations.push_back({
            {first.valid(), first.modified(), first.became_valid(), first.became_invalid(),
             first.valid() ? *first : i64{}, first.last_updated()},
            {second.valid(), second.modified(), second.became_valid(), second.became_invalid(),
             second.valid() ? *second : i64{}, second.last_updated()},
        });
        output.set((first.valid() ? *first : i64{-1}) * 100 + (second.valid() ? *second : i64{-1}));
    });
    const auto graph = [&](wp<TS<i64>> index) {
        const auto first = tsl(make_inner(left(), invalid()));
        const auto second = tsl(make_inner(invalid(), right()));
        return observe(select(index, first, second));
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    const auto actual = hg::run_graph(graph, GraphRunOptions{.start_time = start_time},
                                      std::array{i64{0}, i64{1}, i64{0}});
    CHECK(actual.equals({999, -80, 999}));
    const auto expected = std::vector<Observation>{
        {{true, true, true, false, 10, start_time},
         {false, true, false, false, 0, start_time}},
        {{false, true, false, true, 0, start_time + std::chrono::microseconds{1}},
         {true, true, true, false, 20, start_time + std::chrono::microseconds{1}}},
        {{true, true, true, false, 10, start_time + std::chrono::microseconds{2}},
         {false, true, false, true, 0, start_time + std::chrono::microseconds{2}}},
    };
    REQUIRE(observations.size() == expected.size());
    for (auto index = std::size_t{}; index < expected.size(); ++index) {
        const auto &actual_first = observations[index].first;
        const auto &expected_first = expected[index].first;
        const auto &actual_second = observations[index].second;
        const auto &expected_second = expected[index].second;
        const auto actual_first_time = actual_first.last_updated.time_since_epoch().count();
        const auto expected_first_time = expected_first.last_updated.time_since_epoch().count();
        const auto actual_second_time = actual_second.last_updated.time_since_epoch().count();
        const auto expected_second_time = expected_second.last_updated.time_since_epoch().count();
        CAPTURE(index);
        CAPTURE(actual_first_time, expected_first_time, actual_second_time, expected_second_time);
        CHECK(actual_first.valid == expected_first.valid);
        CHECK(actual_first.modified == expected_first.modified);
        CHECK(actual_first.became_valid == expected_first.became_valid);
        CHECK(actual_first.became_invalid == expected_first.became_invalid);
        CHECK(actual_first.value == expected_first.value);
        CHECK(actual_first.last_updated == expected_first.last_updated);
        CHECK(actual_second.valid == expected_second.valid);
        CHECK(actual_second.modified == expected_second.modified);
        CHECK(actual_second.became_valid == expected_second.became_valid);
        CHECK(actual_second.became_invalid == expected_second.became_invalid);
        CHECK(actual_second.value == expected_second.value);
        CHECK(actual_second.last_updated == expected_second.last_updated);
    }
}

TEST_CASE("same-cycle target changes reach a selected native fixed-list item",
          "[evaluation][reference][tsl][series:fixed-tsl][feature:reference][transition:update]"
          "[feature:getitem][binding:value-to-reference][binding:reference-to-value]"
          "[guarantee:deduplicated][representation:native]") {
    const auto first = node<repeated_value_target>();
    const auto second = node<repeated_value_target>();
    const auto references = node<reference_pair>();
    auto evaluations = 0;
    const auto read = node([&](In<TS<i64>> input, Out<TS<i64>> output) {
        ++evaluations;
        output.set(*input);
    });
    const auto graph = [&] {
        const auto collection = references(first(), second());
        const auto value_reference = collection.as<REF<TSL<TS<i64>, 2>>>();
        return read(value_reference[i64{1}]);
    };

    const auto actual = hg::run_graph(graph);

    CHECK(actual.equals({10, 20}));
    CHECK(evaluations == 2);
}

TEST_CASE("a fixed collection output suppresses an equal nested reference update",
          "[evaluation][reference][tsl][series:fixed-tsl][feature:reference][transition:update]"
          "[guarantee:deduplicated]") {
    const auto source = node<repeated_value_target>();

    const auto copy = node<reference_list_copy>();

    const auto observe = node<reference_list_observer>();
    reference_list_observer::evaluation_count = 0;

    run_graph([&] {
        const auto target = source();
        observe(copy(target, target));
    });

    CHECK(reference_list_observer::evaluation_count == 1);
}

namespace {

struct invalidating_reference {
    static constexpr bool uses_timed_scheduling = true;

    In<REF<TS<i64>>, passive, optional> target;
    State<int> step;
    Out<REF<TS<i64>>> output;

    void start(EvaluationContext *context) const {
        output.copy(target);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output.invalidate();
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        } else {
            output.copy(target);
        }
        ++*step;
    }
};

} // namespace

TEST_CASE("reference invalidation unbinds and revalidation resamples consumers",
          "[evaluation][reference][validity][feature:reference][transition:invalidation]"
          "[transition:revalidation][scalar:integer][binding:value-to-reference]"
          "[binding:reference-to-value][series:value]") {
    const auto source = node<sampled_left_source>();

    const auto reference = node<invalidating_reference>();
    auto observations = std::vector<ReferenceObservation>{};
    const auto observe = node([&](In<TS<i64>, optional> input, Out<TS<i64>> output) {
        observations.push_back({input.valid(), input.modified(), input.became_valid(), input.became_invalid(),
                                input.valid() ? *input : i64{}, input.last_updated()});
        if (input.valid()) {
            output.set(*input);
        } else {
            output.invalidate();
        }
    });
    const auto graph = [&] { return observe(reference(source())); };

    const auto actual = hg::run_graph(graph);

    CHECK(actual.equals({10, std::nullopt, 10}));
    REQUIRE(observations.size() == 3);
    CHECK(observations[0].became_valid);
    CHECK(observations[1].became_invalid);
    CHECK(observations[2].became_valid);
}

TEST_CASE("an initially unbound TSL reference permits optional nested item access",
          "[evaluation][reference][validity][series:fixed-tsl][shape:nested]"
          "[binding:reference-to-value][transition:invalidation][feature:reference]") {
    auto observations = std::vector<std::array<bool, 7>>{};
    const auto unbound = node([](Out<REF<TSL<TSL<TS<i64>, 1>, 1>>>) {});
    const auto trigger = node([](Out<TS<i64>> output) { output.set(1); });
    const auto observe = node([&](In<TSL<TSL<TS<i64>, 1>, 1>, optional> input, In<TS<i64>>) {
        auto outer_updated_count = std::size_t{};
        auto inner_updated_count = std::size_t{};
        input.for_each_updated([&](auto) { ++outer_updated_count; });
        input[0].for_each_updated([&](auto) { ++inner_updated_count; });
        observations.push_back({input.valid(), input[0].valid(), input[0][0].valid(), input.item_updated(0),
                                input[0].item_updated(0), outer_updated_count == 0, inner_updated_count == 0});
    });
    const auto graph = [&] { observe(unbound(), trigger()); };

    hg::run_graph(graph);

    REQUIRE(observations.size() == 1);
    CHECK(observations[0] == std::array{false, false, false, false, false, true, true});
}

TEST_CASE("an initially unbound TSB reference permits optional field item access",
          "[evaluation][reference][validity][series:tsb][shape:nested]"
          "[binding:reference-to-value][transition:invalidation][feature:reference]") {
    auto observations = std::vector<std::array<bool, 5>>{};
    const auto unbound = node([](Out<REF<TSB<NestedReferenceBundle>>>) {});
    const auto trigger = node([](Out<TS<i64>> output) { output.set(1); });
    const auto observe = node([&](In<TSB<NestedReferenceBundle>, optional> input, In<TS<i64>>) {
        auto updated_count = std::size_t{};
        input.for_each_updated([&](auto) { ++updated_count; });
        observations.push_back({input.valid(), input->values[0].valid(), input.item_updated(0),
                                updated_count == 0, input->values.item_updated(0)});
    });
    const auto graph = [&] { observe(wp<TSB<NestedReferenceBundle>>{unbound()}, trigger()); };

    hg::run_graph(graph);

    REQUIRE(observations.size() == 1);
    CHECK(observations[0] == std::array{false, false, false, true, false});
}

TEST_CASE("unbound native fixed collections report no updated items",
          "[evaluation][validity][series:fixed-tsl][series:tsb][representation:native]"
          "[feature:time-series-view][feature:reference]") {
    const auto list = In<TSL<TS<i64>, 1>, optional>{initial_time_series_state, nullptr,
                                                    cpp_time_series_runtime_type<TSL<TS<i64>, 1>>()};
    const auto bundle = In<TSB<NestedReferenceBundle>, optional>{
        initial_time_series_state, nullptr, cpp_time_series_runtime_type<TSB<NestedReferenceBundle>>()};

    CHECK_FALSE(list.item_updated(0));
    auto list_updated_count = std::size_t{};
    list.for_each_updated([&](auto) { ++list_updated_count; });
    CHECK(list_updated_count == 0);

    CHECK_FALSE(bundle.item_updated(0));
    auto bundle_updated_count = std::size_t{};
    bundle.for_each_updated([&](auto) { ++bundle_updated_count; });
    CHECK(bundle_updated_count == 0);
}

TEST_CASE("a sampled TSS output includes a same-cycle change to the previous target",
          "[evaluation][reference][series:tss][feature:sampling][transition:update]") {
    const auto select = node([](In<TS<bool>> condition,
                                    In<REF<TSS<i64>>, passive> old_target,
                                    In<REF<TSS<i64>>, passive> new_target,
                                    Out<REF<TSS<i64>>> output) {
        output.copy(*condition ? old_target : new_target);
    });

    const auto graph = [&](wp<TS<bool>> condition, wp<TSS<i64>> old_target,
                           wp<TSS<i64>> new_target) {
        return select(condition, old_target, new_target);
    };

    const auto same_cycle_change = hg::run_graph(
        graph, hg::input<TS<bool>>({true, false}),
        hg::input<TSS<i64>>({{2}, {3, literal::REMOVED(2)}}),
        hg::input<TSS<i64>>({{3}, literal::SKIP}));
    CHECK(same_cycle_change.equals({{2}, {3, literal::REMOVED(2)}}));

    const auto stale_change = hg::run_graph(
        graph, hg::input<TS<bool>>({true, true, false}),
        hg::input<TSS<i64>>({{2}, {3, literal::REMOVED(2)}, literal::SKIP}),
        hg::input<TSS<i64>>({{3}, literal::SKIP, literal::SKIP}));
    CHECK(stale_change.equals({{2}, {3, literal::REMOVED(2)}, {}}));
}
