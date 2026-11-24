#pragma once

#include <hg/scalar/builtins.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/details/handle_traits.hpp>
#include <hg/scalar/details/data.hpp>
#include <hg/scalar/details/storage_traits.hpp>
#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/scalar/type.hpp>
#include <hg/type/type_of.hpp>

#include <typeinfo>
#include <ddv/serial_visitor.h>
#include <ddv/visitable.h>

#include <concepts>
#include <memory>
#include <type_traits>

namespace hg {

template <typename T> class Scalar;
template <typename T = void> class ScalarValue;
template <typename T> class List;
template <typename T> class Set;
template <typename K, typename V> class Dict;

namespace details {

template <typename... Builtins>
auto scalar_visit_types(tp::tpack<Builtins...>)
    -> ddv::mux<Scalar<List<SCALAR>>, Scalar<Set<SCALAR>>, Scalar<Dict<SCALAR, SCALAR>>, Scalar<HIERARCHICAL>,
                Scalar<STRUCT>, Scalar<TUPLE>, Scalar<ENUM>, Scalar<Builtins>..., Scalar<>>;

} // namespace details

using ScalarVisitTypes = decltype(details::scalar_visit_types(details::builtin_scalar_declarations));

namespace details {

template <typename T> const ScalarData &scalar_data(const Scalar<T> &value) noexcept;
template <typename T> const ScalarData &scalar_data(const ScalarValue<T> &value) noexcept;

template <typename T, typename Stored> [[nodiscard]] consteval bool concrete_scalar_storage_matches() {
    if constexpr (std::same_as<T, void> || scalar_variable<T>) {
        return false;
    } else {
        return std::same_as<std::remove_cvref_t<Stored>, scalar_stored_t<T>>;
    }
}

} // namespace details

template <typename T> class Scalar {
    template <typename U> [[nodiscard]] static consteval bool supports_hash_for() {
        if constexpr (std::same_as<U, void>) {
            return true;
        } else {
            return details::scalar_handle_traits<U>::supports_hash;
        }
    }

    template <typename U> [[nodiscard]] static consteval bool supports_equality_for() {
        if constexpr (std::same_as<U, void>) {
            return true;
        } else {
            return details::scalar_handle_traits<U>::supports_equality;
        }
    }

    static constexpr auto variable = details::scalar_variable<T>;
    static constexpr auto erased = std::same_as<T, void> || variable;
    static constexpr auto supports_hash = supports_hash_for<T>();
    static constexpr auto supports_equality = supports_equality_for<T>();

  public:
    Scalar(const Scalar &) noexcept = default;
    Scalar &operator=(const Scalar &) noexcept = default;
    Scalar(Scalar &&) noexcept = default;
    Scalar &operator=(Scalar &&) noexcept = default;

    decltype(auto) value() const
        requires(!erased)
    {
        return details::scalar_data_value<T>(value_);
    }

    decltype(auto) operator*() const
        requires(!erased)
    {
        return value();
    }

    auto operator->() const
        requires(!erased && details::scalar_value_supports_arrow<T>)
    {
        return details::scalar_value_arrow<T>(value());
    }

    const ScalarType &type() const noexcept { return value_.runtime_type().type(); }
    const ScalarType &concrete_type() const { return value_.concrete_type(); }
    const ScalarRuntimeType &runtime_type() const noexcept { return value_.runtime_type(); }
    const void *data() const noexcept { return value_.data(); }

    std::size_t hash() const
        requires supports_hash
    {
        return value_.hash();
    }

    template <typename Other>
        requires requires(const Other &other) { details::scalar_data(other); } && supports_equality
    bool equals(const Other &other) const {
        return value_.equals(details::scalar_data(other));
    }

    template <typename Visitor, typename... Arguments>
        requires ddv::SerialVisitorType<std::remove_cvref_t<Visitor>>
    auto visit(Visitor &&visitor, Arguments &&...arguments) const;

    // Dispatch this scalar to a reusable visitor mux. Providers use this when they own the mux lifecycle.
    void accept(ScalarVisitTypes &visitor) const;

    template <typename Function, typename... Functions>
    decltype(auto) visit(Function &&function, Functions &&...functions) const {
        return visit(ddv::serial{std::forward<Function>(function), std::forward<Functions>(functions)...});
    }

    using scalar_type = T;

    template <typename Stored>
        requires(details::concrete_scalar_storage_matches<T, Stored>())
    [[nodiscard]] static Scalar from(const Stored &value) noexcept {
        return Scalar{cpp_scalar_runtime_type<T>().borrow(std::addressof(value))};
    }

    template <typename Stored>
        requires(details::concrete_scalar_storage_matches<T, Stored>())
    static Scalar from(const Stored &&) = delete;

    template <typename Value>
        requires erased
    [[nodiscard]] static Scalar from(const details::scalar_stored_t<Value> &value) noexcept {
        return Scalar{cpp_scalar_runtime_type<Value>().borrow(std::addressof(value))};
    }

    template <typename Value>
        requires erased
    static Scalar from(details::scalar_stored_t<Value> &&) = delete;

    template <typename Source> [[nodiscard]] static Scalar from(const Scalar<Source> &value) noexcept {
        return Scalar{details::scalar_data(value)};
    }

    template <typename Source> static Scalar from(const Scalar<Source> &&) = delete;

    template <typename Source> [[nodiscard]] static Scalar from(const ScalarValue<Source> &value) noexcept {
        return Scalar{details::scalar_data(value)};
    }

    template <typename Source> static Scalar from(const ScalarValue<Source> &&) = delete;

    // Borrow an existing runtime descriptor without changing its representation or ownership mode.
    [[nodiscard]] static Scalar from(const ScalarData &value) noexcept
        requires std::same_as<T, void>
    {
        return Scalar{value};
    }

    [[nodiscard]] static Scalar from(const ScalarRuntimeType &runtime_type, const void *data) noexcept {
        return Scalar{runtime_type.borrow(data)};
    }

  private:
    template <typename> friend class Scalar;
    template <typename> friend class ScalarValue;
    template <typename U> friend const details::ScalarData &details::scalar_data(const Scalar<U> &) noexcept;

    explicit Scalar(details::ScalarData value) noexcept : value_{value} {}

    details::ScalarData value_;
};

} // namespace hg

