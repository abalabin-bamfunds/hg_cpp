#pragma once

#include <hg/scalar/value.hpp>
#include <hg/queue_mode.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/util/symbol.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace hg::browser {

enum class PortDirection : std::uint8_t { queue, sink };

struct PortDescription {
    std::uint32_t id;
    std::uint32_t slot;
    std::string name;
    PortDirection direction;
    QueueMode mode;
    const TimeSeriesType *type;
};

struct BrowserPortDescription {
    std::string adaptor_key;
    std::uint32_t id;
    std::uint32_t slot;
    std::string name;
    PortDirection direction;
    QueueMode mode;
    std::uint32_t type_id;
};

struct BrowserAdaptorInfo {
    std::string key;
    std::string contract;
    std::optional<Scalar<>> config;
    std::string role;
    struct Argument {
        std::string name;
        Scalar<> value;
    };
    std::vector<Argument> arguments;
};

struct AdaptorScalarArgument {
    util::symbol name;
    ScalarValue<> value;
};

class AdaptorDescription {
  public:
    AdaptorDescription(util::symbol key, util::symbol contract, std::optional<ScalarValue<>> config,
                       std::vector<PortDescription> ports, std::string role = {},
                       std::vector<AdaptorScalarArgument> arguments = {})
        : key_{key}, contract_{contract}, config_{std::move(config)}, role_{std::move(role)},
          ports_{std::move(ports)}, arguments_{std::move(arguments)} {}

    const util::symbol &key() const noexcept { return key_; }
    const util::symbol &contract() const noexcept { return contract_; }
    std::optional<Scalar<>> config() const {
        return config_ ? std::optional<Scalar<>>{config_->view()} : std::nullopt;
    }
    std::string_view role() const noexcept { return role_; }
    std::vector<BrowserAdaptorInfo::Argument> arguments() const {
        auto result = std::vector<BrowserAdaptorInfo::Argument>{};
        result.reserve(arguments_.size());
        for (const auto &argument : arguments_) {
            result.push_back({std::string{argument.name.text()}, argument.value.view()});
        }
        return result;
    }
    std::span<const PortDescription> ports() const noexcept { return ports_; }
    const PortDescription &port(std::uint32_t slot) const;

  private:
    util::symbol key_;
    util::symbol contract_;
    std::optional<ScalarValue<>> config_;
    std::string role_;
    std::vector<PortDescription> ports_;
    std::vector<AdaptorScalarArgument> arguments_;
};

} // namespace hg::browser
