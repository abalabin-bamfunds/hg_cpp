#pragma once

#include <hg/allocator.hpp>
#include <hg/export.hpp>
#include <hg/graph/graph_argument.hpp>
#include <hg/graph/wiring_point.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/type_of.hpp>
#include <hg/type/type.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/named_argument.hpp>

#include <concepts>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace hg::details {

template <typename T>
inline constexpr bool supported_scalar_argument =
    !is_type_of_v<T> && !std::same_as<std::remove_cvref_t<T>, AutoResolve> &&
    scalar_declaration_traits<std::remove_cvref_t<T>>::supports_implicit_argument &&
    scalar_declaration_traits<canonical_scalar_type_t<T>>::supports_implicit_argument &&
    requires { cpp_scalar_type<canonical_scalar_type_t<T>>(); };

template <typename T> struct optional_scalar_argument {
    static constexpr bool value = false;
};

template <typename T>
struct optional_scalar_argument<std::optional<T>> : std::bool_constant<supported_scalar_argument<T>> {
    using value_type = T;
};

template <typename T>
inline constexpr bool supported_optional_scalar_argument = optional_scalar_argument<std::remove_cvref_t<T>>::value;

template <typename T> struct scalar_value_argument : std::false_type {};

template <typename T> struct scalar_value_argument<ScalarValue<T>> : std::bool_constant<!std::same_as<T, SCALAR>> {
    using scalar_type = T;
};

template <typename T>
inline constexpr bool supported_scalar_value_argument = scalar_value_argument<std::remove_cvref_t<T>>::value;

template <typename T> struct graph_scalar_view : std::false_type {};

template <typename T> struct graph_scalar_view<Scalar<T>> : std::true_type {
    using scalar_type = T;
};

template <typename T>
concept graph_scalar_view_argument = graph_scalar_view<std::remove_cvref_t<T>>::value;

template <typename T>
concept wiring_point_argument = std::same_as<std::remove_cvref_t<T>, WiringPoint> || is_typed_wiring_point<T> ||
                                requires(const std::remove_cvref_t<T> &value) { static_cast<WiringPoint>(value); };

template <typename T>
concept wiring_callable_argument = !supported_scalar_argument<T> &&
    (requires { &std::remove_cvref_t<T>::operator(); } ||
     std::is_function_v<std::remove_pointer_t<std::decay_t<T>>>);

struct WiringArgumentExpansion {
    WiringPoint bundle;
    VariadicMode mode;
    WiringAnnotations annotations;
};

template <typename T>
concept opaque_source_argument = [] {
    using Source = std::remove_cvref_t<T>;
    if constexpr (std::same_as<Source, WiringArgument> || std::same_as<Source, WiringArgumentExpansion>) {
        return false;
    } else if constexpr (requires { cpp_scalar_type<canonical_scalar_type_t<Source>>(); } ||
                         requires { typename optional_scalar_argument<Source>::value_type; } ||
                         requires { typename scalar_value_argument<Source>::scalar_type; } ||
                         graph_scalar_view_argument<T> || wiring_point_argument<T> || graph_argument_facade<T> ||
                         is_named_argument_v<T> || is_opaque_v<Source> || std::same_as<Source, GraphArgument> ||
                         std::derived_from<Source, WiringTemplate> || wiring_callable_argument<T> ||
                         std::same_as<Source, Literal> ||
                         std::convertible_to<Source, std::span<const WiringArgument>> ||
                         std::convertible_to<Source, std::span<const WiringPoint>>) {
        return false;
    } else if constexpr (!std::copy_constructible<Source>) {
        return false;
    } else {
        return true;
    }
}();

} // namespace hg::details

namespace hg {

class Signature;
class Literal;

class WiringArgument {
    struct TimeSeriesArgument {
        explicit TimeSeriesArgument(WiringPoint value) : point{value}, resolution_type{&value.type()} {}

        WiringPoint point;
        const TimeSeriesType *resolution_type;
    };

    struct ScalarArgument {
        template <scalar_source Source>
        explicit ScalarArgument(Source &&source) : owned{std::in_place, std::forward<Source>(source)} {}

        explicit ScalarArgument(ScalarValue<> source) : owned{std::move(source)} {}

