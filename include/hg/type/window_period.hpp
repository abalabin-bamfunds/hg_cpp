#pragma once

#include <hg/type/type_resolution_error.hpp>
#include <hg/type/variable.hpp>
#include <hg/type/variable_registry.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/util/compile_time_string.hpp>
#include <hg/util/symbol.hpp>

#include <chrono>
#include <concepts>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <variant>

namespace hg {

class TypeMap;
class SizeVariable;
class WindowPeriodParameter;
template <util::compile_time_string Name> struct SizeVariableDeclaration;

namespace details {
template <util::compile_time_string Name> const SizeVariable &window_period_size_variable_instance();
}

enum class WindowPeriodMode : std::uint8_t { count, duration, variable };

class WindowPeriodVariable;

struct WindowPeriod {
    using VariableFactory = const WindowPeriodVariable &(*)();
    using SizeVariableFactory = const SizeVariable &(*)();

    WindowPeriodMode mode{WindowPeriodMode::count};
    std::int64_t value{};
    VariableFactory variable_factory{};
    SizeVariableFactory size_variable_factory{};

    template <std::integral Integer>
    constexpr WindowPeriod(Integer count) : mode{WindowPeriodMode::count} {
        if constexpr (std::is_signed_v<Integer>) {
            if (count < 0) {
                throw std::out_of_range{"window count cannot be negative"};
            }
        }
        if constexpr (std::is_unsigned_v<Integer>) {
            if (count > static_cast<std::make_unsigned_t<std::int64_t>>(std::numeric_limits<std::int64_t>::max())) {
                throw std::out_of_range{"window count exceeds the supported range"};
            }
        }
        value = static_cast<std::int64_t>(count);
    }

    template <typename Rep, typename Ratio>
        requires std::integral<Rep> && (!std::same_as<Rep, bool>)
    constexpr WindowPeriod(std::chrono::duration<Rep, Ratio> duration) : mode{WindowPeriodMode::duration} {
        constexpr auto microseconds_per_second = std::uint64_t{1'000'000};
        constexpr auto divisor = static_cast<std::uint64_t>(
            std::gcd(Ratio::den, static_cast<std::intmax_t>(microseconds_per_second)));
        constexpr auto denominator = static_cast<std::uint64_t>(Ratio::den) / divisor;
        constexpr auto multiplier_factor = microseconds_per_second / divisor;

        using UnsignedRep = std::make_unsigned_t<Rep>;
        const auto count = duration.count();
        const auto negative = [&] {
            if constexpr (std::is_signed_v<Rep>) {
                return count < 0;
            }
            return false;
        }();
        const auto magnitude = [&] {
            const auto unsigned_count = static_cast<UnsignedRep>(count);
            if constexpr (std::is_signed_v<Rep>) {
                if (negative) {
                    return static_cast<std::uint64_t>(static_cast<UnsignedRep>(UnsignedRep{} - unsigned_count));
                }
            }
            return static_cast<std::uint64_t>(unsigned_count);
        }();

        if (magnitude % denominator != 0) {
            throw std::out_of_range{"window duration must have microsecond precision"};
        }
        const auto quotient = magnitude / denominator;
        if (quotient == 0) {
            value = 0;
            return;
        }

        const auto numerator = static_cast<std::uint64_t>(Ratio::num);
        if (numerator > std::numeric_limits<std::uint64_t>::max() / multiplier_factor) {
            throw std::out_of_range{"window duration exceeds the supported range"};
        }
        const auto multiplier = numerator * multiplier_factor;
        const auto limit = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) +
                           static_cast<std::uint64_t>(negative);
        if (quotient > limit / multiplier) {
            throw std::out_of_range{"window duration exceeds the supported range"};
        }
        const auto normalized = quotient * multiplier;
        if (negative) {
            value = normalized == limit ? std::numeric_limits<std::int64_t>::min()
                                        : -static_cast<std::int64_t>(normalized);
        } else {
            value = static_cast<std::int64_t>(normalized);
        }
    }

    constexpr explicit WindowPeriod(VariableFactory factory) noexcept
        : mode{WindowPeriodMode::variable}, variable_factory{factory} {}

    template <util::compile_time_string Name>
    constexpr WindowPeriod(SizeVariableDeclaration<Name>) noexcept
        : mode{WindowPeriodMode::variable},
          size_variable_factory{&details::window_period_size_variable_instance<Name>} {}

    constexpr bool is_resolved() const noexcept { return mode != WindowPeriodMode::variable; }
    constexpr bool is_count() const noexcept { return mode == WindowPeriodMode::count; }
    constexpr bool is_duration() const noexcept { return mode == WindowPeriodMode::duration; }
    constexpr bool is_variable() const noexcept { return mode == WindowPeriodMode::variable; }
    constexpr bool is_size_variable() const noexcept { return mode == WindowPeriodMode::variable && size_variable_factory; }

    const WindowPeriodVariable &variable() const;
    const SizeVariable &size_variable() const;
    friend constexpr bool operator==(const WindowPeriod &left, const WindowPeriod &right) noexcept {
        if (left.mode != right.mode) {
            return false;
        }
        if (left.mode == WindowPeriodMode::variable) {
            return left.variable_factory == right.variable_factory &&
                   left.size_variable_factory == right.size_variable_factory;
        }
        return left.value == right.value;
    }
};

class WindowPeriodVariable final : public Variable {
  public:
    using Variable::Variable;

