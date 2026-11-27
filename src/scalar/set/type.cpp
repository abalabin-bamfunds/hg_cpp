#include <hg/scalar/set/scalar_type.hpp>

#include <hg/type/type_map.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/symbol.hpp>

#include "../../type/type_registration.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <vector>

namespace hg {
namespace {

class ResolvedSetScalarType final : public SetScalarType {
  public:
    explicit ResolvedSetScalarType(const ScalarType &item_type) noexcept : item_type_(&item_type) {}

    bool is_resolved() const noexcept override { return true; }
    [[nodiscard]] const Type &resolve(const TypeMap &) const override { return *this; }
    const ScalarType &item_type() const noexcept override { return *item_type_; }

  private:
    const ScalarType *item_type_;
};

} // namespace

void SetScalarType::append_name(std::string &result) const {
    result += "Set<";
    result += item_type().format_name();
    result += '>';
}

void SetScalarType::append_qualified_name(std::string &result) const {
    result += "Set<";
    result += item_type().format_qualified_name();
    result += '>';
}

bool SetScalarType::do_match(const Type &supplied, TypeMap &type_map) const {
    const auto *set = type_cast<SetScalarType>(&supplied);
    if (set == nullptr) {
        return false;
    }

    if (item_type().is_resolved()) {
        return &item_type() == &set->item_type();
    }

    auto trial = type_map.overlay();
    if (!item_type().match(set->item_type(), trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

const Type &GenericSetScalarType::resolve(const TypeMap &type_map) const {
    const auto &item = item_type_->resolve(type_map);
    const auto *scalar = type_cast<ScalarType>(&item);
    if (scalar == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"Set"},
                                  "set item did not resolve to a scalar type"};
    }
    if (scalar->is_resolved() && !scalar->supports_hash()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"Set"},
                                  "set item type does not support hashing"};
    }

    return set_scalar_type(*scalar);
}

const SetScalarType &set_scalar_type(const ScalarType &item_type) {
    if (!item_type.is_resolved()) {
        return TypeRegistry::instance().get_or_create<GenericSetScalarType, std::hash<const ScalarType *>>(
            &item_type, [&] { return std::make_unique<GenericSetScalarType>(item_type); });
    }

    static auto types = util::static_storage<std::vector<std::pair<const ScalarType *, const ResolvedSetScalarType *>>>{};
    auto &cache = types.get();

    if (!item_type.supports_hash()) {
        throw std::invalid_argument{"set item type does not support hashing"};
    }
    if (auto *registration = details::SemanticTypeRegistration::current()) {
        registration->require_hash(item_type, details::HashRequirement::set_item);
    }

    const auto found = std::ranges::find_if(cache, [&](const auto &type) { return type.first == &item_type; });
    if (found != cache.end()) {
        return *found->second;
    }

    const auto &result = static_cast<const ResolvedSetScalarType &>(
        TypeRegistry::instance().register_owned(std::make_unique<ResolvedSetScalarType>(item_type)));
    cache.emplace_back(&item_type, &result);
    return result;
}

} // namespace hg
