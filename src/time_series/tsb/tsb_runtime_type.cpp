#include <hg/time_series/tsb/tsb_free_runtime_type.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/time_series/tsb/tsb_input.hpp>
#include <hg/time_series/tsb/tsb_output.hpp>
#include <hg/time_series/tsb/tsb_runtime_type.hpp>
#include "../fixed/fixed_reference_representation.hpp"

#include <memory>
#include <ranges>
#include <vector>

namespace hg::details {

const ReferenceRepresentationFactory *FreeTimeSeriesBundleRuntimeType::reference_representation_factory()
    const noexcept {
    return fixed_collection_reference_representation_factory();
}

const ReferenceRepresentationFactory *TimeSeriesBundleRuntimeTypeBase::reference_representation_factory()
    const noexcept {
    return fixed_collection_reference_representation_factory();
}

void TimeSeriesBundleRuntimeTypeBase::copy_tick(const TimeSeriesInputData &input,
                                                OutputState &output) const {
    if (input.valid()) {
        const auto *source_type = type_cast<TimeSeriesBundleType>(&input.runtime_type().type());
        if (source_type == nullptr || source_type->item_count() < item_count(output.data())) {
            throw std::invalid_argument{"time series bundle copy requires all destination fields"};
        }
    }

    auto source = In<TSB<SCHEMA>>{input};
    auto target = output_factory::make<Out<TSB<SCHEMA>>>(output);
    target.copy_tick(source);
}

void TimeSeriesBundleRuntimeTypeBase::copy(const TimeSeriesInputData &input, OutputState &output) const {
    if (input.valid()) {
        const auto *source_type = type_cast<TimeSeriesBundleType>(&input.runtime_type().type());
        if (source_type == nullptr || source_type->item_count() < item_count(output.data())) {
            throw std::invalid_argument{"time series bundle copy requires all destination fields"};
        }
    }

    auto source = In<TSB<SCHEMA>>{input};
    auto target = output_factory::make<Out<TSB<SCHEMA>>>(output);
    target.copy(source);
}

Node free_bundle_node(const free_time_series_bundle_storage &storage) noexcept {
    return Node::from_output(*storage.node, const_cast<free_time_series_bundle_storage *>(&storage));
}

bool free_bundle_valid(const free_time_series_bundle_storage &storage) noexcept {
    if (storage.node == nullptr) {
        return false;
    }
    const auto node = free_bundle_node(storage);
    if (node.input_count() == 0) {
        return true;
    }

    for (auto index = std::size_t{}; index < node.input_count(); ++index) {
        if (node.input_last_updated(index).valid()) {
            return true;
        }
    }
    return false;
}

const TimeSeriesRuntimeType &
time_series_bundle_runtime_type(const TimeSeriesBundleType &type,
                                std::span<const TimeSeriesRuntimeType *const> items) {
    struct Lookup {
        const TimeSeriesBundleType *type;
        std::span<const TimeSeriesRuntimeType *const> items;
    };
    struct Key {
        const TimeSeriesBundleType *type;
        std::vector<const TimeSeriesRuntimeType *> items;

        explicit Key(Lookup lookup) : type{lookup.type}, items{lookup.items.begin(), lookup.items.end()} {}

        bool operator==(const Key &) const = default;

        bool operator==(const Lookup &lookup) const {
            return type == lookup.type && std::ranges::equal(items, lookup.items);
        }
    };
    struct Hash {
        std::size_t operator()(const Key &key) const noexcept {
            return hash(key.type, std::span<const TimeSeriesRuntimeType *const>{key.items});
        }

        std::size_t operator()(const Lookup &lookup) const noexcept { return hash(lookup.type, lookup.items); }

      private:
        static std::size_t hash(const TimeSeriesBundleType *type,
                                std::span<const TimeSeriesRuntimeType *const> items) noexcept {
            auto result = std::hash<const TimeSeriesBundleType *>{}(type);
            for (const auto *item : items) {
                result ^= std::hash<const TimeSeriesRuntimeType *>{}(item) + 0x9e3779b9 + (result << 6) + (result >> 2);
            }
            return result;
        }
    };

    const auto lookup = Lookup{&type, items};
    return RuntimeTypeRegistry::instance().get_or_create<RuntimeTimeSeriesBundleRuntimeType, Key, Hash>(
        lookup, [&] { return std::make_unique<RuntimeTimeSeriesBundleRuntimeType>(type, items); });
}

const TimeSeriesRuntimeType &free_time_series_bundle_runtime_type(const TimeSeriesBundleType &type) {
    return RuntimeTypeRegistry::instance().get_or_create<FreeTimeSeriesBundleRuntimeType,
                                                          const TimeSeriesBundleType *,
                                                          std::hash<const TimeSeriesBundleType *>>(
        &type, [&] { return std::make_unique<FreeTimeSeriesBundleRuntimeType>(type); });
}

} // namespace hg::details
