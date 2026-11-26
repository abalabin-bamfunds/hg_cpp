#include <hg/time_series/ref/ref_provider.hpp>

#include "ref_item_notifications.hpp"

#include <hg/allocator.hpp>
#include <hg/evaluation_context.hpp>
#include <hg/graph/dynamic_subscribers.hpp>
#include <hg/graph/node.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/time_series/ref/ref_storage.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <cassert>
#include <concepts>
#include <limits>
#include <memory>
#include <stdexcept>

namespace hg::details {

ReferenceRepresentation::~ReferenceRepresentation() = default;
ReferenceProviderComponent::~ReferenceProviderComponent() = default;

void ReferenceRepresentation::notify_observer(OutputChangeContext &context, void *receiver, OutputChange change) {
    static_cast<ReferenceRepresentation *>(receiver)->notify(context, change);
}

bool ReferenceRepresentation::is_dependent_on(Reference source) const noexcept {
    if (source.get<RepresentationReference>() == static_cast<const RepresentationReference *>(this)) {
        return true;
    }

    auto candidate = base_reference();
    while (candidate) {
        if (candidate == source) {
            return true;
        }
        if (const auto *item = candidate.get<ItemReference>()) {
            // Only marked items are stored by a representation. An ordinary item is an external selection handle;
            // retain(item) protects its parent, but that provenance does not make its owner part of this walk.
            auto *source_parent = item->source_parent();
            if (source_parent == nullptr) {
                return false;
            }
            candidate = Reference{source_parent};
            continue;
        }
        if (const auto *representation = candidate.get<RepresentationReference>()) {
            candidate = representation->base();
            continue;
        }
        return false;
    }
    return false;
}

bool ReferenceRepresentation::is_internal_to(Reference source) noexcept {
    if (is_dependent_on(source)) {
        return true;
    }
    if (const auto *representation = source.get<RepresentationReference>()) {
        return static_cast<const ReferenceRepresentation *>(representation)->is_dependent_on(reference());
    }
    if (const auto *item = source.get<ItemReference>()) {
        if (auto *source_parent = item->source_parent()) {
            return is_dependent_on(Reference{source_parent});
        }
    }
    return false;
}

void ReferenceProvider::retain(Reference reference) {
    if (!reference || reference.holds<RootReference>()) {
        return;
    }

    auto &provider = require(reference);
    if (auto *item = reference.get<ItemReference>()) {
        auto *subscribers = item->subscriptions().has_subscriber_group()
                                ? provider.subscriber_groups_[item->subscriptions().subscriber_group_index()]
                                : nullptr;
        const auto first_use = subscribers == nullptr || subscribers->retained_uses() == 0;
        if (first_use) {
            retain(item->parent());
        }
        auto rollback_parent = util::scope_exit{[&]() noexcept {
            if (first_use) {
                release(item->parent());
            }
        }};
        provider.require_subscribers(item->subscriptions()).add_retained_use();
        rollback_parent.release();
        return;
    }

    auto &representation = *static_cast<ReferenceRepresentation *>(reference.get<RepresentationReference>());
    if (representation.retained_uses() == 0) {
        retain(representation.base_reference());
    }
    representation.add_retained_use();
}

void ReferenceProvider::release(Reference reference) noexcept {
    if (!reference || reference.holds<RootReference>()) {
        return;
    }

    auto *provider = get(reference);
    assert(provider != nullptr && "a retained reference must have a provider");

    if (auto *item = reference.get<ItemReference>()) {
        auto &subscriptions = item->subscriptions();
        assert(subscriptions.has_subscriber_group() && "a retained item reference must have subscriber state");
        auto *subscribers = provider->subscriber_groups_[subscriptions.subscriber_group_index()];
        assert(subscribers != nullptr && "a retained item reference must have a subscriber group");
        if (subscribers->remove_retained_use()) {
            release(item->parent());
        }
        return;
    }

    auto &representation = *static_cast<ReferenceRepresentation *>(reference.get<RepresentationReference>());
    if (representation.remove_retained_use()) {
        release(representation.base_reference());
    }
}

ReferenceSubscriptionDetail &ReferenceProvider::subscriptions(Reference reference) noexcept {
    if (auto *item = reference.get<ItemReference>()) {
        return item->subscriptions();
    }
    return reference.get<RepresentationReference>()->subscriptions();
}

Reference ReferenceProvider::parent(Reference reference) noexcept {
    if (const auto *item = reference.get<ItemReference>()) {
        return item->parent();
    }
    if (const auto *representation = reference.get<RepresentationReference>()) {
        return representation->base();
    }
    return {};
}

RootReference &ReferenceProvider::root(Reference reference) noexcept {
    while (!reference.holds<RootReference>()) {
        reference = parent(reference);
    }
    return *reference.get<RootReference>();
}

ReferenceProvider *ReferenceProvider::get(Reference reference) noexcept {
    if (!reference) {
        return nullptr;
    }
    return root(reference).provider();
}

ReferenceProvider &ReferenceProvider::require(RootReference &root) {
    if (auto *provider = root.provider()) {
        return *provider;
    }

    auto *subscribers = root.dynamic_subscribers();
    if (root.has_inline_subscriber()) {
        subscribers = &root.promote_subscribers();
    }
    auto &memory = root.owner_graph->allocation();
    auto *provider = memory.new_object<ReferenceProvider>(memory, root, subscribers);
    root.set_provider(*provider);
    return *provider;
}

DynamicSubscribers &RootReference::promote_subscribers() {
    auto &memory = owner_graph->allocation();
    notifications_.promote(memory);
    auto *subscribers = dynamic_subscribers();
    assert(subscribers != nullptr);
    return *subscribers;
}

void RootReference::add_subscriber(DynamicNodeSubscriber subscriber) {
    notifications_.add(subscriber, owner_graph->allocation());
}

void RootReference::remove_subscriber(RuntimeGraph &graph, std::size_t input_offset) noexcept {
    notifications_.remove(graph, input_offset);
}

void RootReference::release_subscribers() noexcept { notifications_.release(); }

ReferenceProvider &ReferenceProvider::require(Reference reference) {
    return require(root(reference));
}

ReferenceProvider::ReferenceProvider(allocator memory, RootReference &root, DynamicSubscribers *root_subscribers)
    : memory_{memory}, root_{&root}, representations_{&memory.memory_resource()},
      subscriber_groups_{&memory.memory_resource()} {
    // Group zero holds the root subscribers for the provider's lifetime.
    subscriber_groups_.push_back(root_subscribers);
    (void)assigned_subscriber_groups_.acquire(memory_);
}

ReferenceProvider::~ReferenceProvider() {
    for (auto *component = components_; component != nullptr; component = component->next_component) {
        component->detach();
    }
    for (auto index = newest_representation_; index != ReferenceRepresentation::no_representation;
         index = representations_[index]->next_representation) {
        auto *representation = representations_[index];
        representation->detach();
    }
    for (auto index = newest_representation_; index != ReferenceRepresentation::no_representation;
         index = representations_[index]->next_representation) {
        auto *representation = representations_[index];
        remove_observer(representation->base_reference(), owner(), *representation);
    }
    while (newest_representation_ != ReferenceRepresentation::no_representation) {
        const auto index = newest_representation_;
        auto *retired = representations_[index];
        unlink_representation(*retired);
        retired->destroy(memory_);
        representations_[index] = nullptr;
    }
    assigned_representations_.release(memory_);
    while (components_ != nullptr) {
        auto *component = components_;
        components_ = component->next_component;
        component->destroy(memory_);
    }
    for (auto *subscribers : subscriber_groups_) {
        DynamicSubscribers::release(subscribers);
    }
    assigned_subscriber_groups_.release(memory_);
    memory_.delete_object(item_notifications_);
}

void ReferenceProvider::link_representation(ReferenceRepresentation &representation, std::uint32_t index) noexcept {
    representation.previous_representation = ReferenceRepresentation::no_representation;
    representation.next_representation = newest_representation_;
    if (newest_representation_ != ReferenceRepresentation::no_representation) {
        representations_[newest_representation_]->previous_representation = index;
    }
    newest_representation_ = index;
}

void ReferenceProvider::unlink_representation(ReferenceRepresentation &representation) noexcept {
    const auto previous = representation.previous_representation;
    const auto next = representation.next_representation;
    if (previous == ReferenceRepresentation::no_representation) {
        newest_representation_ = next;
    } else {
        representations_[previous]->next_representation = next;
    }
    if (next != ReferenceRepresentation::no_representation) {
        representations_[next]->previous_representation = previous;
    }
    representation.previous_representation = ReferenceRepresentation::no_representation;
    representation.next_representation = ReferenceRepresentation::no_representation;
}

void ReferenceProvider::add_root_subscriber(RuntimeGraph &graph, std::uint32_t input_offset,
                                            std::size_t notification_data, std::uint32_t node_index, bool active,
                                            bool required, InputNotificationFunction notification,
                                            bool controlled_activity, const CompiledNode *compiled_node) {
    auto &subscribers = DynamicSubscribers::ensure(subscriber_groups_.front(), memory_);
    subscribers.add(graph, input_offset, notification_data, node_index, active, required, notification,
                    controlled_activity, compiled_node);
}

void ReferenceProvider::add_root_observer(RuntimeGraph &graph, void *receiver, RuntimeObserverFunction function) {
    auto &subscribers = DynamicSubscribers::ensure(subscriber_groups_.front(), memory_);
    subscribers.add_observer(graph, receiver, function);
}

void ReferenceProvider::remove_root_subscriber(RuntimeGraph &graph, std::size_t input_offset) noexcept {
    if (subscriber_groups_.front() != nullptr) {
        subscriber_groups_.front()->remove(graph, input_offset);
    }
}

void ReferenceProvider::remove_root_observer(RuntimeGraph &graph, const void *receiver) noexcept {
    if (subscriber_groups_.front() != nullptr) {
        subscriber_groups_.front()->remove_observer(graph, receiver);
    }
}

void ReferenceProvider::notify_root(OutputChangeContext &context, OutputChange change) {
    context.notify_subscribers(subscriber_groups_.front(), change);
    if (item_notifications_ != nullptr) {
        item_notifications_->notify_root(context, change);
    }
}

DynamicSubscribers &ReferenceProvider::require_subscribers(ReferenceSubscriptionDetail &subscriptions) {
    if (!subscriptions.has_subscriber_group()) {
        const auto group = assigned_subscriber_groups_.acquire(memory_);
        auto release_group = util::scope_exit{[&]() noexcept { assigned_subscriber_groups_.reset(group); }};
        if (group == subscriber_groups_.size()) {
            subscriber_groups_.push_back(nullptr);
        }
        assert(subscriber_groups_[group] == nullptr);
        auto *subscribers = memory_.new_object<DynamicSubscribers>(memory_);
        subscriber_groups_[group] = subscribers;
        release_group.release();
        subscriptions.set_subscriber_group(group);
        return *subscribers;
    }

    return DynamicSubscribers::ensure(subscriber_groups_[subscriptions.subscriber_group_index()], memory_);
}

void ReferenceProvider::release_subscribers(ReferenceSubscriptionDetail &subscriptions) noexcept {
    if (!subscriptions.has_subscriber_group()) {
        return;
    }

    auto &subscribers = subscriber_groups_[subscriptions.subscriber_group_index()];
    assert(subscribers != nullptr);
    assert(subscribers->empty());
    assert(subscribers->retained_uses() == 0);

    DynamicSubscribers::release(subscribers);
    subscribers = nullptr;
    assigned_subscriber_groups_.reset(subscriptions.subscriber_group_index());
    subscriptions.clear_subscriber_group();
}

void ReferenceProvider::release_dependent_representations(Reference reference) noexcept {
    if (!reference) {
        return;
    }

    const auto &reference_subscriptions = subscriptions(reference);
    if (!reference_subscriptions.has_subscriber_group()) {
        return;
    }

    auto *subscribers = subscriber_groups_[reference_subscriptions.subscriber_group_index()];
    assert(subscribers != nullptr);

    while (true) {
        auto *dependent = static_cast<ReferenceRepresentation *>(nullptr);
        subscribers->for_each_observer([&](const auto &observer) {
            if (dependent != nullptr || observer.function != &ReferenceRepresentation::notify_observer) {
                return;
            }

            auto &candidate = *static_cast<ReferenceRepresentation *>(observer.receiver);
            if (candidate.is_dependent_on(reference)) {
                dependent = &candidate;
            }
        });
        if (dependent == nullptr) {
            return;
        }
        release_representation(*dependent);

        // Recursive teardown may have released this source's subscriber group.
        if (!reference_subscriptions.has_subscriber_group()) {
            return;
        }
        subscribers = subscriber_groups_[reference_subscriptions.subscriber_group_index()];
        assert(subscribers != nullptr);
    }
}

void ReferenceProvider::release_representation(ReferenceRepresentation &representation) noexcept {
    assert(representation.retained_uses() == 0);

    representation.detach();
    release_dependent_representations(representation.reference());
    remove_observer(representation.base_reference(), owner(), representation);
    release_subscribers(representation.reference().get<RepresentationReference>()->subscriptions());

    const auto index = representation.reference().get<RepresentationReference>()->representation_index();
    unlink_representation(representation);
    representation.destroy(memory_);
    representations_[index] = nullptr;
    assigned_representations_.reset(index);
}

std::size_t ReferenceProvider::add_subscriber(ReferenceSubscriptionDetail &subscriptions, RuntimeGraph &graph,
                                              std::uint32_t input_offset, std::size_t notification_data,
                                              std::uint32_t node_index, bool active, bool required,
                                              InputNotificationFunction notification, bool controlled_activity,
                                              const CompiledNode *compiled_node) {
    auto &subscribers = require_subscribers(subscriptions);
    return subscribers.add(graph, input_offset, notification_data, node_index, active, required, notification,
                           controlled_activity, compiled_node);
}

std::size_t ReferenceProvider::add_observer(ReferenceSubscriptionDetail &subscriptions, RuntimeGraph &graph,
                                            void *receiver, RuntimeObserverFunction function) {
    auto &subscribers = require_subscribers(subscriptions);
    return subscribers.add_observer(graph, receiver, function);
}

std::size_t ReferenceProvider::remove_subscriber(ReferenceSubscriptionDetail &subscriptions, RuntimeGraph &graph,
                                                 std::size_t input_offset) noexcept {
    if (subscriptions.has_subscriber_group()) {
        if (auto *subscribers = subscriber_groups_[subscriptions.subscriber_group_index()]) {
            return subscribers->remove(graph, input_offset);
        }
    }
    return 0;
}

std::size_t ReferenceProvider::remove_observer(ReferenceSubscriptionDetail &subscriptions, RuntimeGraph &graph,
                                               const void *receiver) noexcept {
    if (subscriptions.has_subscriber_group()) {
        if (auto *subscribers = subscriber_groups_[subscriptions.subscriber_group_index()]) {
            return subscribers->remove_observer(graph, receiver);
        }
    }
    return 0;
}

void ReferenceProvider::notify_subscriptions(const ReferenceSubscriptionDetail &subscriptions,
                                             OutputChangeContext &context, OutputChange change) {
    if (subscriptions.has_subscriber_group()) {
        context.notify_subscribers(subscriber_groups_[subscriptions.subscriber_group_index()], change);
    }
    if (item_notifications_ != nullptr) {
        item_notifications_->notify(subscriptions, context, change);
    }
}

void ReferenceProvider::begin_item_notification_batch() {
    require_item_notifications().begin_batch();
}

void ReferenceProvider::cancel_item_notification_batch() noexcept {
    assert(item_notifications_ != nullptr);
    item_notifications_->cancel_batch();
}

void ReferenceProvider::publish_item_notification_batch(OutputChangeContext &context) {
    assert(item_notifications_ != nullptr);
    item_notifications_->publish_batch(context);
}

ItemNotifications &ReferenceProvider::require_item_notifications() {
    if (item_notifications_ == nullptr) {
        item_notifications_ = memory_.new_object<ItemNotifications>(memory_);
    }
    return *item_notifications_;
}

void ReferenceProvider::add_item_notification_record(Reference reference, RuntimeGraph &graph,
                                                     ReferenceRepresentation &destination_representation,
                                                     item_id_t destination_item_id,
                                                     ItemChangeNotificationFunction notify_item_change,
                                                     ItemChangePublicationFunction publish_item_changes) {
    auto &item_notifications = require_item_notifications();
    if (reference.holds<RootReference>()) {
        item_notifications.add_root(graph, destination_representation, destination_item_id, notify_item_change,
                                     publish_item_changes);
        return;
    }

    const auto internal = destination_representation.is_internal_to(reference);
    auto retained = false;
    auto rollback_retention = util::scope_exit{[&]() noexcept {
        if (retained) {
            release(reference);
        }
    }};
    if (!internal) {
        retain(reference);
        retained = true;
    }
    const auto added = item_notifications.add(subscriptions(reference), graph, destination_representation,
                                              destination_item_id, notify_item_change, publish_item_changes);
    if (added) {
        rollback_retention.release();
    }
}

void ReferenceProvider::remove_item_notification_record(Reference reference, RuntimeGraph &graph,
                                                        ReferenceRepresentation &destination_representation,
                                                        item_id_t destination_item_id,
                                                        ItemChangeNotificationFunction notify_item_change) noexcept {
    if (item_notifications_ == nullptr) {
        return;
    }

    if (reference.holds<RootReference>()) {
        item_notifications_->remove_root(graph, destination_representation, destination_item_id, notify_item_change);
        return;
    }

    const auto internal = destination_representation.is_internal_to(reference);
    const auto removed = item_notifications_->remove(subscriptions(reference), graph, destination_representation,
                                                     destination_item_id, notify_item_change);
    if (removed && !internal) {
        release(reference);
    }
}

void ReferenceProvider::add_cycle_callback(void *receiver,
                                           void (*function)(void *, EvaluationContext &) noexcept) {
    owner().add_cycle_callback(receiver, function);
}

void ReferenceProvider::remove_cycle_callback(const void *receiver) noexcept {
    owner().remove_cycle_callback(receiver);
}

bool ReferenceProvider::item_reference_has_subscribers(const ItemReference &reference) const noexcept {
    const auto &subscriptions = reference.subscriptions();
    if (!subscriptions.has_subscriber_group()) {
        return false;
    }

    const auto *subscribers = subscriber_groups_[subscriptions.subscriber_group_index()];
    return subscribers != nullptr && !subscribers->empty();
}

bool ReferenceProvider::item_reference_has_input_subscriber(const ItemReference &reference,
                                                            InputNotificationFunction notification) const noexcept {
    const auto &subscriptions = reference.subscriptions();
    if (!subscriptions.has_subscriber_group()) {
        return false;
    }

    const auto *subscribers = subscriber_groups_[subscriptions.subscriber_group_index()];
    if (subscribers == nullptr) {
        return false;
    }

    auto found = false;
    subscribers->for_each_input_subscriber([&](const auto &subscriber) {
        found |= subscriber.function == notification;
    });
    return found;
}

bool ReferenceProvider::release_item_reference(ItemReference &reference) noexcept {
    const auto &reference_subscriptions = reference.subscriptions();
    if (reference_subscriptions.has_subscriber_group()) {
        const auto *subscribers = subscriber_groups_[reference_subscriptions.subscriber_group_index()];
        if (subscribers != nullptr && subscribers->retained_uses() != 0) {
            return false;
        }
    }

    release_dependent_representations(Reference{&reference});
    release_subscribers(reference.subscriptions());
    return true;
}

void ReferenceProvider::add_component(ReferenceProviderComponent &component) noexcept {
    component.next_component = components_;
    components_ = &component;
}

Reference ReferenceProvider::make_representation(Reference base_reference,
                                                 const TimeSeriesRuntimeType &requested_runtime_type) {
    const auto base_time_series = ResolvedTimeSeries::resolve(base_reference);
    if (&base_time_series.runtime_type->type() == &requested_runtime_type.type()) {
        return base_reference;
    }
    const auto root_time_series = ResolvedTimeSeries::resolve(Reference{root_});
    if (&root_time_series.runtime_type->type() == &requested_runtime_type.type()) {
        return Reference{root_};
    }

    for (auto *representation : representations_) {
        if (representation == nullptr) {
            continue;
        }
        if (representation->base_reference() == base_reference &&
            &representation->resolve().runtime_type->type() == &requested_runtime_type.type()) {
            return representation->reference();
        }
    }

    const auto *factory = base_time_series.runtime_type->reference_representation_factory();
    if (factory == nullptr) {
        throw std::invalid_argument{"the requested time series representation is not implemented"};
    }
    auto *result =
        factory->create(*this, base_reference, *base_time_series.runtime_type, requested_runtime_type, memory_);
    auto release = util::scope_exit{[&]() noexcept {
        result->detach();
        result->destroy(memory_);
    }};
    const auto index = assigned_representations_.acquire(memory_);
    auto release_index = util::scope_exit{[&]() noexcept { assigned_representations_.reset(index); }};
    if (index == representations_.size()) {
        representations_.push_back(nullptr);
    }
    result->initialize_reference(index);
    representations_[index] = result;
    link_representation(*result, index);
    auto remove_entry = util::scope_exit{[&]() noexcept {
        unlink_representation(*result);
        representations_[index] = nullptr;
    }};
    add_observer(base_reference, owner(), *result);
    remove_entry.release();
    release_index.release();
    release.release();
    return result->reference();
}

ResolvedTimeSeries ResolvedTimeSeries::resolve(Reference reference) {
    if (auto *root = reference.get<RootReference>()) {
        const auto &compiled_node = root->node();
        const auto node = root->owner_graph->node(compiled_node);
        if (root->references_output()) {
            return {node.output_last_updated(), node.output_value(), &compiled_node.output_runtime_type()};
        }
        const auto input = node.input_data(0);
        return {input.last_updated, input.value, &node.time_series_input_runtime_type(0)};
    }
    if (const auto *representation = reference.get<RepresentationReference>()) {
        return static_cast<const ReferenceRepresentation *>(representation)->resolve();
    }

    const auto &item_reference = *reference.get<ItemReference>();
    auto parent = item_reference.parent();
    if (const auto *source_parent = item_reference.source_parent()) {
        parent = source_parent->base();
    }
    const auto parent_time_series = ResolvedTimeSeries::resolve(parent);
    const auto item = parent_time_series.runtime_type->item(parent_time_series.last_updated, parent_time_series.storage,
                                                            item_reference.item_id());
    return {item.last_updated, item.value, &item.runtime_type};
}

Reference ReferenceProvider::representation(Reference reference, const TimeSeriesRuntimeType &requested_runtime_type) {
    const auto resolved = ResolvedTimeSeries::resolve(reference);
    if (!representation_required(*resolved.runtime_type, requested_runtime_type)) {
        return reference;
    }
    const auto &runtime_type = representation_runtime_type(*resolved.runtime_type, requested_runtime_type);
    return require(reference).make_representation(reference, runtime_type);
}

bool ReferenceProvider::representation_required(const TimeSeriesRuntimeType &provided,
                                                const TimeSeriesRuntimeType &requested) noexcept {
    if (&provided.type() == &requested.type()) {
        return false;
    }
    const auto *factory = requested.reference_representation_factory();
    return factory != nullptr && factory->is_required(provided, requested);
}

const TimeSeriesRuntimeType &ReferenceProvider::representation_runtime_type(const TimeSeriesRuntimeType &provided,
                                                                            const TimeSeriesRuntimeType &requested) {
    const auto *factory = requested.reference_representation_factory();
    if (factory == nullptr) {
        throw std::invalid_argument{"the requested time series representation is not implemented"};
    }
    return factory->representation_runtime_type(provided, requested);
}

void ReferenceProvider::add_subscriber(Reference reference, RuntimeGraph &graph, std::uint32_t input_offset,
                                       std::size_t notification_data, std::uint32_t node_index, bool active,
                                       bool required, InputNotificationFunction notification,
                                       bool controlled_activity, const CompiledNode *compiled_node) {
    if (auto *root = reference.get<RootReference>()) {
        if (auto *provider = root->provider()) {
            provider->add_root_subscriber(graph, input_offset, notification_data, node_index, active, required,
                                          notification, controlled_activity, compiled_node);
            return;
        }

        const auto has_node_subscriber = active || required || controlled_activity;
        if (!has_node_subscriber && notification == nullptr) {
            return;
        }
        if (notification == nullptr) {
            root->add_subscriber(
                DynamicNodeSubscriber{graph, input_offset, node_index, active, required, controlled_activity});
            return;
        }

        root->promote_subscribers().add(graph, input_offset, notification_data, node_index, active, required,
                                        notification, controlled_activity, compiled_node);
        return;
    }
    auto *provider = get(reference);
    retain(reference);
    auto rollback_retention = util::scope_exit{[&]() noexcept { release(reference); }};
    const auto added = provider->add_subscriber(subscriptions(reference), graph, input_offset, notification_data,
                                                node_index, active, required, notification, controlled_activity,
                                                compiled_node);
    if (added != 0) {
        rollback_retention.release();
    }
}

void ReferenceProvider::add_observer(Reference reference, RuntimeGraph &graph, void *receiver,
                                     RuntimeObserverFunction function) {
    if (reference.holds<RootReference>()) {
        add_root_observer(graph, receiver, function);
        return;
    }
    retain(reference);
    auto rollback_retention = util::scope_exit{[&]() noexcept { release(reference); }};
    const auto added = add_observer(subscriptions(reference), graph, receiver, function);
    if (added != 0) {
        rollback_retention.release();
    }
}

void ReferenceProvider::add_observer(Reference reference, RuntimeGraph &graph,
                                     ReferenceRepresentation &receiver) {
    if (reference.holds<RootReference>()) {
        add_root_observer(graph, &receiver, &ReferenceRepresentation::notify_observer);
        return;
    }

    const auto internal = receiver.is_internal_to(reference);
    auto retained = false;
    auto rollback_retention = util::scope_exit{[&]() noexcept {
        if (retained) {
            release(reference);
        }
    }};
    if (!internal) {
        retain(reference);
        retained = true;
    }
    const auto added = add_observer(subscriptions(reference), graph, &receiver,
                                    &ReferenceRepresentation::notify_observer);
    if (added != 0) {
        rollback_retention.release();
    }
}

void ReferenceProvider::remove_subscriber(Reference reference, RuntimeGraph &graph, std::size_t input_offset) noexcept {
    if (auto *root = reference.get<RootReference>()) {
        if (auto *provider = root->provider()) {
            provider->remove_root_subscriber(graph, input_offset);
        } else {
            root->remove_subscriber(graph, input_offset);
        }
        return;
    }
    auto *provider = get(reference);
    const auto removed = provider->remove_subscriber(subscriptions(reference), graph, input_offset);
    if (removed != 0) {
        release(reference);
    }
}

void ReferenceProvider::remove_observer(Reference reference, RuntimeGraph &graph, const void *receiver) noexcept {
    if (reference.holds<RootReference>()) {
        remove_root_observer(graph, receiver);
        return;
    }
    const auto removed = remove_observer(subscriptions(reference), graph, receiver);
    if (removed != 0) {
        release(reference);
    }
}

void ReferenceProvider::remove_observer(Reference reference, RuntimeGraph &graph,
                                        ReferenceRepresentation &receiver) noexcept {
    if (reference.holds<RootReference>()) {
        remove_root_observer(graph, &receiver);
        return;
    }

    const auto internal = receiver.is_internal_to(reference);
    const auto removed = remove_observer(subscriptions(reference), graph, &receiver);
    if (removed != 0 && !internal) {
        release(reference);
    }
}

void ReferenceProvider::notify(Reference reference, OutputChangeContext &context, OutputChange change) {
    if (auto *root = reference.get<RootReference>()) {
        const auto destination = root->notification_destination();
        if (destination) {
            destination.visit([&]<typename T>(T *target) {
                if constexpr (std::same_as<T, DynamicSubscribers>) {
                    context.notify_subscribers(target, change);
                } else if constexpr (std::same_as<T, ReferenceProvider>) {
                    target->notify_root(context, change);
                } else {
                    target->notify_dynamic_subscriber(root->inline_subscriber(), change);
                }
            });
        }
        return;
    }
    get(reference)->notify_subscriptions(subscriptions(reference), context, change);
}

void ReferenceProvider::notify_item_bindings(Reference collection, item_id_t id,
                                             EvaluationContext &evaluation_context) {
    auto context = OutputChangeContext{evaluation_context};
    notify_item_bindings(collection, id, context);
}

void ReferenceProvider::notify_item_bindings(Reference collection, item_id_t id, OutputChangeContext &context) {
    auto *provider = get(collection);
    if (provider == nullptr) {
        return;
    }

    for (auto *component = provider->components_; component != nullptr; component = component->next_component) {
        component->notify_item_bindings(collection, id, context);
    }
}

void ReferenceProvider::add_item_notification(Reference reference, RuntimeGraph &graph,
                                              ReferenceRepresentation &destination_representation,
                                              item_id_t destination_item_id,
                                              ItemChangeNotificationFunction notify_item_change,
                                              ItemChangePublicationFunction publish_item_changes) {
    auto &provider = require(reference);
    provider.add_item_notification_record(reference, graph, destination_representation, destination_item_id,
                                          notify_item_change, publish_item_changes);
}

void ReferenceProvider::remove_item_notification(Reference reference, RuntimeGraph &graph,
                                                 ReferenceRepresentation &destination_representation,
                                                 item_id_t destination_item_id,
                                                 ItemChangeNotificationFunction notify_item_change) noexcept {
    if (!reference) {
        return;
    }
    auto *provider = get(reference);
    if (provider == nullptr) {
        return;
    }
    provider->remove_item_notification_record(reference, graph, destination_representation, destination_item_id,
                                              notify_item_change);
}

void ReferenceProvider::destroy_root(RootReference &root, allocator &memory) noexcept {
    finalize_root(root, memory);
    std::destroy_at(&root);
}

void ReferenceProvider::finalize_root(RootReference &root, allocator &memory) noexcept {
    if (auto *provider = root.provider()) {
        allocator{memory}.delete_object(provider);
    } else {
        root.release_subscribers();
    }
    root.clear_notifications();
}

} // namespace hg::details
