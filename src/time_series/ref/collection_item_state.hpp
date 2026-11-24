#pragma once

#include <hg/time_series/ref/ref_input_sample.hpp>
#include <hg/time_series/ref/ref_provider.hpp>

namespace hg::details {

struct DereferencedItem {
    TimeSeriesRuntimeType::ConstItem input(const TimeSeriesRuntimeType &expected_type) const {
        if (!output_last_updated_.valid() || !reference_) {
            return {expected_type, output_last_updated_, nullptr};
        }
        const auto current = ResolvedTimeSeries::resolve(reference_);
        if (current.runtime_type == nullptr) {
            return {expected_type, output_last_updated_, nullptr};
        }
        return {*current.runtime_type, output_last_updated_, current.storage};
    }

    void bind(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
              const TimeSeriesRuntimeType &requested_type,
              const ResolvedTimeSeries &base, EvaluationTime evaluation_time,
              ItemChangeNotificationFunction notify_item_change,
              ItemChangePublicationFunction publish_item_changes) {
        auto selected = select_reference(base, id, requested_type);
        replace_reference(provider, receiver, id, selected, notify_item_change, publish_item_changes);
        const auto current = target();
        if (evaluation_time == MIN_DT) {
            output_last_updated_ = current.runtime_type == nullptr ? initial_time_series_state : current.last_updated;
            return;
        }
        update_output_state(current.last_updated.valid(), evaluation_time);
    }

    void rebind(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
                const TimeSeriesRuntimeType &requested_type, const ResolvedTimeSeries &base,
                EvaluationTime evaluation_time, ItemChangeNotificationFunction notify_item_change,
                ItemChangePublicationFunction publish_item_changes, SampledReferenceChange &sample) {
        const auto previous_reference = reference_;
        const auto previous = target();
        const auto selected = select_reference(base, id, requested_type);
        if (selected == previous_reference) {
            update_output_state(previous.last_updated.valid(), evaluation_time);
            return;
        }

        replace_reference(provider, receiver, id, selected, notify_item_change, publish_item_changes);
        const auto current = target();
        replace_sample(requested_type, previous, current, evaluation_time, provider.allocation(), sample);
        update_output_state(current.valid(), evaluation_time);
    }

    void revalidate(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
                    const TimeSeriesRuntimeType &requested_type, const ResolvedTimeSeries &base,
                    EvaluationTime evaluation_time, ItemChangeNotificationFunction notify_item_change,
                    ItemChangePublicationFunction publish_item_changes, SampledReferenceChange &sample) {
        const auto previous = target();
        bind(provider, receiver, id, requested_type, base, evaluation_time, notify_item_change,
             publish_item_changes);
        const auto current = target();
        replace_sample(requested_type, previous, current, evaluation_time, provider.allocation(), sample);
    }

    void target_changed(const TimeSeriesRuntimeType &requested_type, OutputChange change,
                        EvaluationTime evaluation_time, allocator &memory, SampledReferenceChange &sample) {
        const auto current = target();
        if (change == OutputChange::invalidation) {
            replace_sample(requested_type, current, {}, evaluation_time, memory, sample);
        } else if (change == OutputChange::revalidation) {
            replace_sample(requested_type, {}, current, evaluation_time, memory, sample);
        }
        update_output_state(current.valid(), evaluation_time);
    }

    void invalidate(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
                    const TimeSeriesRuntimeType &requested_type, EvaluationTime evaluation_time,
                    ItemChangeNotificationFunction notify_item_change,
                    ItemChangePublicationFunction publish_item_changes, SampledReferenceChange &sample) {
        const auto previous = target();
        replace_sample(requested_type, previous, {}, evaluation_time, provider.allocation(), sample);
        if (output_last_updated_.valid()) {
            output_last_updated_.invalidate(evaluation_time);
        }
        replace_reference(provider, receiver, id, {}, notify_item_change, publish_item_changes);
    }