#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/bundle/scalar.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/set/scalar.hpp>
#include <hg/scalar/struct/scalar.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/scalar/enum/scalar.hpp>

namespace hg {

template <typename T> void Scalar<T>::accept(ScalarVisitTypes &types) const {
    const auto &semantic_type = type();
    semantic_type.visit(
        [&]<typename RuntimeType>(const RuntimeType *runtime_type) {
            if constexpr (std::same_as<RuntimeType, BuiltinScalarType>) {
                runtime_type->visit_builtin_type([&]<typename Builtin>() {
                    auto typed = Scalar<Builtin>::from(*this);
                    types.visit(&typed);
                });
            } else if constexpr (std::same_as<RuntimeType, ScalarType>) {
                auto typed = Scalar<>::from(*this);
                types.visit(&typed);
            } else if constexpr (requires { typename RuntimeType::generic_scalar_view; }) {
                using View = typename RuntimeType::generic_scalar_view;
                auto typed = View::from(*this);
                types.visit(&typed);
            }
        },
        ddv::noop);
}

template <typename T>
template <typename Visitor, typename... Arguments>
    requires ddv::SerialVisitorType<std::remove_cvref_t<Visitor>>
auto Scalar<T>::visit(Visitor &&visitor, Arguments &&...arguments) const {
    auto dispatch = ddv::make_visitable_visitor<ScalarVisitTypes>(
        std::forward_as_tuple(std::forward<Arguments>(arguments)...), std::forward<Visitor>(visitor));
    auto &types = static_cast<ScalarVisitTypes &>(dispatch);
    accept(types);
    if constexpr (!decltype(dispatch)::is_result_void) {
        return *dispatch;
    }
}

namespace details {

template <typename T> const ScalarData &scalar_data(const Scalar<T> &value) noexcept {
    return value.value_;
}

} // namespace details

static_assert(sizeof(Scalar<int>) == 2 * sizeof(void *));

} // namespace hg
