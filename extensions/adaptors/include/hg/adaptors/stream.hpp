#pragma once

#include <hg/adaptors/export.hpp>
#include <hg/operator.hpp>
#include <hg/schema/template_identity.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/scalar/enum/declaration.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/time_series/time_series_variable.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/type/details/declaration_variables.hpp>
#include <hg/type/details/time_series_type_traits.hpp>
#include <hg/type/schema_metadata.hpp>
#include <hg/util/compile_time_string.hpp>

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace hg::adaptors {

enum class StreamStatus : int { OK, STALE, WAITING, NA, ERROR, FATAL };

} // namespace hg::adaptors

namespace hg {

template <> struct enum_traits<adaptors::StreamStatus>
    : enum_members<adaptors::StreamStatus::OK, adaptors::StreamStatus::STALE,
                   adaptors::StreamStatus::WAITING, adaptors::StreamStatus::NA,
                   adaptors::StreamStatus::ERROR, adaptors::StreamStatus::FATAL> {};

} // namespace hg

namespace hg::adaptors {

template <template <typename, auto...> typename Field, typename PAYLOAD> struct data_schema_definition {
    static constexpr std::string_view schema_name = "hg_adaptors.stream.Data";

    Field<PAYLOAD> values;
    Field<date_time_t> timestamp;
};

template <typename PAYLOAD> struct Data {
    template <template <typename, auto...> typename Field>
    using schema = data_schema_definition<Field, PAYLOAD>;
};

template <template <typename, auto...> typename Field> struct stream_header_schema {
    Field<TS<StreamStatus>> status;
    Field<TS<string>> status_msg;
};

template <template <typename, auto...> typename Field,
          template <template <typename, auto...> typename> typename PAYLOAD>
struct stream_schema_definition : schema_concat<Field, stream_header_schema, PAYLOAD> {
    static constexpr std::string_view schema_name = "hg_adaptors.stream.Stream";

    static SchemaMetadata metadata() { return {}; }
};

template <template <template <typename, auto...> typename> typename PAYLOAD> struct Stream {
    template <template <typename, auto...> typename Field>
    using schema = stream_schema_definition<Field, PAYLOAD>;
};

struct stream_schema_identity {};

struct data_schema_types {
    const Schema *scalar{};
    const Schema *time_series{};
};

HG_ADAPTORS_API const Schema &stream_schema(const Schema &payload);
HG_ADAPTORS_API data_schema_types data_schema(const ScalarType &payload);

HG_ADAPTORS_API StreamStatus combine_statuses_values(
    std::optional<StreamStatus> lhs, std::optional<StreamStatus> rhs) noexcept;
HG_ADAPTORS_API std::string combine_status_messages_values(
    std::optional<std::string_view> lhs, std::optional<std::string_view> rhs);
HG_ADAPTORS_API std::string merge_join_values(
    std::optional<std::string_view> lhs, std::optional<std::string_view> rhs, std::string_view separator);
HG_ADAPTORS_API void register_status_message_pattern(std::string_view pattern);

extern HG_ADAPTORS_API operator_<auto(TS<StreamStatus>, TS<StreamStatus>) -> TS<StreamStatus>> combine_statuses;
extern HG_ADAPTORS_API operator_<auto(TS<string>, TS<string>) -> TS<string>> combine_status_messages;
extern HG_ADAPTORS_API operator_<auto(TS<string>, TS<string>, std::string_view) -> TS<string>> merge_join;

extern HG_ADAPTORS_API operator_<auto(TS_T) -> TS<StreamStatus>> reduce_statuses;
extern HG_ADAPTORS_API operator_<auto(TS_T) -> TS<string>> reduce_status_messages;

} // namespace hg::adaptors

namespace hg::details {

template <template <template <typename, auto...> typename> typename PAYLOAD>
struct schema_template_identity_traits<adaptors::stream_schema_definition<schema_identity_field, PAYLOAD>> {
    using PayloadBundle = TSB<PAYLOAD>;

    static constexpr bool supported = time_series_type_traits<PayloadBundle>::supported;
    static constexpr bool generic = time_series_type_traits<PayloadBundle>::generic;

    static SchemaIdentity get() {
        return TemplateSchemaIdentity{
            typeid(adaptors::stream_schema_identity), {&PayloadBundle::type().schema()}};
    }

    template <typename Visitor> static void for_each_argument(Visitor &&visitor) {
        visitor.template operator()<PayloadBundle>();
    }
};

} // namespace hg::details
