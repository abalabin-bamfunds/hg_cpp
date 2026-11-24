#include "tsl_reference_representation.hpp"

#include "../ref/collection_item_state.hpp"

#include <hg/allocator.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/time_series/ref/ref_runtime_type.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/util/occupancy_index.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/sparse_bunch.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <vector>

namespace hg::details {
namespace {

enum class ItemMode : std::uint8_t { routed_reference, dereferenced, adapted };

class SparseTslRepresentation;

class SparseTslRepresentationRuntimeType final : public SparseTimeSeriesListRuntimeType {
  public:
    SparseTslRepresentationRuntimeType(const TimeSeriesListType &type, const TimeSeriesRuntimeType &item,
                                       ItemMode mode)
        : SparseTimeSeriesListRuntimeType{type, 0, 1, false, false, false}, item_{&item}, mode_{mode} {}

    const TimeSeriesRuntimeType &item_runtime_type(item_id_t id) const override {
        if (id == key_set_item_id) {
            throw std::out_of_range{"time series list item index is out of range"};
        }
        return *item_;
    }

    std::size_t item_count(const void *value) const override;
    ConstItem item(const void *value, item_id_t id) const override;
    MutableItem item(void *, item_id_t) const override;
    void for_each_item_id(const void *value, void *context, ItemIdFunction function) const override;
    bool all_valid(const TimeSeriesState &last_updated, const void *value) const noexcept override;
    bool item_updated(const TimeSeriesState &last_updated, const void *value, item_id_t id) const override;
    void for_each_updated_item(const TimeSeriesState &last_updated, const void *value, void *context,
                               ItemIdFunction function) const override;
    bool collection_valid(const void *value) const noexcept override;
    void for_each_modified_item(const TimeSeriesState &last_updated, const void *value,
                                EvaluationTime evaluation_time, void *context,
                                ModifiedItemFunction function) const override;
    void invalidate_output(const OutputState &) const override;
    void copy_tick(const TimeSeriesInputData &, OutputState &) const override;
    void copy(const TimeSeriesInputData &, OutputState &) const override;
    void construct_initial_value(void *) const noexcept override;
    void destroy_value(void *, allocator &) const noexcept override;
    bool contains_item_id(const void *value, item_id_t id) const noexcept override;
    bool item_in_range(const TimeSeriesState &last_updated, const void *value, ItemRange range,
                       item_id_t id) const override;
    item_id_t next_item_id(const TimeSeriesState &last_updated, const void *value, ItemRange range,
                           item_id_t start) const override;
    const ReferenceRepresentationFactory *reference_representation_factory() const noexcept override;

    ItemMode mode() const noexcept { return mode_; }

  private:
    static const SparseTslRepresentation &representation(const void *value) noexcept;
    static const SparseTimeSeriesListRuntimeType &base_type(const ResolvedTimeSeries &base) noexcept;

    const TimeSeriesRuntimeType *item_;
    ItemMode mode_;
};

struct RetiredItem {
    item_id_t id;
    EvaluationTime time;
};

class SparseTslRepresentation final : public ReferenceRepresentation {
  public:
    using ItemRange = SparseTimeSeriesListRuntimeType::ItemRange;

    SparseTslRepresentation(ReferenceProvider &provider, Reference base_reference,
                            const SparseTslRepresentationRuntimeType &runtime_type)
        : ReferenceRepresentation{base_reference}, provider_{&provider}, runtime_type_{&runtime_type},
          retired_{&provider.allocation().memory_resource()} {
        auto rollback = util::scope_exit{[&]() noexcept {
            release_items();
            release_storage(provider.allocation().memory_resource());
        }};
        const auto base = ResolvedTimeSeries::resolve(base_reference);
        last_updated_ = base.last_updated;
        if (last_updated_.valid()) {
            routed_reference_state_.publish(last_updated_.time());
        }
        if (base.storage == nullptr) {
            return;
        }
        base_type(base).for_each_item_id(base.storage, this, [](void *value, item_id_t id) {
            static_cast<SparseTslRepresentation *>(value)->add_item(id, MIN_DT, false);
        });
        rollback.release();
    }

    ResolvedTimeSeries resolve() const override { return {last_updated_, this, runtime_type_}; }
    ResolvedTimeSeries base_time_series() const { return ResolvedTimeSeries::resolve(base_reference()); }