        ScalarArgument(const ScalarType &scalar_type, const ScalarRuntimeType &scalar_runtime_type,
                       const void *scalar_data = nullptr)
            : type{&scalar_type}, source{scalar_runtime_type, scalar_data} {}

        explicit ScalarArgument(const ScalarType &scalar_type) : type{&scalar_type} {}

        ScalarArgument(const ScalarType &scalar_type, const details::ScalarData &scalar_source)
            : type{&scalar_type}, source{scalar_source} {}

        std::optional<ScalarValue<>> owned;
        const ScalarType *type{};
        const ScalarType *concrete_type{};
        details::ScalarData source;
    };

    struct OpaqueScalarCandidate {
        ScalarArgument scalar;
    };

  public:
    WiringArgument(const WiringArgument &other)
        : value_{copy_value(other)}, name_{other.name_}, variadic_capture_mode_{other.variadic_capture_mode_},
          match_fixed_parameter_by_name_{other.match_fixed_parameter_by_name_}, annotations_{other.annotations_} {
        if (is_scalar() && other.scalar_has_value()) {
            auto &scalar = scalar_argument();
            scalar.owned.emplace(other.scalar());
            scalar.source = {};
        }
    }

    WiringArgument(WiringArgument &&) noexcept = default;
    WiringArgument &operator=(const WiringArgument &) = delete;
    WiringArgument &operator=(WiringArgument &&) noexcept = default;

    HG_EXPORT WiringArgument(WiringPoint point);

    // Construct a time-series argument when the engine has just created a scalar-backed point for a selected
    // time-series binding. Normal WiringPoint construction recovers the scalar source for forwarding.
    static WiringArgument from_time_series(WiringPoint point, details::WiringAnnotations annotations = {}) {
        annotations.passive |= point.is_passive();
        if (annotations.passive) {
            point = point.with_passive_activity();
        }
        auto result = WiringArgument{point, time_series_argument_tag{}};
        result.annotations_ = annotations;
        return result;
    }

    WiringArgument(ScalarValue<> value) : value_{ScalarArgument{std::move(value)}} {}

    template <typename T> WiringArgument(const TypeOf<T> &value) : WiringArgument{type_argument(value)} {}

    WiringArgument(AutoResolve)
        : value_{ScalarArgument{auto_resolve_type(), cpp_scalar_runtime_type<AutoResolve>(), &AUTO_RESOLVE}} {}

    WiringArgument(std::nullopt_t) : value_{ScalarArgument{untyped_absent_scalar_type()}} {}

