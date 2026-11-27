#include <hg/scalar/dict/scalar_type.hpp>

#include <hg/type/type_map.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/symbol.hpp>

#include "../../type/type_registration.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace hg {
namespace {

class ResolvedDictScalarType final : public DictScalarType {
  public:
    ResolvedDictScalarType(const ScalarType &key_type, const ScalarType &mapped_type) noexcept
        : key_type_(&key_type), mapped_type_(&mapped_type) {}

    bool is_resolved() const noexcept override { return true; }
    [[nodiscard]] const Type &resolve(const TypeMap &) const override { return *this; }
    const ScalarType &key_type() const noexcept override { return *key_type_; }
    const ScalarType &mapped_type() const noexcept override { return *mapped_type_; }

  private:
    const ScalarType *key_type_;
    const ScalarType *mapped_type_;
};

struct GenericDictScalarTypeKey {
    const ScalarType *key_type;
    const ScalarType *mapped_type;

    bool operator==(const GenericDictScalarTypeKey &) const = default;
};

struct GenericDictScalarTypeKeyHash {
    std::size_t operator()(const GenericDictScalarTypeKey &key) const noexcept {
        const auto key_hash = std::hash<const ScalarType *>{}(key.key_type);
        const auto mapped_hash = std::hash<const ScalarType *>{}(key.mapped_type);
        return key_hash ^ (mapped_hash << 1U);
    }
};

} // namespace

void DictScalarType::append_name(std::string &result) const {
    result += "Dict<";
    result += key_type().format_name();
    result += ", ";
    result += mapped_type().format_name();
    result += '>';
}

void DictScalarType::append_qualified_name(std::string &result) const {
    result += "Dict<";
    result += key_type().format_qualified_name();
    result += ", ";
    result += mapped_type().format_qualified_name();
    result += '>';
}

bool DictScalarType::do_match(const Type &supplied, TypeMap &type_map) const {
    const auto *dict = type_cast<DictScalarType>(&supplied);
    if (dict == nullptr) {
        return false;
    }

    auto trial = type_map.overlay();
    const auto key_matches = key_type().is_resolved()
                                 ? &key_type() == &dict->key_type()
                                 : key_type().match(dict->key_type(), trial);
    if (!key_matches || !mapped_type().match(dict->mapped_type(), trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

const Type &GenericDictScalarType::resolve(const TypeMap &type_map) const {
    const auto &key = key_type_->resolve(type_map);
    const auto &mapped = mapped_type_->resolve(type_map);
    const auto *key_scalar = type_cast<ScalarType>(&key);
    const auto *mapped_scalar = type_cast<ScalarType>(&mapped);
    if (key_scalar == nullptr || mapped_scalar == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"Dict"},
                                  "dictionary components did not resolve to scalar types"};
    }
    if (key_scalar->is_resolved() && !key_scalar->supports_hash()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, util::symbol{"Dict"},
                                  "dictionary key type does not support hashing"};
    }

    return dict_scalar_type(*key_scalar, *mapped_scalar);
}

const DictScalarType &dict_scalar_type(const ScalarType &key_type, const ScalarType &mapped_type) {
    if (!key_type.is_resolved() || !mapped_type.is_resolved()) {
        const auto key = GenericDictScalarTypeKey{&key_type, &mapped_type};
        return TypeRegistry::instance().get_or_create<GenericDictScalarType, GenericDictScalarTypeKeyHash>(
            key, [&] { return std::make_unique<GenericDictScalarType>(key_type, mapped_type); });
    }

    static auto types = util::static_storage<std::vector<std::pair<std::pair<const ScalarType *, const ScalarType *>,
                                                                  const ResolvedDictScalarType *>>>{};
    auto &cache = types.get();

    if (!key_type.supports_hash()) {
        throw std::invalid_argument{"dictionary key type does not support hashing"};
    }
    if (auto *registration = details::SemanticTypeRegistration::current()) {
        registration->require_hash(key_type, details::HashRequirement::dictionary_key);
    }

    const auto found = std::ranges::find_if(cache, [&](const auto &type) {
        return type.first.first == &key_type && type.first.second == &mapped_type;
    });
    if (found != cache.end()) {
        return *found->second;
    }

    const auto &result = static_cast<const ResolvedDictScalarType &>(TypeRegistry::instance().register_owned(
        std::make_unique<ResolvedDictScalarType>(key_type, mapped_type)));
    cache.emplace_back(std::pair{&key_type, &mapped_type}, &result);
    return result;
}

} // namespace hg
