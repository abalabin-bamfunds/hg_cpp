#pragma once

#include <hg/literal/scalar_literal.hpp>
#include <hg/scalar/literal_operations.hpp>

#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/scalar/dict/type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/set/runtime_type.hpp>
#include <hg/scalar/set/type.hpp>
#include <hg/scalar/bundle/runtime_type.hpp>
#include <hg/scalar/struct/runtime_type.hpp>
#include <hg/scalar/struct/scalar_type.hpp>
#include <hg/scalar/tuple/runtime_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/scope_exit.hpp>

#include <cstddef>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace hg::details {

using literal::ScalarLiteral;
using literal::ScalarLiteralItem;

template <typename LiteralType> class ScalarLiteralConstructionContext {
  public:
    explicit ScalarLiteralConstructionContext(const LiteralType &literal, bool explicit_allocator = false) noexcept
        : literal_{&literal}, explicit_allocator_{explicit_allocator} {}

    static void callback(void *context, const hg::ScalarRuntimeType &runtime_type, void *destination,
                         hg::allocator &memory) {
        static_cast<const ScalarLiteralConstructionContext *>(context)->construct(runtime_type, destination, memory);
    }

    void construct(const hg::ScalarRuntimeType &runtime_type, void *destination, hg::allocator &memory) const {
        literal_->visit(
            [&](const typename LiteralType::leaf_type &item) {
                item.visit_scalar([&](auto *source) {
                    runtime_type.construct_from_input(destination, hg::details::scalar_data(*source), memory);
                });
            },
            [&](std::span<const LiteralType> children) {
                runtime_type.type().visit(
                    [&](const hg::ListScalarType *) {
                        const auto &list_runtime_type = static_cast<const hg::ScalarListRuntimeType &>(runtime_type);
                        struct Context {
                            std::span<const LiteralType> children;
                            bool explicit_allocator;
                        } context{children, explicit_allocator_};
                        const auto construct_item = [](void *opaque_context, std::size_t index,
                                                       const hg::ScalarRuntimeType &item_runtime_type,
                                                       void *item_destination, hg::allocator &item_memory) {
                            const auto &context = *static_cast<const Context *>(opaque_context);
                            auto child_context = ScalarLiteralConstructionContext{context.children[index],
                                                                                  context.explicit_allocator};
                            child_context.construct(item_runtime_type, item_destination, item_memory);
                            return true;
                        };
                        list_runtime_type.construct_items_with(destination, memory, children.size(),
                                                               {&context, construct_item});
                    },
                    [&](const hg::DictScalarType *) {
                        const auto &dict_runtime_type = static_cast<const hg::ScalarDictRuntimeType &>(runtime_type);
                        dict_runtime_type.construct_runtime_value(destination, memory);
                        auto rollback = hg::util::scope_exit{
                            [&]() noexcept { dict_runtime_type.destroy(destination, memory); }};
                        for (const auto &entry : children) {
                            entry.visit(
                                [&](const typename LiteralType::leaf_type &) {
                                    throw std::invalid_argument{
                                        "dictionary literal entries must contain a key and mapped value"};
                                },
                                [&](std::span<const LiteralType> fields) {
                                    if (fields.size() != 2) {
                                        throw std::invalid_argument{
                                            "dictionary literal entries must contain exactly two values"};
                                    }

                                    auto key_context = ScalarLiteralConstructionContext{fields[0], explicit_allocator_};
                                    auto mapped_context = ScalarLiteralConstructionContext{fields[1], explicit_allocator_};
                                    if (!dict_runtime_type.try_emplace_with(
                                            destination, memory,
                                            {&key_context, &ScalarLiteralConstructionContext::callback},
                                            {&mapped_context, &ScalarLiteralConstructionContext::callback})) {
                                        throw std::invalid_argument{"dictionary literal contains duplicate keys"};
                                    }
                                });
                        }
                        rollback.release();
                    },
                    [&](const hg::SetScalarType *) {
                        const auto &set_runtime_type = static_cast<const hg::ScalarSetRuntimeType &>(runtime_type);
                        set_runtime_type.construct_runtime_value(destination, memory);
                        auto rollback = hg::util::scope_exit{
                            [&]() noexcept { set_runtime_type.destroy(destination, memory); }};
                        for (const auto &child : children) {
                            auto child_context = ScalarLiteralConstructionContext{child, explicit_allocator_};
                            (void)set_runtime_type.insert_with(
                                destination, memory, {&child_context, &ScalarLiteralConstructionContext::callback});
                        }
                        rollback.release();
                    },
                    [&](const hg::StructScalarType *struct_type) {
                        auto fields = NamedFieldConstructionContext{*this, children, struct_type, nullptr};
                        fields.validate();
                        static_cast<const hg::StructScalarRuntimeType &>(runtime_type).construct_fields_with(
                            destination, memory, {&fields, &NamedFieldConstructionContext::callback});
                    },
                    [&](const hg::TupleScalarType *tuple_type) {
                        if (children.size() != tuple_type->size()) {
                            throw std::invalid_argument{"tuple literal item count does not match its type"};
                        }
                        auto fields = PositionalFieldConstructionContext{*this, children};
                        static_cast<const hg::ScalarTupleRuntimeType &>(runtime_type).construct_fields_with(
                            destination, memory, {&fields, &PositionalFieldConstructionContext::callback});
                    },
                    [&](const hg::HierarchicalScalarType *) {
                        if (!explicit_allocator_ && hg::details::current_scalar_allocation_owner() == nullptr) {
                            throw std::logic_error{"constructing a Bundle literal requires an explicit allocator"};
                        }
                        const auto &hierarchical_type =
                            static_cast<const hg::HierarchicalScalarRuntimeType &>(runtime_type).type();
                        auto fields = NamedFieldConstructionContext{*this, children, nullptr, &hierarchical_type};
                        fields.validate();
                        static_cast<const hg::HierarchicalScalarRuntimeType &>(runtime_type).construct_fields_with(
                            destination, memory, {&fields, &NamedFieldConstructionContext::callback});
                    },
                    [&](auto *) {
                        if constexpr (std::same_as<LiteralType, literal::ScalarLiteral>) {
                            const auto *operations =
                                hg::ScalarDispatch<hg::ScalarLiteralOperations>::instance().find(
                                    runtime_type, &hg::ScalarLiteralOperations::construct);
                            if (operations != nullptr) {
                                operations->construct(*literal_, runtime_type, destination, memory);
                                return;
                            }
                        }
                        throw std::invalid_argument{"scalar runtime type does not support literal construction"};
                    });
            });
    }

    [[nodiscard]] OwnedScalarData make_value(const ScalarRuntimeType &runtime_type, allocator *memory) const {
        return literal_->visit(
            [&](const typename LiteralType::leaf_type &item) {
                return item.visit_scalar([&](auto *source) {
                    return copy_scalar_value(scalar_data(*source), runtime_type, memory);
                }).value();
            },
            [&](std::span<const LiteralType>) {
                return allocate_scalar_value(runtime_type, memory, [&](void *destination, allocator &resource) {
                    construct(runtime_type, destination, resource);
                });
            }).value();
    }

  private:
    template <typename Value, typename ScalarView, typename Function>
    static bool read_name(const ScalarView &source, Function &&function) {
        const auto &data = hg::details::scalar_data(source);
        alignas(Value) std::byte storage[sizeof(Value)];
        data.runtime_type().read_value(data.mode(), data.data_word(), storage);
        auto *value = std::launder(reinterpret_cast<Value *>(storage));
        auto cleanup = hg::util::scope_exit{[value]() noexcept { std::destroy_at(value); }};
        return function(*value);
    }

    struct NamedField {
        const LiteralType *name;
        const LiteralType *value;
    };

    struct PositionalFieldConstructionContext {
        const ScalarLiteralConstructionContext &parent;
        std::span<const LiteralType> items;

        static bool callback(void *context, std::size_t field_index, const hg::ScalarRuntimeType &runtime_type,
                             void *destination, hg::allocator &memory) {
            const auto &fields = *static_cast<const PositionalFieldConstructionContext *>(context);
            if (field_index >= fields.items.size()) {
                return false;
            }

            auto item = ScalarLiteralConstructionContext{fields.items[field_index], fields.parent.explicit_allocator_};
            item.construct(runtime_type, destination, memory);
            return true;
        }
    };

    struct NamedFieldConstructionContext {
        const ScalarLiteralConstructionContext &parent;
        std::span<const LiteralType> entries;
        const hg::StructScalarType *struct_type;
        const hg::ResolvedHierarchicalScalarType *hierarchical_type;

        std::size_t field_count() const noexcept {
            return struct_type != nullptr ? struct_type->field_count() : hierarchical_type->field_count();
        }

        std::string_view field_name(std::size_t index) const {
            const auto name = struct_type != nullptr ? struct_type->field(index).name : hierarchical_type->field(index).name;
            return name.text();
        }

        bool field_optional(std::size_t index) const {
            return hierarchical_type != nullptr && hierarchical_type->field(index).optional;
        }

        static bool callback(void *context, std::size_t field_index, const hg::ScalarRuntimeType &runtime_type,
                             void *destination, hg::allocator &memory) {
            const auto &fields = *static_cast<const NamedFieldConstructionContext *>(context);
            const auto expected_name = fields.field_name(field_index);
            for (const auto &entry : fields.entries) {
                const auto supplied = parse_entry(entry);
                if (name_matches(*supplied.name, expected_name)) {
                    auto child = ScalarLiteralConstructionContext{*supplied.value, fields.parent.explicit_allocator_};
                    child.construct(runtime_type, destination, memory);
                    return true;
                }
            }
            return false;
        }

        void validate() const {
            for (auto entry_index = std::size_t{}; entry_index < entries.size(); ++entry_index) {
                const auto supplied = parse_entry(entries[entry_index]);
                auto known = false;
                for (auto field_index = std::size_t{}; field_index < field_count(); ++field_index) {
                    known = known || name_matches(*supplied.name, field_name(field_index));
                }
                if (!known) {
                    throw std::invalid_argument{"named scalar literal contains an unknown field"};
                }

                for (auto previous_index = std::size_t{}; previous_index < entry_index; ++previous_index) {
                    if (same_name(*supplied.name, *parse_entry(entries[previous_index]).name)) {
                        throw std::invalid_argument{"named scalar literal contains a duplicate field"};
                    }
                }
            }

            for (auto field_index = std::size_t{}; field_index < field_count(); ++field_index) {
                auto supplied = false;
                for (const auto &entry : entries) {
                    supplied = supplied || name_matches(*parse_entry(entry).name, field_name(field_index));
                }
                if (!supplied && !field_optional(field_index)) {
                    throw std::invalid_argument{"named scalar literal omits a required field"};
                }
            }
        }
    };

    template <typename Function> static bool visit_name(const LiteralType &literal, Function &&function) {
        return literal.visit(
            [&](const typename LiteralType::leaf_type &item) {
                return item.visit_scalar([&](auto *source) -> bool {
                    using View = std::remove_cvref_t<decltype(*source)>;
                    if constexpr (std::same_as<View, hg::Scalar<hg::string>>) {
                        return read_name<std::string_view>(*source, std::forward<Function>(function));
                    } else if constexpr (std::same_as<View, hg::Scalar<hg::symbol>>) {
                        return read_name<hg::symbol>(*source, [&](const hg::symbol &value) {
                            return function(value.text());
                        });
                    } else if constexpr (std::same_as<View, hg::Scalar<>>) {
                        throw std::invalid_argument{"named scalar literal field name must be a string or symbol"};
                    } else {
                        throw std::invalid_argument{"named scalar literal field name must be a string or symbol"};
                    }
                });
            },
            [](std::span<const LiteralType>) -> bool {
                throw std::invalid_argument{"named scalar literal field name must be a string or symbol"};
            }).value();
    }

    static bool name_matches(const LiteralType &literal, std::string_view expected) {
        return visit_name(literal, [&](std::string_view actual) { return actual == expected; });
    }

    static bool same_name(const LiteralType &left, const LiteralType &right) {
        return visit_name(left, [&](std::string_view left_name) {
            return visit_name(right, [&](std::string_view right_name) { return left_name == right_name; });
        });
    }

    static NamedField parse_entry(const LiteralType &entry) {
        return entry.visit(
            [](const typename LiteralType::leaf_type &) -> NamedField {
                throw std::invalid_argument{"named scalar literal entries must contain a field name and value"};
            },
            [](std::span<const LiteralType> fields) -> NamedField {
                if (fields.size() != 2) {
                    throw std::invalid_argument{"named scalar literal entries must contain exactly two values"};
                }
                (void)visit_name(fields[0], [](std::string_view) { return true; });
                return {&fields[0], &fields[1]};
            }).value();
    }

    const LiteralType *literal_;
    bool explicit_allocator_;
};

} // namespace details

