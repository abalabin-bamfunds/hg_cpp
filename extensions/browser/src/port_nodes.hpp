#pragma once

#include <hg/browser/adaptor.hpp>
#include <hg/node/node_invocation.hpp>
#include <hg/node/runtime_signature_node_template.hpp>

#include <memory>
#include <utility>

namespace hg::browser::internal {

struct PortBinding {
    util::symbol adaptor_key;
    std::uint32_t slot;
    const TimeSeriesType *type;
};

struct PortNodeState {
    static constexpr bool supports_byte_copy_initialization = true;

    std::shared_ptr<Adaptor> *adaptor{};
    Adaptor *cached_adaptor{};
    const PortDescription *port{};

    void bind(std::shared_ptr<Adaptor> value) {
        adaptor = new std::shared_ptr<Adaptor>{std::move(value)};
        cached_adaptor = adaptor->get();
    }
    void release() noexcept {
        delete std::exchange(adaptor, nullptr);
        cached_adaptor = nullptr;
        port = nullptr;
    }
};

util::symbol global_state_key(util::symbol adaptor_key);
std::shared_ptr<Adaptor> adaptor_for(EvaluationContext &context, util::symbol key);

class QueuePortDefinition {
  public:
    using compiled_data_type = PortBinding;
    using state_type = PortNodeState;

    QueuePortDefinition(util::symbol key, std::uint32_t slot, const TimeSeriesType &type, QueueMode mode);

    const Signature &signature() const noexcept { return signature_; }
    bool uses_queue() const noexcept { return true; }
    QueueMode queue_mode() const noexcept { return mode_; }
    const TimeSeriesRuntimeType &output_runtime_type(const WiringArguments &arguments) const;

    PortBinding compile(const ResolvedSignature &, allocator &) const { return {key_, slot_, type_}; }
    static void start(NodeInvocation<PortBinding, PortNodeState> invocation);
    static void stop(NodeInvocation<PortBinding, PortNodeState> invocation) noexcept;
    static void destroy_state(NodeInvocation<PortBinding, PortNodeState> invocation) noexcept;

  private:
    util::symbol key_;
    std::uint32_t slot_;
    const TimeSeriesType *type_;
    QueueMode mode_;
    Signature signature_;
};

class SinkPortDefinition {
  public:
    using compiled_data_type = PortBinding;
    using state_type = PortNodeState;

    SinkPortDefinition(util::symbol key, std::uint32_t slot, const TimeSeriesType &type);

    const Signature &signature() const noexcept { return signature_; }
    PortBinding compile(const ResolvedSignature &, allocator &) const { return {key_, slot_, type_}; }
    static void start(NodeInvocation<PortBinding, PortNodeState> invocation);
    static void stop(NodeInvocation<PortBinding, PortNodeState> invocation) noexcept;
    static void evaluate(NodeInvocation<PortBinding, PortNodeState> invocation);
    static void on_invalidation(NodeInvocation<PortBinding, PortNodeState> invocation);
    static void destroy_state(NodeInvocation<PortBinding, PortNodeState> invocation) noexcept;

  private:
    static void capture(NodeInvocation<PortBinding, PortNodeState> invocation);

    util::symbol key_;
    std::uint32_t slot_;
    const TimeSeriesType *type_;
    Signature signature_;
};

} // namespace hg::browser::internal
