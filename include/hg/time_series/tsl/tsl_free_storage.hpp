#pragma once

#include <hg/evaluation_time.hpp>
#include <hg/util/byte_copy.hpp>
#include <hg/util/index.hpp>

namespace hg {

class CompiledNode;

namespace details {

struct free_fixed_time_series_list_storage {
    static constexpr bool supports_byte_copy_initialization = true;

    const CompiledNode *node{};
    EvaluationTime change_time{MIN_DT};
    util::index<> updated;
};

static_assert(util::byte_copy_initializable<free_fixed_time_series_list_storage>);

} // namespace details
} // namespace hg
