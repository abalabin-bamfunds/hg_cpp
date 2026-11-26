#include "fixed_reference_representation.hpp"
#include "../ref/collection_item_state.hpp"

#include <hg/allocator.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/time_series/ref/ref_input_sample.hpp>
#include <hg/time_series/ref/ref_runtime_type.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/util/index.hpp>
#include <hg/util/occupancy_index.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/sparse_bunch.hpp>

#include <algorithm>
#include <exception>
#include <functional>
#include <memory>
#include <stdexcept>
#include <vector>

namespace hg::details {
namespace {

enum class FieldMode : std::uint8_t { direct, routed_reference, dereferenced, adapted };

struct Field {
    FieldMode mode;
    std::size_t state_index;
    const TimeSeriesRuntimeType *runtime_type;

    bool operator==(const Field &) const = default;
};

class FixedCollectionRepresentation;

class FixedCollectionRepresentationRuntimeType final : public TimeSeriesRuntimeType {
  public:
    FixedCollectionRepresentationRuntimeType(const TimeSeriesType &type, std::vector<Field> fields)
        : TimeSeriesRuntimeType{type, 0, 1, false, false, false}, fields_{std::move(fields)} {}

    const TimeSeriesRuntimeType &item_runtime_type(item_id_t id) const override { return *fields_.at(id).runtime_type; }

    std::size_t item_count(const void *) const override { return fields_.size(); }

    ConstItem item(const TimeSeriesState &, const void *value, item_id_t id) const override;

    MutableItem item(void *, item_id_t) const override {
        throw std::logic_error{"a fixed collection reference representation is immutable"};
    }

    void for_each_item_id(const void *, void *context, ItemIdFunction function) const override {
        for (auto id = item_id_t{}; id < fields_.size(); ++id) {
            function(context, id);
        }
    }

    bool all_valid(const TimeSeriesState &last_updated, const void *value) const noexcept override;

    bool all_valid(const TimeSeriesState &last_updated, const void *value,
                   const TimeSeriesType &declared_type) const noexcept override;

    bool item_updated(const TimeSeriesState &last_updated, const void *value, item_id_t id) const override;

    void for_each_updated_item(const TimeSeriesState &last_updated, const void *value, void *context,
                               ItemIdFunction function) const override;

    bool mark_item_modified(void *, item_id_t, EvaluationTime, bool, allocator &) const
        noexcept override {
        std::terminate();
    }

    bool collection_valid(const void *value) const noexcept override;

    void for_each_modified_item(const TimeSeriesState &last_updated, const void *value, EvaluationTime evaluation_time,
                                void *context, ModifiedItemFunction function) const override;

    void copy_tick(const TimeSeriesInputData &, OutputState &) const override {
        throw std::logic_error{"a fixed collection reference representation cannot be an output"};
    }

    void copy(const TimeSeriesInputData &, OutputState &) const override {
        throw std::logic_error{"a fixed collection reference representation cannot be an output"};
    }

    void construct_initial_value(void *) const noexcept override { std::terminate(); }

    void destroy_value(void *, allocator &) const noexcept override { std::terminate(); }

    const Field &field(item_id_t id) const noexcept { return fields_[id]; }

    const ReferenceRepresentationFactory *reference_representation_factory() const noexcept override {
        return fixed_collection_reference_representation_factory();
    }

  private:
    const FixedCollectionRepresentation &representation(const void *value) const noexcept;
    bool fields_all_valid(const TimeSeriesState &last_updated, const void *value,
                          std::size_t field_count) const noexcept;

