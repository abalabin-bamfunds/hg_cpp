#pragma once

#include <hg/allocator.hpp>
#include <hg/export.hpp>
#include <hg/scalar/dispatch.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/type/type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/util/hash_dictionary.hpp>

#include <stdexcept>
#include <typeinfo>
#include <optional>
#include <vector>

namespace hg {

// Infers scalar type mappings from a source value and constructs the resolved scalar.
struct ScalarInferenceOperations {
    bool (*infer)(Scalar<>, const ScalarType &, TypeMap &){};
    ScalarValue<> (*convert)(Scalar<>, const ScalarType &, allocator &){};
    std::optional<bool> (*infer_type)(const ScalarType &, const ScalarType &, TypeMap &){};
};

// Selects scalar inference operations by source runtime type and destination descriptor class.
class HG_EXPORT ScalarInferenceDispatch {
  public:
    ScalarInferenceDispatch();
    ~ScalarInferenceDispatch();

    static ScalarInferenceDispatch &instance() noexcept;

    template <typename DestinationClass>
        requires std::derived_from<DestinationClass, ScalarType>
    [[nodiscard]] bool add(const ScalarRuntimeType &source, ScalarInferenceOperations operations) {
        return add(source, typeid(DestinationClass), operations);
    }

    [[nodiscard]] bool add(const ScalarRuntimeType &source, const std::type_info &destination_class,
                           ScalarInferenceOperations operations) {
        if (operations.infer == nullptr || operations.convert == nullptr) {
            throw std::invalid_argument{"a scalar inference registration requires infer and convert operations"};
        }
        return operations_for(source).add(destination_class, operations);
    }

    static void append_scalar_destinations(const Type &type, const TypeMap &type_map,
                                           std::vector<const ScalarType *> &destinations);
    const ScalarInferenceOperations *find(const ScalarRuntimeType &source, const ScalarType &destination) const noexcept;
    bool has_source(const ScalarRuntimeType &source) const noexcept;
    // Reports whether any registered source runtime can infer a destination of this descriptor class.
    bool has_destination(const ScalarType &destination) const noexcept;

  private:
    using DestinationDispatch = TypeDispatch<ScalarType, ScalarRuntimeType, ScalarInferenceOperations>;

    DestinationDispatch &operations_for(const ScalarRuntimeType &source);

    allocator memory_;
    util::hash_dictionary<const ScalarRuntimeType *, DestinationDispatch> sources_;
};

} // namespace hg
