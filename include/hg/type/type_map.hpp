#pragma once

#include <hg/type/size.hpp>
#include <hg/type/time_series_guarantee.hpp>
#include <hg/type/type.hpp>
#include <hg/type/window_period.hpp>
#include <hg/type/variable.hpp>

#include <algorithm>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace hg {

struct VariableAlias {
    const Variable *variable;

    bool operator==(const VariableAlias &) const noexcept = default;
};

using TypeMapValue = std::variant<const Type *, TimeSeriesGuarantee, Size, WindowPeriod, VariableAlias>;

template <typename Category> class TypeVariableType;

class TypeMap {
  public:
    TypeMap() = default;
    TypeMap(const TypeMap &) = delete;
    TypeMap &operator=(const TypeMap &) = delete;
    TypeMap(TypeMap &&) = default;
    TypeMap &operator=(TypeMap &&) = default;

    const TypeMapValue *find(const Variable &variable) const {
        auto &lookup_map = const_cast<TypeMap &>(*this);
        if (const auto *value = find(variable, lookup_map); value != nullptr) {
            return value;
        }
        if (!has_identity_defaults()) {
            return nullptr;
        }

        variable.map_to_self(lookup_map);
        return lookup_map.find(variable, lookup_map);
    }

    [[nodiscard]] TypeMap overlay() const { return TypeMap{this}; }

    [[nodiscard]] TypeMap copy() const {
        auto result = TypeMap{};
        copy_into(result);
        result.matching_structure_only_ = matching_structure_only();
        result.matching_reference_target_ = matching_reference_target_;
        return result;
    }

    [[nodiscard]] TypeMap with_identity_defaults() const {
        // The result borrows this map and applies identity mappings after resolver lookup.
        auto result = overlay();
        result.matching_reference_target_ = matching_reference_target_;
        result.identity_defaults_ = true;
        return result;
    }

    void set(const Variable &variable, TypeMapValue value) { values_.insert_or_assign(&variable, std::move(value)); }

    [[nodiscard]] bool bind_type_argument(const Type &parameter, const Type &supplied) {
        const auto *variable = dynamic_cast<const Variable *>(&parameter);
        if (variable != nullptr) {
            const auto *existing = find(*variable);
            if (existing != nullptr) {
                const auto *mapped_type = std::get_if<const Type *>(existing);
                return mapped_type != nullptr && *mapped_type == &supplied;
            }
        }

        auto trial = overlay();
        if (!parameter.match(supplied, trial)) {
            return false;
        }

        if (variable != nullptr) {
            trial.set(*variable, &supplied);
        }

        return apply_compatible(std::move(trial));
    }

    void apply(TypeMap &&overlay) {
        for (auto &[variable, value] : overlay.values_) {
            set(*variable, std::move(value));
        }
    }

    [[nodiscard]] bool apply_compatible(TypeMap &&overlay) {
        const auto compatible = std::ranges::all_of(overlay.values_, [&](const auto &entry) {
            const auto *current = find(*entry.first);
            return current == nullptr || *current == entry.second;
        });
        if (!compatible) {
            return false;
        }

        apply(std::move(overlay));
        return true;
    }

    bool has_same_mappings(const TypeMap &other) const {
        if (parent_ == nullptr && other.parent_ == nullptr) {
            return values_ == other.values_;
        }

        const auto left = copy();
        const auto right = other.copy();
        return left.values_ == right.values_;
    }

    bool includes(const TypeMap &required) const {
        const auto mappings = required.copy();
        return std::ranges::all_of(mappings.values_, [&](const auto &entry) {
            const auto *value = find(*entry.first);
            return value != nullptr && *value == entry.second;
        });
    }

    bool matching_structure_only() const noexcept {
        return matching_structure_only_ || (parent_ != nullptr && parent_->matching_structure_only());
    }

    bool matching_reference_target() const noexcept { return matching_reference_target_; }

    [[nodiscard]] TypeMap reference_target_overlay() const {
        auto result = overlay();
        result.matching_reference_target_ = true;
        return result;
    }

  private:
    friend class Signature;
    template <typename Category> friend class TypeVariableType;

    using MissingMappingFunction = const TypeMapValue *(*)(void *, TypeMap &, const Variable &);

    explicit TypeMap(const TypeMap *parent) : parent_(parent), observed_reads_{parent->observed_reads_} {}

    const TypeMapValue *find(const Variable &variable, TypeMap &lookup_map) const {
        const auto found = values_.find(&variable);

        if (found != values_.end()) {
            if (observed_reads_ != nullptr) {
                observed_reads_->push_back(&variable);
            }
            return &found->second;
        }

        if (parent_ != nullptr) {
            auto &parent_lookup_map = identity_defaults_ && &lookup_map == this
                                          ? *const_cast<TypeMap *>(parent_)
                                          : lookup_map;
            if (const auto *value = parent_->find(variable, parent_lookup_map); value != nullptr) {
                return value;
            }
        }

        return missing_mapping_ == nullptr
                   ? nullptr
                   : missing_mapping_(missing_mapping_context_, lookup_map, variable);
    }

    bool has_identity_defaults() const noexcept {
        return identity_defaults_ || (parent_ != nullptr && parent_->has_identity_defaults());
    }

    void missing_mapping_handler(void *context, MissingMappingFunction function) noexcept {
        missing_mapping_context_ = context;
        missing_mapping_ = function;
    }

    void copy_into(TypeMap &destination) const {
        if (parent_ != nullptr) {
            parent_->copy_into(destination);
        }
        for (const auto &[variable, value] : values_) {
            destination.set(*variable, value);
        }
    }

    const TypeMap *parent_{};
    std::unordered_map<const Variable *, TypeMapValue> values_;
    bool matching_structure_only_{};
    bool matching_reference_target_{};
    bool identity_defaults_{};
    std::vector<const Variable *> *observed_reads_{};
    void *missing_mapping_context_{};
    MissingMappingFunction missing_mapping_{};
};

} // namespace hg
