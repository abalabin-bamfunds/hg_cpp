#pragma once

#include <hg/util/compile_time_string.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace hg::util {

class symbol {
  public:
    symbol() noexcept = default;
    explicit symbol(std::string_view text);

    bool has_value() const noexcept { return text_ != nullptr; }
    std::uint32_t id() const noexcept;
    std::string_view text() const noexcept {
        return text_ == nullptr ? std::string_view{} : std::string_view{text_->data(), text_->size()};
    }

    bool operator==(const symbol &) const noexcept = default;

  private:
    [[nodiscard]] static const std::string *intern(std::string_view text);

    const std::string *text_{};
};

namespace literals {

template <compile_time_string Text> [[nodiscard]] symbol operator""_sym() {
    static const symbol value{Text.view()};

    return value;
}

} // namespace literals

} // namespace hg::util