    std::vector<Field> fields_;
};

class FixedCollectionRepresentation final : public ReferenceRepresentation {
  public:
    FixedCollectionRepresentation(ReferenceProvider &provider, Reference base_reference,
                                 const FixedCollectionRepresentationRuntimeType &runtime_type)
        : ReferenceRepresentation{base_reference}, provider_{&provider}, runtime_type_{&runtime_type},
          routed_items_{&provider.allocation().memory_resource()},
          adapted_items_{&provider.allocation().memory_resource()},
          dereferenced_items_{&provider.allocation().memory_resource()} {
        const auto base = ResolvedTimeSeries::resolve(base_reference);
        last_updated_ = base.last_updated;
        auto release_slots = util::scope_exit{[&]() noexcept {
            for (auto id = item_id_t{}; id < runtime_type_->item_count(nullptr); ++id) {
                const auto &field = runtime_type_->field(id);
                if (field.mode == FieldMode::dereferenced && field.state_index < dereferenced_items_.size()) {
                    auto &item = dereferenced_items_[field.state_index];
                    item.detach(*provider_, *this, id, &notify_target_callback);
                } else if (field.mode == FieldMode::adapted && field.state_index < adapted_items_.size()) {
                    auto &item = adapted_items_[field.state_index];
                    item.detach(provider, *this, id, &notify_target_callback);
                    if (!item.release(provider)) {
                        std::terminate();
                    }
                }
            }
            if (sample_cleanup_registered_) {
                provider_->remove_cycle_callback(this);
            }
            clear_samples();
            modified_.release(provider_->allocation());
        }};
        const auto evaluation_time = provider.owner().evaluation_time();
        initialize_slots(base, evaluation_time);
        update_routed_reference_state(evaluation_time);
        if (any_items_valid() && !last_updated_.valid()) {
            last_updated_.publish(evaluation_time);
        } else if (!any_items_valid() && last_updated_.valid()) {
            last_updated_.invalidate(evaluation_time);
        }
        release_slots.release();
    }

    ResolvedTimeSeries resolve() const override { return {last_updated_, this, runtime_type_}; }

    void notify(OutputChangeContext &context, OutputChange change) override {
        reset_changes(context.evaluation_time());
        update_routed_reference_state(context.evaluation_time());
        provider_->begin_item_notification_batch();
        auto cancel_batch = util::scope_exit{[&]() noexcept { provider_->cancel_item_notification_batch(); }};
        if (change == OutputChange::invalidation) {
            invalidate(context);
        } else if (!last_updated_.valid()) {
            revalidate(context);
        } else {
            const auto base = ResolvedTimeSeries::resolve(base_reference());
            bool changed = false;
            for (auto id = item_id_t{}; id < runtime_type_->item_count(base.storage); ++id) {
                if (!base.runtime_type->item_updated(base.last_updated, base.storage, id)) {
                    continue;
                }

                const auto &field = runtime_type_->field(id);
                if (field.mode == FieldMode::routed_reference) {
                    ReferenceProvider::notify_item_bindings(reference(), id, context);
                    const auto source_item = base.runtime_type->item(base.last_updated, base.storage, id);
                    const auto item_change = source_item.last_updated.became_valid()
                                                 ? OutputChange::revalidation
                                                 : source_item.last_updated.became_invalid()
                                                       ? OutputChange::invalidation
                                                       : OutputChange::update;
                    provider_->notify_subscriptions(routed_items_[field.state_index].subscriptions(), context,
                                                    item_change);
                    continue;
                }
                if (field.mode == FieldMode::direct) {
                    if (field.runtime_type->is_reference()) {
                        ReferenceProvider::notify_item_bindings(reference(), id, context);
                    }
                    modified_.set(id, provider_->allocation());
                    changed = true;
                    continue;
                }
                if (field.mode == FieldMode::adapted) {
                    const auto source_item = base.runtime_type->item(base.last_updated, base.storage, id);
                    const auto item_change = source_item.last_updated.became_valid()
                                                 ? OutputChange::revalidation
                                                 : source_item.last_updated.became_invalid()
                                                       ? OutputChange::invalidation
                                                       : OutputChange::update;
                    adapted_items_[field.state_index].notify_source(context, item_change);
                    continue;
                }
                auto &target = dereferenced_items_[field.state_index];
                track_sample(id, [&](SampledReferenceChange &sample) {
                    target.rebind(*provider_, *this, id, *field.runtime_type, base,
                                  context.evaluation_time(), &notify_target_callback,
                                  &publish_item_changes_callback, sample);
                });
                modified_.set(id, provider_->allocation());
                changed = true;
            }
            if (changed) {
                publish(context, context.evaluation_time());
            }
        }
        provider_->publish_item_notification_batch(context);
        cancel_batch.release();
    }

    void detach() noexcept override {
        if (sample_cleanup_registered_) {
            provider_->remove_cycle_callback(this);
            sample_cleanup_registered_ = false;
        }
        for (auto id = item_id_t{}; id < runtime_type_->item_count(nullptr); ++id) {
            const auto &field = runtime_type_->field(id);
            if (field.mode == FieldMode::dereferenced) {
                auto &item = dereferenced_items_[field.state_index];
                item.detach(*provider_, *this, id, &notify_target_callback);
                continue;
            }
            if (field.mode != FieldMode::adapted) {
                continue;
            }
            auto &item = adapted_items_[field.state_index];
            item.detach(*provider_, *this, id, &notify_target_callback);
        }
    }