    [[nodiscard]] bool match(WindowPeriod supplied, TypeMap &type_map) const;
    [[nodiscard]] WindowPeriodParameter resolve(const TypeMap &type_map) const;
};

class WindowPeriodParameter {
    using Value = std::variant<WindowPeriod, const WindowPeriodVariable *, const SizeVariable *>;

  public:
    WindowPeriodParameter() = default;
    WindowPeriodParameter(WindowPeriod period)
        : value_{period.is_size_variable() ? Value{&period.size_variable()}
                  : period.is_variable()   ? Value{&period.variable()}
                                           : Value{period}} {}
    WindowPeriodParameter(const WindowPeriodVariable &variable) : value_{&variable} {}
    WindowPeriodParameter(const SizeVariable &variable) : value_{&variable} {}

    bool is_resolved() const noexcept { return std::holds_alternative<WindowPeriod>(value_); }
    std::optional<WindowPeriod> value() const noexcept {
        if (const auto *period = std::get_if<WindowPeriod>(&value_)) {
            return *period;
        }
        return std::nullopt;
    }
    const WindowPeriodVariable *variable() const noexcept {
        if (const auto *variable = std::get_if<const WindowPeriodVariable *>(&value_)) {
            return *variable;
        }
        return nullptr;
    }

    const SizeVariable *size_variable() const noexcept {
        if (const auto *variable = std::get_if<const SizeVariable *>(&value_)) {
            return *variable;
        }
        return nullptr;
    }
    [[nodiscard]] bool match(WindowPeriod supplied, TypeMap &type_map) const;
    [[nodiscard]] WindowPeriodParameter resolve(const TypeMap &type_map) const;

    bool operator==(const WindowPeriodParameter &) const noexcept = default;

  private:
    Value value_{WindowPeriod{std::int64_t{0}}};
};

template <util::compile_time_string Name> struct WindowPeriodVariableDeclaration;

namespace details {

template <util::compile_time_string Name> const WindowPeriodVariable &window_period_variable_instance();

template <util::compile_time_string Name> const WindowPeriodVariable &window_period_variable_instance() {
    static const auto &variable = VariableRegistry::instance().get_or_create_static<
        WindowPeriodVariableDeclaration<Name>, WindowPeriodVariable>([]() -> const WindowPeriodVariable & {
        static const auto storage = util::static_storage<WindowPeriodVariable>{util::symbol{Name.view()}};
        return storage.get();
    });
    return variable;
}

} // namespace details

template <util::compile_time_string Name>
struct WindowPeriodVariableDeclaration {
    static constexpr auto name = Name;
    constexpr operator WindowPeriod() const noexcept {
        return WindowPeriod{&details::window_period_variable_instance<Name>};
    }
};

template <util::compile_time_string Name>
inline constexpr WindowPeriodVariableDeclaration<Name> window_period_variable{};

inline constexpr auto PERIOD = window_period_variable<"PERIOD">;
inline constexpr auto MIN_PERIOD = window_period_variable<"MIN_PERIOD">;

inline const WindowPeriodVariable &WindowPeriod::variable() const {
    if (!is_variable() || variable_factory == nullptr) {
        throw std::logic_error{"a concrete window period has no variable"};
    }
    return variable_factory();
}

inline const SizeVariable &WindowPeriod::size_variable() const {
    if (!is_size_variable() || size_variable_factory == nullptr) {
        throw std::logic_error{"a window period has no size variable"};
    }
    return size_variable_factory();
}

template <typename Source = void>
struct WindowPeriodArgument : WindowPeriod {
    using source_type = Source;
    using WindowPeriod::WindowPeriod;

    constexpr WindowPeriodArgument(WindowPeriod period) noexcept : WindowPeriod{period} {}

    template <util::compile_time_string Name>
    constexpr WindowPeriodArgument(WindowPeriodVariableDeclaration<Name> source) noexcept
        : WindowPeriod{static_cast<WindowPeriod>(source)} {}

    template <util::compile_time_string Name>
    constexpr WindowPeriodArgument(SizeVariableDeclaration<Name> source) noexcept
        : WindowPeriod{WindowPeriod{source}} {}
};

template <std::integral Integer>
WindowPeriodArgument(Integer) -> WindowPeriodArgument<void>;

template <typename Rep, typename Ratio>
    requires std::integral<Rep> && (!std::same_as<Rep, bool>)
WindowPeriodArgument(std::chrono::duration<Rep, Ratio>) -> WindowPeriodArgument<void>;

WindowPeriodArgument(WindowPeriod) -> WindowPeriodArgument<void>;

template <util::compile_time_string Name>
WindowPeriodArgument(WindowPeriodVariableDeclaration<Name>) -> WindowPeriodArgument<WindowPeriodVariableDeclaration<Name>>;

template <util::compile_time_string Name>
WindowPeriodArgument(SizeVariableDeclaration<Name>) -> WindowPeriodArgument<SizeVariableDeclaration<Name>>;

} // namespace hg

namespace hg::details {

template <typename T> struct is_window_period_variable_declaration : std::false_type {};

template <util::compile_time_string Name>
struct is_window_period_variable_declaration<WindowPeriodVariableDeclaration<Name>> : std::true_type {};

template <typename T>
concept window_period_variable_declaration =
    is_window_period_variable_declaration<std::remove_cv_t<T>>::value;

} // namespace hg::details
