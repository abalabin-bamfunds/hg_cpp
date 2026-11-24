#include "evaluation_profiler_report.hpp"

#include <hg/evaluation_profiler_report.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/python/callback_scope.hpp>
#include <hg/python/object.hpp>
#include <hg/python/scalar_conversion.hpp>

#include <nanobind/stl/chrono.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/string_view.h>

#include <Python.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace hg::python {
namespace {

namespace nb = nanobind;
using namespace nanobind::literals;

class CallbackView {
  public:
    CallbackView(std::shared_ptr<CallbackLifetime> lifetime, std::uint64_t generation) noexcept
        : lifetime_{std::move(lifetime)}, generation_{generation} {}

    void require_active() const {
        if (!lifetime_ || !lifetime_->active(generation_)) {
            throw std::runtime_error{"profiler report views are only valid during their callback"};
        }
    }

    const std::shared_ptr<CallbackLifetime> &lifetime() const noexcept { return lifetime_; }
    std::uint64_t generation() const noexcept { return generation_; }

  private:
    std::shared_ptr<CallbackLifetime> lifetime_;
    std::uint64_t generation_;
};

class PythonProfilerNode {
  public:
    PythonProfilerNode(EvaluationProfilerNodeView view, std::shared_ptr<CallbackLifetime> lifetime,
                       std::uint64_t generation) noexcept
        : callback_{std::move(lifetime), generation}, view_{view} {}

    std::uint32_t node_index() const {
        callback_.require_active();
        return view_.node_index();
    }

    std::uint64_t evaluations() const {
        callback_.require_active();
        return view_.evaluations();
    }

    std::uint64_t checkpoint_ticks() const {
        callback_.require_active();
        return view_.checkpoint_ticks();
    }

  private:
    CallbackView callback_;
    EvaluationProfilerNodeView view_;
};

template <typename RANGE, typename ITEM_VIEW, typename ITEM>
class PythonProfilerIterator {
  public:
    PythonProfilerIterator(RANGE range, std::shared_ptr<CallbackLifetime> lifetime, std::uint64_t generation)
        : callback_{std::move(lifetime), generation}, range_{range}, current_{range.begin()} {}

    PythonProfilerIterator &iter() {
        callback_.require_active();
        return *this;
    }

    ITEM next() {
        callback_.require_active();
        const auto end = range_.end();
        if (current_ == end) {
            throw nb::stop_iteration();
        }
        const ITEM_VIEW view = *current_;
        ++current_;
        return ITEM{view, callback_.lifetime(), callback_.generation()};
    }

  private:
    CallbackView callback_;
    RANGE range_;
    typename RANGE::iterator current_;
};

template <typename RANGE, typename ITEM_VIEW, typename ITEM>
class PythonProfilerRange {
  public:
    PythonProfilerRange(RANGE range, std::shared_ptr<CallbackLifetime> lifetime,
                        std::uint64_t generation) noexcept
        : callback_{std::move(lifetime), generation}, range_{range} {}

    PythonProfilerIterator<RANGE, ITEM_VIEW, ITEM> iter() const {
        callback_.require_active();
        return PythonProfilerIterator<RANGE, ITEM_VIEW, ITEM>{range_, callback_.lifetime(), callback_.generation()};
    }

    std::size_t size() const {
        callback_.require_active();
        return range_.size();
    }

  private:
    CallbackView callback_;
    RANGE range_;
};

using PythonProfilerNodeIterator =
    PythonProfilerIterator<EvaluationProfilerNodeRange, EvaluationProfilerNodeView, PythonProfilerNode>;
using PythonProfilerNodeRange =
    PythonProfilerRange<EvaluationProfilerNodeRange, EvaluationProfilerNodeView, PythonProfilerNode>;

class PythonProfilerGraph {
  public:
    PythonProfilerGraph(EvaluationProfilerGraphView view, std::shared_ptr<CallbackLifetime> lifetime,
                        std::uint64_t generation) noexcept
        : callback_{std::move(lifetime), generation}, view_{view} {}

