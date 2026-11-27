#include <hg/browser/browser_literal.hpp>

#include <array>

namespace hg::browser {

literal::TimeSeriesLiteral BrowserLiteralBuilder::scalar(ScalarValue<> value) {
    auto &entry = entries_.emplace_back(std::in_place_type<ScalarValue<>>, std::move(value));
    return literal::TimeSeriesLiteral(std::get<ScalarValue<>>(entry));
}

literal::TimeSeriesLiteral BrowserLiteralBuilder::sequence(std::vector<literal::TimeSeriesLiteral> values) {
    auto &entry = entries_.emplace_back(std::in_place_type<std::vector<literal::TimeSeriesLiteral>>,
                                        std::move(values));
    const auto &children = std::get<std::vector<literal::TimeSeriesLiteral>>(entry);
    return literal::TimeSeriesLiteral(std::span<const literal::TimeSeriesLiteral>{children});
}

literal::TimeSeriesLiteral BrowserLiteralBuilder::pair(literal::TimeSeriesLiteral first,
                                                       literal::TimeSeriesLiteral second) {
    auto &entry = entries_.emplace_back(std::in_place_type<std::array<literal::TimeSeriesLiteral, 2>>,
                                        std::array<literal::TimeSeriesLiteral, 2>{first, second});
    const auto &children = std::get<std::array<literal::TimeSeriesLiteral, 2>>(entry);
    return literal::TimeSeriesLiteral(std::span<const literal::TimeSeriesLiteral>{children});
}

literal::TimeSeriesLiteral BrowserLiteralBuilder::removed(const literal::TimeSeriesLiteral &value) {
    return tagged(literal::REMOVED, value);
}

literal::TimeSeriesLiteral BrowserLiteralBuilder::tagged(const literal::Sentinel &sentinel,
                                                         const literal::TimeSeriesLiteral &value) {
    auto &entry = entries_.emplace_back(std::in_place_type<TaggedEntry>, sentinel, value);
    return literal::TimeSeriesLiteral(std::get<TaggedEntry>(entry).tagged);
}

} // namespace hg::browser
