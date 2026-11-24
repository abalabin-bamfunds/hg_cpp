#include <hg/type/type_of.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/type/type_registry.hpp>

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <utility>

namespace hg {
namespace {

class ResolvedTypeScalarType final : public TypeScalarType {
  public:
    explicit ResolvedTypeScalarType(const Type &type) : TypeScalarType(type) {}

    bool is_resolved() const noexcept override { return true; }

    [[nodiscard]] const Type &resolve(const TypeMap &) const override { return *this; }
};

class AutoResolveScalarType final : public ScalarType {
  public:
    bool is_resolved() const noexcept override { return true; }
    const Type &resolve(const TypeMap &) const override { return *this; }
    void append_name(std::string &result) const override { result += "AUTO_RESOLVE"; }
};

class UntypedAbsentScalarType final : public ScalarType {
  public:
    bool is_resolved() const noexcept override { return true; }
    const Type &resolve(const TypeMap &) const override { return *this; }
    void append_name(std::string &result) const override { result += "std::nullopt"; }
};

class TypeScalarRuntimeType final : public ScalarRuntimeType {
  public:
    explicit TypeScalarRuntimeType(const ScalarType &type)
        : ScalarRuntimeType{type, sizeof(const Type *), alignof(const Type *), false, false, true} {}

    bool accepts_input(const ScalarRuntimeType &source) const noexcept override {
        return type_cast<TypeScalarType>(&source.type()) != nullptr;
    }
    const ScalarType &concrete_type(const details::ScalarData &value) const override {
        return type_of(*descriptor(value));
    }

    void construct_initial_value(void *destination) const noexcept override {
        const auto &target = static_cast<const TypeScalarType &>(type()).type();
        std::construct_at(static_cast<const Type **>(destination), &target);
    }
    void read_value(ScalarDataMode mode, std::uintptr_t data, void *destination) const override {
        std::construct_at(static_cast<const Type **>(destination), descriptor(mode, data));
    }
    void construct_from_value(void *destination, const void *value, allocator &) const override {
        const auto *target = *static_cast<const Type *const *>(value);
        validate(*target);
        std::construct_at(static_cast<const Type **>(destination), target);
    }
    void copy_construct(void *destination, const void *source, allocator &) const override {
        std::construct_at(static_cast<const Type **>(destination), *static_cast<const Type *const *>(source));
    }
    std::size_t hash(const void *value) const override {
        return hash_descriptor(*static_cast<const Type *const *>(value));
    }
    std::size_t hash(ScalarDataMode mode, std::uintptr_t data) const override {
        return hash_descriptor(descriptor(mode, data));
    }
    bool equals(ScalarDataMode mode, std::uintptr_t data, const details::ScalarData &other) const override {
        return &type() == &other.type() && type_cast<TypeScalarType>(&other.type()) != nullptr &&
               descriptor(mode, data) == descriptor(other);
    }
    void destroy(void *, allocator &) const noexcept override {}

  protected:
    void do_construct_from_input(void *destination, const details::ScalarData &value, allocator &) const override {
        const auto *target = descriptor(value);
        validate(*target);
        std::construct_at(static_cast<const Type **>(destination), target);
    }
    void do_assign_from_input(void *destination, const details::ScalarData &value) const override {
        const auto *target = descriptor(value);
        validate(*target);
        *static_cast<const Type **>(destination) = target;
    }

  private:
    bool equals_same_type(const void *value, const details::ScalarData &other) const override {
        return *static_cast<const Type *const *>(value) == descriptor(other);
    }

    static const Type *descriptor(ScalarDataMode mode, std::uintptr_t data) noexcept {
        if (mode == ScalarDataMode::inline_value) {
            return reinterpret_cast<const Type *>(data);
        }
        return *reinterpret_cast<const Type *const *>(data);
    }

    static const Type *descriptor(const details::ScalarData &value) noexcept {
        return descriptor(value.mode(), value.data_word());
    }

    std::size_t hash_descriptor(const Type *target) const {
        const auto semantic_type = std::hash<const ScalarType *>{}(&type());
        const auto value_type = std::hash<const Type *>{}(target);
        return semantic_type ^ (value_type + std::size_t{0x9e3779b9} + (semantic_type << 6) + (semantic_type >> 2));
    }

    void validate(const Type &target) const {
        const auto &declared_type = static_cast<const TypeScalarType &>(type()).type();
        if (!target.is_resolved() || !declared_type.accepts(target)) {
            throw std::invalid_argument{"a type scalar value does not satisfy its declared type"};
        }
    }
};

const ScalarRuntimeType &type_scalar_runtime_type(const ScalarType &type) {
    return RuntimeTypeRegistry::instance().get_or_create<TypeScalarRuntimeType, const ScalarType *,
                                                         std::hash<const ScalarType *>>(
        &type, [&] { return std::make_unique<TypeScalarRuntimeType>(type); },
        [](TypeScalarRuntimeType &runtime_type) { register_scalar_runtime_type(runtime_type); });
}

} // namespace

TypeScalarType::TypeScalarType(const Type &type) : type_(&type) {
    set_default_runtime_type_factory(&type_scalar_runtime_type);
}

void TypeScalarType::append_name(std::string &result) const {
    result += "Type<";
    result += type().format_name();
    result += '>';
}

void TypeScalarType::append_qualified_name(std::string &result) const {
    result += "Type<";
    result += type().format_qualified_name();
    result += '>';
}

const TypeScalarType &type_of(const Type &type) {
    if (type.is_resolved()) {
        return TypeRegistry::instance().get_or_create<ResolvedTypeScalarType, std::hash<const Type *>>(
            &type, [&] { return std::make_unique<ResolvedTypeScalarType>(type); });
    }
    return TypeRegistry::instance().get_or_create<GenericTypeScalarType, std::hash<const Type *>>(
        &type, [&] { return std::make_unique<GenericTypeScalarType>(type); });
}

const ScalarType &auto_resolve_type() {
    static const auto type = AutoResolveScalarType{};
    return type;
}

const ScalarType &untyped_absent_scalar_type() {
    static const auto type = UntypedAbsentScalarType{};
    return type;
}

bool TypeScalarType::do_match(const Type &supplied, TypeMap &type_map) const {
    const auto *supplied_type = type_cast<TypeScalarType>(&supplied);
    if (supplied_type == nullptr || !supplied_type->is_resolved()) {
        return false;
    }

    auto trial_type_map = type_map.overlay();
    if (!type().match(supplied_type->type(), trial_type_map)) {
        return false;
    }

    type_map.apply(std::move(trial_type_map));
    return true;
}

const Type &GenericTypeScalarType::resolve(const TypeMap &type_map) const {
    return type_of(type().resolve(type_map));
}

} // namespace hg