    std::uint64_t graph_id() const {
        callback_.require_active();
        return view_.graph_id().value;
    }

    std::uint64_t parent_graph_id() const {
        callback_.require_active();
        return view_.parent_graph_id().value;
    }

    nb::object parent_index() const {
        callback_.require_active();
        if (const auto index = view_.parent_index()) {
            return nb::cast(*index);
        }
        return nb::none();
    }

    std::uint32_t owner_node_index() const {
        callback_.require_active();
        return view_.owner_node_index();
    }

    std::uint64_t evaluations() const {
        callback_.require_active();
        return view_.evaluations();
    }

    std::uint64_t checkpoint_ticks() const {
        callback_.require_active();
        return view_.checkpoint_ticks();
    }

    nb::object label() const {
        callback_.require_active();
        const auto value = view_.label();
        return value ? scalar_conversions().to_python(*value) : nb::none();
    }

    PythonProfilerNodeRange nodes() const {
        callback_.require_active();
        return PythonProfilerNodeRange{view_.nodes(), callback_.lifetime(), callback_.generation()};
    }

    std::string wiring_path(std::size_t node_index) const {
        callback_.require_active();
        const auto &compiled = view_.compiled_graph();
        if (node_index >= compiled.node_count()) {
            throw nb::index_error();
        }
        return compiled.wiring_path(node_index).text();
    }

  private:
    CallbackView callback_;
    EvaluationProfilerGraphView view_;
};

using PythonProfilerGraphIterator =
    PythonProfilerIterator<EvaluationProfilerGraphRange, EvaluationProfilerGraphView, PythonProfilerGraph>;
using PythonProfilerGraphRange =
    PythonProfilerRange<EvaluationProfilerGraphRange, EvaluationProfilerGraphView, PythonProfilerGraph>;

class PythonProfilerInterval {
  public:
    PythonProfilerInterval(const EvaluationProfilerInterval &view, std::shared_ptr<CallbackLifetime> lifetime,
                           std::uint64_t generation) noexcept
        : callback_{std::move(lifetime), generation}, view_{view} {}

    EvaluationTime start() const {
        callback_.require_active();
        return view_.start();
    }

    EvaluationTime end() const {
        callback_.require_active();
        return view_.end();
    }

    bool final() const {
        callback_.require_active();
        return view_.final();
    }

    double nanoseconds_per_tick() const {
        callback_.require_active();
        return view_.nanoseconds_per_tick();
    }

    PythonProfilerGraphRange graphs() const {
        callback_.require_active();
        return PythonProfilerGraphRange{view_.graphs(), callback_.lifetime(), callback_.generation()};
    }

    const EvaluationProfilerInterval &view() const {
        callback_.require_active();
        return view_;
    }

  private:
    CallbackView callback_;
    EvaluationProfilerInterval view_;
};

nb::list report_rows(const EvaluationProfilerReport &report) {
    auto result = nb::list{};
    for (const auto &row : report.rows()) {
        auto value = nb::dict{};
        if (row.parent_index) {
            value["parent_index"] = *row.parent_index;
        } else {
            value["parent_index"] = nb::none();
        }
        value["name"] = row.name.text();
        value["path"] = row.path;
        value["evaluations"] = row.evaluations;
        value["own_nanoseconds"] = row.own_nanoseconds;
        value["total_nanoseconds"] = row.total_nanoseconds;
        result.append(std::move(value));
    }
    return result;
}

} // namespace

