#pragma once

#include <hg/graph/graph_wiring.hpp>
#include <hg/node/node_template.hpp>
#include <hg/graph/wiring_point.hpp>
#include <hg/python/export.hpp>
#include <hg/python/object.hpp>

#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace hg {
class NodeTemplate;
class WiringArgument;
}

namespace hg::python {

class HG_PYTHON_API PythonWiringLifetime {
  public:
    explicit PythonWiringLifetime(GraphWiring &wiring) noexcept : wiring_{&wiring} {}

    void end() noexcept {
        active_ = false;
        node_templates_.clear();
    }

    bool is_active_for(const GraphWiring &wiring) const noexcept { return active_ && wiring_ == &wiring; }

    const NodeTemplate *node_template(const void *identity) const noexcept {
        const auto found = node_templates_.find(identity);
        return found == node_templates_.end() ? nullptr : &found->second;
    }

    void add_node_template(const void *identity, const NodeTemplate &node_template) {
        node_templates_.emplace(identity, node_template);
    }

    void check(const GraphWiring &wiring) const {
        if (!is_active_for(wiring)) {
            throw std::runtime_error{"a Python wiring point was used outside its graph construction"};
        }
    }

    void check() const {
        if (!active_) {
            throw std::runtime_error{"a Python wiring point was used outside its graph construction"};
        }
    }

    void enter_graph(nanobind::handle function, const WiringPath *path);
    void label_graph();
    void leave_graph() noexcept;
    void observe();

  private:
    struct GraphCall {
        Object code;
        const WiringPath *path{};
        Object frame;
    };

    GraphWiring *wiring_;
    std::unordered_map<const void *, NodeTemplate> node_templates_;
    std::vector<GraphCall> graph_calls_;
    bool active_{true};
};

class HG_PYTHON_API PythonWiringPoint {
  public:
    PythonWiringPoint(WiringPoint point, std::shared_ptr<PythonWiringLifetime> lifetime,
                      bool requires_optional = false, bool requires_valid_items = false)
        : point_{point}, lifetime_{std::move(lifetime)}, requires_optional_{requires_optional},
          requires_valid_items_{requires_valid_items} {
        lifetime_->observe();
    }

    WiringPoint get(const GraphWiring &wiring) const {
        lifetime_->check(wiring);
        return point_;
    }

    WiringArgument argument(const GraphWiring &wiring) const;
    nanobind::object copy_with(nanobind::kwargs replacements) const;

    PythonWiringPoint as_optional() const;
    PythonWiringPoint as_valid_items() const;

    bool has_output() const {
        lifetime_->check();
        return point_.has_output();
    }

    const TimeSeriesType &type() const {
        lifetime_->check();
        return point_.type();
    }

  private:
    WiringPoint point_;
    std::shared_ptr<PythonWiringLifetime> lifetime_;
    bool requires_optional_{};
    bool requires_valid_items_{};
};

class HG_PYTHON_API PythonWiringScope {
  public:
    explicit PythonWiringScope(GraphWiring &wiring);
    ~PythonWiringScope();

    PythonWiringScope(const PythonWiringScope &) = delete;
    PythonWiringScope &operator=(const PythonWiringScope &) = delete;

    const std::shared_ptr<PythonWiringLifetime> &lifetime() const noexcept { return lifetime_; }
    static std::shared_ptr<PythonWiringLifetime> current();

  private:
    std::shared_ptr<PythonWiringLifetime> lifetime_;
    std::shared_ptr<PythonWiringLifetime> previous_lifetime_;
    bool owner_{};
};

} // namespace hg::python
