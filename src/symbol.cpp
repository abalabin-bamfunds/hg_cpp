#include <hg/util/symbol.hpp>
#include <hg/util/hash_set.hpp>
#include <hg/util/static_storage.hpp>

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <string>
#include <string_view>

namespace hg::util {
namespace {

struct interned_string : std::string {
    interned_string(std::string_view text, std::uint32_t id) : std::string{text}, id{id} {}

    const std::uint32_t id;
};

struct symbol_hash {
    std::size_t operator()(std::string_view text) const noexcept {
        return std::hash<std::string_view>{}(text);
    }
};

struct symbol_equal {
    bool operator()(std::string_view left, std::string_view right) const noexcept {
        return left == right;
    }
};

class symbol_table {
  public:
    [[nodiscard]] const std::string *intern(std::string_view text) {
        const std::lock_guard lock(mutex_);
        const auto id = values_.size();
        const auto entry = values_.insert_with(
            text, *std::pmr::new_delete_resource(),
            [text, id](interned_string *destination) { std::construct_at(destination, text, id); },
            [](interned_string *value) { std::destroy_at(value); }).first;

        return static_cast<const std::string *>(entry);
    }

  private:
    std::mutex mutex_;
    hash_set<interned_string, symbol_hash, symbol_equal> values_;
};

symbol_table &symbols() {
    static auto value = static_storage<symbol_table>{};

    return value.get();
}

} // namespace

symbol::symbol(std::string_view text) : text_(intern(text)) {}

const std::string *symbol::intern(std::string_view text) {
    return symbols().intern(text);
}

std::uint32_t symbol::id() const noexcept {
    if (text_ == nullptr) {
        return std::numeric_limits<std::uint32_t>::max();
    }

    return static_cast<const interned_string *>(text_)->id;
}

} // namespace hg::util