namespace hg {

template <typename T>
ScalarValue<T> ScalarValue<T>::from_literal(const literal::ScalarLiteral &literal)
    requires(!details::generic_scalar<T>) {
    auto context = details::ScalarLiteralConstructionContext{literal};
    return ScalarValue<T>{context.make_value(cpp_scalar_runtime_type<T>(), nullptr)};
}

template <typename T>
ScalarValue<T> ScalarValue<T>::from_literal(const literal::ScalarLiteral &literal, allocator &memory)
    requires(!details::generic_scalar<T>) {
    auto context = details::ScalarLiteralConstructionContext{literal, true};
    return ScalarValue<T>{context.make_value(cpp_scalar_runtime_type<T>(), &memory)};
}

template <typename T>
template <typename Leaf>
ScalarValue<T> ScalarValue<T>::from_literal(const literal::Literal<Leaf> &literal)
    requires(!details::generic_scalar<T>) {
    auto context = details::ScalarLiteralConstructionContext{literal};
    return ScalarValue<T>{context.make_value(cpp_scalar_runtime_type<T>(), nullptr)};
}

template <typename T>
template <typename Leaf>
ScalarValue<T> ScalarValue<T>::from_literal(const literal::Literal<Leaf> &literal, allocator &memory)
    requires(!details::generic_scalar<T>) {
    auto context = details::ScalarLiteralConstructionContext{literal, true};
    return ScalarValue<T>{context.make_value(cpp_scalar_runtime_type<T>(), &memory)};
}

inline ScalarValue<> ScalarValue<>::from_literal(const ScalarRuntimeType &runtime_type,
                                                const literal::ScalarLiteral &literal) {
    auto context = details::ScalarLiteralConstructionContext{literal};
    return ScalarValue<>{context.make_value(runtime_type, nullptr)};
}

inline ScalarValue<> ScalarValue<>::from_literal(const ScalarRuntimeType &runtime_type,
                                                const literal::ScalarLiteral &literal, allocator &memory) {
    auto context = details::ScalarLiteralConstructionContext{literal, true};
    return ScalarValue<>{context.make_value(runtime_type, &memory)};
}

template <typename Leaf>
ScalarValue<> ScalarValue<>::from_literal(const ScalarRuntimeType &runtime_type,
                                         const literal::Literal<Leaf> &literal) {
    auto context = details::ScalarLiteralConstructionContext{literal};
    return ScalarValue<>{context.make_value(runtime_type, nullptr)};
}

template <typename Leaf>
ScalarValue<> ScalarValue<>::from_literal(const ScalarRuntimeType &runtime_type,
                                         const literal::Literal<Leaf> &literal, allocator &memory) {
    auto context = details::ScalarLiteralConstructionContext{literal, true};
    return ScalarValue<>{context.make_value(runtime_type, &memory)};
}

} // namespace hg
