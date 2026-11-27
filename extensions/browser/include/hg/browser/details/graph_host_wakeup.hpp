#pragma once

#include <hg/evaluation_context.hpp>
#include <hg/browser/export.hpp>

#include <functional>
#include <memory>
#include <mutex>
#include <exception>

namespace hg::browser::internal {

class HG_BROWSER_EXPORT GraphHostWakeup {
  public:
    void set_callback(std::function<void()> callback);
    void notify() noexcept;
    void report_failure(std::exception_ptr failure) noexcept;
    std::exception_ptr take_failure() noexcept;
    void close() noexcept;

  private:
    std::mutex mutex_;
    std::function<void()> callback_;
    std::exception_ptr failure_;
    bool closed_{};
};

[[nodiscard]] HG_BROWSER_EXPORT std::shared_ptr<GraphHostWakeup> graph_host_wakeup(EvaluationContext &context);

} // namespace hg::browser::internal
