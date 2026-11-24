#include <hg/runtime_type.hpp>
#include <hg/runtime_type_registry.hpp>

#include <new>

namespace hg {

RuntimeTypeRegistry &RuntimeTypeRegistry::instance() noexcept {
    alignas(RuntimeTypeRegistry) static std::byte storage[sizeof(RuntimeTypeRegistry)];
    static auto *registry = ::new (static_cast<void *>(storage)) RuntimeTypeRegistry{};
    return *registry;
}

RuntimeType::~RuntimeType() = default;

} // namespace hg
