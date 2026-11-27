#include <hg/type/time_series_list_type.hpp>

#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/symbol.hpp>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <unordered_map>

namespace hg {
namespace {

class ResolvedTimeSeriesListType final : public TimeSeriesListType {
  public:
    ResolvedTimeSeriesListType(const TimeSeriesType &item_type, std::size_t size, TimeSeriesGuarantee guarantee)
        : TimeSeriesListType(item_type, size, guarantee) {
        set_default_runtime_type_factory([](const TimeSeriesType &type) -> const TimeSeriesRuntimeType & {
            const auto &list = static_cast<const TimeSeriesListType &>(type);
            const auto &item = resolve_default_time_series_runtime_type(list.item_type());
            if (list.item_count() == std::dynamic_extent) {
                return details::sparse_time_series_list_runtime_type(list, item);
            }
            return details::fixed_time_series_list_runtime_type(list, item);
        });
    }

    bool is_resolved() const noexcept override { return true; }
    [[nodiscard]] const Type &resolve(const TypeMap &) const override { return *this; }
};

struct ListTypeKey {
    const TimeSeriesType *item_type;
    std::size_t size;
    TimeSeriesGuarantee guarantee;

    bool operator==(const ListTypeKey &) const = default;
};

struct ListTypeKeyHash {
    std::size_t operator()(const ListTypeKey &key) const noexcept {
        auto result = std::hash<const TimeSeriesType *>{}(key.item_type);
        result ^= std::hash<std::size_t>{}(key.size) + (result << 6) + (result >> 2);
        result ^= std::hash<int>{}(static_cast<int>(key.guarantee)) + (result << 6) + (result >> 2);

        return result;
    }
};

struct GenericListTypeKey {
    const TimeSeriesType *item_type;
    SizeParameter size;
    GuaranteeParameter guarantee;

    bool operator==(const GenericListTypeKey &) const = default;
};

struct GenericListTypeKeyHash {
    std::size_t operator()(const GenericListTypeKey &key) const noexcept {
        auto result = std::hash<const TimeSeriesType *>{}(key.item_type);
        const auto size_hash = key.size.value()
                                  ? std::hash<std::size_t>{}(*key.size.value()) ^ std::size_t{1}
                                  : std::hash<const SizeVariable *>{}(key.size.variable()) ^ std::size_t{2};
        result ^= size_hash + (result << 6U) + (result >> 2U);
        const auto guarantee_hash = key.guarantee.value()
                                        ? std::hash<int>{}(static_cast<int>(*key.guarantee.value())) ^ std::size_t{1}
                                        : std::hash<const GuaranteeVariable *>{}(key.guarantee.variable()) ^
                                              std::size_t{2};
        result ^= guarantee_hash + (result << 6U) + (result >> 2U);
        return result;
    }
};

} // namespace

void TimeSeriesListType::append_name(std::string &result) const {
    result += "TSL<";
    result += item_type().format_name();
    if (const auto size_value = size().value(); size_value && *size_value != std::dynamic_extent) {
        result += ", ";
        result += std::to_string(*size_value);
    } else if (size().variable() != nullptr) {
        result += ", ";
        result += size().variable()->name().text();
    }
    append_guarantee(result);
    result += '>';
}

void TimeSeriesListType::append_qualified_name(std::string &result) const {
    const auto size_value = size().value();
    result += "TSL<";
    result += item_type().format_qualified_name();
    if (size_value && *size_value != std::dynamic_extent) {
        result += ", ";
        result += std::to_string(*size_value);
    } else if (size().variable() != nullptr) {
        result += ", ";
        result += size().variable()->name().text();
    }
    append_guarantee(result);
    result += '>';
}

const TimeSeriesType &TimeSeriesListType::reference_free_type() const {
    if (!is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSL"},
                                  "an unresolved time series type cannot be made reference-free"};
    }
    const auto &item = item_type().reference_free_type();
    return &item == &item_type() ? *this : time_series_list_type(item, item_count(), *guarantee().value());
}

const TimeSeriesListType &TimeSeriesListType::from_items(std::span<const TimeSeriesType *const> items,
                                                        TimeSeriesGuarantee collection_guarantee) {
    if (items.empty()) {
        throw std::invalid_argument{"a time series list type requires at least one item"};
    }
    if (std::ranges::any_of(items, [](const auto *item) { return item == nullptr || !item->is_resolved(); })) {
        throw std::invalid_argument{"a time series list type requires resolved item types"};
    }

    auto common = &items.front()->dereferenced_type();

    for (const auto *item : items.subspan(1)) {
        common = common->common_type(item->dereferenced_type());
        if (common == nullptr) {
            throw std::invalid_argument{"a time series list requires compatible item types"};
        }
    }

    return time_series_list_type(*common, items.size(), collection_guarantee);
}

const TimeSeriesType &TimeSeriesListType::item_type(std::size_t index) const {
    if (index >= item_count()) {
        throw std::out_of_range{"time series list item index is out of range"};
    }

    return item_type();
}

