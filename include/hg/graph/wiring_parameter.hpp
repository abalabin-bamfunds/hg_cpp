#pragma once

#include <hg/allocator.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/util/named_argument.hpp>
#include <hg/util/reflection.hpp>

#include <concepts>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg {

struct positional_only_t {};
inline constexpr positional_only_t positional_only{};

namespace details {

template <typename T>
inline constexpr bool wiring_parameter_default =
    supported_scalar_argument<T> || is_type_of_v<T> ||
    std::same_as<std::remove_cvref_t<T>, AutoResolve> ||
    std::same_as<std::remove_cvref_t<T>, std::nullopt_t> || supported_optional_scalar_argument<T> ||
    supported_scalar_value_argument<T> || graph_scalar_view_argument<T> ||
    std::same_as<std::remove_cvref_t<T>, Literal>;

} // namespace details

class WiringParameter {
  public:
    template <util::compile_time_string Name>
    WiringParameter(details::compile_time_name<Name>) : name_{Name.view()} {}

    template <util::compile_time_string Name>
    WiringParameter(details::compile_time_name<Name>, positional_only_t)
        : name_{Name.view()}, positional_only_{true} {}

    template <util::compile_time_string Name, typename Value>
        requires details::wiring_parameter_default<Value>
    WiringParameter(details::named_argument<Name, Value> &&value)
        : name_{Name.view()}, default_argument_{make_default(std::move(value.value))} {}

    template <util::compile_time_string Name, typename Value>
        requires details::wiring_parameter_default<Value>
    WiringParameter(const details::named_argument<Name, Value> &value)
        : name_{Name.view()}, default_argument_{make_default(value.value)} {}

    template <util::compile_time_string Name, typename Value>
        requires details::wiring_parameter_default<Value>
    WiringParameter(details::named_argument<Name, Value> &&value, positional_only_t)
        : name_{Name.view()}, default_argument_{make_default(std::move(value.value))}, positional_only_{true} {}

    template <util::compile_time_string Name, typename Value>
        requires details::wiring_parameter_default<Value>
    WiringParameter(const details::named_argument<Name, Value> &value, positional_only_t)
        : name_{Name.view()}, default_argument_{make_default(value.value)}, positional_only_{true} {}

    WiringParameter(std::string_view name) : name_{name} {}
    WiringParameter(std::string_view name, positional_only_t) : name_{name}, positional_only_{true} {}
    WiringParameter(const char *name) : name_{name} {}
    WiringParameter(std::string_view name, WiringArgument argument)
        : name_{name}, default_argument_{store_default(std::move(argument))} {}

    WiringParameter(std::string_view name, WiringArgument argument, positional_only_t)
        : name_{name}, default_argument_{store_default(std::move(argument))}, positional_only_{true} {}

    template <typename Value>
        requires details::wiring_parameter_default<Value>
    WiringParameter(std::string_view name, Value &&value)
        : name_{name}, default_argument_{make_default(std::forward<Value>(value))} {}

    template <typename Value>
        requires details::wiring_parameter_default<Value>
    WiringParameter(std::string_view name, Value &&value, positional_only_t)
        : name_{name}, default_argument_{make_default(std::forward<Value>(value))}, positional_only_{true} {}

    util::symbol name() const noexcept { return name_; }
    const std::shared_ptr<const WiringArgument> &default_argument() const noexcept { return default_argument_; }
    bool is_positional_only() const noexcept { return positional_only_; }

  private:
    template <typename Value>
        requires details::wiring_parameter_default<Value>
    std::shared_ptr<const WiringArgument> make_default(Value &&value) {
        return store_default(WiringArgument{name_, std::forward<Value>(value)});
    }

    std::shared_ptr<const WiringArgument> store_default(WiringArgument argument) {
        if (!argument.is_scalar()) {
            throw std::invalid_argument{"a wiring parameter default must be a scalar value"};
        }
        argument.set_name(name_);
        auto memory = allocator{};
        argument = argument.clone(memory);
        return std::make_shared<const WiringArgument>(std::move(argument));
    }

    util::symbol name_;
    std::shared_ptr<const WiringArgument> default_argument_;
    bool positional_only_{};
};

namespace details {

template <typename Defaults, std::size_t... Index>
std::vector<WiringParameter> aggregate_wiring_parameters(const Defaults &defaults,
                                                         std::index_sequence<Index...>) {
    const auto members = util::aggregate_members(defaults);
    return {WiringParameter{util::aggregate_member_names<Defaults>[Index], std::get<Index>(members)}...};
}

template <typename Defaults>
std::vector<WiringParameter> aggregate_wiring_parameters(const Defaults &defaults) {
    return aggregate_wiring_parameters(
        defaults, std::make_index_sequence<util::aggregate_member_count<Defaults>>{});
}

} // namespace details

} // namespace hg
