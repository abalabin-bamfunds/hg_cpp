#pragma once

#include <cstdint>
#include <limits>

namespace hg {

using item_id_t = std::uint32_t;
inline constexpr auto key_set_item_id = std::numeric_limits<item_id_t>::max();
inline constexpr auto values_item_id = key_set_item_id - 1;
// Sampled dictionaries set bit 31 on previous item IDs; keep those IDs below component IDs.
inline constexpr item_id_t max_dictionary_item_id = 0x7fff'fffdu;

} // namespace hg