    void destroy(allocator &memory) noexcept override {
        clear_samples();
        for (auto &item : adapted_items_) {
            if (!item.release(*provider_)) {
                std::terminate();
            }
        }
        for (auto &item : routed_items_) {
            if (!provider_->release_item_reference(item)) {
                std::terminate();
            }
        }
        modified_.release(memory);
        memory.delete_object(this);
    }

    TimeSeriesRuntimeType::ConstItem item(item_id_t id) const {
        const auto &field = runtime_type_->field(id);
        const auto base = ResolvedTimeSeries::resolve(base_reference());
        if (field.mode == FieldMode::direct) {
            if (base.storage == nullptr) {
                return {*field.runtime_type, initial_time_series_state, nullptr};
            }
            return base.runtime_type->item(base.last_updated, base.storage, id);
        }
        if (field.mode == FieldMode::routed_reference) {
            return {*field.runtime_type, routed_reference_state_, &routed_items_[field.state_index]};
        }
        if (field.mode == FieldMode::adapted) {
            const auto target = ResolvedTimeSeries::resolve(adapted_items_[field.state_index].representation());
            if (target.runtime_type == nullptr) {
                return {*field.runtime_type, initial_time_series_state, nullptr};
            }
            return {*target.runtime_type, target.last_updated, target.storage};
        }

        if (const auto *sample = samples_.get(id, sample_positions_)) {
            return sample->input();
        }
        return dereferenced_items_[field.state_index].input(*field.runtime_type);
    }

    bool item_updated(const TimeSeriesState &last_updated, item_id_t id) const noexcept {
        if (!last_updated.valid() || id >= runtime_type_->item_count(nullptr)) {
            return false;
        }
        const auto &field = runtime_type_->field(id);
        if (field.mode == FieldMode::routed_reference) {
            return routed_reference_state_.became_valid() &&
                   routed_reference_state_.time() == last_updated.time();
        }
        if (item_modified(last_updated, id)) {
            return true;
        }
        if (field.mode != FieldMode::direct) {
            return false;
        }
        const auto base = ResolvedTimeSeries::resolve(base_reference());
        return base.storage != nullptr && base.runtime_type->item_updated(last_updated, base.storage, id);
    }

    bool item_modified(const TimeSeriesState &last_updated, item_id_t id) const noexcept {
        return last_updated.valid() && change_time_ == last_updated.time() && modified_.contains(id);
    }

    void for_each_updated_item(const TimeSeriesState &last_updated, void *context,
                               TimeSeriesRuntimeType::ItemIdFunction function) const {
        for (auto id = item_id_t{}; id < runtime_type_->item_count(nullptr); ++id) {
            if (item_updated(last_updated, id)) {
                function(context, id);
            }
        }
    }

    void for_each_modified_item(const TimeSeriesState &last_updated, EvaluationTime evaluation_time, void *context,
                                TimeSeriesRuntimeType::ModifiedItemFunction function) const {
        auto publish_item = [&](item_id_t id) {
            const auto current = item(id);
            function(context, {id, &current.runtime_type, &current.last_updated, current.value});
        };
        if (!last_updated.valid()) {
            for (auto id = item_id_t{}; id < runtime_type_->item_count(nullptr); ++id) {
                publish_item(id);
            }
            return;
        }
        if (last_updated.time() != evaluation_time) {
            return;
        }
        for_each_updated_item(last_updated, &publish_item, [](void *value, item_id_t id) {
            (*static_cast<decltype(publish_item) *>(value))(id);
        });
    }

    bool collection_valid() const noexcept {
        for (auto id = item_id_t{}; id < runtime_type_->item_count(nullptr); ++id) {
            if (item(id).last_updated.valid()) {
                return true;
            }
        }
        return false;
    }

