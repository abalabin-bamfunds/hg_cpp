#include <hg/operators.hpp>

#include <hg/node/node_template.hpp>
#include <hg/time_series/tsb/operators.hpp>
#include <hg/time_series/tsd/operators.hpp>
#include <hg/time_series/tsl/operators.hpp>

#include <array>
#include <optional>
#include <span>

namespace hg::operators {

namespace {

class ConstantNodeDefinition final : public NodeWiringDefinition {
  public:
    const Signature &signature() const override {
        static const auto signature = Signature{util::symbol{"const"},
                                                {{util::symbol{"value"}, &SCALAR::type()}},
                                                TS<SCALAR, TimeSeriesGuarantee::const_>::type()};
        return signature;
    }

    EvaluationFunction evaluation_function(const ResolvedSignature &) const noexcept override { return nullptr; }

    std::optional<ConstantOutput> constant_output(const ResolvedSignature &) const noexcept override {
        return ConstantOutput{0};
    }
};

class NothingNodeDefinition final : public NodeWiringDefinition {
  public:
    const Signature &signature() const override {
        static const auto signature =
            Signature{util::symbol{"nothing"}, {}, TS_T::with<TimeSeriesGuarantee::final>::type()};
        return signature;
    }

    EvaluationFunction evaluation_function(const ResolvedSignature &) const noexcept override { return nullptr; }

    bool produces_nothing(const ResolvedSignature &) const noexcept override { return true; }
};

const auto nothing_node = NodeTemplate{std::make_shared<NothingNodeDefinition>()};

class DefaultInputNodeDefinition final : public NodeWiringDefinition {
  public:
    const Signature &signature() const override {
        static const auto signature =
            Signature{util::symbol{"default input"},
                      {{util::symbol{"value"}, &TS<SCALAR>::type(), active, optional},
                       {util::symbol{"fallback"}, &TS<SCALAR, TimeSeriesGuarantee::const_>::type()}},
                      TS<SCALAR>::type()};
        return signature;
    }

    EvaluationFunction evaluation_function(const ResolvedSignature &) const noexcept override { return nullptr; }

    std::optional<DefaultOutput> default_output(const ResolvedSignature &) const noexcept override {
        return DefaultOutput{0, 1};
    }
};

const auto default_input_node = NodeTemplate{std::make_shared<DefaultInputNodeDefinition>()};

class DefaultValueDefinition final : public WiringDefinition {
  public:
    const Signature &signature() const override {
        static const auto signature =
            Signature{util::symbol{"default"},
                      {{util::symbol{"value"}, &TS<SCALAR>::type(), active, optional},
                       {util::symbol{"fallback"}, &SCALAR::type()}},
                      TS<SCALAR>::type()};
        return signature;
    }

  private:
    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &, ResolvedSignature,
                                    const WiringArguments &,
                                    std::span<const WiringArgument> arguments) const override {
        const auto fallback = std::array{arguments[1]};
        const auto result = static_cast<const WiringTemplate &>(const_)(std::span<const WiringArgument>{fallback});
        const auto default_arguments = std::array{arguments[0], WiringArgument{*result}};
        return default_input_node(default_arguments);
    }
};

} // namespace

operator_<auto(SCALAR)->TS<SCALAR, TimeSeriesGuarantee::const_>> const_{"const", {"value"}};
operator_<auto(TS<SCALAR>, SCALAR)->TS<SCALAR>> default_{"default", {"value", "fallback"}};
operator_<CONVERT_RESULT, auto(TS_T) -> CONVERT_RESULT> convert{"convert", {"value"}};
operator_<TS_T, auto() -> TS_T::with<TimeSeriesGuarantee::final>> nothing{"nothing"};
operator_<VALUE, auto(COLLECTION, Union<"key", K, TS<K>, TSS<K>>)->ITEM> getitem{"getitem", {"collection", "key"}};
operator_<VALUE, auto(TS_T, SCALAR)->ITEM> getattr{"getattr", {"bundle", "name"}};

namespace {

const auto registered = [] {
    const_.overload(NodeTemplate{std::make_shared<ConstantNodeDefinition>()});
    default_.overload(WiringTemplate{std::make_shared<DefaultValueDefinition>()});
    nothing.overload(nothing_node);
    details::register_time_series_list_operators(getitem);
    details::register_time_series_dict_operators(getitem);
    details::register_time_series_bundle_operators(getattr);
    return true;
}();

} // namespace
} // namespace hg::operators
