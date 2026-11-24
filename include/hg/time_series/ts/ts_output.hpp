#pragma once

#include <hg/evaluation_context.hpp>
#include <hg/node/details/output_factory.hpp>
#include <hg/time_series/output_binding.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/literal.hpp>
#include <hg/scalar/details/value_storage.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/scalar/set/runtime_type.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/time_series/details/output_state.hpp>
#include <hg/time_series/time_series_output.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <concepts>
#include <functional>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <tuple>
#include <utility>

namespace hg {

template <details::scalar_variable Variable, auto... Properties>
class Out<TS<Variable, Properties...>> {
  public:
    explicit Out(TimeSeriesOutputBinding state) noexcept : state_(std::move(state)) {}
    Out(Out &&) noexcept = default;
    Out(const Out &) = delete;

    bool valid() const noexcept { return state_->valid(); }
    EvaluationTime last_updated() const noexcept { return state_->last_updated(); }
    const TimeSeriesRuntimeType &runtime_type() const noexcept { return state_->runtime_type(); }
    // Engine API for runtime-selected scalar mutation and publication through the containing output path.
    OutputState &output_state() const noexcept { return state_.get(); }

    template <typename Value> void set_value(const Scalar<Value> &value) const {
        const auto &source = details::scalar_data(value);
        const auto &runtime_type =
            static_cast<const TimeSeriesValueRuntimeType &>(state_->runtime_type()).scalar_runtime_type();
        if (state_->suppresses_equal_updates()) {
            if (!runtime_type.accepts_input(source.runtime_type())) {
                throw std::invalid_argument{"incompatible scalar runtime representations"};
            }
            if (valid() && runtime_type.equals(state_->data(), source)) {
                return;
            }
        }

        runtime_type.assign_from_input(state_->mutable_data(), source);
        state_->publish();
    }

    template <typename Value> void set_value(ScalarValue<Value> value) const {
        const auto &source = details::scalar_data(value);
        const auto &runtime_type =
            static_cast<const TimeSeriesValueRuntimeType &>(state_->runtime_type()).scalar_runtime_type();
        if (state_->suppresses_equal_updates()) {
            if (!runtime_type.accepts_input(source.runtime_type())) {
                throw std::invalid_argument{"incompatible scalar runtime representations"};
            }
            if (valid() && runtime_type.equals(state_->data(), source)) {
                return;
            }
        }

        std::move(value).move_to(runtime_type, state_->mutable_data());
        state_->publish();
    }

    void invalidate() const { state_->invalidate(); }

    void apply(const literal::TimeSeriesLiteral &literal) const {
        if (const auto sentinel = literal::Sentinel::from(literal)) {
            if (*sentinel == literal::SKIP) {
                return;
            }
            if (*sentinel == literal::INVALID) {
                invalidate();
                return;
            }
        }

        const auto &runtime_type =
            static_cast<const TimeSeriesValueRuntimeType &>(state_->runtime_type()).scalar_runtime_type();
        set_value(ScalarValue<>::from_literal(runtime_type, literal));
    }

    template <typename Input, auto... TimeSeriesProperties, auto... InputProperties>
    void copy_tick(const In<TS<Input, TimeSeriesProperties...>, InputProperties...> &input) const {
        if (input.last_updated() != state_->evaluation_time() || !input.modified()) {
            return;
        }
        copy(input);
    }

    template <typename Input, auto... TimeSeriesProperties, auto... InputProperties>
    void copy(const In<TS<Input, TimeSeriesProperties...>, InputProperties...> &input) const {
        if (!input.valid()) {
            invalidate();
            return;
        }
        set_value(input.value_view());
    }

    const Out *operator->() const noexcept { return this; }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        auto output = details::output_factory::make<Out<TS_T>>(state_.get());
        return output.visit(std::forward<Functions>(functions)...);
    }

    using time_series_type = TS<Variable, Properties...>;

  private:
    TimeSeriesOutputBinding state_;
};

template <typename T, auto... Properties>
class Out<TS<T, Properties...>> {
    using Traits = scalar_storage_traits<T>;

  public:
    using storage_type = typename Traits::stored_type;
    using value_type = typename Traits::value_type;

  public:
    explicit Out(TimeSeriesOutputBinding state) noexcept : state_(std::move(state)) {}