    void detach(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
                ItemChangeNotificationFunction notify_item_change) noexcept {
        unsubscribe(provider, receiver, id, notify_item_change);
        reference_ = {};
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

    static ResolvedTimeSeries pre_cycle_target(ResolvedTimeSeries previous, EvaluationTime evaluation_time) {
        if (previous.runtime_type == nullptr || previous.last_updated.time() != evaluation_time ||
            (!previous.last_updated.became_valid() && !previous.last_updated.became_invalid())) {
            return previous;
        }
        const auto was_valid = previous.last_updated.valid_before(evaluation_time);
        previous.last_updated = TimeSeriesState::from_validity_transition(evaluation_time, was_valid, was_valid);
        return previous;
    }

    void replace_sample(const TimeSeriesRuntimeType &requested_type, ResolvedTimeSeries previous,
                        ResolvedTimeSeries current, EvaluationTime evaluation_time, allocator &memory,
                        SampledReferenceChange &sample) {
        if (sample) {
            previous = sample.previous();
        } else {
            previous = pre_cycle_target(previous, evaluation_time);
        }
        if (!previous.valid() && !current.valid()) {
            sample.release();
            sample = {};
            return;
        }
        auto replacement = SampledReferenceChange::create(requested_type, previous, current, evaluation_time, memory);
        sample.release();
        sample = {};
        if (!replacement) {
            return;
        }
        sample = replacement;
    }

    void update_output_state(bool valid, EvaluationTime evaluation_time) noexcept {
        output_last_updated_.update_collection_validity(evaluation_time, valid);
    }

    ResolvedTimeSeries target() const {
        return reference_ ? ResolvedTimeSeries::resolve(reference_) : ResolvedTimeSeries{};
    }

    void replace_reference(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
                           Reference selected,
                           ItemChangeNotificationFunction notify_item_change,
                           ItemChangePublicationFunction publish_item_changes) {
        unsubscribe(provider, receiver, id, notify_item_change);
        reference_ = selected;
        if (reference_) {
            ReferenceProvider::add_item_notification(reference_, provider.owner(), receiver, id, notify_item_change,
                                                     publish_item_changes);
        }
    }

    void unsubscribe(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
                     ItemChangeNotificationFunction notify_item_change) noexcept {
        if (reference_) {
            ReferenceProvider::remove_item_notification(reference_, provider.owner(), receiver, id,
                                                        notify_item_change);
        }
    }

    Reference reference_;
    TimeSeriesState output_last_updated_;
};

static_assert(sizeof(DereferencedItem) == 2 * sizeof(void *));

struct AdaptedItem {
    void set_source(ItemReference source) noexcept { source_ = source; }
    void set_source_parent(ReferenceRepresentation &parent) noexcept { source_.set_source_parent(parent); }

    Reference representation() const noexcept { return representation_; }

    void bind(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
              const TimeSeriesRuntimeType &requested_type, ItemChangeNotificationFunction notify_item_change,
              ItemChangePublicationFunction publish_item_changes) {
        unsubscribe(provider, receiver, id, notify_item_change);
        representation_ = ReferenceProvider::representation(Reference{&source_}, requested_type);
        ReferenceProvider::add_item_notification(representation_, provider.owner(), receiver, id, notify_item_change,
                                                 publish_item_changes);
    }

    void invalidate_source(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
                           OutputChangeContext &context, ItemChangeNotificationFunction notify_item_change) {
        notify_source(context, OutputChange::invalidation);
        unsubscribe(provider, receiver, id, notify_item_change);
    }

    void detach(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
                ItemChangeNotificationFunction notify_item_change) noexcept {
        unsubscribe(provider, receiver, id, notify_item_change);
        representation_ = {};
    }

    void stop_notifications(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
                            ItemChangeNotificationFunction notify_item_change) noexcept {
        unsubscribe(provider, receiver, id, notify_item_change);
    }

    bool release(ReferenceProvider &provider) noexcept { return provider.release_item_reference(source_); }

    void notify_source(OutputChangeContext &context, OutputChange change) {
        ReferenceProvider::notify(Reference{&source_}, context, change);
    }

  private:
    void unsubscribe(ReferenceProvider &provider, ReferenceRepresentation &receiver, item_id_t id,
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
