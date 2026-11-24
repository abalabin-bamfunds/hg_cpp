#pragma once

#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/type/details/declaration_variables.hpp>
#include <hg/type/details/time_series_type_traits.hpp>
#include <hg/type/schema_variable_instance.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/schema/name.hpp>
#include <hg/schema/template_identity.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>

#include <algorithm>
#include <type_traits>
#include <vector>

namespace hg::details {

template <typename Scope, TimeSeriesTypeRole Role,
          template <template <typename, auto...> typename> typename Schema,
          std::size_t... Index>
std::vector<SchemaField> direct_bundle_fields(GuaranteeParameter guarantee, std::index_sequence<Index...>) {
    auto fields = std::vector<SchemaField>{};
    fields.reserve(sizeof...(Index));
    (fields.push_back({util::symbol{direct_bundle_field_name<Index, Schema>()},
                       &time_series_type_for<Scope, direct_bundle_field_logical_index<Index, Schema>, Role,
                                             direct_bundle_field_time_series<Index, Schema>>(guarantee)}),
     ...);
    return fields;
}

template <typename Scope, TimeSeriesTypeRole Role,
          template <template <typename, auto...> typename> typename Schema>
const hg::Schema &cpp_bundle_schema(GuaranteeParameter guarantee) {
    const hg::Schema *base = nullptr;
    if constexpr (bundle_has_base<Schema>) {
        using Base = bundle_base_t<Schema>;
        base = &cpp_bundle_schema<Scope, Role, Base::template apply>(guarantee);
    }

    const auto fields = direct_bundle_fields<Scope, Role, Schema>(
        guarantee, std::make_index_sequence<direct_bundle_field_count<Schema>>{});
    auto metadata = declared_schema_metadata<Schema, bundle_schema_field>();
    const auto qualified_name = util::symbol{cpp_schema_qualified_name<Schema, bundle_schema_field>()};
    auto declared_variables = std::vector<const Variable *>{};
    for_each_declaration_variable<TSB<Schema>>([&]<typename>(const Variable &variable) {
        if (!std::ranges::contains(declared_variables, &variable)) {
            declared_variables.push_back(&variable);
        }
    });
    return hg::schema(util::symbol{util::unqualified_type_name<Schema<bundle_schema_field>>()},
                      schema_identity<Schema<schema_identity_field>>(), base, fields, std::move(metadata),
                      qualified_name, std::move(declared_variables), {}, cpp_schema_is_local<Schema>());
}

template <template <template <typename, auto...> typename> typename Schema, bool HasBase>
struct bundle_base_type_traits {
    static constexpr bool generic = false;
    static constexpr bool supported = true;
};

template <template <template <typename, auto...> typename> typename Schema>
struct bundle_base_type_traits<Schema, true> {
    using Base = bundle_base_t<Schema>;
    using Traits = time_series_type_traits<TSB<Base::template apply>>;

    static constexpr bool generic = Traits::generic;
    static constexpr bool supported = Traits::supported;
};

template <typename Field, typename = void> struct bundle_field_type_traits {
    static constexpr bool generic = false;
    static constexpr bool supported = false;
};

template <typename Field>
struct bundle_field_type_traits<Field, std::void_t<typename Field::time_series_type>> {
    using TimeSeries = typename Field::time_series_type;

    static constexpr bool generic = generic_time_series<TimeSeries>;
    static constexpr bool supported = supported_time_series<TimeSeries>;
};

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
struct time_series_type_traits<TSB<Schema, Properties...>> {
    using semantic_type = TimeSeriesBundleType;

    static constexpr bool schema_variable = bundle_schema_variable_declaration<Schema<bundle_schema_field>>;
    using BaseTraits = bundle_base_type_traits<Schema, !schema_variable && bundle_has_base<Schema>>;

    template <std::size_t... Index> static consteval bool fields_generic(std::index_sequence<Index...>) {
        return (false || ... || bundle_field_type_traits<direct_bundle_field<Index, Schema>>::generic);
    }

