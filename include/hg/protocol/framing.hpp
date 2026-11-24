#pragma once

#include <hg/library/export.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/buffer.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <variant>

namespace hg::protocol {

// Transport implementations use these helpers to frame one protocol message per binary transport message.
// decode consumes exactly one complete transport message; a ClientData payload retains its remaining bytes.
inline constexpr std::uint32_t null_symbol_id = std::numeric_limits<std::uint32_t>::max();

struct SymbolDefinition {
    std::uint32_t id;
    std::string text;
};

struct ClientData {
    std::int64_t client_id;
    ScalarValue<List<buffer>> payload;
};

struct ClientRemoval {
    std::int64_t client_id;
};

using Message = std::variant<SymbolDefinition, ClientData, ClientRemoval>;

[[nodiscard]] HG_LIBRARY_EXPORT ScalarValue<List<buffer>> encode_symbol_definition(std::uint32_t id,
                                                                                   std::string_view text);
[[nodiscard]] HG_LIBRARY_EXPORT ScalarValue<List<buffer>> encode_data(std::int64_t client_id,
                                                                      Scalar<List<buffer>> payload);
[[nodiscard]] HG_LIBRARY_EXPORT ScalarValue<List<buffer>> encode_removal(std::int64_t client_id);
[[nodiscard]] HG_LIBRARY_EXPORT Message decode(Scalar<List<buffer>> message);
[[nodiscard]] HG_LIBRARY_EXPORT Message decode(buffer message);

} // namespace hg::protocol
