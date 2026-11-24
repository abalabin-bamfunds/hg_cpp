#pragma once

#include <hg/literal/sentinel.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/literal_operations.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/struct/scalar_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/time_series/details/scalar_literal.hpp>
#include <hg/time_series/item_id.hpp>
#include <hg/time_series/literal_operations.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/time_series_window_type.hpp>
#include <hg/type/type_variable.hpp>

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

namespace hg::details {

inline bool literal_matches_scalar(const literal::TimeSeriesLiteral &value, const ScalarType &type);

inline std::optional<std::span<const literal::TimeSeriesLiteral>> literal_sequence(
    const literal::TimeSeriesLiteral &value) {
    return value.visit(
        [](const literal::ScalarLiteralItem &) -> std::optional<std::span<const literal::TimeSeriesLiteral>> {
            return std::nullopt;
        },
        [](std::span<const literal::TimeSeriesLiteral> elements)
            -> std::optional<std::span<const literal::TimeSeriesLiteral>> { return elements; });
}

inline std::optional<std::string_view> literal_name(const literal::TimeSeriesLiteral &value) {
    return value.visit(
        [](const literal::ScalarLiteralItem &item) -> std::optional<std::string_view> {
            return item.visit_scalar(
                [](const auto *source) -> std::optional<std::string_view> {
                    using Scalar = std::remove_cvref_t<decltype(*source)>;
                    if constexpr (std::same_as<typename Scalar::scalar_type, string>) {
                        return source->value();
                    } else if constexpr (std::same_as<typename Scalar::scalar_type, symbol>) {
                        return source->value().text();
                    } else {
                        return std::nullopt;
                    }
                });
        },
        [](std::span<const literal::TimeSeriesLiteral>) -> std::optional<std::string_view> { return std::nullopt; });
}

inline std::optional<std::span<const literal::TimeSeriesLiteral>> literal_pair(
    const literal::TimeSeriesLiteral &value) {
    const auto elements = literal_sequence(value);
    return elements && elements->size() == 2 ? elements : std::nullopt;
}

inline bool named_scalar_fields_match(std::span<const literal::TimeSeriesLiteral> entries,
                                      const auto &field_count, const auto &field_name, const auto &field_type,
                                      const auto &field_optional) {
    auto supplied = std::vector<bool>(field_count(), false);
    for (const auto &entry : entries) {
        const auto pair = literal_pair(entry);
        if (!pair) {
            return false;
        }
        const auto name = literal_name((*pair)[0]);
        if (!name) {
            return false;
        }
        auto found = false;
        for (auto index = std::size_t{}; index < field_count(); ++index) {
            if (*name != field_name(index)) {
                continue;
            }
            if (supplied[index] || !literal_matches_scalar((*pair)[1], field_type(index))) {
                return false;
            }
            supplied[index] = true;
            found = true;
            break;
        }
        if (!found) {
            return false;
        }
    }
    for (auto index = std::size_t{}; index < field_count(); ++index) {
        if (!supplied[index] && !field_optional(index)) {
            return false;
        }
    }
    return true;
}

inline bool literal_matches_scalar(const literal::TimeSeriesLiteral &value, const ScalarType &type) {
    const auto elements = literal_sequence(value);
    if (!elements) {
        const auto *source_type = value.visit(
            [](const literal::ScalarLiteralItem &item) -> const ScalarRuntimeType * {
                return item.visit_scalar([](const auto *source) -> const ScalarRuntimeType * {
                    return &source->runtime_type();
                }).value_or(nullptr);
            },
            [](std::span<const literal::TimeSeriesLiteral>) -> const ScalarRuntimeType * { return nullptr; })
                                    .value_or(nullptr);
        return source_type != nullptr && resolve_default_scalar_runtime_type(type).accepts_input(*source_type);
    }

    if (const auto *list = type_cast<ListScalarType>(&type)) {
        return std::ranges::all_of(*elements, [&](const auto &item) {
            return literal_matches_scalar(item, list->item_type());
        });
    }
    if (const auto *set = type_cast<SetScalarType>(&type)) {
        return std::ranges::all_of(*elements, [&](const auto &item) {
            return literal_matches_scalar(item, set->item_type());
        });
    }
    if (const auto *dict = type_cast<DictScalarType>(&type)) {
        return std::ranges::all_of(*elements, [&](const auto &entry) {
            const auto pair = literal_pair(entry);
            return pair && literal_matches_scalar((*pair)[0], dict->key_type()) &&
                   literal_matches_scalar((*pair)[1], dict->mapped_type());
        });
    }
    if (const auto *tuple = type_cast<TupleScalarType>(&type)) {
        return tuple->size() == elements->size() && [&] {
            for (auto index = std::size_t{}; index < tuple->size(); ++index) {
                if (!literal_matches_scalar((*elements)[index], tuple->item_type(index))) {
                    return false;
                }
            }
            return true;
        }();
    }
    if (const auto *structure = type_cast<StructScalarType>(&type)) {
        return named_scalar_fields_match(
            *elements,
            [&] { return structure->field_count(); },
            [&](std::size_t index) { return structure->field(index).name.text(); },
            [&](std::size_t index) -> const ScalarType & { return *structure->field(index).type; },
            [](std::size_t) { return false; });
    }
    const auto *hierarchical = type_cast<HierarchicalScalarType>(&type);
    if (const auto *bundle = dynamic_cast<const ResolvedHierarchicalScalarType *>(hierarchical)) {
        return named_scalar_fields_match(
            *elements,
            [&] { return bundle->field_count(); },
            [&](std::size_t index) { return bundle->field(index).name.text(); },
            [&](std::size_t index) -> const ScalarType & {
                return static_cast<const ScalarType &>(*bundle->field(index).type);
            },
            [&](std::size_t index) { return bundle->field(index).optional; });
    }
    if (type_cast<BuiltinScalarType>(&type) != nullptr) {
        return false;
    }
    const auto &runtime_type = resolve_default_scalar_runtime_type(type);
    return ScalarDispatch<ScalarLiteralOperations>::instance().find(
        runtime_type, &ScalarLiteralOperations::construct) != nullptr;
}

inline bool literal_matches_time_series(const literal::TimeSeriesLiteral &value, const TimeSeriesType &type) {
    if (const auto sentinel = literal::Sentinel::from(value);
        sentinel && (*sentinel == literal::SKIP || *sentinel == literal::INVALID)) {
        return true;
    }
    if (const auto *reference = type_cast<TimeSeriesReferenceType>(&type)) {
        return literal_matches_time_series(value, reference->target_type());
    }
    if (const auto *scalar = type_cast<TimeSeriesValueType>(&type)) {
        return literal_matches_scalar(value, scalar->value_type());
    }
    if (const auto *window = type_cast<TimeSeriesWindowType>(&type)) {
        const auto period = window->period().value();
        if (!period || !period->is_count()) {
            return false;
        }
        if (const auto *sentinel = literal::Sentinel::from(value); sentinel && *sentinel == literal::CLEAR) {
            return true;
        }
        if (const auto tagged = literal::TaggedLiteral::from(value);
            tagged && tagged->sentinel == literal::CLEAR) {
            return literal_matches_scalar(tagged->argument, window->item_type());
        }
        return literal_matches_scalar(value, window->item_type());
    }
    const auto elements = literal_sequence(value);
    if (!elements) {
        return false;
    }
    if (const auto *dictionary = type_cast<TimeSeriesDictionaryType>(&type)) {
        return std::ranges::all_of(*elements, [&](const auto &entry) {
            const auto pair = literal_pair(entry);
            if (!pair || !literal_matches_scalar((*pair)[0], dictionary->key_type())) {
                return false;
            }
            const auto value_sentinel = literal::Sentinel::from((*pair)[1]);
            return (value_sentinel && (*value_sentinel == literal::SKIP || *value_sentinel == literal::REMOVE)) ||
                   literal_matches_time_series((*pair)[1], dictionary->value_type());
        });
    }
    if (const auto *list = type_cast<TimeSeriesListType>(&type)) {
        auto indices = std::vector<std::size_t>{};
        indices.reserve(elements->size());
        for (const auto &entry : *elements) {
            const auto pair = literal_pair(entry);
            if (!pair) {
                return false;
            }

            auto index = std::size_t{};
            try {
                index = scalar_literal::list_index((*pair)[0]);
            } catch (const std::invalid_argument &) {
                return false;
            }
            if ((list->item_count() != std::dynamic_extent && index >= list->item_count()) ||
                !std::in_range<item_id_t>(index) || std::ranges::contains(indices, index) ||
                !literal_matches_time_series((*pair)[1], list->item_type())) {
                return false;
            }
            indices.push_back(index);
        }
        return true;
    }
    if (const auto *set = type_cast<TimeSeriesSetType>(&type)) {
        return std::ranges::all_of(*elements, [&](const auto &item) {
            if (const auto tagged = literal::TaggedLiteral::from(item);
                tagged && tagged->sentinel == literal::REMOVED) {
                return literal_matches_scalar(tagged->argument, set->item_type());
            }
            return literal_matches_scalar(item, set->item_type());
        });
    }
    if (const auto *bundle = type_cast<TimeSeriesBundleType>(&type)) {
        return std::ranges::all_of(*elements, [&](const auto &entry) {
            const auto pair = literal_pair(entry);
            if (!pair) {
                return false;
            }
            const auto name = literal_name((*pair)[0]);
            if (!name) {
                return false;
            }
            for (auto index = std::size_t{}; index < bundle->item_count(); ++index) {
                if (*name == bundle->item_name(index).text()) {
                    return literal_matches_time_series((*pair)[1], bundle->item_type(index));
                }
            }
            return false;
        });
    }
    return TimeSeriesDispatch<TimeSeriesLiteralOperations>::instance().find(
        type, &TimeSeriesLiteralOperations::apply) != nullptr;
}

} // namespace hg::details
