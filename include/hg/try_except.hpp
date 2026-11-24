#pragma once

#include <hg/details/try_except_invoke.hpp>
#include <hg/export.hpp>
#include <hg/node/node_error.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/operator.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/time_series/schema_variable.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/time_series/time_series_variable.hpp>

namespace hg {

namespace details {

template <template <typename, auto...> typename Field>
struct TryCatchBundle {
    Field<TS_T> out;
    Field<TS<NodeError>> exception;
};

template <template <typename, auto...> typename Field>
struct TryCatchGraphBundle {
    Field<REF<TS_T, TimeSeriesGuarantee::deduplicated>> out;
    Field<TS<NodeError>> exception;
};

template <template <typename, auto...> typename Field>
using TRY_EXCEPT_POSITIONAL = BundleSchemaVariableDeclaration<"TRY_EXCEPT_POSITIONAL", Field>;

template <template <typename, auto...> typename Field>
using TRY_EXCEPT_NAMED = BundleSchemaVariableDeclaration<"TRY_EXCEPT_NAMED", Field>;

} // namespace details

extern HG_EXPORT operator_<
    auto(Opaque<const WiringTemplate *>, TSB<details::TRY_EXCEPT_POSITIONAL>, TSB<details::TRY_EXCEPT_NAMED>) -> TS_T,
    details::try_except_operator_implementation>
    try_except;

} // namespace hg
