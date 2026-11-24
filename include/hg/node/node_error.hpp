#pragma once

#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/builtins.hpp>

namespace hg {

namespace details {

template <template <typename, auto...> typename Field> struct NODE_ERROR {
    Field<string> message;
    Field<string> wiring_path;
    Field<date_time_t> evaluation_time;
};

} // namespace details

using NodeError = Bundle<details::NODE_ERROR>;

} // namespace hg