  private:
    void initialize_slots(const ResolvedTimeSeries &base, EvaluationTime evaluation_time) {
        auto routed_count = std::size_t{};
        auto adapted_count = std::size_t{};
        auto dereferenced_count = std::size_t{};
        for (auto id = item_id_t{}; id < runtime_type_->item_count(base.storage); ++id) {
            const auto mode = runtime_type_->field(id).mode;
            routed_count += mode == FieldMode::routed_reference;
            adapted_count += mode == FieldMode::adapted;
            dereferenced_count += mode == FieldMode::dereferenced;
        }
        routed_items_.reserve(routed_count);
        adapted_items_.reserve(adapted_count);
        dereferenced_items_.reserve(dereferenced_count);
        for (auto id = item_id_t{}; id < runtime_type_->item_count(base.storage); ++id) {
            const auto &field = runtime_type_->field(id);
            if (field.mode == FieldMode::routed_reference) {
                routed_items_.push_back(source_reference(id));
                continue;
            }
            if (field.mode == FieldMode::adapted) {
                adapted_items_.emplace_back();
                auto &item = adapted_items_.back();
                item.set_source(source_reference(id));
                item.bind(*provider_, *this, id, *field.runtime_type, &notify_target_callback,
                          &publish_item_changes_callback);
                continue;
            }
            if (field.mode == FieldMode::dereferenced) {
                dereferenced_items_.emplace_back();
                auto &item = dereferenced_items_.back();
                if (base.last_updated.time() == evaluation_time &&
                    base.runtime_type->item_updated(base.last_updated, base.storage, id)) {
                    track_sample(id, [&](SampledReferenceChange &sample) {
                        item.revalidate(*provider_, *this, id, *field.runtime_type, base, evaluation_time,
                                        &notify_target_callback, &publish_item_changes_callback, sample);
                    });
                    modified_.set(id, provider_->allocation());
                    change_time_ = evaluation_time;
                } else {
                    item.bind(*provider_, *this, id, *field.runtime_type, base, MIN_DT, &notify_target_callback,
                              &publish_item_changes_callback);
                }
            }
        }
    }

    template <typename Operation> void track_sample(item_id_t id, Operation operation) {
        auto &memory = provider_->allocation();
        auto *stored = samples_.get(id, sample_positions_);
        auto sample = SampledReferenceChange{};
        auto &current_sample = stored == nullptr ? sample : *stored;
        auto release_sample = util::scope_exit{[&]() noexcept { sample.release(); }};
        operation(current_sample);
        const auto has_sample = static_cast<bool>(current_sample);

        if (has_sample && !sample_cleanup_registered_) {
            provider_->add_cycle_callback(this, &clear_samples_callback);
            sample_cleanup_registered_ = true;
        }

        if (has_sample && stored == nullptr) {
            sample_positions_.set(id, memory.memory_resource());
            auto reset_position = util::scope_exit{[&]() noexcept { sample_positions_.reset(id); }};
            samples_.emplace_at(id, memory.memory_resource(), sample);
            reset_position.release();
            sample = {};
        } else if (!has_sample && stored != nullptr) {
            samples_.erase_at(id, memory.memory_resource());
            sample_positions_.reset(id);
        }
    }

    void clear_samples() noexcept {
        auto &memory = provider_->allocation();
        for (const auto id : sample_positions_) {
            samples_[id].release();
        }
        samples_.release(sample_positions_, memory.memory_resource());
        sample_positions_.release(memory.memory_resource());
        sample_cleanup_registered_ = false;
    }

    void notify_target(OutputChangeContext &context, item_id_t id, OutputChange change) {
        reset_changes(context.evaluation_time());
        const auto &field = runtime_type_->field(id);
        if (field.mode == FieldMode::adapted) {
            modified_.set(id, provider_->allocation());
            return;
        }
        if (field.mode != FieldMode::dereferenced) {
            return;
        }
        auto &target = dereferenced_items_[field.state_index];
        track_sample(id, [&](SampledReferenceChange &sample) {
            target.target_changed(*field.runtime_type, change, context.evaluation_time(),
                                  provider_->allocation(), sample);
        });
        modified_.set(id, provider_->allocation());
    }

    bool any_items_valid() const noexcept {
        for (auto id = item_id_t{}; id < runtime_type_->item_count(nullptr); ++id) {
            if (item(id).last_updated.valid()) {
                return true;
            }
        }
        return false;
    }

    void update_routed_reference_state(EvaluationTime evaluation_time) noexcept {
        if (routed_reference_state_.valid()) {
            return;
        }
        routed_reference_state_.publish(evaluation_time);
    }

