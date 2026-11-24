#pragma once

#include <hg/graph/type_mapping.hpp>
#include <hg/node/node_template.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>

#include <concepts>
#include <functional>
#include <type_traits>
#include <utility>

namespace hg::details {

struct try_except_operator_implementation {
    template <typename SelectOverload, typename... Arguments>
        requires(graph_code_argument<Arguments> && ...)
    static decltype(auto) invoke(const TypeMap &, SelectOverload &&select_overload,
                                 const NodeTemplate &node_template, Arguments &&...arguments) {
        return std::invoke(std::forward<SelectOverload>(select_overload),
                           ScalarValue<Opaque<const NodeTemplate *>>{&node_template},
                           std::forward<Arguments>(arguments)...);
    }
};

} // namespace hg::details