    Out(TimeSeriesState &last_updated, storage_type &value, EvaluationContext &context)
        requires(!scalar_declaration_traits<T>::generic)
        : state_{last_updated,
                 &value,
                 cpp_time_series_runtime_type<TS<T, Properties...>, TimeSeriesTypeRole::output>(),
                 context} {}

    Out(TimeSeriesState &last_updated, storage_type &value, const TimeSeriesRuntimeType &runtime_type,
        EvaluationContext &context)
        requires(!scalar_declaration_traits<T>::generic)
        : state_{last_updated, &value, runtime_type, context} {}

    Out(TimeSeriesState &last_updated, storage_type &value, void *output_path)
        requires(!scalar_declaration_traits<T>::generic)
        : state_{last_updated,
                 &value,
                 cpp_time_series_runtime_type<TS<T, Properties...>, TimeSeriesTypeRole::output>(),
                 output_path} {}

    Out(Out &&) noexcept = default;
    Out(const Out &) = delete;

    bool valid() const noexcept { return state_->valid(); }
    EvaluationTime last_updated() const noexcept { return state_->last_updated(); }
    const TimeSeriesRuntimeType &runtime_type() const noexcept { return state_->runtime_type(); }
    value_type value() const
        requires details::scalar_exposes_value<T>
    {
        if constexpr (!details::scalar_storage_supports_alternative_layouts<T>) {
            return Traits::read(*static_cast<const storage_type *>(state_->data()));
        } else {
            const auto &scalar_runtime_type =
                static_cast<const TimeSeriesValueRuntimeType &>(state_->runtime_type()).scalar_runtime_type();
            return Scalar<T>::from(scalar_runtime_type, state_->data()).value();
        }
    }

    Scalar<T> value() const
        requires(!details::scalar_exposes_value<T>)
    {
        const auto &runtime_type =
            static_cast<const TimeSeriesValueRuntimeType &>(state_->runtime_type()).scalar_runtime_type();
        return Scalar<T>::from(runtime_type, state_->data());
    }

    template <typename Value>
        requires details::scalar_exposes_value<T> &&
                std::constructible_from<std::remove_cvref_t<value_type>, Value &&> &&
                (details::scalar_storage_has_borrow_value<T> ||
                 details::scalar_storage_supports_alternative_layouts<T> ||
                 requires(storage_type &target, const std::remove_cvref_t<value_type> &source, allocator &memory) {
                     Traits::assign(target, source, memory);
                 })
    void set(Value &&value) const {
        auto requested = std::remove_cvref_t<value_type>(std::forward<Value>(value));
        if constexpr (details::scalar_storage_has_borrow_value<T> ||
                      details::scalar_storage_supports_alternative_layouts<T>) {
            const auto source = details::make_scalar_source<T>(requested);
            set_scalar_data(source);
        } else {
            if constexpr (Traits::supports_equality) {
                if (state_->suppresses_equal_updates() && valid() && Traits::equals(this->value(), requested)) {
                    return;
                }
            }

            auto allocator = hg::allocator{};
            if constexpr (Traits::assign_uses_memory_resource) {
                allocator = state_->allocator();
            }
            Traits::assign(*static_cast<storage_type *>(state_->mutable_data()), requested, allocator);
            state_->publish();
        }
    }

    template <details::hierarchical_scalar_handle Value>
        requires details::hierarchical_scalar_declaration<T>
    void set(const Value &value) const {
        set_value(Scalar<typename Value::scalar_type>::from(value));
    }

    template <typename Value> void set_value(const Scalar<Value> &value) const {
        set_scalar_data(details::scalar_data(value));
    }

    template <typename Value> void set_value(ScalarValue<Value> value) const {
        auto output = details::output_factory::make<Out<TS<SCALAR>>>(state_.get());
        output.set_value(std::move(value));
    }

