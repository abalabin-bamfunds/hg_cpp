#pragma once

#include <hg/allocator.hpp>
#include <hg/graph/output_notification.hpp>
#include <hg/time_series/item_id.hpp>
#include <hg/time_series/ref/ref_storage.hpp>
#include <hg/util/occupancy_index.hpp>

#include <cstdint>
#include <cassert>
#include <cstddef>
#include <type_traits>
#include <typeinfo>
#include <vector>

namespace hg {

class RuntimeGraph;
class EvaluationContext;
class TimeSeriesRuntimeType;

namespace details {

class ItemNotifications;
class ReferenceProvider;
class ReferenceRepresentation;

using ItemChangeNotificationFunction = void (*)(OutputChangeContext &, ReferenceRepresentation *, item_id_t,
                                                OutputChange);
using ItemChangePublicationFunction = void (*)(OutputChangeContext &, ReferenceRepresentation *);

class ReferenceProviderComponent {
  public:
    virtual ~ReferenceProviderComponent();

    ReferenceProviderComponent(const ReferenceProviderComponent &) = delete;
    ReferenceProviderComponent &operator=(const ReferenceProviderComponent &) = delete;

    virtual void detach() noexcept = 0;
    virtual void notify_item_bindings(Reference collection, item_id_t id, OutputChangeContext &context) = 0;
    virtual void destroy(allocator &memory) noexcept = 0;

    ReferenceProviderComponent *next_component{};

  protected:
    ReferenceProviderComponent() = default;
};

static_assert(sizeof(ReferenceProviderComponent) == 2 * sizeof(void *));

class ReferenceRepresentation : public RepresentationReference {
  public:
    explicit ReferenceRepresentation(Reference base_reference) noexcept
        : RepresentationReference{base_reference, std::numeric_limits<std::uint32_t>::max()} {
        assert(base_reference);
    }
    virtual ~ReferenceRepresentation();

    Reference base_reference() const noexcept { return RepresentationReference::base(); }
    Reference reference() noexcept { return static_cast<RepresentationReference *>(this); }
    void initialize_reference(std::uint32_t index) noexcept { set_representation_index(index); }
    // Removes outgoing subscriptions while referenced objects are alive. It may be called again.
    virtual void detach() noexcept {}
    virtual ResolvedTimeSeries resolve() const = 0;
    virtual void notify(OutputChangeContext &context, OutputChange change) = 0;
    static void notify_observer(OutputChangeContext &context, void *receiver, OutputChange change);
    bool is_dependent_on(Reference source) const noexcept;
    bool is_internal_to(Reference source) noexcept;
    // Releases representation-owned storage after detach.
    virtual void destroy(allocator &memory) noexcept = 0;

    std::size_t retained_uses() const noexcept { return retained_uses_; }
    void add_retained_use() noexcept { ++retained_uses_; }
    bool remove_retained_use() noexcept {
        assert(retained_uses_ != 0);
        return --retained_uses_ == 0;
    }

    // Links the provider's live representations from the newest to the oldest.
    static constexpr auto no_representation = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t previous_representation{no_representation};
    std::uint32_t next_representation{no_representation};

  protected:
    ItemReference source_reference(item_id_t id) noexcept {
        auto result = ItemReference{base_reference(), id};
        result.set_source_parent(*this);
        return result;
    }

  private:
    std::size_t retained_uses_{};
};

class ReferenceRepresentationFactory {
  public:
    using IsRequiredFunction = bool (*)(const TimeSeriesRuntimeType &, const TimeSeriesRuntimeType &) noexcept;
    using RepresentationRuntimeTypeFunction = const TimeSeriesRuntimeType &(*)(const TimeSeriesRuntimeType &,
                                                                               const TimeSeriesRuntimeType &);
    using CreateFunction = ReferenceRepresentation *(*)(ReferenceProvider &, Reference, const TimeSeriesRuntimeType &,
                                                        const TimeSeriesRuntimeType &, allocator &);

    explicit constexpr ReferenceRepresentationFactory(IsRequiredFunction is_required,
                                                      RepresentationRuntimeTypeFunction representation_runtime_type,
                                                      CreateFunction create) noexcept
        : is_required_{is_required}, representation_runtime_type_{representation_runtime_type}, create_{create} {}

    bool is_required(const TimeSeriesRuntimeType &provided, const TimeSeriesRuntimeType &requested) const noexcept {
        return is_required_(provided, requested);
    }

