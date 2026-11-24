#include <hg/browser/browser_literal.hpp>

namespace hg::browser {

literal::TimeSeriesLiteral BrowserLiteralBuilder::scalar(ScalarValue<> value) {
    entries_.emplace_back();
    auto &entry = entries_.back();
    entry.scalar.emplace(std::move(value));
    return literal::TimeSeriesLiteral(*entry.scalar);
}

literal::TimeSeriesLiteral BrowserLiteralBuilder::sequence(std::vector<literal::TimeSeriesLiteral> values) {
    entries_.emplace_back();
    auto &entry = entries_.back();
    entry.children = std::move(values);
    return literal::TimeSeriesLiteral(std::span<const literal::TimeSeriesLiteral>{entry.children});
}

literal::TimeSeriesLiteral BrowserLiteralBuilder::removed(const literal::TimeSeriesLiteral &value) {
    return tagged(literal::REMOVED, value);
}

literal::TimeSeriesLiteral BrowserLiteralBuilder::tagged(const literal::Sentinel &sentinel,
                                                         const literal::TimeSeriesLiteral &value) {
    entries_.emplace_back();
    auto &entry = entries_.back();
    entry.children.push_back(value);
    entry.tagged.emplace(sentinel(entry.children.front()));
    return literal::TimeSeriesLiteral(*entry.tagged);
}

} // namespace hg::browser
