#include <hg/scalar/value.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/type/type_of.hpp>

void instantiate_scalar_dispatch_before_type_scalar_definition();

int main() {
    instantiate_scalar_dispatch_before_type_scalar_definition();

    const auto type = hg::TypeOf<double>{hg::cpp_scalar_type<double>()};
    const auto value = hg::ScalarValue<hg::TypeOf<double>>{type};
    const auto typed_scalar = value.view();
    const auto scalar = hg::Scalar<>::from(typed_scalar);
    const auto is_generic_scalar = scalar.visit(
        [](const hg::Scalar<> *) { return true; },
        [](const auto *) { return false; });

    return is_generic_scalar.has_value() && *is_generic_scalar ? 0 : 1;
}
