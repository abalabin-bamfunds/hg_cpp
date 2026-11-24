#include <hg/adaptors/stream.hpp>

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/enum/scalar_type.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/string_builder.hpp>
#include <hg/schema/template_identity.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/occupancy_index.hpp>
#include <hg/util/reflection.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/symbol.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hg::adaptors {
namespace {

struct status_message_pattern {
    std::string prefix;
    std::string suffix;

    std::optional<std::string_view> match(std::string_view message) const {
        if (message.size() < prefix.size() + suffix.size() || !message.starts_with(prefix) ||
            !message.ends_with(suffix)) {
            return std::nullopt;
        }

        const auto capture = message.substr(prefix.size(), message.size() - prefix.size() - suffix.size());
        if (capture.find_first_of("\r\n") != std::string_view::npos) {
            return std::nullopt;
        }
        return capture;
    }
};

std::shared_mutex status_message_patterns_mutex;
std::vector<status_message_pattern> status_message_patterns;

std::vector<std::string> split(std::string_view value, std::string_view separator) {
    auto result = std::vector<std::string>{};
    for (auto start = std::size_t{}; start <= value.size();) {
        const auto end = value.find(separator, start);
        const auto piece = value.substr(start, end == std::string_view::npos ? value.size() - start : end - start);
        if (!piece.empty()) {
            result.emplace_back(piece);
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + separator.size();
    }
    return result;
}

std::string join(const std::set<std::string> &parts, std::string_view separator) {
    auto result = std::string{};
    for (const auto &part : parts) {
        if (!result.empty()) {
            result.append(separator);
        }
        result += part;
    }
    return result;
}

bool merge_status_message_components(std::set<std::string> &remaining,
                                     const std::vector<status_message_pattern> &patterns) {
    auto grouped = std::vector<std::set<std::string>>(patterns.size());
    for (auto pattern_index = std::size_t{}; pattern_index < patterns.size(); ++pattern_index) {
        for (auto it = remaining.begin(); it != remaining.end();) {
            const auto capture = patterns[pattern_index].match(*it);
            if (!capture) {
                ++it;
                continue;
            }

            for (auto identifier : split(*capture, ", ")) {
                grouped[pattern_index].insert(std::move(identifier));
            }
            it = remaining.erase(it);
        }
    }

    auto generated_component_contains_separator = false;
    for (auto index = std::size_t{}; index < patterns.size(); ++index) {
        if (grouped[index].empty()) {
            continue;
        }
        auto component = patterns[index].prefix + join(grouped[index], ", ") + patterns[index].suffix;
        generated_component_contains_separator |= component.find("; ") != std::string::npos;
        remaining.insert(std::move(component));
    }
    return generated_component_contains_separator;
}

std::string merge_status_messages(std::string_view lhs, std::string_view rhs,
                                  const std::vector<status_message_pattern> &patterns) {
    if (lhs.empty()) {
        return std::string{rhs};
    }
    if (rhs.empty()) {
        return std::string{lhs};
    }
    if (lhs.find(rhs) != std::string_view::npos) {
        return std::string{lhs};
    }
    if (rhs.find(lhs) != std::string_view::npos) {
        return std::string{rhs};
    }

    auto remaining = std::set<std::string>{};
    for (auto &component : split(lhs, "; ")) {
        remaining.insert(std::move(component));
    }
    for (auto &component : split(rhs, "; ")) {
        remaining.insert(std::move(component));
    }
    merge_status_message_components(remaining, patterns);
    return join(remaining, "; ");
}

std::vector<std::string_view> merge_join_parts(std::string_view lhs, std::string_view rhs,
                                               std::string_view separator) {
    auto parts = std::vector<std::string_view>{};
    const auto add_parts = [&](std::string_view value) {
        for (auto start = std::size_t{}; start <= value.size();) {
            const auto end = value.find(separator, start);
            auto part = value.substr(start, end == std::string_view::npos ? value.size() - start : end - start);
            const auto first = part.find_first_not_of(" \t\r\n");
            if (first != std::string_view::npos) {
                const auto last = part.find_last_not_of(" \t\r\n");
                parts.push_back(part.substr(first, last - first + 1));
            }
            if (end == std::string_view::npos) {
                break;
            }
            start = end + separator.size();
        }
    };

    add_parts(lhs);
    add_parts(rhs);
    std::sort(parts.begin(), parts.end());
    parts.erase(std::unique(parts.begin(), parts.end()), parts.end());
    return parts;
}

class status_message_accumulator {
  public:
    explicit status_message_accumulator(const std::vector<status_message_pattern> &patterns) : patterns_{patterns} {}

    void add(std::string_view message) {
        if (value_.empty()) {
            value_ = std::string{message};
            components_valid_ = false;
            return;
        }
        if (message.empty() || value_.find(message) != std::string::npos) {
            return;
        }
        if (message.find(value_) != std::string_view::npos) {
            value_ = std::string{message};
            components_.clear();
            components_valid_ = false;
            return;
        }

        if (!components_valid_) {
            for (auto &component : split(value_, "; ")) {
                components_.insert(std::move(component));
            }
        }
        for (auto &component : split(message, "; ")) {
            components_.insert(std::move(component));
        }

        const auto resplit_on_next_merge = merge_status_message_components(components_, patterns_);
        value_.clear();
        for (const auto &component : components_) {
            if (!value_.empty()) {
                value_.append("; ");
            }
            value_.append(component);
        }
        components_valid_ = !resplit_on_next_merge;
        if (!components_valid_) {
            // Keep this fold's output unchanged; the next fold will split the rendered value.
            components_.clear();
        }
    }

    std::string_view value() const noexcept { return value_; }

  private:
    const std::vector<status_message_pattern> &patterns_;
    std::string value_;
    std::set<std::string> components_;
    bool components_valid_{};
};

struct combine_statuses_node {
    In<TS<StreamStatus>, optional> lhs;
    In<TS<StreamStatus>, optional> rhs;
    Out<TS<StreamStatus>> output;

    void evaluate() const {
        output.set(combine_statuses_values(
            lhs.valid() ? std::optional<StreamStatus>{lhs.value()} : std::nullopt,
            rhs.valid() ? std::optional<StreamStatus>{rhs.value()} : std::nullopt));
    }
};

struct combine_status_messages_node {
    In<TS<string>, optional> lhs;
    In<TS<string>, optional> rhs;
    Out<TS<string>> output;

    void evaluate() const {
        const auto lhs_value = lhs.valid() ? std::optional{lhs.value()} : std::nullopt;
        const auto rhs_value = rhs.valid() ? std::optional{rhs.value()} : std::nullopt;
        const auto result = combine_status_messages_values(lhs_value, rhs_value);
        auto builder = StringBuilder{};
        builder.append(result);
        output.set_value(std::move(builder).finish());
    }
};

struct merge_join_node {
    In<TS<string>, optional> lhs;
    In<TS<string>, optional> rhs;
    Scalar<string> separator;
    Out<TS<string>> output;

    void evaluate() const {
        if (!lhs.valid() && !rhs.valid()) {
            output.invalidate();
            return;
        }

        const auto separator_value = separator.value();
        if (separator_value.empty()) {
            throw std::invalid_argument{"merge_join separator must not be empty"};
        }
        if (!lhs.valid()) {
            output.copy(rhs);
            return;
        }
        if (!rhs.valid()) {
            output.copy(lhs);
            return;
        }

        const auto parts = merge_join_parts(lhs.value(), rhs.value(), separator_value);
        auto builder = StringBuilder{};
        auto first = true;
        for (const auto part : parts) {
            if (!first) {
                builder.append(separator_value);
            }
            builder.append(part);
            first = false;
        }
        output.set_value(std::move(builder).finish());
    }
};

struct status_maximum {
    item_id_t item_id{util::occupancy_index::npos};
    StreamStatus value{StreamStatus::WAITING};
    bool initialized{};
};

using namespace operators;
inline constexpr auto ITEM_G = guarantee_variable<"ADAPTORS_STREAM_ITEM_G">;
inline constexpr auto COLLECTION_G = guarantee_variable<"ADAPTORS_STREAM_COLLECTION_G">;

struct reduce_statuses_node {
    In<TSD<K, TS<StreamStatus, ITEM_G>, COLLECTION_G>, optional> values;
    State<status_maximum> maximum;
    Out<TS<StreamStatus>> output;

    void evaluate() const {
        auto reset_after_failure = util::scope_exit{[&]() noexcept { maximum->initialized = false; }};
        if (!values.valid()) {
            *maximum = {};
            output.set(StreamStatus::WAITING);
            reset_after_failure.release();
            return;
        }

        if (!maximum->initialized || values.has_item_id_remapping() || maximum_was_removed() ||
            maximum_was_modified()) {
            rebuild_maximum();
        } else {
            apply_modified_items();
        }

        output.set(maximum->item_id == util::occupancy_index::npos ? StreamStatus::WAITING : maximum->value);
        reset_after_failure.release();
    }

  private:
    void rebuild_maximum() const {
        *maximum = {.item_id = util::occupancy_index::npos, .value = StreamStatus::WAITING, .initialized = true};
        values.for_each_id_value([&](item_id_t id, const auto &item) { update_maximum(id, item); });
    }

    void apply_modified_items() const {
        for (auto id = values.next_modified_id(0); id != util::occupancy_index::npos;
             id = values.next_modified_id(id + 1)) {
            update_maximum(id, values.item_at(id));
        }
    }

    bool maximum_was_removed() const {
        if (maximum->item_id == util::occupancy_index::npos) {
            return false;
        }

        auto removed = false;
        values.for_each_removed_physical_id([&](item_id_t id) { removed = removed || id == maximum->item_id; });
        return removed;
    }

    bool maximum_was_modified() const {
        if (maximum->item_id == util::occupancy_index::npos) {
            return false;
        }

        return values.item_at(maximum->item_id).modified();
    }

    void update_maximum(item_id_t id, const auto &item) const {
        if (!item.valid()) {
            return;
        }
        const auto status = item.value();
        if (maximum->item_id == util::occupancy_index::npos || maximum->value < status) {
            *maximum = {.item_id = id, .value = status, .initialized = true};
        }
    }
};

struct stream_operators {
    overload<combine_statuses, combine_statuses_node> combine_statuses_impl;
    overload<combine_status_messages, combine_status_messages_node> combine_status_messages_impl;
    overload<merge_join, merge_join_node> merge_join_impl;

    overload<reduce_statuses, reduce_statuses_node> reduce_statuses_tsd;
    overload<reduce_statuses> reduce_statuses_tsl{node(
        eval = [](In<TSL<TS<StreamStatus, ITEM_G>, SIZE, COLLECTION_G>, optional> values,
                  Out<TS<StreamStatus>> output) {
            auto status = std::optional<StreamStatus>{};
            if (values.valid()) {
                values.for_each_value([&](const auto &item) {
                    if (item.valid()) {
                        status = std::max(status.value_or(item.value()), item.value());
                    }
                });
            }
            output.set(status.value_or(StreamStatus::WAITING));
        })};

    overload<reduce_status_messages> reduce_messages_tsd{node(
        eval = [](In<TSD<K, TS<string, ITEM_G>, COLLECTION_G>, optional, valid_items> values,
                  Out<TS<string>> output) {
            const auto lock = std::shared_lock{status_message_patterns_mutex};
            auto result = status_message_accumulator{status_message_patterns};
            if (values.valid()) {
                values.for_each_value([&](const auto &item) {
                    result.add(item.value());
                });
            }
            auto builder = StringBuilder{};
            builder.append(result.value());
            output.set_value(std::move(builder).finish());
        })};

    overload<reduce_status_messages> reduce_messages_tsl{node(
        eval = [](In<TSL<TS<string, ITEM_G>, SIZE, COLLECTION_G>, optional> values,
                  Out<TS<string>> output) {
            const auto lock = std::shared_lock{status_message_patterns_mutex};
            auto result = status_message_accumulator{status_message_patterns};
            if (values.valid()) {
                values.for_each_value([&](const auto &item) {
                    if (item.valid()) {
                        result.add(item.value());
                    }
                });
            }
            auto builder = StringBuilder{};
            builder.append(result.value());
            output.set_value(std::move(builder).finish());
        })};
};

constexpr auto two_input_names = std::array{std::string_view{"lhs"}, std::string_view{"rhs"}};
constexpr auto merge_join_names =
    std::array{std::string_view{"str1"}, std::string_view{"str2"}, std::string_view{"separator"}};
constexpr auto collection_input_name = std::array{std::string_view{"values"}};

} // namespace

decltype(combine_statuses) combine_statuses{"combine_statuses", two_input_names};
decltype(combine_status_messages) combine_status_messages{"combine_status_messages", two_input_names};
decltype(merge_join) merge_join{"merge_join", merge_join_names};
decltype(reduce_statuses) reduce_statuses{"reduce_statuses", collection_input_name};
decltype(reduce_status_messages) reduce_status_messages{"reduce_status_messages", collection_input_name};

namespace {
const auto stream_operators_registered = [] {
    register_overloads<stream_operators>();
    return true;
}();
} // namespace

const Schema &stream_schema(const Schema &payload) {
    auto fields = std::vector<SchemaField>{};
    fields.reserve(payload.fields().size() + 2);
    fields.push_back({util::symbol{"status"}, &TS<StreamStatus>::type()});
    fields.push_back({util::symbol{"status_msg"}, &TS<string>::type()});
    for (const auto &field : payload.fields()) {
        if (!field.type->is_time_series()) {
            throw std::invalid_argument{"Stream payload fields must be time-series types"};
        }
        if (field.name == util::symbol{"status"} || field.name == util::symbol{"status_msg"}) {
            throw std::invalid_argument{"Stream payload fields cannot use the names 'status' or 'status_msg'"};
        }
        fields.push_back(field);
    }

    auto identity = TemplateSchemaIdentity{typeid(stream_schema_identity), {&payload}};
    const auto qualified_name = std::string{"hg_adaptors.stream.Stream"};
    const auto name = util::unqualified_type_name<
        stream_schema_definition<details::schema_identity_field, Data<i64>::schema>>();
    return schema(util::symbol{name}, std::move(identity), nullptr, fields, {}, util::symbol{qualified_name});
}

data_schema_types data_schema(const ScalarType &payload) {
    auto identity = TemplateSchemaIdentity{
        typeid(details::schema_template_primary_identity<data_schema_definition>), {&payload}};
    const auto name = util::symbol{
        util::unqualified_type_name<data_schema_definition<details::schema_identity_field, i64>>()};
    const auto qualified_name = util::symbol{"hg_adaptors.stream.Data"};
    const auto scalar_fields = std::array{
        SchemaField{util::symbol{"values"}, &payload},
        SchemaField{util::symbol{"timestamp"}, &scalar_type_traits<date_time_t>::type()}};
    const auto &time_series_payload = payload.is_resolved()
                                          ? static_cast<const TimeSeriesType &>(
                                                time_series_value_type(payload, TimeSeriesGuarantee::ordinary))
                                          : static_cast<const TimeSeriesType &>(generic_time_series_value_type(
                                                payload, GuaranteeParameter{TimeSeriesGuarantee::ordinary}));
    const auto time_series_fields = std::array{
        SchemaField{util::symbol{"values"}, &time_series_payload},
        SchemaField{util::symbol{"timestamp"}, &TS<date_time_t>::type()}};
    const auto &scalar = schema(name, identity, nullptr, scalar_fields, {}, qualified_name);
    const auto &time_series = schema(name, std::move(identity), nullptr, time_series_fields, {}, qualified_name);
    return {&scalar, &time_series};
}

StreamStatus combine_statuses_values(std::optional<StreamStatus> lhs,
                                     std::optional<StreamStatus> rhs) noexcept {
    return std::max(lhs.value_or(StreamStatus::WAITING), rhs.value_or(StreamStatus::WAITING));
}

std::string combine_status_messages_values(std::optional<std::string_view> lhs,
                                          std::optional<std::string_view> rhs) {
    const auto lock = std::shared_lock{status_message_patterns_mutex};
    return merge_status_messages(lhs.value_or(std::string_view{}), rhs.value_or(std::string_view{}),
                                 status_message_patterns);
}

std::string merge_join_values(std::optional<std::string_view> lhs,
                              std::optional<std::string_view> rhs,
                              std::string_view separator) {
    if (separator.empty()) {
        throw std::invalid_argument{"merge_join separator must not be empty"};
    }
    if (!lhs) {
        return rhs ? std::string{*rhs} : std::string{};
    }
    if (!rhs) {
        return std::string{*lhs};
    }

    const auto parts = merge_join_parts(*lhs, *rhs, separator);
    auto result = std::string{};
    for (const auto part : parts) {
        if (!result.empty()) {
            result.append(separator);
        }
        result.append(part);
    }
    return result;
}

void register_status_message_pattern(std::string_view pattern) {
    constexpr auto token = std::string_view{"(\\w+)"};
    const auto token_position = pattern.find(token);
    if (token_position == std::string_view::npos ||
        pattern.find(token, token_position + token.size()) != std::string_view::npos) {
        throw std::invalid_argument{"status message pattern must contain exactly one '(\\w+)' group"};
    }

    auto prefix = std::string{pattern.substr(0, token_position)};
    auto suffix = std::string{pattern.substr(token_position + token.size())};
    auto lock = std::scoped_lock{status_message_patterns_mutex};
    status_message_patterns.push_back({std::move(prefix), std::move(suffix)});
}

} // namespace hg::adaptors
