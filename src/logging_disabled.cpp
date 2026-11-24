#include <hg/logging.hpp>

namespace hg::logging {

void initialize(Config) {}

void set_level(Level) {}

Level level() noexcept { return Level::off; }

bool enabled(Level) noexcept { return false; }

void flush() {}

void details::submit(Level, std::function<std::string()>) {}

} // namespace hg::logging
