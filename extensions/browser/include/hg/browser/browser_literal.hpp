#pragma once

#include <hg/literal/time_series_literal.hpp>
#include <hg/literal/sentinel.hpp>
#include <hg/scalar/value.hpp>

#include <deque>
#include <optional>
#include <vector>

namespace hg::browser {

class BrowserLiteralBuilder {
  public:
    BrowserLiteralBuilder() = default;
    BrowserLiteralBuilder(const BrowserLiteralBuilder &) = delete;
    BrowserLiteralBuilder &operator=(const BrowserLiteralBuilder &) = delete;

    literal::TimeSeriesLiteral scalar(ScalarValue<> value);
    literal::TimeSeriesLiteral sequence(std::vector<literal::TimeSeriesLiteral> values);
    literal::TimeSeriesLiteral removed(const literal::TimeSeriesLiteral &value);
    literal::TimeSeriesLiteral tagged(const literal::Sentinel &sentinel, const literal::TimeSeriesLiteral &value);

  private:
    struct Entry {
        std::optional<ScalarValue<>> scalar;
        std::optional<literal::TaggedLiteral> tagged;
        std::vector<literal::TimeSeriesLiteral> children;
    };

    std::deque<Entry> entries_;
};

} // namespace hg::browser
