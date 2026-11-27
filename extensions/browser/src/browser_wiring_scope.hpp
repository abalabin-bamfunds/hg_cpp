#pragma once

#include <hg/browser/adaptor_definition.hpp>
#include <hg/graph/graph_wiring.hpp>

#include <memory>
#include <string>
#include <vector>

namespace hg::browser::internal {

class BrowserWiringScope {
  public:
    explicit BrowserWiringScope(GraphWiring &wiring);
    ~BrowserWiringScope();

    BrowserWiringScope(const BrowserWiringScope &) = delete;
    BrowserWiringScope &operator=(const BrowserWiringScope &) = delete;

    static BrowserWiringScope &current();
    AdaptorDefinition &make_adaptor(util::symbol contract, std::string role,
                                    std::vector<AdaptorScalarArgument> arguments);
    std::vector<std::shared_ptr<const AdaptorDescription>> finish();

  private:
    GraphWiring *wiring_;
    std::vector<std::unique_ptr<AdaptorDefinition>> definitions_;
};

} // namespace hg::browser::internal
