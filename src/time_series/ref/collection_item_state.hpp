#pragma once

#include <hg/time_series/ref/ref_input_sample.hpp>
#include <hg/time_series/ref/ref_provider.hpp>

namespace hg::details {

struct DereferencedItem {
    TimeSeriesRuntimeType::ConstItem input(const TimeSeriesRuntimeType &expected_type) const {
        if (sample_) {
            return sample_.input();
        }
        if (!output_last_updated_.valid() || !reference_) {
            return {expected_type, output_last_updated_, nullptr};
        }
        const auto target = ResolvedTimeSeries::resolve(reference_);
        if (target.runtime_type == nullptr) {
            return {expected_type, output_last_updated_, nullptr};
        }
        return {*target.runtime_type, output_last_updated_, target.storage};
    }

    ResolvedTimeSeries snapshot() const noexcept { return {last_updated_, storage_, runtime_type_}; }
    void bind(ReferenceProvider &provider, void *receiver, item_id_t id, const TimeSeriesRuntimeType &requested_type,
              const ResolvedTimeSeries &base, EvaluationTime evaluation_time,
              ItemChangeNotificationFunction notify_item_change,
              ItemChangePublicationFunction publish_item_changes) {
        auto selected = select_reference(base, id, requested_type);
        replace_reference(provider, receiver, id, selected, notify_item_change, publish_item_changes);
        refresh_snapshot();
        if (evaluation_time == MIN_DT) {
            output_last_updated_ = runtime_type_ == nullptr ? initial_time_series_state : last_updated_;
            return;
        }
        update_output_state(last_updated_.valid(), evaluation_time);
    }

    bool rebind(ReferenceProvider &provider, void *receiver, item_id_t id,
                const TimeSeriesRuntimeType &requested_type, const ResolvedTimeSeries &base,
                EvaluationTime evaluation_time, ItemChangeNotificationFunction notify_item_change,
                ItemChangePublicationFunction publish_item_changes) {
        const auto previous_reference = reference_;
        const auto previous = snapshot();
        const auto selected = select_reference(base, id, requested_type);
        if (selected == previous_reference) {
            refresh_snapshot();
            update_output_state(last_updated_.valid(), evaluation_time);
            return false;
        }

        replace_reference(provider, receiver, id, selected, notify_item_change, publish_item_changes);
        const auto current = target();
        const auto has_sample = replace_sample(requested_type, previous, current, evaluation_time,
                                               provider.allocation());
        refresh_snapshot();
        update_output_state(current.valid(), evaluation_time);
        return has_sample;
    }

    bool revalidate(ReferenceProvider &provider, void *receiver, item_id_t id,
                    const TimeSeriesRuntimeType &requested_type, const ResolvedTimeSeries &base,
                    EvaluationTime evaluation_time, ItemChangeNotificationFunction notify_item_change,
                    ItemChangePublicationFunction publish_item_changes) {
        const auto previous = snapshot();
        bind(provider, receiver, id, requested_type, base, evaluation_time, notify_item_change,
             publish_item_changes);
        const auto current = target();
        return replace_sample(requested_type, previous, current, evaluation_time, provider.allocation());
    }

    bool target_changed(const TimeSeriesRuntimeType &requested_type, OutputChange change,
                        EvaluationTime evaluation_time, allocator &memory) {
        const auto previous = snapshot();
        const auto current = target();
        auto has_sample = false;
        if (change == OutputChange::invalidation) {
            has_sample = replace_sample(requested_type, previous, {}, evaluation_time, memory);
        } else if (change == OutputChange::revalidation) {
            has_sample = replace_sample(requested_type, {}, current, evaluation_time, memory);
        }
        refresh_snapshot();
        update_output_state(current.valid(), evaluation_time);
        return has_sample;
    }

    bool invalidate(ReferenceProvider &provider, void *receiver, item_id_t id,
                    const TimeSeriesRuntimeType &requested_type, EvaluationTime evaluation_time,
                    ItemChangeNotificationFunction notify_item_change,
                    ItemChangePublicationFunction publish_item_changes) {
        const auto previous = snapshot();
        const auto has_sample = replace_sample(requested_type, previous, {}, evaluation_time, provider.allocation());
        if (output_last_updated_.valid()) {
            output_last_updated_.invalidate(evaluation_time);
        }
        replace_reference(provider, receiver, id, {}, notify_item_change, publish_item_changes);
        refresh_snapshot();
        return has_sample;
    }

    void detach(ReferenceProvider &provider, void *receiver, item_id_t id,
                ItemChangeNotificationFunction notify_item_change) noexcept {
        unsubscribe(provider, receiver, id, notify_item_change);
        reference_ = {};
    }

    void clear_sample() noexcept {
        sample_.release();
        sample_ = {};
    }