void bind_evaluation_profiler_reports(nb::module_ &module) {
    nb::class_<PythonProfilerNode>(module, "EvaluationProfilerNodeView")
        .def_prop_ro("node_index", &PythonProfilerNode::node_index)
        .def_prop_ro("evaluations", &PythonProfilerNode::evaluations)
        .def_prop_ro("checkpoint_ticks", &PythonProfilerNode::checkpoint_ticks);

    nb::class_<PythonProfilerNodeIterator>(module, "_EvaluationProfilerNodeIterator")
        .def("__iter__", &PythonProfilerNodeIterator::iter, nb::rv_policy::reference)
        .def("__next__", &PythonProfilerNodeIterator::next);

    nb::class_<PythonProfilerNodeRange>(module, "EvaluationProfilerNodeRange")
        .def("__iter__", &PythonProfilerNodeRange::iter)
        .def("__len__", &PythonProfilerNodeRange::size);

    nb::class_<PythonProfilerGraph>(module, "EvaluationProfilerGraphView")
        .def_prop_ro("graph_id", &PythonProfilerGraph::graph_id)
        .def_prop_ro("parent_graph_id", &PythonProfilerGraph::parent_graph_id)
        .def_prop_ro("parent_index", &PythonProfilerGraph::parent_index)
        .def_prop_ro("owner_node_index", &PythonProfilerGraph::owner_node_index)
        .def_prop_ro("evaluations", &PythonProfilerGraph::evaluations)
        .def_prop_ro("checkpoint_ticks", &PythonProfilerGraph::checkpoint_ticks)
        .def_prop_ro("label", &PythonProfilerGraph::label)
        .def("nodes", &PythonProfilerGraph::nodes)
        .def("wiring_path", &PythonProfilerGraph::wiring_path, "node_index"_a);

    nb::class_<PythonProfilerGraphIterator>(module, "_EvaluationProfilerGraphIterator")
        .def("__iter__", &PythonProfilerGraphIterator::iter, nb::rv_policy::reference)
        .def("__next__", &PythonProfilerGraphIterator::next);

    nb::class_<PythonProfilerGraphRange>(module, "EvaluationProfilerGraphRange")
        .def("__iter__", &PythonProfilerGraphRange::iter)
        .def("__len__", &PythonProfilerGraphRange::size);

    nb::class_<PythonProfilerInterval>(module, "EvaluationProfilerInterval")
        .def_prop_ro("start", &PythonProfilerInterval::start)
        .def_prop_ro("end", &PythonProfilerInterval::end)
        .def_prop_ro("final", &PythonProfilerInterval::final)
        .def_prop_ro("nanoseconds_per_tick", &PythonProfilerInterval::nanoseconds_per_tick)
        .def("graphs", &PythonProfilerInterval::graphs);

    nb::class_<EvaluationProfilerReport>(module, "EvaluationProfilerReport")
        .def(nb::new_([](const PythonProfilerInterval &interval, bool nested_labels) {
                 return new EvaluationProfilerReport{
                     interval.view(), EvaluationProfilerReportOptions{.nested_labels = nested_labels}};
             }),
             "interval"_a, "nested_labels"_a = false)
        .def("rows", &report_rows)
        .def("text", &EvaluationProfilerReport::text)
        .def("__str__", &EvaluationProfilerReport::text);
}

void add_evaluation_profiler_report(EvaluationProfiler &profiler, std::chrono::microseconds every,
                                   nb::handle callback) {
    if (PyCallable_Check(callback.ptr()) == 0) {
        throw std::invalid_argument{"evaluation profiler report callback must be callable"};
    }

    auto callback_object = Object{callback};
    auto lifetime = std::make_shared<CallbackLifetime>();
    profiler.add_report(every, [callback_object = std::move(callback_object), lifetime](const auto &interval) {
        auto gil = nb::gil_scoped_acquire{};
        Object::drain_deferred_releases();
        auto scope = CallbackScope{*lifetime};

        auto view = PythonProfilerInterval{interval, lifetime, scope.generation()};
        auto argument = nb::cast(std::move(view));
        nb::borrow<nb::object>(callback_object.get())(argument);
    });
}

} // namespace hg::python