    void notify(OutputChangeContext &context, OutputChange change) override {
        release_retired(context.evaluation_time());
        reset_changes(context.evaluation_time());
        provider_->begin_item_notification_batch();
        auto cancel_batch = util::scope_exit{[&]() noexcept { provider_->cancel_item_notification_batch(); }};
        const auto base = ResolvedTimeSeries::resolve(base_reference());
        auto membership_changed = false;
        if (change == OutputChange::invalidation) {
            for_each_source_item(base, SparseTimeSeriesListRuntimeType::ItemRange::removed,
                                 [&](item_id_t id) { remove_item(context, id); });
            publish(context, context.evaluation_time(), false);
        } else if (!last_updated_.valid()) {
            revalidate(context, base);
        } else if (base.storage != nullptr) {
            struct Callback {
                SparseTslRepresentation *view;
                OutputChangeContext *context;
                const ResolvedTimeSeries *base;
                bool *membership_changed;
            } callback{this, &context, &base, &membership_changed};
            base_type(base).for_each_updated_item(base.last_updated, base.storage, &callback,
                                                  [](void *value, item_id_t id) {
                auto &callback = *static_cast<Callback *>(value);
                auto &view = *callback.view;
                if (!view.base_contains(*callback.base, id)) {
                    *callback.membership_changed |= view.remove_item(*callback.context, id);
                    return;
                }
                if (view.base_item_in_range(*callback.base, ItemRange::added, id)) {
                    view.add_item(id, callback.context->evaluation_time(), true);
                    *callback.membership_changed = true;
                    view.update_item(*callback.context, id);
                    return;
                }
                view.update_item(*callback.context, id);
            });
            if (runtime_type_->mode() != ItemMode::adapted || membership_changed) {
                publish(context, context.evaluation_time(), base.last_updated.valid());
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
        for (const auto id : adapted_ids_) {
            adapted_items_[id].detach(*provider_, *this, id, &notify_target_callback);
        }
        for (const auto id : dereferenced_ids_) {
            dereferenced_items_[id].detach(*provider_, *this, id, &notify_target_callback);
        }
    }

    void destroy(allocator &memory) noexcept override {
        release_items();
        release_storage(memory.memory_resource());
        modified_.release(memory);
        added_.release(memory);
        removed_.release(memory);
        updated_.release(memory);
        memory.delete_object(this);
    }

    TimeSeriesRuntimeType::ConstItem item(item_id_t id) const {
        if (!state_exists(id)) {
            return {runtime_type_->item_runtime_type(id), initial_time_series_state, nullptr};
        }
        if (runtime_type_->mode() == ItemMode::routed_reference) {
            return {runtime_type_->item_runtime_type(id), routed_reference_state_, &routed_items_[id]};
        }
        if (runtime_type_->mode() == ItemMode::adapted) {
            const auto target = ResolvedTimeSeries::resolve(adapted_items_[id].representation());
            if (target.runtime_type == nullptr) {
                return {runtime_type_->item_runtime_type(id), initial_time_series_state, nullptr};
            }
            return {*target.runtime_type, target.last_updated, target.storage};
        }
        if (runtime_type_->mode() == ItemMode::dereferenced) {
            if (retired_item_ids_.contains(id)) {
                const auto &snapshot = retired_items_[id];
                return snapshot.runtime_type == nullptr
                           ? TimeSeriesRuntimeType::ConstItem{runtime_type_->item_runtime_type(id),
                                                              snapshot.last_updated, snapshot.storage}
                           : TimeSeriesRuntimeType::ConstItem{*snapshot.runtime_type, snapshot.last_updated,
                                                              snapshot.storage};
            }
            if (const auto *sample = samples_.get(id, sample_positions_)) {
                return sample->input();
            }
            return dereferenced_items_[id].input(runtime_type_->item_runtime_type(id));
        }
        std::terminate();
    }

    bool item_updated(const TimeSeriesState &last_updated, item_id_t id) const noexcept {
        return change_time_ == last_updated.time() && (modified_.contains(id) || removed_.contains(id));
    }

    void for_each_updated_item(const TimeSeriesState &last_updated, void *context,
                               TimeSeriesRuntimeType::ItemIdFunction function) const {
        if (change_time_ != last_updated.time()) {
            return;
        }
        if (last_updated.valid()) {
            for_each_index(modified_, context, function);
        }
        for_each_index(removed_, context, function);
    }

    void for_each_modified_item(const TimeSeriesState &last_updated, EvaluationTime evaluation_time, void *context,
                                TimeSeriesRuntimeType::ModifiedItemFunction function) const {
        struct Callback {
            const SparseTslRepresentation *view;
            void *context;
            TimeSeriesRuntimeType::ModifiedItemFunction function;
        } callback{this, context, function};
        if (!last_updated.valid() && change_time_ != evaluation_time) {
            const auto base = ResolvedTimeSeries::resolve(base_reference());
            if (base.storage != nullptr) {
                base_type(base).for_each_item_id(base.storage, &callback, [](void *value, item_id_t id) {
                    auto &callback = *static_cast<Callback *>(value);
                    const auto current = callback.view->item(id);
                    callback.function(callback.context,
                                      {id, &current.runtime_type, &initial_time_series_state, current.value});
                });
            }
            return;
        }
        if (last_updated.valid() && last_updated.time() != evaluation_time) {
            return;
        }
        if (change_time_ != evaluation_time) {
            return;
        }
        if (last_updated.valid()) {
            for_each_index(modified_, &callback, [](void *value, item_id_t id) {
                auto &callback = *static_cast<Callback *>(value);
                const auto current = callback.view->item(id);
                callback.function(callback.context,
                                  {id, &current.runtime_type, &current.last_updated, current.value});
            });
        }
        for_each_index(removed_, &callback, [](void *value, item_id_t id) {
            auto &callback = *static_cast<Callback *>(value);
            const auto current = callback.view->item(id);
            callback.function(callback.context, {id, &current.runtime_type, &initial_time_series_state,
                                                current.value});
        });
    }

    bool item_in_range(const TimeSeriesState &last_updated, ItemRange range, item_id_t id) const noexcept {
        if (range == ItemRange::current) {
            return base_contains(id);
        }
        if ((!last_updated.valid() && range != ItemRange::removed) || change_time_ != last_updated.time()) {
            return false;
        }
        if (range == ItemRange::added) {
            return added_.contains(id);
        }
        if (range == ItemRange::updated) {
            return updated_.contains(id);
        }
        if (range == ItemRange::removed) {
            return removed_.contains(id);
        }
        return modified_.contains(id);
    }

    item_id_t next_item_id(const TimeSeriesState &last_updated, ItemRange range, item_id_t start) const noexcept {
        if (range == ItemRange::current) {
            const auto base = ResolvedTimeSeries::resolve(base_reference());
            return base.storage == nullptr ? util::occupancy_index::npos
                                           : base_type(base).next_item_id(base.last_updated, base.storage, range,
                                                                          start);
        }
        const util::index<> *indices = range == ItemRange::added     ? &added_
                                       : range == ItemRange::updated ? &updated_
                                       : range == ItemRange::removed ? &removed_
                                                                     : &modified_;
        if ((!last_updated.valid() && range != ItemRange::removed) || change_time_ != last_updated.time()) {
            return util::occupancy_index::npos;
        }
        const auto id = indices->first_set(start);
        return id == indices->size() ? util::occupancy_index::npos : static_cast<item_id_t>(id);
    }

    bool collection_valid() const noexcept {
        const auto base = ResolvedTimeSeries::resolve(base_reference());
        return base.storage != nullptr && base_type(base).collection_valid(base.storage);
    }

  private:
    void attach_sources() noexcept override {
        for (const auto id : routed_ids_) {
            routed_items_[id].set_source_parent(*this);
        }
        for (const auto id : adapted_ids_) {
            adapted_items_[id].set_source_parent(*this);
        }
    }

    void release_items() noexcept {
        for (const auto id : adapted_ids_) {
            auto &item = adapted_items_[id];
            item.detach(*provider_, *this, id, &notify_target_callback);
            if (!item.release(*provider_)) {
                std::terminate();
            }
        }
        for (const auto id : routed_ids_) {
            if (!provider_->release_item_reference(routed_items_[id])) {
                std::terminate();
            }
        }
        for (const auto id : dereferenced_ids_) {
            auto &item = dereferenced_items_[id];
            item.detach(*provider_, *this, id, &notify_target_callback);
        }
        clear_samples();
    }

    void release_storage(std::pmr::memory_resource &memory) noexcept {
        routed_items_.release(routed_ids_, memory);
        adapted_items_.release(adapted_ids_, memory);
        dereferenced_items_.release(dereferenced_ids_, memory);
        retired_items_.release(retired_item_ids_, memory);
        routed_ids_.release(memory);
        adapted_ids_.release(memory);
        dereferenced_ids_.release(memory);
        retired_item_ids_.release(memory);
    }

    static void for_each_index(const util::index<> &indices, void *context,
                               TimeSeriesRuntimeType::ItemIdFunction function) {
        for (const auto id : indices) {
            function(context, id);
        }
    }

    static const SparseTimeSeriesListRuntimeType &base_type(const ResolvedTimeSeries &base) noexcept {
        return static_cast<const SparseTimeSeriesListRuntimeType &>(*base.runtime_type);
    }

    bool base_contains(const ResolvedTimeSeries &base, item_id_t id) const noexcept {
        return base.storage != nullptr && base_type(base).contains_item_id(base.storage, id);
    }

    bool base_contains(item_id_t id) const noexcept {
        return base_contains(ResolvedTimeSeries::resolve(base_reference()), id);
    }

    bool base_item_in_range(const ResolvedTimeSeries &base, ItemRange range, item_id_t id) const {
        return base.storage != nullptr && base_type(base).item_in_range(base.last_updated, base.storage, range, id);
    }

    template <typename Function> void for_each_source_item(const ResolvedTimeSeries &base, ItemRange range,
                                                           Function function) const {
        if (base.storage == nullptr) {
            return;
        }
        for (auto id = base_type(base).next_item_id(base.last_updated, base.storage, range, 0);
             id != util::occupancy_index::npos;
             id = base_type(base).next_item_id(base.last_updated, base.storage, range, id + 1)) {
            function(id);
        }
    }

    bool add_item(item_id_t id, EvaluationTime evaluation_time, bool mark_added) {
        const auto restored = restore_item(id, evaluation_time);
        const auto mode = runtime_type_->mode();
        auto &memory = provider_->allocation();
        const auto base = ResolvedTimeSeries::resolve(base_reference());
        if (mode == ItemMode::routed_reference && !routed_ids_.contains(id)) {
            routed_items_.emplace_at(id, memory.memory_resource(), source_reference(id));
            auto rollback = util::scope_exit{[&]() noexcept {
                if (!provider_->release_item_reference(routed_items_[id])) {
                    std::terminate();
                }
                routed_items_.erase_at(id, memory.memory_resource());
            }};
            routed_ids_.set(id, memory.memory_resource());
            rollback.release();
        } else if (mode == ItemMode::adapted && !adapted_ids_.contains(id)) {
            adapted_items_.emplace_at(id, memory.memory_resource());
            auto rollback = util::scope_exit{[&]() noexcept {
                auto &item = adapted_items_[id];
                item.detach(*provider_, *this, id, &notify_target_callback);
                if (!item.release(*provider_)) {
                    std::terminate();
                }
                adapted_ids_.reset(id);
                adapted_items_.erase_at(id, memory.memory_resource());
            }};
            adapted_ids_.set(id, memory.memory_resource());
            auto &item = adapted_items_[id];
            item.set_source(source_reference(id));
            item.bind(*provider_, *this, id, runtime_type_->item_runtime_type(id), &notify_target_callback,
                      &publish_item_changes_callback);
            rollback.release();
        } else if (mode == ItemMode::dereferenced && !dereferenced_ids_.contains(id)) {
            dereferenced_items_.emplace_at(id, memory.memory_resource());
            auto rollback = util::scope_exit{[&]() noexcept {
                auto &item = dereferenced_items_[id];
                item.detach(*provider_, *this, id, &notify_target_callback);
                erase_sample(id);
                dereferenced_ids_.reset(id);
                dereferenced_items_.erase_at(id, memory.memory_resource());
            }};
            dereferenced_ids_.set(id, memory.memory_resource());
            dereferenced_items_[id].bind(*provider_, *this, id, runtime_type_->item_runtime_type(id), base,
                                         evaluation_time, &notify_target_callback,
                                         &publish_item_changes_callback);
            rollback.release();
        }
        if (mark_added) {
            mark_added_item(id);
        }
        return restored;
    }

    void update_item(OutputChangeContext &context, item_id_t id) {
        if (runtime_type_->mode() == ItemMode::routed_reference) {
            const auto base = ResolvedTimeSeries::resolve(base_reference());
            const auto source_item = base_type(base).item(base.storage, id);
            const auto item_change = source_item.last_updated.became_valid()
                                         ? OutputChange::revalidation
                                         : source_item.last_updated.became_invalid()
                                               ? OutputChange::invalidation
                                               : OutputChange::update;
            provider_->notify_item_bindings(reference(), id, context);
            provider_->notify_subscriptions(routed_items_[id].subscriptions(), context, item_change);
            mark_updated(id);
            return;
        }
        if (runtime_type_->mode() == ItemMode::adapted) {
            const auto base = ResolvedTimeSeries::resolve(base_reference());
            const auto source_item = base_type(base).item(base.storage, id);
            const auto item_change = source_item.last_updated.became_valid()
                                         ? OutputChange::revalidation
                                         : source_item.last_updated.became_invalid()
                                               ? OutputChange::invalidation
                                               : OutputChange::update;
            adapted_items_[id].notify_source(context, item_change);
            return;
        }
        const auto base = ResolvedTimeSeries::resolve(base_reference());
        auto &target = dereferenced_items_[id];
        track_sample(id, [&](SampledReferenceChange &sample) {
            target.rebind(*provider_, *this, id, runtime_type_->item_runtime_type(id), base,
                          context.evaluation_time(), &notify_target_callback,
                          &publish_item_changes_callback, sample);
        });
        mark_updated(id);
    }

    bool remove_item(OutputChangeContext &context, item_id_t id) {
        if (!state_exists(id)) {
            return false;
        }
        if (runtime_type_->mode() == ItemMode::adapted && adapted_ids_.contains(id)) {
            adapted_items_[id].stop_notifications(*provider_, *this, id, &notify_target_callback);
        } else if (runtime_type_->mode() == ItemMode::dereferenced && dereferenced_ids_.contains(id)) {
            const auto current = item(id);
            if (!retired_item_ids_.contains(id)) {
                retired_items_.emplace_at(id, provider_->allocation().memory_resource(),
                                          ResolvedTimeSeries{current.last_updated, current.value,
                                                             &current.runtime_type});
                retired_item_ids_.set(id, provider_->allocation().memory_resource());
            }
            dereferenced_items_[id].detach(*provider_, *this, id, &notify_target_callback);
        } else if (runtime_type_->mode() == ItemMode::routed_reference && routed_ids_.contains(id)) {
            provider_->notify_subscriptions(routed_items_[id].subscriptions(), context, OutputChange::invalidation);
        }
        modified_.reset(id);
        added_.reset(id);
        updated_.reset(id);
        provider_->notify_item_bindings(reference(), id, context);
        removed_.set(id, provider_->allocation());
        retire_item(id, context.evaluation_time());
        return true;
    }

    void revalidate(OutputChangeContext &context, const ResolvedTimeSeries &base) {
        for_each_source_item(base, ItemRange::current, [&](item_id_t id) {
            const auto existed = state_exists(id);
            const auto restored = add_item(id, context.evaluation_time(), true);
            if (!existed) {
                return;
            }
            if (runtime_type_->mode() == ItemMode::adapted) {
                const auto source_item = base_type(base).item(base.storage, id);
                adapted_items_[id].notify_source(context, source_item.last_updated.valid()
                                                          ? OutputChange::revalidation
                                                          : OutputChange::invalidation);
            } else if (runtime_type_->mode() == ItemMode::dereferenced) {
                if (!restored) {
                    track_sample(id, [&](SampledReferenceChange &sample) {
                        dereferenced_items_[id].revalidate(
                            *provider_, *this, id, runtime_type_->item_runtime_type(id), base,
                            context.evaluation_time(), &notify_target_callback, &publish_item_changes_callback,
                            sample);
                    });
                }
            } else if (runtime_type_->mode() == ItemMode::routed_reference) {
                provider_->notify_subscriptions(routed_items_[id].subscriptions(), context,
                                                OutputChange::revalidation);
            }
        });
        if (runtime_type_->mode() == ItemMode::routed_reference && !routed_reference_state_.valid()) {
            routed_reference_state_.publish(context.evaluation_time());
        }
        publish(context, context.evaluation_time(), base.last_updated.valid());
    }

    void publish(OutputChangeContext &context, EvaluationTime time, bool valid) {
        const auto was_valid = last_updated_.valid();
        last_updated_.update_collection_validity(time, valid);
        if (runtime_type_->mode() == ItemMode::routed_reference) {
            if (valid && !routed_reference_state_.valid()) {
                routed_reference_state_.publish(time);
            } else if (!valid && routed_reference_state_.valid()) {
                routed_reference_state_.invalidate(time);
            }
        }
        if (!valid && !was_valid) {
            return;
        }
        const auto change = valid ? (was_valid ? OutputChange::update : OutputChange::revalidation)
                                  : OutputChange::invalidation;
        ReferenceProvider::notify(reference(), context, change);
    }

    void mark_added_item(item_id_t id) {
        removed_.reset(id);
        updated_.reset(id);
        modified_.set(id, provider_->allocation());
        added_.set(id, provider_->allocation());
    }

    void mark_updated(item_id_t id) {
        removed_.reset(id);
        modified_.set(id, provider_->allocation());
        if (!added_.contains(id)) {
            updated_.set(id, provider_->allocation());
        }
    }

    void reset_changes(EvaluationTime time) {
        if (change_time_ == time) {
            return;
        }
        change_time_ = time;
        modified_.clear();
        added_.clear();
        removed_.clear();
        updated_.clear();
    }

    bool state_exists(item_id_t id) const noexcept {
        switch (runtime_type_->mode()) {
        case ItemMode::routed_reference:
            return routed_ids_.contains(id);
        case ItemMode::adapted:
            return adapted_ids_.contains(id);
        case ItemMode::dereferenced:
            return dereferenced_ids_.contains(id);
        }
        return false;
    }

    void retire_item(item_id_t id, EvaluationTime time) {
        const auto found = std::ranges::find(retired_, id, &RetiredItem::id);
        if (found == retired_.end()) {
            retired_.push_back({id, time});
        }
    }

    bool restore_item(item_id_t id, EvaluationTime evaluation_time) {
        const auto found = std::ranges::find(retired_, id, &RetiredItem::id);
        if (found == retired_.end()) {
            return false;
        }
        retired_.erase(found);
        if (retired_item_ids_.contains(id)) {
            retired_items_.erase_at(id, provider_->allocation().memory_resource());
            retired_item_ids_.reset(id);
        }
        if (runtime_type_->mode() == ItemMode::adapted) {
            adapted_items_[id].bind(*provider_, *this, id, runtime_type_->item_runtime_type(id),
                                    &notify_target_callback, &publish_item_changes_callback);
        } else if (runtime_type_->mode() == ItemMode::dereferenced) {
            const auto base = ResolvedTimeSeries::resolve(base_reference());
            track_sample(id, [&](SampledReferenceChange &sample) {
                dereferenced_items_[id].rebind(*provider_, *this, id,
                                                runtime_type_->item_runtime_type(id), base,
                                                evaluation_time, &notify_target_callback,
                                                &publish_item_changes_callback, sample);
            });
        }
        return true;
    }

    void release_retired(EvaluationTime time) noexcept {
        auto retained = retired_.begin();
        for (const auto retired : retired_) {
            if (retired.time >= time || !release_item(retired.id)) {
                *retained++ = retired;
                continue;
            }
            erase_item(retired.id);
        }
        retired_.erase(retained, retired_.end());
    }

    bool release_item(item_id_t id) noexcept {
        if (runtime_type_->mode() == ItemMode::routed_reference) {
            return !routed_ids_.contains(id) || provider_->release_item_reference(routed_items_[id]);
        }
        if (runtime_type_->mode() == ItemMode::adapted) {
            auto &item = adapted_items_[id];
            item.stop_notifications(*provider_, *this, id, &notify_target_callback);
            return item.release(*provider_);
        }
        return true;
    }

    void erase_item(item_id_t id) noexcept {
        auto &memory = provider_->allocation().memory_resource();
        if (runtime_type_->mode() == ItemMode::routed_reference && routed_ids_.contains(id)) {
            routed_items_.erase_at(id, memory);
            routed_ids_.reset(id);
        } else if (runtime_type_->mode() == ItemMode::adapted && adapted_ids_.contains(id)) {
            adapted_items_.erase_at(id, memory);
            adapted_ids_.reset(id);
        } else if (runtime_type_->mode() == ItemMode::dereferenced && dereferenced_ids_.contains(id)) {
            erase_sample(id);
            dereferenced_items_.erase_at(id, memory);
            dereferenced_ids_.reset(id);
            if (retired_item_ids_.contains(id)) {
                retired_items_.erase_at(id, memory);
                retired_item_ids_.reset(id);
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

    void erase_sample(item_id_t id) noexcept {
        if (!sample_positions_.contains(id)) {
            return;
        }
        auto &memory = provider_->allocation();
        samples_[id].release();
        samples_.erase_at(id, memory.memory_resource());
        sample_positions_.reset(id);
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
        if (runtime_type_->mode() == ItemMode::dereferenced) {
            auto &target = dereferenced_items_[id];
            track_sample(id, [&](SampledReferenceChange &sample) {
                target.target_changed(runtime_type_->item_runtime_type(id), change,
                                      context.evaluation_time(), provider_->allocation(), sample);
            });
        }
        mark_updated(id);
        if (runtime_type_->mode() != ItemMode::adapted) {
            publish(context, context.evaluation_time(), collection_valid());
        }
    }

    static void notify_target_callback(OutputChangeContext &context, ReferenceRepresentation *representation,
                                       item_id_t id,
                                       OutputChange change) {
        static_cast<SparseTslRepresentation *>(representation)->notify_target(context, id, change);
    }

    static void publish_item_changes_callback(OutputChangeContext &context, ReferenceRepresentation *representation) {
        auto &self = *static_cast<SparseTslRepresentation *>(representation);
        self.reset_changes(context.evaluation_time());
        self.publish(context, context.evaluation_time(), self.collection_valid());
    }

    static void clear_samples_callback(void *representation, EvaluationContext &) noexcept {
        auto &self = *static_cast<SparseTslRepresentation *>(representation);
        self.clear_samples();
    }

    ReferenceProvider *provider_;
    const SparseTslRepresentationRuntimeType *runtime_type_;
    TimeSeriesState last_updated_;
    TimeSeriesState routed_reference_state_;
    util::sparse_bunch<ItemReference> routed_items_;
    util::sparse_bunch<AdaptedItem> adapted_items_;
    util::sparse_bunch<DereferencedItem> dereferenced_items_;
    util::sparse_bunch<ResolvedTimeSeries> retired_items_;
    util::occupancy_index routed_ids_;
    util::occupancy_index adapted_ids_;
    util::occupancy_index dereferenced_ids_;
    util::occupancy_index retired_item_ids_;
    util::occupancy_index sample_positions_;
    util::sparse_bunch<SampledReferenceChange> samples_;
    util::index<> modified_;
    util::index<> added_;
    util::index<> removed_;
    util::index<> updated_;
    std::pmr::vector<RetiredItem> retired_;
    EvaluationTime change_time_{MIN_DT};
    bool sample_cleanup_registered_{};
};

const SparseTslRepresentation &SparseTslRepresentationRuntimeType::representation(const void *value) noexcept {
    return *static_cast<const SparseTslRepresentation *>(value);
}

const SparseTimeSeriesListRuntimeType &SparseTslRepresentationRuntimeType::base_type(
    const ResolvedTimeSeries &base) noexcept {
    return static_cast<const SparseTimeSeriesListRuntimeType &>(*base.runtime_type);
}

std::size_t SparseTslRepresentationRuntimeType::item_count(const void *value) const {
    const auto base = representation(value).base_time_series();
    return base.storage == nullptr ? 0 : base_type(base).item_count(base.storage);
}

TimeSeriesRuntimeType::ConstItem SparseTslRepresentationRuntimeType::item(const void *value, item_id_t id) const {
    return representation(value).item(id);
}

TimeSeriesRuntimeType::MutableItem SparseTslRepresentationRuntimeType::item(void *, item_id_t) const {
    throw std::logic_error{"a sparse TSL reference representation is immutable"};
}

void SparseTslRepresentationRuntimeType::for_each_item_id(const void *value, void *context,
                                                           ItemIdFunction function) const {
    const auto base = representation(value).base_time_series();
    if (base.storage != nullptr) {
        base_type(base).for_each_item_id(base.storage, context, function);
    }
}

bool SparseTslRepresentationRuntimeType::all_valid(const TimeSeriesState &last_updated,
                                                   const void *value) const noexcept {
    if (!last_updated.valid()) {
        return false;
    }
    const auto &view = representation(value);
    const auto base = view.base_time_series();
    if (base.storage == nullptr) {
        return false;
    }
    const auto &runtime_type = base_type(base);
    for (auto id = runtime_type.next_item_id(base.last_updated, base.storage,
                                             SparseTimeSeriesListRuntimeType::ItemRange::current, 0);
         id != util::occupancy_index::npos;
         id = runtime_type.next_item_id(base.last_updated, base.storage,
                                        SparseTimeSeriesListRuntimeType::ItemRange::current, id + 1)) {
        if (!view.item(id).last_updated.valid()) {
            return false;
        }
    }
    return true;
}

bool SparseTslRepresentationRuntimeType::item_updated(const TimeSeriesState &last_updated, const void *value,
                                                      item_id_t id) const {
    return representation(value).item_updated(last_updated, id);
}

void SparseTslRepresentationRuntimeType::for_each_updated_item(const TimeSeriesState &last_updated,
                                                               const void *value, void *context,
                                                               ItemIdFunction function) const {
    representation(value).for_each_updated_item(last_updated, context, function);
}

bool SparseTslRepresentationRuntimeType::collection_valid(const void *value) const noexcept {
    return representation(value).collection_valid();
}

void SparseTslRepresentationRuntimeType::for_each_modified_item(const TimeSeriesState &last_updated,
                                                                const void *value, EvaluationTime evaluation_time,
                                                                void *context,
                                                                ModifiedItemFunction function) const {
    representation(value).for_each_modified_item(last_updated, evaluation_time, context, function);
}

void SparseTslRepresentationRuntimeType::invalidate_output(const OutputState &) const {
    throw std::logic_error{"a sparse TSL reference representation cannot be an output"};
}

void SparseTslRepresentationRuntimeType::copy_tick(const TimeSeriesInputData &, OutputState &) const {
    throw std::logic_error{"a sparse TSL reference representation cannot be an output"};
}

void SparseTslRepresentationRuntimeType::copy(const TimeSeriesInputData &, OutputState &) const {
    throw std::logic_error{"a sparse TSL reference representation cannot be an output"};
}

void SparseTslRepresentationRuntimeType::construct_initial_value(void *) const noexcept { std::terminate(); }
void SparseTslRepresentationRuntimeType::destroy_value(void *, allocator &) const noexcept { std::terminate(); }

bool SparseTslRepresentationRuntimeType::contains_item_id(const void *value, item_id_t id) const noexcept {
    const auto base = representation(value).base_time_series();
    return base.storage != nullptr && base_type(base).contains_item_id(base.storage, id);
}

bool SparseTslRepresentationRuntimeType::item_in_range(const TimeSeriesState &last_updated, const void *value,
                                                       ItemRange range, item_id_t id) const {
    return representation(value).item_in_range(last_updated, range, id);
}

item_id_t SparseTslRepresentationRuntimeType::next_item_id(const TimeSeriesState &last_updated, const void *value,
                                                           ItemRange range, item_id_t start) const {
    return representation(value).next_item_id(last_updated, range, start);
}

const ReferenceRepresentationFactory *SparseTslRepresentationRuntimeType::reference_representation_factory()
    const noexcept {
    return sparse_tsl_reference_representation_factory();
}

bool representation_required(const TimeSeriesRuntimeType &provided, const TimeSeriesRuntimeType &requested) noexcept {
    const auto &provided_list = static_cast<const SparseTimeSeriesListRuntimeType &>(provided);
    const auto &requested_list = static_cast<const SparseTimeSeriesListRuntimeType &>(requested);
    const auto &provided_item = provided_list.item_runtime_type(0);
    const auto &requested_item = requested_list.item_runtime_type(0);
    if (provided_item.is_reference() != requested_item.is_reference()) {
        return true;
    }
    return !provided_item.is_reference() && ReferenceProvider::representation_required(provided_item, requested_item);
}

const TimeSeriesRuntimeType &representation_runtime_type(const TimeSeriesRuntimeType &provided,
                                                         const TimeSeriesRuntimeType &requested) {
    const auto &provided_list = static_cast<const SparseTimeSeriesListRuntimeType &>(provided);
    const auto &requested_list = static_cast<const SparseTimeSeriesListRuntimeType &>(requested);
    const auto &provided_item = provided_list.item_runtime_type(0);
    const auto &requested_item = requested_list.item_runtime_type(0);
    auto mode = ItemMode::adapted;
    const auto *output_item = &requested_item;
    if (provided_item.is_reference() && !requested_item.is_reference()) {
        mode = ItemMode::dereferenced;
    } else if (!provided_item.is_reference() && requested_item.is_reference()) {
        mode = ItemMode::routed_reference;
        const auto &reference_type = static_cast<const TimeSeriesReferenceType &>(requested_item.type());
        output_item = &routed_time_series_reference_runtime_type(reference_type);
    }

    struct Key {
        const TimeSeriesType *type;
        const TimeSeriesRuntimeType *output_item;
        ItemMode mode;
        bool operator==(const Key &) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key &key) const noexcept {
            auto result = std::hash<const TimeSeriesType *>{}(key.type);
            result ^= std::hash<const TimeSeriesRuntimeType *>{}(key.output_item) + 0x9e3779b9 + (result << 6) +
                      (result >> 2);
            result ^= std::hash<std::underlying_type_t<ItemMode>>{}(std::to_underlying(key.mode)) + 0x9e3779b9 +
                      (result << 6) + (result >> 2);
            return result;
        }
    };

    const auto key = Key{&requested.type(), output_item, mode};
    return RuntimeTypeRegistry::instance().get_or_create<SparseTslRepresentationRuntimeType, Key, Hash>(
        key, [&] {
            return std::make_unique<SparseTslRepresentationRuntimeType>(
                static_cast<const TimeSeriesListType &>(*key.type), *key.output_item, key.mode);
        });
}

ReferenceRepresentation *create_representation(ReferenceProvider &provider, Reference base_reference,
                                               const TimeSeriesRuntimeType &, const TimeSeriesRuntimeType &requested,
                                               allocator &memory) {
    const auto &runtime_type = static_cast<const SparseTslRepresentationRuntimeType &>(requested);
    return memory.new_object<SparseTslRepresentation>(provider, base_reference, runtime_type);
}

const ReferenceRepresentationFactory factory{&representation_required, &representation_runtime_type,
                                             &create_representation};

} // namespace

const ReferenceRepresentationFactory *sparse_tsl_reference_representation_factory() noexcept { return &factory; }

} // namespace hg::details