    template <std::ranges::input_range Range>
        requires((is_list_v<T> || is_set_v<T> || is_dict_v<T>) &&
                 !std::same_as<std::remove_cvref_t<Range>, std::remove_cvref_t<value_type>>)
    void set(Range &&values) const {
        auto *range = std::addressof(values);
        using RangePointer = decltype(range);
        const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                  allocator &memory) {
            auto &values = **static_cast<RangePointer *>(context);
            if constexpr (is_list_v<T>) {
                const auto &list = static_cast<const ScalarListRuntimeType &>(runtime_type);
                if constexpr (std::ranges::sized_range<Range> && std::ranges::random_access_range<Range>) {
                    using RangeType = std::remove_reference_t<Range>;
                    auto list_context = ListRangeConstructionContext<RangeType>{std::addressof(values)};
                    list.construct_items_with(destination, memory, std::ranges::size(values),
                                              {&list_context, &construct_list_range_item<RangeType>});
                } else {
                    runtime_type.construct_initial_value(destination);
                    auto rollback = util::scope_exit{[&]() noexcept { runtime_type.destroy(destination, memory); }};
                    for (auto &&item : values) {
                        using Item = std::remove_cvref_t<decltype(item)>;
                        const auto *source = std::addressof(item);
                        list.emplace_back_with(destination, memory, {&source, &construct_scalar_item<Item>});
                    }
                    rollback.release();
                }
            } else if constexpr (is_set_v<T>) {
                runtime_type.construct_initial_value(destination);
                auto rollback = util::scope_exit{[&]() noexcept { runtime_type.destroy(destination, memory); }};
                const auto &set = static_cast<const ScalarSetRuntimeType &>(runtime_type);
                for (auto &&item : values) {
                    using Item = std::remove_cvref_t<decltype(item)>;
                    const auto *source = std::addressof(item);
                    (void)set.insert_with(destination, memory, {&source, &construct_scalar_item<Item>});
                }
                rollback.release();
            } else {
                runtime_type.construct_initial_value(destination);
                auto rollback = util::scope_exit{[&]() noexcept { runtime_type.destroy(destination, memory); }};
                const auto &dict = static_cast<const ScalarDictRuntimeType &>(runtime_type);
                for (auto &&entry : values) {
                    using Key = std::remove_cvref_t<decltype(entry.first)>;
                    using Value = std::remove_cvref_t<decltype(entry.second)>;
                    const auto *key = std::addressof(entry.first);
                    const auto *value = std::addressof(entry.second);
                    if (!dict.try_emplace_with(destination, memory, {&key, &construct_scalar_item<Key>},
                                               {&value, &construct_scalar_item<Value>})) {
                        throw std::invalid_argument{"scalar dictionary range contains a duplicate key"};
                    }
                }
                rollback.release();
            }
        };

