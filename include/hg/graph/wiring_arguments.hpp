#pragma once

#include <hg/graph/details/wiring_argument_descriptor.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/type/signature.hpp>

#include <cstddef>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace hg {

class WiringArguments {
  public:
    using ScalarReadFunction = void (*)(void *, std::size_t, Scalar<>);

    WiringArguments(const Signature &signature, const TypeMap &type_map,
                    std::span<const details::WiringArgumentDescriptor> arguments,
                    void *scalar_read_context = nullptr,
                    ScalarReadFunction scalar_read = nullptr) noexcept
        : signature_{&signature}, type_map_{&type_map}, arguments_{arguments},
          scalar_read_context_{scalar_read_context}, scalar_read_{scalar_read} {}

    // Return a borrowed view with the same descriptors and scalar-read tracking, bound to another type map.
    WiringArguments with_type_map(const TypeMap &type_map) const noexcept {
        return {*signature_, type_map, arguments_, scalar_read_context_, scalar_read_};
    }

    std::size_t size() const noexcept { return arguments_.size(); }

    util::symbol argument_name(std::size_t index) const {
        const auto mode = arguments_[index].variadic_mode();
        if (mode == details::VariadicMode::none) {
            return signature_->parameter(index).name;
        }
        if (mode == details::VariadicMode::positional) {
            return util::symbol{std::to_string(index)};
        }
        return *arguments_[index].name();
    }

    std::size_t argument_index(util::symbol name) const { return find_argument(name.text()); }

    std::size_t argument_index(std::string_view name) const { return find_argument(name); }

    bool present(std::size_t index) const noexcept { return arguments_[index].present(); }

    bool present(util::symbol name) const { return present(argument_index(name)); }

    bool present(std::string_view name) const { return present(argument_index(name)); }

    InputActivity input_activity(std::size_t index) const noexcept {
        return signature_->parameter(index).activity == InputActivity::passive ||
                       arguments_[index].annotations().passive
                   ? InputActivity::passive
                   : InputActivity::active;
    }

    InputActivity input_activity(util::symbol name) const { return input_activity(argument_index(name)); }

    InputActivity input_activity(std::string_view name) const { return input_activity(argument_index(name)); }

    const Type &original_type(std::size_t index) const {
        if (&arguments_[index].type() == &untyped_absent_scalar_type() &&
            arguments_[index].variadic_mode() == details::VariadicMode::none) {
            return signature_->parameter(index).type->resolve(*type_map_);
        }
        return arguments_[index].type();
    }

    const Type &original_type(util::symbol name) const { return original_type(argument_index(name)); }

    const Type &original_type(std::string_view name) const { return original_type(argument_index(name)); }

    const Type &resolved_type(std::size_t index) const {
        if (arguments_[index].variadic_mode() != details::VariadicMode::none) {
            return original_type(index);
        }
        return signature_->parameter(index).type->resolve(*type_map_);
    }

    const Type &resolved_type(util::symbol name) const { return resolved_type(argument_index(name)); }

    const Type &resolved_type(std::string_view name) const { return resolved_type(argument_index(name)); }

    const TimeSeriesType *resolved_output_type() const {
        if (!signature_->has_output()) {
            return nullptr;
        }
        return type_cast<TimeSeriesType>(&signature_->output()->resolve(*type_map_));
    }

    const TypeMap &type_map() const noexcept { return *type_map_; }

    std::optional<Scalar<>> scalar(std::size_t index) const {
        const auto &argument = arguments_[index];
        if (!argument.is_scalar() || !argument.present()) {
            return std::nullopt;
        }

        auto value = *argument.scalar();
        if (scalar_read_ != nullptr) {
            scalar_read_(scalar_read_context_, index, value);
        }
        return value;
    }

    std::optional<Scalar<>> scalar(util::symbol name) const { return scalar(argument_index(name)); }

    std::optional<Scalar<>> scalar(std::string_view name) const { return scalar(argument_index(name)); }

    const GraphArgument *graph(std::size_t index) const noexcept { return arguments_[index].graph(); }

    const GraphArgument *graph(util::symbol name) const { return graph(argument_index(name)); }

    const GraphArgument *graph(std::string_view name) const { return graph(argument_index(name)); }

  private:
    std::size_t find_argument(std::string_view name) const {
        for (auto index = std::size_t{}; index < arguments_.size(); ++index) {
            if (argument_name(index).text() == name) {
                return index;
            }
        }

        throw std::out_of_range{"unknown wiring argument"};
    }

    const Signature *signature_;
    const TypeMap *type_map_;
    std::span<const details::WiringArgumentDescriptor> arguments_;
    void *scalar_read_context_;
    ScalarReadFunction scalar_read_;
};

} // namespace hg