  private:
    static Reference select_reference(const ResolvedTimeSeries &base, item_id_t id,
                                      const TimeSeriesRuntimeType &requested_type) {
        auto selected = Reference{};
        if (base.storage != nullptr) {
            const auto source_item = base.runtime_type->item(base.storage, id);
            if (source_item.last_updated.valid() && source_item.value != nullptr) {
                selected = source_item.runtime_type.reference(source_item.value);
            }
        }
        return selected ? ReferenceProvider::representation(selected, requested_type) : Reference{};
    }

    void refresh_snapshot() noexcept {
        if (!reference_) {
            last_updated_ = initial_time_series_state;
            storage_ = nullptr;
            runtime_type_ = nullptr;
            return;
        }
        const auto current = ResolvedTimeSeries::resolve(reference_);
        if (current.runtime_type != nullptr) {
            last_updated_ = current.last_updated;
            storage_ = current.storage;
            runtime_type_ = current.runtime_type;
            return;
        }
        last_updated_ = initial_time_series_state;
        storage_ = nullptr;
        runtime_type_ = nullptr;
    }

    bool replace_sample(const TimeSeriesRuntimeType &requested_type, ResolvedTimeSeries previous,
                        ResolvedTimeSeries current, EvaluationTime evaluation_time, allocator &memory) {
        if (sample_) {
            previous = sample_.previous();
        }
        if (!previous.valid() && !current.valid()) {
            clear_sample();
            return false;
        }
        auto replacement = SampledReferenceChange::create(requested_type, previous, current, evaluation_time, memory);
        clear_sample();
        if (!replacement) {
            return false;
        }
        sample_ = replacement;
        return true;
    }

    void update_output_state(bool valid, EvaluationTime evaluation_time) noexcept {
        output_last_updated_.update_collection_validity(evaluation_time, valid);
    }

    ResolvedTimeSeries target() const {
        return reference_ ? ResolvedTimeSeries::resolve(reference_) : ResolvedTimeSeries{};
    }

    void replace_reference(ReferenceProvider &provider, void *receiver, item_id_t id, Reference selected,
                           ItemChangeNotificationFunction notify_item_change,
                           ItemChangePublicationFunction publish_item_changes) {
        unsubscribe(provider, receiver, id, notify_item_change);
        reference_ = selected;
        if (reference_) {
            ReferenceProvider::add_item_notification(reference_, provider.owner(), receiver, id, notify_item_change,
                                                     publish_item_changes);
        }
    }

    void unsubscribe(ReferenceProvider &provider, void *receiver, item_id_t id,
                     ItemChangeNotificationFunction notify_item_change) noexcept {
        if (reference_) {
            ReferenceProvider::remove_item_notification(reference_, provider.owner(), receiver, id,
                                                        notify_item_change);
        }
    }

    Reference reference_;
    TimeSeriesState last_updated_;
    TimeSeriesState output_last_updated_;
    const void *storage_{};
    const TimeSeriesRuntimeType *runtime_type_{};
    SampledReferenceChange sample_;
};

struct AdaptedItem {
    void set_source(ItemReference source) noexcept { source_ = source; }

    Reference representation() const noexcept { return representation_; }

    void bind(ReferenceProvider &provider, void *receiver, item_id_t id,
              const TimeSeriesRuntimeType &requested_type, ItemChangeNotificationFunction notify_item_change,
              ItemChangePublicationFunction publish_item_changes) {
        unsubscribe(provider, receiver, id, notify_item_change);
        representation_ = ReferenceProvider::representation(Reference{&source_}, requested_type);
        ReferenceProvider::add_item_notification(representation_, provider.owner(), receiver, id, notify_item_change,
                                                 publish_item_changes);
    }

    void invalidate_source(ReferenceProvider &provider, void *receiver, item_id_t id,
                           OutputChangeContext &context, ItemChangeNotificationFunction notify_item_change) {
        notify_source(context, OutputChange::invalidation);
        unsubscribe(provider, receiver, id, notify_item_change);
    }

    void detach(ReferenceProvider &provider, void *receiver, item_id_t id,
                ItemChangeNotificationFunction notify_item_change) noexcept {
        unsubscribe(provider, receiver, id, notify_item_change);
        representation_ = {};
    }

    void stop_notifications(ReferenceProvider &provider, void *receiver, item_id_t id,
                            ItemChangeNotificationFunction notify_item_change) noexcept {
        unsubscribe(provider, receiver, id, notify_item_change);
    }

    bool release(ReferenceProvider &provider) noexcept { return provider.release_item_reference(source_); }

    void notify_source(OutputChangeContext &context, OutputChange change) {
        ReferenceProvider::notify(Reference{&source_}, context, change);
    }

  private:
    void unsubscribe(ReferenceProvider &provider, void *receiver, item_id_t id,
                     ItemChangeNotificationFunction notify_item_change) noexcept {
        if (representation_) {
            ReferenceProvider::remove_item_notification(representation_, provider.owner(), receiver, id,
                                                       notify_item_change);
        }
    }

    ItemReference source_;
    Reference representation_;
};

static_assert(sizeof(AdaptedItem) == 4 * sizeof(void *));

} // namespace hg::details