    static WiringArgument type_argument(const Type &type) {
        if (!type.is_resolved()) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"type"},
                                      "a type argument must be resolved", nullptr, &type};
        }
        const auto &scalar_type = type_of(type);
        const auto &runtime_type = resolve_scalar_runtime_type(scalar_type, {});
        const auto value = details::ScalarData{runtime_type, reinterpret_cast<std::uintptr_t>(&type),
                                               ScalarDataMode::inline_value};
        return WiringArgument{ScalarArgument{scalar_type, value}};
    }

    template <typename T> static WiringArgument type_argument(const TypeOf<T> &value) {
        const auto &declaration = details::type_of_declaration<T>();
        if (!value.type().is_resolved() || !declaration.accepts(value.type())) {
            throw TypeResolutionError{TypeResolutionErrorCode::mismatch, util::symbol{"type"},
                                      "a type argument does not satisfy its declared type", &declaration,
                                      &value.type()};
        }
        return type_argument(value.type());
    }

    static WiringArgument absent_scalar(const ScalarType &type, const ScalarRuntimeType &runtime_type) {
        return WiringArgument{ScalarArgument{type, runtime_type}};
    }

    void resolve_absent_scalar(const ScalarType &type, const ScalarRuntimeType &runtime_type) {
        if (!is_untyped_absent_scalar()) {
            throw std::logic_error{"only an untyped absent scalar can acquire a scalar type"};
        }
        value_ = ScalarArgument{type, runtime_type};
    }

    WiringArgument(GraphArgument graph) : value_(std::move(graph)) {}

    template <typename T>
        requires std::derived_from<std::remove_cvref_t<T>, WiringTemplate>
    WiringArgument(const T &function) : WiringArgument{GraphArgument{function}} {}

    template <typename T>
        requires details::wiring_callable_argument<T>
    WiringArgument(T &&function) : WiringArgument{GraphArgument::from_callable(std::forward<T>(function))} {}

    HG_EXPORT WiringArgument(Literal value);

    template <typename T>
        requires requires(T &&value) { WiringArgument{std::forward<T>(value)}; }
    WiringArgument(util::symbol name, T &&value) : WiringArgument{std::forward<T>(value)} {
        name_ = name;
    }

    template <typename T>
        requires details::graph_argument_facade<T>
    WiringArgument(const T &graph) : WiringArgument{graph.graph_argument()} {}

    template <typename T>
        requires details::is_typed_wiring_point<T>
    WiringArgument(T point) : WiringArgument{static_cast<WiringPoint>(point)} {
        annotations_.optional |= std::remove_cvref_t<T>::annotations.optional;
        annotations_.valid_items |= std::remove_cvref_t<T>::annotations.valid_items;
    }

    template <typename T>
        requires(details::wiring_point_argument<T> && !details::is_typed_wiring_point<T> &&
                 !std::same_as<std::remove_cvref_t<T>, WiringPoint>)
    WiringArgument(const T &value) : WiringArgument{static_cast<WiringPoint>(value)} {}

    template <typename T>
        requires details::supported_scalar_argument<T>
    WiringArgument(T &&value) : value_(make_scalar_argument(std::forward<T>(value))) {}

    template <typename T>
        requires details::opaque_source_argument<T>
    explicit WiringArgument(T &&value)
        : value_(OpaqueScalarCandidate{ScalarArgument{cpp_scalar_type<Opaque<std::remove_cvref_t<T>>>(),
                                                      cpp_scalar_runtime_type<Opaque<std::remove_cvref_t<T>>>(),
                                                      std::addressof(value)}}) {}

    template <typename T>
        requires details::supported_optional_scalar_argument<T>
    WiringArgument(T &&value) : value_(make_optional_scalar_argument(std::forward<T>(value))) {}

    template <typename T>
        requires details::supported_scalar_value_argument<T>
    WiringArgument(const T &value)
        : value_([&] {
              using Scalar = typename details::scalar_value_argument<std::remove_cvref_t<T>>::scalar_type;
              const auto &type = scalar_declaration_traits<Scalar>::generic ? value.type() : cpp_scalar_type<Scalar>();
              return ScalarArgument{type, details::scalar_data(value)};
          }()) {}

    template <typename T>
        requires details::graph_scalar_view_argument<Scalar<T>>
    WiringArgument(const Scalar<T> &value) : WiringArgument{ScalarValue<>{Scalar<>::from(value)}} {}

    template <util::compile_time_string Name, typename T>
        requires requires(T &value) { WiringArgument{value}; }
    WiringArgument(details::named_argument<Name, T> &value) : WiringArgument{value.value} {
        name_ = util::symbol{Name.view()};
        variadic_capture_mode_ = details::VariadicMode::none;
    }

    template <util::compile_time_string Name, typename T>
        requires requires(const T &value) { WiringArgument{value}; }
    WiringArgument(const details::named_argument<Name, T> &value) : WiringArgument{value.value} {
        name_ = util::symbol{Name.view()};
        variadic_capture_mode_ = details::VariadicMode::none;
    }

    template <util::compile_time_string Name, typename T>
        requires requires(T &&value) { WiringArgument{std::forward<T>(value)}; }
    WiringArgument(details::named_argument<Name, T> &&value) : WiringArgument{std::move(value.value)} {
        name_ = util::symbol{Name.view()};
        variadic_capture_mode_ = details::VariadicMode::none;
    }

    bool is_time_series() const noexcept { return std::holds_alternative<TimeSeriesArgument>(value_); }
    bool is_scalar() const noexcept {
        return std::holds_alternative<ScalarArgument>(value_) || std::holds_alternative<OpaqueScalarCandidate>(value_);
    }
    bool is_opaque_candidate() const noexcept { return std::holds_alternative<OpaqueScalarCandidate>(value_); }
    bool is_untyped_absent_scalar() const noexcept {
        return is_scalar() && !scalar_has_value() && &scalar_type() == &untyped_absent_scalar_type();
    }
    bool is_graph() const noexcept { return std::holds_alternative<GraphArgument>(value_); }
    HG_EXPORT bool is_literal() const noexcept;
    HG_EXPORT bool is_scalar_lifted() const noexcept;
    bool requires_optional() const noexcept { return annotations_.optional; }
    details::WiringAnnotations annotations() const noexcept { return annotations_; }
    bool present() const noexcept {
        if (!is_scalar()) {
            return true;
        }
        return scalar_has_value();
    }
    std::optional<util::symbol> name() const noexcept { return name_; }
    const Type &type() const {
        if (is_time_series()) {
            return *std::get<TimeSeriesArgument>(value_).resolution_type;
        }
        if (is_scalar()) {
            const auto &declared_type = scalar_type();
            if (type_cast<TypeScalarType>(&declared_type) != nullptr && scalar_has_value()) {
                return scalar_view().concrete_type();
            }
            return declared_type;
        }
        return graph().exact_type();
    }

    const ScalarType &concrete_type() const {
        if (!is_scalar() || !scalar_has_value()) {
            throw std::logic_error{"a concrete scalar type requires a present scalar argument"};
        }
        const auto &concrete_type = scalar_argument().concrete_type;
        return concrete_type != nullptr ? *concrete_type : scalar().concrete_type();
    }

    void set_concrete_type(const ScalarType &type) {
        if (!is_scalar() || !scalar_has_value()) {
            throw std::logic_error{"a concrete scalar type requires a present scalar argument"};
        }
        scalar_argument().concrete_type = &type;
    }

    void reset_concrete_type() noexcept {
        if (is_scalar()) {
            scalar_argument().concrete_type = nullptr;
        }
    }

    WiringPoint time_series() const {
        if (!is_time_series()) {
            throw std::logic_error{"a wiring argument does not contain a time series"};
        }
        return std::get<TimeSeriesArgument>(value_).point;
    }

    Scalar<> scalar() const {
        if (!is_scalar() || !scalar_has_value()) {
            throw std::logic_error{"a wiring argument does not contain a scalar value"};
        }

        return Scalar<>::from(scalar_view());
    }

    void replace_scalar(ScalarValue<> value) {
        if (!is_scalar()) {
            throw std::logic_error{"only a scalar wiring argument can be replaced with a scalar value"};
        }
        value_ = ScalarArgument{std::move(value)};
    }

    const GraphArgument &graph() const {
        if (!is_graph()) {
            throw std::logic_error{"a wiring argument does not contain a graph"};
        }
        return std::get<GraphArgument>(value_);
    }

    HG_EXPORT const Literal &literal() const;

    static WiringArgument borrow(const WiringArgument &other) {
        auto result = WiringArgument{copy_value(other)};
        result.name_ = other.name_;
        result.variadic_capture_mode_ = other.variadic_capture_mode_;
        result.match_fixed_parameter_by_name_ = other.match_fixed_parameter_by_name_;
        result.annotations_ = other.annotations_;
        return result;
    }

    void clear_name() noexcept { name_.reset(); }
    void set_name(util::symbol name) noexcept { name_ = name; }
    void require_optional() {
        if (!is_time_series() && !is_scalar()) {
            throw WiringError{"only a scalar or time-series wiring argument can require an optional input"};
        }
        annotations_.optional = true;
    }
    void require_valid_items() {
        if (!is_time_series() && !is_scalar()) {
            throw WiringError{"only a scalar or time-series wiring argument can require valid_items"};
        }
        annotations_.valid_items = true;
    }
    void require_passive() {
        if (!is_time_series() && !is_scalar()) {
            throw WiringError{"only a scalar or time-series wiring argument can require passive activity"};
        }
        annotations_.passive = true;
        if (is_time_series()) {
            replace_time_series(time_series().with_passive_activity());
        }
    }
    void replace_time_series(WiringPoint point) {
        annotations_.passive |= time_series().is_passive();
        if (annotations_.passive) {
            point = point.with_passive_activity();
        }
        std::get<TimeSeriesArgument>(value_).point = point;
    }
    void set_resolution_type(const TimeSeriesType &type) {
        if (!type.accepts(time_series().type())) {
            throw WiringError{"a wiring argument is incompatible with its resolution type"};
        }
        std::get<TimeSeriesArgument>(value_).resolution_type = &type;
    }

    details::VariadicMode variadic_capture_mode() const noexcept { return variadic_capture_mode_; }
    void clear_variadic_capture_mode() noexcept { variadic_capture_mode_ = details::VariadicMode::none; }
    void set_variadic_name(util::symbol name, details::VariadicMode mode) noexcept {
        name_ = name;
        variadic_capture_mode_ = mode;
    }
    void match_fixed_parameter_by_name() noexcept { match_fixed_parameter_by_name_ = true; }
    bool matches_fixed_parameter_by_name() const noexcept { return match_fixed_parameter_by_name_; }

    const ScalarRuntimeType &scalar_runtime_type() const noexcept {
        const auto &scalar = scalar_argument();
        return scalar.owned ? scalar.owned->runtime_type() : scalar.source.runtime_type();
    }

    void bind_opaque_candidate(const Type &expected_type) {
        if (!is_opaque_candidate() || &scalar_type() != &expected_type) {
            throw WiringError{"an opaque C++ argument requires an exact matching fixed parameter"};
        }
        auto scalar = std::move(std::get<OpaqueScalarCandidate>(value_).scalar);
        value_.emplace<ScalarArgument>(std::move(scalar));
    }

    WiringArgument clone(allocator &memory) const {
        if (!is_scalar() || !scalar_has_value()) {
            return *this;
        }

        auto result = is_opaque_candidate()
                          ? WiringArgument{OpaqueScalarCandidate{ScalarArgument{scalar_type(), scalar_runtime_type()}}}
                          : WiringArgument{ScalarArgument{scalar_type(), scalar_runtime_type()}};
        result.scalar_argument().owned.emplace(scalar(), memory);
        result.name_ = name_;
        result.variadic_capture_mode_ = variadic_capture_mode_;
        result.match_fixed_parameter_by_name_ = match_fixed_parameter_by_name_;
        result.annotations_ = annotations_;
        result.scalar_argument().concrete_type = scalar_argument().concrete_type;
        return result;
    }

  private:
    struct time_series_argument_tag {};

    WiringArgument(WiringPoint point, time_series_argument_tag) : value_(TimeSeriesArgument{point}) {}

    explicit WiringArgument(OpaqueScalarCandidate candidate) : value_(std::move(candidate)) {}

    ScalarArgument &scalar_argument() noexcept {
        if (auto *scalar = std::get_if<ScalarArgument>(&value_)) {
            return *scalar;
        }
        return std::get<OpaqueScalarCandidate>(value_).scalar;
    }
    const ScalarArgument &scalar_argument() const noexcept {
        if (const auto *scalar = std::get_if<ScalarArgument>(&value_)) {
            return *scalar;
        }
        return std::get<OpaqueScalarCandidate>(value_).scalar;
    }
    const ScalarType &scalar_type() const noexcept {
        const auto &scalar = scalar_argument();
        return scalar.type != nullptr ? *scalar.type : scalar.owned->type();
    }
    const details::ScalarData &scalar_view() const noexcept {
        const auto &scalar = scalar_argument();
        if (scalar.owned) {
            return details::scalar_data(*scalar.owned);
        }
        return scalar.source;
    }
    bool scalar_has_value() const noexcept { return scalar_view().data() != nullptr; }

    static std::variant<TimeSeriesArgument, ScalarArgument, OpaqueScalarCandidate, GraphArgument>
    copy_value(const WiringArgument &other) {
        if (other.is_time_series()) {
            return std::get<TimeSeriesArgument>(other.value_);
        }
        if (other.is_graph()) {
            return std::get<GraphArgument>(other.value_);
        }
        auto scalar = ScalarArgument{other.scalar_type(), other.scalar_view()};
        scalar.concrete_type = other.scalar_argument().concrete_type;
        if (other.is_opaque_candidate()) {
            return OpaqueScalarCandidate{std::move(scalar)};
        }
        return scalar;
    }

    explicit WiringArgument(ScalarArgument scalar) : value_(std::move(scalar)) {}
    explicit WiringArgument(std::variant<TimeSeriesArgument, ScalarArgument, OpaqueScalarCandidate, GraphArgument> value)
        : value_(std::move(value)) {}

    template <typename T> static ScalarArgument make_scalar_argument(T &&value) {
        using Source = std::remove_cvref_t<T>;
        using Scalar = details::canonical_scalar_type_t<Source>;

        if constexpr (scalar_source<Source>) {
            return ScalarArgument{std::forward<T>(value)};
        } else if constexpr (std::same_as<
                                 Source, std::remove_cvref_t<typename scalar_storage_traits<Scalar>::value_type>>) {
            return ScalarArgument{cpp_scalar_type<Scalar>(), details::make_scalar_source<Scalar>(value)};
        } else {
            return ScalarArgument{ScalarValue<>{ScalarValue<Scalar>{std::forward<T>(value)}}};
        }
    }

    template <typename T> static ScalarArgument make_optional_scalar_argument(T &&value) {
        using Source = typename details::optional_scalar_argument<std::remove_cvref_t<T>>::value_type;
        using Scalar = details::canonical_scalar_type_t<Source>;

        if (!value) {
            return ScalarArgument{cpp_scalar_type<Scalar>(), cpp_scalar_runtime_type<Scalar>()};
        }
        return make_scalar_argument(*value);
    }

    std::variant<TimeSeriesArgument, ScalarArgument, OpaqueScalarCandidate, GraphArgument> value_;
    std::optional<util::symbol> name_;
    details::VariadicMode variadic_capture_mode_{details::VariadicMode::none};
    bool match_fixed_parameter_by_name_{};
    details::WiringAnnotations annotations_{};
};

} // namespace hg

