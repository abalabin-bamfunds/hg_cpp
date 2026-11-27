#pragma once

#include <hg/literal/time_series_literal.hpp>
#include <hg/literal/sentinel.hpp>
#include <hg/scalar/value.hpp>

#include <array>
#include <deque>
#include <variant>
#include <vector>

namespace hg::browser {

class BrowserLiteralBuilder {
  public:
    BrowserLiteralBuilder() = default;
    BrowserLiteralBuilder(const BrowserLiteralBuilder &) = delete;
    BrowserLiteralBuilder &operator=(const BrowserLiteralBuilder &) = delete;

    literal::TimeSeriesLiteral scalar(ScalarValue<> value);
    literal::TimeSeriesLiteral sequence(std::vector<literal::TimeSeriesLiteral> values);
    literal::TimeSeriesLiteral pair(literal::TimeSeriesLiteral first, literal::TimeSeriesLiteral second);
    literal::TimeSeriesLiteral removed(const literal::TimeSeriesLiteral &value);
    literal::TimeSeriesLiteral tagged(const literal::Sentinel &sentinel, const literal::TimeSeriesLiteral &value);

  private:
    struct TaggedEntry {
        // TaggedLiteral refers to argument, so this entry cannot move after construction.
        TaggedEntry(const literal::Sentinel &sentinel, const literal::TimeSeriesLiteral &value)
            : argument(value), tagged{sentinel(argument)} {}
        TaggedEntry(const TaggedEntry &) = delete;
        TaggedEntry &operator=(const TaggedEntry &) = delete;
        TaggedEntry(TaggedEntry &&) = delete;
        TaggedEntry &operator=(TaggedEntry &&) = delete;

        literal::TimeSeriesLiteral argument;
        literal::TaggedLiteral tagged;
    };

    using Entry = std::variant<ScalarValue<>, std::vector<literal::TimeSeriesLiteral>,
                               std::array<literal::TimeSeriesLiteral, 2>, TaggedEntry>;

    std::deque<Entry> entries_;
};

} // namespace hg::browser
