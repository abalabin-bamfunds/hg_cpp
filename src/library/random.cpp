#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>

#include <cstdint>
#include <optional>
#include <random>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

struct random_node {
    In<SIGNAL> trigger;
    Scalar<i64> seed;
    Scalar<bool> has_seed;
    State<std::mt19937_64> generator;
    Out<TS<double>> output;

    static constexpr bool deduplicate_wiring = false;

    void start() const {
        if (has_seed.value()) {
            generator->seed(static_cast<std::mt19937_64::result_type>(seed.value()));
            return;
        }

        auto entropy_source = std::random_device{};
        auto seed_sequence = std::seed_seq{entropy_source(), entropy_source(), entropy_source(), entropy_source(),
                                           entropy_source(), entropy_source(), entropy_source(), entropy_source()};
        generator->seed(seed_sequence);
    }

    void evaluate() const {
        output.set(std::uniform_real_distribution<double>{0.0, 1.0}(*generator));
    }
};

struct random_overloads {
    overload<random> random_impl{graph([](wp<SIGNAL> trigger, std::optional<i64> seed) -> wp<TS<double>> {
        static const auto random = node<random_node>();
        return random(trigger, seed.value_or(0), seed.has_value());
    })};
};

} // namespace

void register_random_operators() { register_overloads<random_overloads>(); }

} // namespace hg::operators::details