namespace hg::details {

template <typename T>
concept graph_code_argument_value =
    wiring_point_argument<T> || supported_scalar_argument<T> || is_type_of_v<T> ||
    std::derived_from<std::remove_cvref_t<T>, WiringTemplate> || wiring_callable_argument<T> ||
    std::same_as<std::remove_cvref_t<T>, AutoResolve> || opaque_source_argument<T> ||
    std::same_as<std::remove_cvref_t<T>, std::nullopt_t> ||
    supported_optional_scalar_argument<T> ||
    supported_scalar_value_argument<T> || graph_scalar_view_argument<T> ||
    std::same_as<std::remove_cvref_t<T>, GraphArgument> ||
    std::same_as<std::remove_cvref_t<T>, WiringArgument> ||
    std::same_as<std::remove_cvref_t<T>, WiringArgumentExpansion> ||
    std::same_as<std::remove_cvref_t<T>, Literal> || graph_argument_facade<T>;

template <typename T>
concept graph_code_argument = graph_code_argument_value<T> ||
                              (is_named_argument_v<T> && graph_code_argument_value<decltype(std::declval<T>().value)>);

HG_EXPORT void append_wiring_arguments(std::vector<WiringArgument> &result, WiringArgumentExpansion expansion);

// Bind generated arguments to a target signature before making an ordinary wiring call.
HG_EXPORT std::vector<WiringArgument> bind_wiring_arguments(const Signature &signature,
                                                            std::span<const WiringArgument> arguments);

template <typename Argument>
void append_wiring_arguments(std::vector<WiringArgument> &result, Argument &&argument) {
    result.emplace_back(std::forward<Argument>(argument));
}

template <typename... Arguments> std::vector<WiringArgument> make_wiring_arguments(Arguments &&...arguments) {
    auto result = std::vector<WiringArgument>{};
    result.reserve(sizeof...(Arguments));
    (append_wiring_arguments(result, std::forward<Arguments>(arguments)), ...);
    return result;
}

} // namespace hg::details

namespace hg {

template <details::wiring_point_argument Point> auto args(const Point &bundle) {
    constexpr auto annotations = [] {
        if constexpr (details::is_typed_wiring_point<Point>) {
            return std::remove_cvref_t<Point>::annotations;
        }
        return details::WiringAnnotations{};
    }();
    return details::WiringArgumentExpansion{static_cast<WiringPoint>(bundle), details::VariadicMode::positional,
                                            annotations};
}

template <details::wiring_point_argument Point> auto kwargs(const Point &bundle) {
    constexpr auto annotations = [] {
        if constexpr (details::is_typed_wiring_point<Point>) {
            return std::remove_cvref_t<Point>::annotations;
        }
        return details::WiringAnnotations{};
    }();
    return details::WiringArgumentExpansion{static_cast<WiringPoint>(bundle), details::VariadicMode::named,
                                            annotations};
}

inline WiringArgument opt(WiringArgument argument) {
    argument.require_optional();
    return argument;
}

template <typename Value>
    requires(details::supported_scalar_argument<Value> || details::supported_optional_scalar_argument<Value> ||
             details::supported_scalar_value_argument<Value>)
void opt(Value &&) = delete;

} // namespace hg
