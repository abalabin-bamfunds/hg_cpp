#include <hg/evaluation_profiler_report.hpp>

#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/wiring_path.hpp>
#include <hg/scalar/format.hpp>

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <fmt/format.h>
#include <fmt/ostream.h>
#include <limits>
#include <map>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace hg {
namespace {

struct PathSegment {
    using Label = std::variant<symbol, std::string>;

    symbol name;
    Label label;
    bool quoted{};
    bool runtime{};

    std::strong_ordering operator<=>(const PathSegment &other) const noexcept {
        if (const auto order = name.text() <=> other.name.text(); order != 0) {
            return order;
        }
        if (const auto order = label_text() <=> other.label_text(); order != 0) {
            return order;
        }
        if (const auto order = quoted <=> other.quoted; order != 0) {
            return order;
        }
        return runtime <=> other.runtime;
    }

    bool operator==(const PathSegment &other) const noexcept { return (*this <=> other) == 0; }

    std::string_view label_text() const noexcept {
        if (const auto *value = std::get_if<symbol>(&label)) {
            return value->text();
        }
        return std::get<std::string>(label);
    }
};

using ReportPath = std::vector<PathSegment>;

struct NodeIdentity {
    std::size_t graph_index;
    std::uint32_t node_index;

    auto operator<=>(const NodeIdentity &) const = default;
};

struct ReportEntry {
    EvaluationProfilerReportRow row;
    ReportPath parent_path;
    bool has_parent{};
    bool measured{};
    std::uint64_t own_ticks{};
    std::uint64_t total_ticks{};
};

struct GraphData {
    EvaluationProfilerGraphView view;
    ReportPath prefix;
    bool paths_ready{};
    bool paths_building{};
};

ReportPath wiring_path(const WiringPath &path) {
    auto result = ReportPath{};
    for (auto *section = &path; section != nullptr; section = section->parent) {
        result.push_back({section->name, section->label, false});
    }
    std::ranges::reverse(result);
    return result;
}

std::string path_text(const ReportPath &path) {
    auto result = std::string{};
    for (const auto &segment : path) {
        if (!result.empty()) {
            result += '/';
        }
        result += segment.name.text();
        if (segment.label_text().empty() && !segment.quoted) {
            continue;
        }
        result += '[';
        if (segment.quoted) {
            result += fmt::format("{:?}", segment.label_text());
        } else {
            result += segment.label_text();
        }
        result += ']';
    }
    return result;
}

void write_csv_path(std::ostream &stream, std::string_view path) {
    const auto quoted = path.find_first_of(",\"\r\n") != std::string_view::npos;
    if (quoted) {
        stream.put('"');
    }
    for (const auto character : path) {
        if (character == '"') {
            stream.write("\"\"", 2);
        } else {
            stream.put(character);
        }
    }
    if (quoted) {
        stream.put('"');
    }
}

std::pair<PathSegment::Label, bool> scalar_label(Scalar<> value) {
    auto result = std::pair<PathSegment::Label, bool>{std::string{}, false};
    value.visit(
        [&](const Scalar<symbol> *item) { result = {item->value(), true}; },
        [&](const Scalar<string> *item) { result = {std::string{item->value()}, true}; },
        [&](const auto *) { result = {fmt::format("{}", value), false}; }, ddv::noop);
    return result;
}

std::uint64_t nanoseconds(std::uint64_t ticks, double nanoseconds_per_tick) {
    const auto converted = static_cast<long double>(ticks) * nanoseconds_per_tick;
    if (converted >= std::numeric_limits<std::uint64_t>::max()) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return static_cast<std::uint64_t>(converted);
}

} // namespace

