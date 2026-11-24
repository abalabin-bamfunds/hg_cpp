#pragma once

#include <hg/graph/requirement.hpp>
#include <hg/graph/wiring_arguments.hpp>

#include <nanobind/nanobind.h>

#include <atomic>
#include <memory>
#include <optional>
#include <stdexcept>

namespace hg::python {

class PythonWiringArgumentsView {
  public:
    explicit PythonWiringArgumentsView(const WiringArguments &arguments)
        : scope_{std::make_shared<Scope>(arguments)} {}

    void expire() const noexcept { scope_->active = false; }
    const WiringArguments &arguments() const {
        if (!scope_->active.load(std::memory_order_acquire)) {
            throw std::runtime_error{"a Python wiring-requirement view expired after its callback"};
        }
        return *scope_->arguments;
    }

  private:
    struct Scope {
        explicit Scope(const WiringArguments &arguments) : arguments{&arguments} {}

        const WiringArguments *arguments;
        std::atomic_bool active{true};
    };

    std::shared_ptr<Scope> scope_;
};

RequirementResult python_requirement(nanobind::handle function, const WiringArguments &arguments);

} // namespace hg::python
