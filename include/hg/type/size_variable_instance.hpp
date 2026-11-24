#pragma once

#include <hg/time_series/size_variable.hpp>
#include <hg/type/size_parameter.hpp>
#include <hg/type/variable_registry.hpp>
#include <hg/util/static_storage.hpp>

namespace hg::details {

template <typename Declaration>
    requires size_variable_declaration<Declaration>
const SizeVariable &size_variable_instance() {
    using Variable = std::remove_cv_t<Declaration>;
    static const auto &variable = VariableRegistry::instance().get_or_create_static<
        Variable, SizeVariable>([&]() -> const auto & {
            static const auto variable = util::static_storage<SizeVariable>{util::symbol{Variable::name.view()}};
            return variable.get();
        });

    return variable;
}

template <auto Declaration>
    requires size_variable_declaration<decltype(Declaration)>
const SizeVariable &size_variable_instance() {
    return size_variable_instance<std::remove_cv_t<decltype(Declaration)>>();
}

template <util::compile_time_string Name>
const SizeVariable &window_period_size_variable_instance() {
    return size_variable_instance<SizeVariableDeclaration<Name>>();
}

template <auto Size> [[nodiscard]] SizeParameter size_parameter() {
    if constexpr (size_variable_declaration<decltype(Size)>) {
        return SizeParameter{size_variable_instance<Size>()};
    } else {
        return SizeParameter{Size};
    }
}

} // namespace hg::details
