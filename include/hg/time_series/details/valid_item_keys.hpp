#pragma once

namespace hg::details {

// Reconciles an output TSS with the valid keys of an input TSD.
template <typename Dictionary, typename Keys>
void update_valid_item_keys(const Dictionary &dictionary, const Keys &keys) {
    if (!keys.valid() || dictionary.became_valid()) {
        keys.clear();
        dictionary.for_each_key([&](const auto &key) { keys.insert(key); });
        return;
    }

    dictionary.key_set().for_each_removed([&](const auto &key) { keys.erase(key); });
    dictionary.for_each_removed_key([&](const auto &key) { keys.erase(key); });
    dictionary.for_each_added_key([&](const auto &key) { keys.insert(key); });
}

} // namespace hg::details
