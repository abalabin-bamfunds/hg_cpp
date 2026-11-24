#pragma once

#include <hg/literal/owned_storage.hpp>
#include <hg/literal/scalar_literal.hpp>
#include <hg/util/named_argument.hpp>

#include <concepts>
#include <initializer_list>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>

namespace hg {

// Owns the scalar values referenced by a literal tree.
class Literal {
  public:
    Literal() : storage_{std::make_shared<details::OwnedLiteralStorage>()}, value_(storage_->copy_sequence({})) {}

    Literal(const literal::ScalarLiteral &value)
        : storage_{std::make_shared<details::OwnedLiteralStorage>()}, value_(storage_->copy(value)) {}

    template <typename Source>
        requires(!std::same_as<std::remove_cvref_t<Source>, Literal> &&
                 !std::same_as<std::remove_cvref_t<Source>, literal::ScalarLiteral> &&
                 std::constructible_from<literal::ScalarLiteral, Source &&>)
    Literal(Source &&source) : Literal(literal::ScalarLiteral(std::forward<Source>(source))) {}

    Literal(std::initializer_list<literal::ScalarLiteral> values)
        : storage_{std::make_shared<details::OwnedLiteralStorage>()},
          value_(storage_->copy_sequence(std::span<const literal::ScalarLiteral>{values.begin(), values.size()})) {}

    const literal::ScalarLiteral &value() const noexcept { return value_; }

  private:
    std::shared_ptr<details::OwnedLiteralStorage> storage_;
    literal::ScalarLiteral value_;
};

} // namespace hg

namespace hg::details {

template <util::compile_time_string Name>
auto compile_time_name<Name>::operator=(std::initializer_list<literal::ScalarLiteral> values)
    -> named_argument<Name, hg::Literal> {
    return {hg::Literal(values)};
}

template <util::compile_time_string Name>
auto compile_time_name<Name>::operator=(std::initializer_list<literal::ScalarLiteral> values) const
    -> named_argument<Name, hg::Literal> {
    return {hg::Literal(values)};
}

} // namespace hg::details