    void publish(OutputChangeContext &context, EvaluationTime time) {
        const auto valid = any_items_valid();
        const auto was_valid = last_updated_.valid();
        last_updated_.update_collection_validity(time, valid);
        if (!valid && !was_valid) {
            return;
        }
        const auto change = valid ? (was_valid ? OutputChange::update : OutputChange::revalidation)
                                  : OutputChange::invalidation;
        ReferenceProvider::notify(reference(), context, change);
    }

    void invalidate(OutputChangeContext &context) {
        auto changed = false;
        for (auto id = item_id_t{}; id < runtime_type_->item_count(nullptr); ++id) {
            const auto &field = runtime_type_->field(id);
            if (field.mode == FieldMode::routed_reference) {
                const auto base = ResolvedTimeSeries::resolve(base_reference());
                if (base.storage == nullptr || !base.runtime_type->item(base.last_updated, base.storage, id)
                                                    .last_updated.valid()) {
                    provider_->notify_subscriptions(routed_items_[field.state_index].subscriptions(), context,
                                                    OutputChange::invalidation);
                }
                continue;
            } else if (field.mode == FieldMode::direct) {
                modified_.set(id, provider_->allocation());
                changed = true;
                continue;
            } else if (field.mode == FieldMode::dereferenced || field.mode == FieldMode::adapted) {
                changed = true;
                if (field.mode == FieldMode::dereferenced) {
                    auto &target = dereferenced_items_[field.state_index];
                    track_sample(id, [&](SampledReferenceChange &sample) {
                        target.invalidate(*provider_, *this, id, *field.runtime_type,
                                          context.evaluation_time(), &notify_target_callback,
                                          &publish_item_changes_callback, sample);
                    });
                    modified_.set(id, provider_->allocation());
                } else {
                    auto &target = adapted_items_[field.state_index];
                    target.invalidate_source(*provider_, *this, id, context, &notify_target_callback);
                }
            }
        }
        if (changed) {
            publish(context, context.evaluation_time());
        }
    }

    void revalidate(OutputChangeContext &context) {
        const auto base = ResolvedTimeSeries::resolve(base_reference());
        if (base.runtime_type == nullptr || base.storage == nullptr) {
            return;
        }
        update_routed_reference_state(context.evaluation_time());
        auto changed = false;
        for (auto id = item_id_t{}; id < runtime_type_->item_count(base.storage); ++id) {
            const auto &field = runtime_type_->field(id);
            if (field.mode == FieldMode::routed_reference) {
                if (base.runtime_type->item(base.last_updated, base.storage, id).last_updated.valid()) {
                    provider_->notify_subscriptions(routed_items_[field.state_index].subscriptions(), context,
                                                    OutputChange::revalidation);
                }
                continue;
            } else if (field.mode == FieldMode::direct) {
                if (field.runtime_type->is_reference()) {
                    ReferenceProvider::notify_item_bindings(reference(), id, context);
                }
                modified_.set(id, provider_->allocation());
                changed = true;
            } else if (field.mode == FieldMode::dereferenced) {
                auto &target = dereferenced_items_[field.state_index];
                track_sample(id, [&](SampledReferenceChange &sample) {
                    target.revalidate(*provider_, *this, id, *field.runtime_type, base,
                                      context.evaluation_time(), &notify_target_callback,
                                      &publish_item_changes_callback, sample);
                });
                modified_.set(id, provider_->allocation());
                changed = true;
            } else {
                auto &target = adapted_items_[field.state_index];
                target.bind(*provider_, *this, id, *field.runtime_type, &notify_target_callback,
                            &publish_item_changes_callback);
                const auto source_item = base.runtime_type->item(base.last_updated, base.storage, id);
                target.notify_source(context, source_item.last_updated.valid() ? OutputChange::revalidation
                                                                               : OutputChange::invalidation);
                modified_.set(id, provider_->allocation());
                changed = true;
            }
        }
        if (changed) {
            publish(context, context.evaluation_time());
        }
    }

    void reset_changes(EvaluationTime evaluation_time) {
        if (change_time_ == evaluation_time) {
            return;
        }
        modified_.clear();
        change_time_ = evaluation_time;
    }

    static void notify_target_callback(OutputChangeContext &context, ReferenceRepresentation *representation,
                                       item_id_t id,
                                       OutputChange change) {
        static_cast<FixedCollectionRepresentation *>(representation)->notify_target(context, id, change);
    }