    template <std::size_t... Index> static consteval bool fields_supported(std::index_sequence<Index...>) {
        return (true && ... && bundle_field_type_traits<direct_bundle_field<Index, Schema>>::supported);
    }

    static consteval bool is_generic() {
        if constexpr (schema_variable) {
            return true;
        } else {
            return BaseTraits::generic ||
                   schema_template_identity_traits<Schema<schema_identity_field>>::generic ||
                   fields_generic(std::make_index_sequence<direct_bundle_field_count<Schema>>{});
        }
    }
    static consteval bool is_supported() {
        if constexpr (schema_variable) {
            return true;
        } else {
            return BaseTraits::supported &&
                   fields_supported(std::make_index_sequence<direct_bundle_field_count<Schema>>{});
        }
    }

    static constexpr bool generic = is_generic();
    static constexpr bool supported = is_supported();

    template <typename Scope, std::size_t Index, TimeSeriesTypeRole Role>
    static const TimeSeriesType &get(GuaranteeParameter guarantee) {
        using Declaration = time_series_declaration_identity<time_series_type_traits, Scope, Index, Role>;
        if constexpr (schema_variable) {
            static const auto &type = TypeRegistry::instance().get_or_create_static<
                Declaration, GenericTimeSeriesBundleType>([&]() -> const auto & {
                    static const auto type = util::static_storage<GenericTimeSeriesBundleType>{
                        schema_variable_instance<Schema>(), guarantee};
                    return type.get();
                });
            return type;
        } else {
            const auto &schema = cpp_bundle_schema<Scope, Role, Schema>(guarantee);
            if constexpr (Role == TimeSeriesTypeRole::input || generic) {
                static const auto &type = TypeRegistry::instance().get_or_create_static<
                    Declaration, GenericTimeSeriesBundleType>([&]() -> const auto & {
                        static const auto type = util::static_storage<GenericTimeSeriesBundleType>{schema, guarantee};
                        return type.get();
                    });
                return type;
            }
            if (!schema.is_resolved() || !guarantee.is_resolved()) {
                static const auto &type = TypeRegistry::instance().get_or_create_static<
                    Declaration, GenericTimeSeriesBundleType>([&]() -> const auto & {
                        static const auto type = util::static_storage<GenericTimeSeriesBundleType>{schema, guarantee};
                        return type.get();
                    });
                return type;
            }
            return time_series_bundle_type(schema, *guarantee.value());
        }
    }
};

template <template <template <typename, auto...> typename> typename Schema, std::size_t... Index,
          typename Visitor>
void for_each_bundle_field_variable(std::index_sequence<Index...>, Visitor &&visitor) {
    (for_each_declaration_variable<direct_bundle_field_time_series<Index, Schema>>(visitor), ...);
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
struct declaration_variable_traits<TSB<Schema, Properties...>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        if constexpr (bundle_schema_variable_declaration<Schema<bundle_schema_field>>) {
            using Declaration = schema_type<Schema>;
            visitor.template operator()<Declaration>(schema_variable_instance<Schema>());
        } else {
            if constexpr (bundle_has_base<Schema>) {
                using Base = bundle_base_t<Schema>;
                for_each_declaration_variable<TSB<Base::template apply>>(visitor);
            }
            for_each_bundle_field_variable<Schema>(std::make_index_sequence<direct_bundle_field_count<Schema>>{},
                                                   visitor);
            schema_template_identity_traits<Schema<schema_identity_field>>::for_each_argument(
                [&]<typename Argument> { for_each_declaration_variable<Argument>(visitor); });
        }
        time_series_properties<Properties...>::for_each_variable(std::forward<Visitor>(visitor));
    }
};

} // namespace hg::details

namespace hg::details {

template <template <template <typename, auto...> typename> typename Schema>
const SchemaType &time_series_schema_type() {
    return TSB<Schema>::type().schema_type();
}

} // namespace hg::details