    const TimeSeriesRuntimeType &representation_runtime_type(const TimeSeriesRuntimeType &provided,
                                                             const TimeSeriesRuntimeType &requested) const {
        return representation_runtime_type_(provided, requested);
    }

    [[nodiscard]] ReferenceRepresentation *create(ReferenceProvider &provider, Reference reference,
                                                  const TimeSeriesRuntimeType &provided,
                                                  const TimeSeriesRuntimeType &requested, allocator &memory) const {
        return create_(provider, reference, provided, requested, memory);
    }

  private:
    IsRequiredFunction is_required_;
    RepresentationRuntimeTypeFunction representation_runtime_type_;
    CreateFunction create_;
};

class ReferenceProvider {
  public:
    ReferenceProvider(allocator memory, RootReference &root, DynamicSubscribers *root_subscribers);
    ~ReferenceProvider();

    ReferenceProvider(const ReferenceProvider &) = delete;
    ReferenceProvider &operator=(const ReferenceProvider &) = delete;

    // Returns the root's existing provider without creating one.
    static ReferenceProvider *get(Reference reference) noexcept;

    // Returns the root that owns the reference.
    static RootReference &root(Reference reference) noexcept;

    // Returns the root's provider, creating it when necessary.
    static ReferenceProvider &require(Reference reference);

    [[nodiscard]] static Reference representation(Reference reference,
                                                  const TimeSeriesRuntimeType &requested_runtime_type);
    static bool representation_required(const TimeSeriesRuntimeType &provided,
                                        const TimeSeriesRuntimeType &requested) noexcept;
    static const TimeSeriesRuntimeType &representation_runtime_type(const TimeSeriesRuntimeType &provided,
                                                                    const TimeSeriesRuntimeType &requested);

    static void add_subscriber(Reference reference, RuntimeGraph &graph, std::uint32_t input_offset,
                               std::size_t notification_data, std::uint32_t node_index, bool active, bool required,
                               InputNotificationFunction notification = nullptr, bool controlled_activity = false,
                               const CompiledNode *compiled_node = nullptr);
    static void remove_subscriber(Reference reference, RuntimeGraph &graph, std::size_t input_offset) noexcept;
    static void retain(Reference reference);
    static void release(Reference reference) noexcept;
    static void notify(Reference reference, OutputChangeContext &context, OutputChange change);
    static void notify_item_bindings(Reference collection, item_id_t id, OutputChangeContext &context);
    static void notify_item_bindings(Reference collection, item_id_t id, EvaluationContext &context);

    static void add_item_notification(Reference reference, RuntimeGraph &graph,
                                      ReferenceRepresentation &destination_representation,
                                      item_id_t destination_item_id, ItemChangeNotificationFunction notify_item_change,
                                      ItemChangePublicationFunction publish_item_changes);
    static void remove_item_notification(Reference reference, RuntimeGraph &graph,
                                         ReferenceRepresentation &destination_representation,
                                         item_id_t destination_item_id,
                                         ItemChangeNotificationFunction notify_item_change) noexcept;

    static void destroy_root(RootReference &root, allocator &memory) noexcept;
    static void finalize_root(RootReference &root, allocator &memory) noexcept;

    RuntimeGraph &owner() const noexcept { return *root_->owner_graph; }
    allocator &allocation() noexcept { return memory_; }
    const allocator &allocation() const noexcept { return memory_; }

    void add_observer(Reference reference, RuntimeGraph &graph, void *receiver, RuntimeObserverFunction function);
    void add_observer(Reference reference, RuntimeGraph &graph, ReferenceRepresentation &receiver);
    void remove_observer(Reference reference, RuntimeGraph &graph, const void *receiver) noexcept;
    void remove_observer(Reference reference, RuntimeGraph &graph, ReferenceRepresentation &receiver) noexcept;
    void notify_subscriptions(const ReferenceSubscriptionDetail &subscriptions, OutputChangeContext &context,
                              OutputChange change);

    void begin_item_notification_batch();
    void cancel_item_notification_batch() noexcept;
    void publish_item_notification_batch(OutputChangeContext &context);

    void add_cycle_callback(void *receiver, void (*function)(void *, EvaluationContext &) noexcept);
    void remove_cycle_callback(const void *receiver) noexcept;

    bool item_reference_has_subscribers(const ItemReference &reference) const noexcept;
    bool item_reference_has_input_subscriber(const ItemReference &reference,
                                             InputNotificationFunction notification) const noexcept;
    bool release_item_reference(ItemReference &reference) noexcept;