    static void publish_item_changes_callback(OutputChangeContext &context, ReferenceRepresentation *representation) {
        auto &self = *static_cast<FixedCollectionRepresentation *>(representation);
        self.update_routed_reference_state(context.evaluation_time());
        self.publish(context, context.evaluation_time());
    }

    static void clear_samples_callback(void *representation, EvaluationContext &) noexcept {
        auto &self = *static_cast<FixedCollectionRepresentation *>(representation);
        self.clear_samples();
    }

    ReferenceProvider *provider_;
    const FixedCollectionRepresentationRuntimeType *runtime_type_;
    TimeSeriesState last_updated_;
    TimeSeriesState routed_reference_state_;
    std::pmr::vector<ItemReference> routed_items_;
    std::pmr::vector<AdaptedItem> adapted_items_;
    std::pmr::vector<DereferencedItem> dereferenced_items_;
    util::occupancy_index sample_positions_;
    util::sparse_bunch<SampledReferenceChange> samples_;
    util::index<> modified_;
    EvaluationTime change_time_{MIN_DT};
    bool sample_cleanup_registered_{};
};

const FixedCollectionRepresentation &FixedCollectionRepresentationRuntimeType::representation(
    const void *value) const noexcept {
    return *static_cast<const FixedCollectionRepresentation *>(value);
}

TimeSeriesRuntimeType::ConstItem FixedCollectionRepresentationRuntimeType::item(const TimeSeriesState &,
                                                                                const void *value,
                                                                                item_id_t id) const {
    return representation(value).item(id);
}

bool FixedCollectionRepresentationRuntimeType::all_valid(const TimeSeriesState &last_updated,
                                                          const void *value) const noexcept {
    return fields_all_valid(last_updated, value, fields_.size());
}

bool FixedCollectionRepresentationRuntimeType::all_valid(const TimeSeriesState &last_updated, const void *value,
                                                          const TimeSeriesType &declared_type) const noexcept {
    const auto *declared_list = type_cast<TimeSeriesListType>(&declared_type);
    const auto *declared_bundle = type_cast<TimeSeriesBundleType>(&declared_type);
    if (declared_list == nullptr && declared_bundle == nullptr) {
        return TimeSeriesRuntimeType::all_valid(last_updated, value, declared_type);
    }
    const auto field_count = declared_list != nullptr ? declared_list->item_count() : declared_bundle->item_count();
    if (field_count == std::dynamic_extent) {
        return TimeSeriesRuntimeType::all_valid(last_updated, value, declared_type);
    }
    return fields_all_valid(last_updated, value, field_count);
}

bool FixedCollectionRepresentationRuntimeType::item_updated(const TimeSeriesState &last_updated, const void *value,
                                                             item_id_t id) const {
    return representation(value).item_updated(last_updated, id);
}

void FixedCollectionRepresentationRuntimeType::for_each_updated_item(const TimeSeriesState &last_updated,
                                                                      const void *value, void *context,
                                                                      ItemIdFunction function) const {
    representation(value).for_each_updated_item(last_updated, context, function);
}

bool FixedCollectionRepresentationRuntimeType::collection_valid(const void *value) const noexcept {
    return representation(value).collection_valid();
}

void FixedCollectionRepresentationRuntimeType::for_each_modified_item(
    const TimeSeriesState &last_updated, const void *value, EvaluationTime evaluation_time, void *context,
    ModifiedItemFunction function) const {
    representation(value).for_each_modified_item(last_updated, evaluation_time, context, function);
}

bool FixedCollectionRepresentationRuntimeType::fields_all_valid(const TimeSeriesState &last_updated,
                                                                 const void *value,
                                                                 std::size_t field_count) const noexcept {
    if (!last_updated.valid() || value == nullptr || field_count > fields_.size()) {
        return false;
    }
    const auto &view = representation(value);
    for (auto id = std::size_t{}; id < field_count; ++id) {
        if (!view.item(static_cast<item_id_t>(id)).last_updated.valid()) {
            return false;
        }
    }
    return true;
}

bool is_fixed_collection(const TimeSeriesRuntimeType &runtime_type) noexcept {
    return type_cast<TimeSeriesListType>(&runtime_type.type()) != nullptr ||
           type_cast<TimeSeriesBundleType>(&runtime_type.type()) != nullptr;
}

bool representation_required(const TimeSeriesRuntimeType &provided,
                             const TimeSeriesRuntimeType &requested) noexcept {
    if (!is_fixed_collection(provided) || !is_fixed_collection(requested)) {
        return false;
    }
    const auto &provided_type = static_cast<const FixedItemTimeSeriesType &>(provided.type());
    const auto &requested_type = static_cast<const FixedItemTimeSeriesType &>(requested.type());
    if (provided_type.item_count() < requested_type.item_count()) {
        return false;
    }
    for (auto id = std::size_t{}; id < requested_type.item_count(); ++id) {
        const auto &provided_item = provided.item_runtime_type(static_cast<item_id_t>(id));
        const auto &requested_item = requested.item_runtime_type(static_cast<item_id_t>(id));
        if (provided_item.is_reference() != requested_item.is_reference() ||
            ReferenceProvider::representation_required(provided_item, requested_item)) {
            return true;
        }
    }
    return false;
}

const TimeSeriesRuntimeType &representation_runtime_type(const TimeSeriesRuntimeType &provided,
                                                         const TimeSeriesRuntimeType &requested) {
    const auto &requested_type = static_cast<const FixedItemTimeSeriesType &>(requested.type());
    auto fields = std::vector<Field>{};
    fields.reserve(requested_type.item_count());
    auto routed_count = std::size_t{};
    auto dereferenced_count = std::size_t{};
    auto adapted_count = std::size_t{};
    for (auto id = std::size_t{}; id < requested_type.item_count(); ++id) {
        const auto &provided_item = provided.item_runtime_type(static_cast<item_id_t>(id));
        const auto &requested_item = requested.item_runtime_type(static_cast<item_id_t>(id));
        if (!provided_item.is_reference() && requested_item.is_reference()) {
            const auto &reference_type = static_cast<const TimeSeriesReferenceType &>(requested_item.type());
            fields.push_back({FieldMode::routed_reference, routed_count++,
                              &routed_time_series_reference_runtime_type(reference_type)});
            continue;
        }

        const auto &requested_runtime_type = resolve_time_series_runtime_type(requested_item.type());
        if (provided_item.is_reference() && !requested_item.is_reference()) {
            fields.push_back({FieldMode::dereferenced, dereferenced_count++, &requested_runtime_type});
        } else if (ReferenceProvider::representation_required(provided_item, requested_item)) {
            fields.push_back({FieldMode::adapted, adapted_count++, &requested_runtime_type});
        } else {
            fields.push_back({FieldMode::direct, 0, &requested_runtime_type});
        }
    }

    struct Key {
        const TimeSeriesType *type;
        std::vector<Field> fields;
        bool operator==(const Key &) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key &key) const noexcept {
            auto result = std::hash<const TimeSeriesType *>{}(key.type);
            for (const auto &field : key.fields) {
                result ^= std::hash<std::size_t>{}(std::to_underlying(field.mode)) + 0x9e3779b9 + (result << 6) +
                          (result >> 2);
                result ^= std::hash<std::size_t>{}(field.state_index) + 0x9e3779b9 + (result << 6) + (result >> 2);
                result ^= std::hash<const TimeSeriesRuntimeType *>{}(field.runtime_type) + 0x9e3779b9 +
                          (result << 6) + (result >> 2);
            }
            return result;
        }
    };

    auto key = Key{&requested.type(), fields};
    return RuntimeTypeRegistry::instance().get_or_create<FixedCollectionRepresentationRuntimeType, Key, Hash>(
        std::move(key), [&] {
            return std::make_unique<FixedCollectionRepresentationRuntimeType>(requested.type(), std::move(fields));
        });
}

ReferenceRepresentation *create_representation(ReferenceProvider &provider, Reference base_reference,
                                               const TimeSeriesRuntimeType &, const TimeSeriesRuntimeType &requested,
                                               allocator &memory) {
    const auto &runtime_type = static_cast<const FixedCollectionRepresentationRuntimeType &>(requested);
    return memory.new_object<FixedCollectionRepresentation>(provider, base_reference, runtime_type);
}

const ReferenceRepresentationFactory factory{&representation_required, &representation_runtime_type,
                                             &create_representation};

} // namespace

const ReferenceRepresentationFactory *fixed_collection_reference_representation_factory() noexcept {
    return &factory;
}

} // namespace hg::details