EvaluationProfilerReport::EvaluationProfilerReport(const EvaluationProfilerInterval &interval,
                                                   EvaluationProfilerReportOptions options) {
    auto graphs = std::vector<GraphData>{};
    for (const auto graph : interval.graphs()) {
        graphs.push_back({.view = graph});
    }

    const auto graph_prefix = [&](auto &&self, std::size_t graph_index) -> const ReportPath & {
        auto &graph = graphs[graph_index];
        if (graph.paths_ready) {
            return graph.prefix;
        }
        if (graph.paths_building) {
            throw std::logic_error{"evaluation profiler graph ownership contains a cycle"};
        }
        graph.paths_building = true;
        if (const auto parent_index = graph.view.parent_index()) {
            auto &parent_graph = graphs[*parent_index];
            (void)self(self, *parent_index);
            const auto owner_path = wiring_path(
                parent_graph.view.compiled_graph().wiring_path(graph.view.owner_node_index()));
            graph.prefix = parent_graph.prefix;
            graph.prefix.insert(graph.prefix.end(), owner_path.begin(), owner_path.end());
            if (options.nested_labels) {
                if (const auto label = graph.view.label()) {
                    using namespace hg::util::literals;
                    auto [label_text, quoted] = scalar_label(*label);
                    graph.prefix.push_back(PathSegment{.name = "branch"_sym,
                                                       .label = std::move(label_text),
                                                       .quoted = quoted,
                                                       .runtime = true});
                }
            }
        }

        graph.paths_building = false;
        graph.paths_ready = true;
        return graph.prefix;
    };

    for (std::size_t index = 0; index < graphs.size(); ++index) {
        (void)graph_prefix(graph_prefix, index);
    }

    auto nested_ticks = std::map<NodeIdentity, std::uint64_t>{};
    for (const auto &graph : graphs) {
        if (const auto parent_index = graph.view.parent_index()) {
            nested_ticks[{*parent_index, graph.view.owner_node_index()}] += graph.view.checkpoint_ticks();
        }
    }

    auto entries = std::map<ReportPath, ReportEntry>{};
    for (std::size_t graph_index = 0; graph_index < graphs.size(); ++graph_index) {
        const auto &graph = graphs[graph_index];
        for (const auto node : graph.view.nodes()) {
            const auto node_index = node.node_index();
            auto key = graph.prefix;
            const auto node_path = wiring_path(graph.view.compiled_graph().wiring_path(node_index));
            key.insert(key.end(), node_path.begin(), node_path.end());

            auto prefix = ReportPath{};
            for (const auto &segment : key) {
                prefix.push_back(segment);
                const auto [entry, inserted] = entries.try_emplace(prefix);
                if (!inserted) {
                    continue;
                }

                entry->second.row.name = segment.name;
                entry->second.row.path = path_text(prefix);
                if (prefix.size() > 1) {
                    entry->second.parent_path.assign(prefix.begin(), prefix.end() - 1);
                    entry->second.has_parent = true;
                }
            }

            auto &entry = entries.at(key);
            entry.measured = true;
            entry.row.evaluations += node.evaluations();
            auto total_ticks = node.checkpoint_ticks();
            if (const auto child_ticks = nested_ticks.find({graph_index, node_index});
                child_ticks != nested_ticks.end()) {
                total_ticks += child_ticks->second;
            }
            entry.total_ticks += total_ticks;
            entry.own_ticks += node.checkpoint_ticks();
        }
    }

    auto children = std::map<ReportPath, std::vector<ReportPath>>{};
    auto roots = std::vector<ReportPath>{};
    for (auto &[path, entry] : entries) {
        if (entry.has_parent && entries.contains(entry.parent_path)) {
            children[entry.parent_path].push_back(path);
            continue;
        }
        roots.push_back(path);
    }

    const auto sort_by_total = [&](std::vector<ReportPath> &paths) {
        std::ranges::sort(paths, [&](const auto &left, const auto &right) {
            const auto left_total = entries.at(left).row.total_nanoseconds;
            const auto right_total = entries.at(right).row.total_nanoseconds;
            if (left_total != right_total) {
                return left_total > right_total;
            }
            return entries.at(left).row.path < entries.at(right).row.path;
        });
    };

    const auto calculate_scope = [&](auto &&self, const ReportPath &path) -> void {
        auto &entry = entries.at(path);
        auto child_total_ticks = std::uint64_t{};
        auto child_own_ticks = std::uint64_t{};
        auto child_evaluations = std::uint64_t{};
        for (const auto &child : children[path]) {
            self(self, child);
            const auto &child_row = entries.at(child).row;
            const auto &child_entry = entries.at(child);
            child_total_ticks += child_entry.total_ticks;
            child_own_ticks += child_entry.own_ticks;
            child_evaluations += child_row.evaluations;
        }
        if (!entry.measured) {
            entry.total_ticks = child_total_ticks;
            entry.own_ticks = child_own_ticks;
            entry.row.evaluations = child_evaluations;
        }
        entry.row.total_nanoseconds = nanoseconds(entry.total_ticks, interval.nanoseconds_per_tick());
        entry.row.own_nanoseconds = nanoseconds(entry.own_ticks, interval.nanoseconds_per_tick());
    };

    for (const auto &root : roots) {
        calculate_scope(calculate_scope, root);
    }

    sort_by_total(roots);
    for (auto &[parent, child_paths] : children) {
        (void)parent;
        sort_by_total(child_paths);
    }

    const auto append_rows = [&](auto &&self, const ReportPath &path,
                                 std::optional<std::size_t> parent_index) -> void {
        auto row = entries.at(path).row;
        row.parent_index = parent_index;
        const auto row_index = rows_.size();
        rows_.push_back(std::move(row));
        for (const auto &child : children[path]) {
            self(self, child, row_index);
        }
    };
    for (const auto &root : roots) {
        append_rows(append_rows, root, std::nullopt);
    }
}

void EvaluationProfilerReport::write(std::ostream &stream) const {
    constexpr auto header = std::string_view{"path,total_nanoseconds,own_nanoseconds,evaluations\n"};
    stream.write(header.data(), static_cast<std::streamsize>(header.size()));
    for (const auto &row : rows_) {
        write_csv_path(stream, row.path);
        fmt::print(stream, ",{},{},{}\n", row.total_nanoseconds, row.own_nanoseconds, row.evaluations);
    }
}

std::string EvaluationProfilerReport::text() const {
    auto stream = std::ostringstream{};
    write(stream);
    return std::move(stream).str();
}

} // namespace hg