        const auto &runtime_type =
            static_cast<const TimeSeriesValueRuntimeType &>(state_->runtime_type()).scalar_runtime_type();
        if (runtime_type.assign_with(state_->mutable_data(), {&range, construct},
                                     valid() && state_->suppresses_equal_updates())) {
            state_->publish();
        }
    }

    template <typename Producer>
        requires((is_set_v<T> || is_dict_v<T>) &&
                 !std::same_as<std::remove_cvref_t<Producer>, std::remove_cvref_t<value_type>> &&
                 !std::ranges::input_range<std::remove_cvref_t<Producer>> &&
                 std::invocable<std::remove_reference_t<Producer> &, decltype([](auto &&...) {})>)
    void set(Producer &&producer) const {
        auto *producer_pointer = std::addressof(producer);
        using ProducerPointer = decltype(producer_pointer);
        const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                  allocator &memory) {
            auto &producer = **static_cast<ProducerPointer *>(context);
            runtime_type.construct_initial_value(destination);
            auto rollback = util::scope_exit{[&]() noexcept { runtime_type.destroy(destination, memory); }};
            auto emit = [&](auto &&...items) {
                if constexpr (is_set_v<T>) {
                    static_assert(sizeof...(items) == 1);
                    const auto &set = static_cast<const ScalarSetRuntimeType &>(runtime_type);
                    auto &&item = std::get<0>(std::forward_as_tuple(std::forward<decltype(items)>(items)...));
                    using Item = std::remove_cvref_t<decltype(item)>;
                    const auto *source = std::addressof(item);
                    (void)set.insert_with(destination, memory, {&source, &construct_scalar_item<Item>});
                } else {
                    static_assert(sizeof...(items) == 2);
                    auto entry = std::forward_as_tuple(std::forward<decltype(items)>(items)...);
                    const auto &dict = static_cast<const ScalarDictRuntimeType &>(runtime_type);
                    auto &&key = std::get<0>(entry);
                    auto &&value = std::get<1>(entry);
                    using Key = std::remove_cvref_t<decltype(key)>;
                    using Value = std::remove_cvref_t<decltype(value)>;
                    const auto *key_source = std::addressof(key);
                    const auto *value_source = std::addressof(value);
                    if (!dict.try_emplace_with(destination, memory, {&key_source, &construct_scalar_item<Key>},
                                               {&value_source, &construct_scalar_item<Value>})) {
                        throw std::invalid_argument{"scalar dictionary producer contains a duplicate key"};
                    }
                }
            };
            std::invoke(producer, emit);
            rollback.release();
        };

        const auto &runtime_type =
            static_cast<const TimeSeriesValueRuntimeType &>(state_->runtime_type()).scalar_runtime_type();
        if (runtime_type.assign_with(state_->mutable_data(), {&producer_pointer, construct},
                                     valid() && state_->suppresses_equal_updates())) {
            state_->publish();
        }
    }

    template <typename Leaf = literal::ScalarLiteralItem>
        requires std::same_as<Leaf, literal::ScalarLiteralItem>
    void apply(const literal::Literal<Leaf> &literal) const {
        auto output = details::output_factory::make<Out<TS<SCALAR>>>(state_.get());
        output.apply(literal);
    }

    void apply(const literal::TimeSeriesLiteral &literal) const {
        auto output = details::output_factory::make<Out<TS<SCALAR>>>(state_.get());
        output.apply(literal);
    }

    template <auto... TimeSeriesProperties, auto... InputProperties>
    void copy_tick(const In<TS<T, TimeSeriesProperties...>, InputProperties...> &input) const {
        if (input.last_updated() != state_->evaluation_time() || !input.modified()) {
            return;
        }
        copy(input);
    }

    template <auto... TimeSeriesProperties, auto... InputProperties>
    void copy(const In<TS<T, TimeSeriesProperties...>, InputProperties...> &input) const {
        if (!input.valid()) {
            invalidate();
            return;
        }

        if constexpr (!details::scalar_exposes_value<T> || details::scalar_uses_shared_handle<T>) {
            set_value(input.value_view());
        } else {
            set(input.value());
        }
    }

    void invalidate() const { state_->invalidate(); }

    const Out *operator->() const noexcept { return this; }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        auto output = details::output_factory::make<Out<TS_T>>(state_.get());
        return output.visit(std::forward<Functions>(functions)...);
    }

    using time_series_type = TS<T, Properties...>;

  private:
    TimeSeriesOutputBinding state_;

    template <typename Range> struct ListRangeConstructionContext {
        Range *values;
    };

    template <typename Range>
    static bool construct_list_range_item(void *context, std::size_t index, const ScalarRuntimeType &runtime_type,
                                          void *destination, allocator &memory) {
        auto &values = *static_cast<ListRangeConstructionContext<Range> *>(context)->values;
        auto &&item = std::ranges::begin(values)[index];
        using Item = std::remove_cvref_t<decltype(item)>;
        const auto *source = std::addressof(item);
        construct_scalar_item<Item>(&source, runtime_type, destination, memory);
        return true;
    }

    template <typename Source>
    static void construct_scalar_item(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                      allocator &memory) {
        const auto &source = **static_cast<const Source *const *>(context);
        if constexpr (requires { details::scalar_data(source); }) {
            runtime_type.construct_from_input(destination, details::scalar_data(source), memory);
        } else {
            auto item = literal::ScalarLiteralItem{source};
            item.visit_scalar([&](auto *value) {
                runtime_type.construct_from_input(destination, details::scalar_data(*value), memory);
            });
        }
    }

    void set_scalar_data(const details::ScalarData &source) const {
        const auto &runtime_type =
            static_cast<const TimeSeriesValueRuntimeType &>(state_->runtime_type()).scalar_runtime_type();
        if (state_->suppresses_equal_updates()) {
            if (!runtime_type.accepts_input(source.runtime_type())) {
                throw std::invalid_argument{"incompatible scalar runtime representations"};
            }
            if (valid() && runtime_type.equals(state_->data(), source)) {
                return;
            }
        }

        runtime_type.assign_from_input(state_->mutable_data(), source);
        state_->publish();
    }
};

static_assert(sizeof(Out<TS<i64>>) == sizeof(void *));

} // namespace hg