const TimeSeriesType &TimeSeriesListType::with_guarantee(GuaranteeParameter guarantee) const {
    return time_series_list_type(item_type(), size(), guarantee);
}

const TimeSeriesType &TimeSeriesListType::do_with_guarantees_from(
    const TimeSeriesType &source, std::optional<TimeSeriesGuarantee> reference_limit) const {
    const auto &list = type_cast<TimeSeriesListType>(source);

    const auto &item = item_type().with_guarantees_from(list.item_type(), reference_limit);
    auto source_guarantee = *list.guarantee().value();
    if (reference_limit) {
        source_guarantee = weakest(source_guarantee, *reference_limit);
    }
    const auto guarantee = strongest(*this->guarantee().value(), source_guarantee);
    return time_series_list_type(item, item_count(), guarantee);
}

const TimeSeriesType &TimeSeriesListType::with_guarantee_limit(TimeSeriesGuarantee limit) const {
    if (!is_resolved()) {
        return TimeSeriesType::with_guarantee_limit(limit);
    }

    const auto current = *guarantee().value();
    const auto &limited_item = item_type().with_guarantee_limit(limit);
    const auto limited_guarantee = weakest(current, limit);
    if (&limited_item == &item_type() && limited_guarantee == current) {
        return *this;
    }

    return time_series_list_type(limited_item, item_count(), limited_guarantee);
}

const TimeSeriesType *TimeSeriesListType::common_type(const TimeSeriesType &other) const {
    const auto *list = type_cast<TimeSeriesListType>(&other);
    if (list == nullptr || !is_resolved() || !list->is_resolved() || item_count() != list->item_count()) {
        return nullptr;
    }

    const auto *common_item = item_type().common_type(list->item_type());
    if (common_item == nullptr) {
        return nullptr;
    }

    const auto common_guarantee = weakest(*guarantee().value(), *list->guarantee().value());
    return &time_series_list_type(*common_item, item_count(), common_guarantee);
}

bool TimeSeriesListType::do_match(const Type &supplied, TypeMap &type_map) const {
    return do_match(supplied, type_map, std::nullopt);
}

bool TimeSeriesListType::do_match(const Type &supplied, TypeMap &type_map,
                                  std::optional<TimeSeriesGuarantee> reference_limit) const {
    const auto *list = type_cast<TimeSeriesListType>(&supplied);
    if (list == nullptr || !list->size().value() || !list->guarantee().value()) {
        return false;
    }

    auto trial = type_map.overlay();
    const auto supplied_guarantee = *list->guarantee().value();
    const auto observed_guarantee = reference_limit ? weakest(supplied_guarantee, *reference_limit)
                                                    : supplied_guarantee;
    if (!size().match(list->item_count(), trial) || !item_type().match(list->item_type(), trial, reference_limit) ||
        !guarantee().match(observed_guarantee, trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

const Type &GenericTimeSeriesListType::resolve(const TypeMap &type_map) const {
    const auto &resolved_item = item_type().resolve(type_map);
    const auto *time_series = type_cast<TimeSeriesType>(&resolved_item);
    if (time_series == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSL"},
                                  "time series list item did not resolve to a time series type"};
    }

    const auto resolved_size = size().resolve(type_map);
    const auto resolved_guarantee = guarantee().resolve(type_map);
    return time_series_list_type(*time_series, resolved_size, resolved_guarantee);
}

const GenericTimeSeriesListType &generic_time_series_list_type(const TimeSeriesType &item_type, SizeParameter size,
                                                               GuaranteeParameter guarantee) {
    const auto key = GenericListTypeKey{&item_type, size, guarantee};
    return TypeRegistry::instance().get_or_create<GenericTimeSeriesListType, GenericListTypeKeyHash>(
        key, [&] { return std::make_unique<GenericTimeSeriesListType>(item_type, size, guarantee); });
}

const TimeSeriesListType &time_series_list_type(const TimeSeriesType &item_type, SizeParameter size,
                                                GuaranteeParameter guarantee) {
    if (item_type.is_resolved() && size.value() && guarantee.value()) {
        return time_series_list_type(item_type, *size.value(), *guarantee.value());
    }
    return generic_time_series_list_type(item_type, size, guarantee);
}

const TimeSeriesListType &time_series_list_type(const TimeSeriesType &item_type, std::size_t size,
                                                TimeSeriesGuarantee guarantee) {
    if (!item_type.is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"TSL"},
                                  "time series list item type is unresolved"};
    }

    static auto types = util::static_storage<
        std::unordered_map<ListTypeKey, const ResolvedTimeSeriesListType *, ListTypeKeyHash>>{};

    const auto &effective_item = item_type.with_guarantee(strongest(*item_type.guarantee().value(), guarantee));
    auto &cache = types.get();
    const auto key = ListTypeKey{&effective_item, size, guarantee};
    if (const auto entry = cache.find(key); entry != cache.end()) {
        return *entry->second;
    }

    const auto &type = TypeRegistry::instance().register_owned(
        std::make_unique<ResolvedTimeSeriesListType>(effective_item, size, guarantee));
    cache.emplace(key, &type);
    return type;
}

} // namespace hg