    void add_component(ReferenceProviderComponent &component) noexcept;

    template <typename Component> Component *component() noexcept {
        static_assert(std::is_base_of_v<ReferenceProviderComponent, Component>);
        static_assert(std::is_final_v<Component>);
        for (auto *candidate = components_; candidate != nullptr; candidate = candidate->next_component) {
            if (typeid(*candidate) == typeid(Component)) {
                return static_cast<Component *>(candidate);
            }
        }
        return nullptr;
    }

    template <typename Component> Component &require_component() {
        if (auto *existing = component<Component>()) {
            return *existing;
        }

        auto *result = memory_.new_object<Component>(*this, memory_);
        add_component(*result);
        return *result;
    }

  private:
    static ReferenceSubscriptionDetail &subscriptions(Reference reference) noexcept;
    static Reference parent(Reference reference) noexcept;
    static ReferenceProvider &require(RootReference &root);

    void link_representation(ReferenceRepresentation &representation, std::uint32_t index) noexcept;
    void unlink_representation(ReferenceRepresentation &representation) noexcept;
    void release_subscribers(ReferenceSubscriptionDetail &subscriptions) noexcept;
    void release_dependent_representations(Reference reference) noexcept;
    void release_representation(ReferenceRepresentation &representation) noexcept;

    void add_root_subscriber(RuntimeGraph &graph, std::uint32_t input_offset, std::size_t notification_data,
                             std::uint32_t node_index, bool active, bool required,
                             InputNotificationFunction notification, bool controlled_activity,
                             const CompiledNode *compiled_node);
    void add_root_observer(RuntimeGraph &graph, void *receiver, RuntimeObserverFunction function);
    void remove_root_subscriber(RuntimeGraph &graph, std::size_t input_offset) noexcept;
    void remove_root_observer(RuntimeGraph &graph, const void *receiver) noexcept;
    void notify_root(OutputChangeContext &context, OutputChange change);
    // Assigns a subscriber group to subscriptions, reusing the lowest released group slot.
    DynamicSubscribers &require_subscribers(ReferenceSubscriptionDetail &subscriptions);
    std::size_t add_subscriber(ReferenceSubscriptionDetail &subscriptions, RuntimeGraph &graph,
                               std::uint32_t input_offset, std::size_t notification_data,
                               std::uint32_t node_index, bool active, bool required,
                               InputNotificationFunction notification, bool controlled_activity,
                               const CompiledNode *compiled_node);
    std::size_t add_observer(ReferenceSubscriptionDetail &subscriptions, RuntimeGraph &graph, void *receiver,
                             RuntimeObserverFunction function);
    std::size_t remove_subscriber(ReferenceSubscriptionDetail &subscriptions, RuntimeGraph &graph,
                                  std::size_t input_offset) noexcept;
    std::size_t remove_observer(ReferenceSubscriptionDetail &subscriptions, RuntimeGraph &graph,
                                const void *receiver) noexcept;
    void add_item_notification_record(Reference reference, RuntimeGraph &graph,
                                      ReferenceRepresentation &destination_representation,
                                      item_id_t destination_item_id, ItemChangeNotificationFunction notify_item_change,
                                      ItemChangePublicationFunction publish_item_changes);
    ItemNotifications &require_item_notifications();
    void remove_item_notification_record(Reference reference, RuntimeGraph &graph,
                                         ReferenceRepresentation &destination_representation,
                                         item_id_t destination_item_id,
                                         ItemChangeNotificationFunction notify_item_change) noexcept;
    [[nodiscard]] Reference make_representation(Reference base_reference,
                                                const TimeSeriesRuntimeType &requested_runtime_type);

    allocator memory_;
    RootReference *root_;
    // Indexed by RepresentationReference::representation_index. A released slot holds nullptr until it is reused.
    std::pmr::vector<ReferenceRepresentation *> representations_;
    util::occupancy_index assigned_representations_;
    // Live representation indices from the newest to the oldest.
    std::uint32_t newest_representation_{ReferenceRepresentation::no_representation};
    std::pmr::vector<DynamicSubscribers *> subscriber_groups_;
    util::occupancy_index assigned_subscriber_groups_;
    ReferenceProviderComponent *components_{};
    ItemNotifications *item_notifications_{};
};

} // namespace details
} // namespace hg
