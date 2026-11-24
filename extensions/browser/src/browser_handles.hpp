#pragma once

#include <hg/browser/browser_values.hpp>

#include <functional>
#include <utility>
#include <vector>

namespace hg::browser::internal {

template <typename Function>
BrowserValueHandle track_handle(std::vector<BrowserValueHandle> &handles, Function &&create) {
    handles.emplace_back();
    try {
        handles.back() = std::invoke(std::forward<Function>(create));
    } catch (...) {
        handles.pop_back();
        throw;
    }
    return handles.back();
}

} // namespace hg::browser::internal
