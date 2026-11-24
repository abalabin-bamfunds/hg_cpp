#pragma once

#include <hg/evaluation_context.hpp>

#include <cstddef>
#include <exception>
#include <utility>

namespace hg::details {

inline constexpr unsigned char evaluation_exception_capture_section_type{};

struct EvaluationExceptionCapture {
    std::exception_ptr first_exception;

    void record(std::exception_ptr exception) noexcept {
        if (!first_exception) {
            first_exception = std::move(exception);
        }
    }

    void reset_exception() noexcept { first_exception = nullptr; }
};

struct EvaluationExceptionCaptureSection : EvaluationContextSection {
    EvaluationExceptionCapture *capture;
    bool keep_running;
    std::size_t *failure_count;

    EvaluationExceptionCaptureSection(EvaluationExceptionCapture &capture, bool keep_running,
                                      std::size_t *failure_count = nullptr) noexcept
        : EvaluationContextSection{nullptr, &evaluation_exception_capture_section_type},
          capture{&capture}, keep_running{keep_running}, failure_count{failure_count} {}

    static const EvaluationExceptionCaptureSection *find(const EvaluationContext &context) noexcept {
        return static_cast<const EvaluationExceptionCaptureSection *>(
            context.find_section(&evaluation_exception_capture_section_type));
    }
};

} // namespace hg::details
