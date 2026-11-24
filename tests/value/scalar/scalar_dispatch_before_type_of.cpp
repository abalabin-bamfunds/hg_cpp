#include <hg/scalar/scalar.hpp>

void instantiate_scalar_dispatch_before_type_scalar_definition() {
    const auto value = 7;
    const auto scalar = hg::Scalar<>::from(hg::cpp_scalar_runtime_type<int>(), &value);
    scalar.visit([](const auto *) {});
}
