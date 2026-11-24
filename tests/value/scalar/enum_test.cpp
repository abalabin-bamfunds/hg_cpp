#include <hg/hg.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/enum/runtime_type.hpp>
#include <hg/scalar/enum/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <fmt/format.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory_resource>

enum class Side : std::int8_t { BUY = -2, SELL = 7 };
enum class Flag : bool { OFF = false, ON = true };
enum class OtherEnumProbe : std::uint8_t { UNKNOWN = 0 };
enum class WideSide : std::uint64_t { MAX = UINT64_MAX };

template <> struct hg::enum_traits<Side> : hg::enum_members<Side::BUY, Side::SELL> {};
template <> struct hg::enum_traits<Flag> : hg::enum_members<Flag::OFF, Flag::ON> {};
template <> struct hg::enum_traits<OtherEnumProbe> : hg::enum_members<OtherEnumProbe::UNKNOWN> {};
template <> struct hg::enum_traits<WideSide> : hg::enum_members<WideSide::MAX> {};

namespace {

using namespace hg;

struct Trade {
    Side side;
    hg::i64 quantity;
};

class AlternateSideRuntime final : public EnumScalarRuntimeType {
  public:
    AlternateSideRuntime()
        : EnumScalarRuntimeType{type_cast<EnumScalarType>(cpp_scalar_type<Side>()), sizeof(std::uint64_t),
                                alignof(std::uint64_t), false, false,
                                true} {}

    std::uint64_t value_bits(const ScalarData &value) const override {
        if (value.mode() == ScalarDataMode::inline_value) {
            return value.data_word();
        }
        return *static_cast<const std::uint64_t *>(value.data());
    }

    void construct_from_bits(void *destination, std::uint64_t value, allocator &) const override {
        std::construct_at(static_cast<std::uint64_t *>(destination), value);
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<std::uint64_t *>(destination));
    }

    void construct_from_value(void *destination, const void *value, allocator &) const override {
        std::construct_at(static_cast<std::uint64_t *>(destination), *static_cast<const std::uint64_t *>(value));
    }

    void copy_construct(void *destination, const void *source, allocator &) const override {
        std::construct_at(static_cast<std::uint64_t *>(destination), *static_cast<const std::uint64_t *>(source));
    }

    void do_construct_from_input(void *destination, const ScalarData &source, allocator &memory) const override {
        construct_from_bits(destination, static_cast<const EnumScalarRuntimeType &>(source.runtime_type())
                                           .value_bits(source),
                            memory);
    }

    void do_assign_from_input(void *destination, const ScalarData &source) const override {
        *static_cast<std::uint64_t *>(destination) =
            static_cast<const EnumScalarRuntimeType &>(source.runtime_type()).value_bits(source);
    }

    std::size_t hash(const void *value) const override {
        return std::hash<std::uint64_t>{}(*static_cast<const std::uint64_t *>(value));
    }

    bool equals_same_type(const void *value, const ScalarData &other) const override {
        return *static_cast<const std::uint64_t *>(value) ==
               static_cast<const EnumScalarRuntimeType &>(other.runtime_type()).value_bits(other);
    }

    void destroy(void *value, allocator &) const noexcept override { std::destroy_at(static_cast<std::uint64_t *>(value)); }
};

class CountingMemoryResource final : public std::pmr::memory_resource {
  public:
    std::size_t allocations() const noexcept { return allocations_; }

  private:
    void *do_allocate(std::size_t size, std::size_t alignment) override {
        ++allocations_;
        return std::pmr::new_delete_resource()->allocate(size, alignment);
    }

    void do_deallocate(void *pointer, std::size_t size, std::size_t alignment) override {
        std::pmr::new_delete_resource()->deallocate(pointer, size, alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }

    std::size_t allocations_{};
};

static_assert(hg::native_struct<Trade>);

} // namespace

TEST_CASE("native enums have nominal scalar types and construct through literals",
          "[feature:type-system][feature:scalar-api][scalar:enum]") {
    using namespace hg;

    const auto &side_type = cpp_scalar_type<Side>();
    CHECK(&side_type == &cpp_scalar_type<Side>());
    CHECK(&side_type != &cpp_scalar_type<OtherEnumProbe>());
    CHECK(type_cast<EnumScalarType>(side_type).name().text() == "Side");
    CHECK(type_cast<EnumScalarType>(side_type).members()[0].name.text() == "BUY");
    CHECK(ENUM::type().accepts(side_type));

    const auto buy_source = Side::BUY;
    const auto sell_source = Side::SELL;
    const auto buy_literal = literal::ScalarLiteral(buy_source);
    const auto sell_literal = literal::ScalarLiteral(sell_source);
    const auto buy = ScalarValue<Side>::from_literal(buy_literal);
    const auto sell = ScalarValue<Side>::from_literal(sell_literal);
    const auto same_buy = ScalarValue<Side>{Side::BUY};
    const auto buy_scalar = buy.view();
    const auto trade = ScalarValue<Trade>::from_literal({{"side", Side::BUY}, {"quantity", 15}});
    CHECK(scalar_cast<Side>(buy.view()).value() == Side::BUY);
    CHECK(buy.view().hash() == same_buy.view().hash());
    CHECK(scalar_cast<Side>(Scalar<STRUCT>::from(trade)[0]).value() == Side::BUY);
    CHECK(fmt::format("{}", buy.view()) == "Side.BUY");
    CHECK(fmt::format("{}", sell.view()) == "Side.SELL");
}

TEST_CASE("generic enum views retain runtime representations",
          "[feature:scalar-api][feature:scalar-storage][scalar:enum]") {
    using namespace hg;

    const auto buy = ScalarValue<Side>{Side::BUY};
    const auto buy_scalar = buy.view();
    auto no_allocations = allocator{*std::pmr::null_memory_resource()};
    auto constructions = 0;
    const auto construct_enum = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                   allocator &memory) {
        ++*static_cast<int *>(context);
        static_cast<const EnumScalarRuntimeType &>(runtime_type).construct_from_bits(
            destination, details::enum_value_bits(Side::BUY), memory);
    };
    const auto erased = ScalarValue<>::from_construction(
        cpp_scalar_runtime_type<Side>(), {&constructions, construct_enum}, no_allocations);
    CHECK(Scalar<ENUM>::from(erased).value_bits() == details::enum_value_bits(Side::BUY));
    CHECK(constructions == 1);

    auto alternate_runtime = AlternateSideRuntime{};
    auto alternate_bits = details::enum_value_bits(Side::BUY);
    const auto alternate = Scalar<ENUM>::from(alternate_runtime, &alternate_bits);
    CHECK(alternate.value_bits() == Scalar<ENUM>::from(buy_scalar).value_bits());
    CHECK(alternate.equals(buy.view()));
    CHECK(alternate.hash() == buy.view().hash());

    const auto normalized_buy = type_cast<EnumScalarType>(cpp_scalar_type<Side>())
                                    .normalize_value_bits(static_cast<std::uint64_t>(-2));
    CHECK(normalized_buy == details::enum_value_bits(Side::BUY));
    struct AlternateConstruction {
        int calls;
        std::uint64_t bits;
    } normalized_alternate_construction{0, normalized_buy};
    const auto construct_normalized_alternate = [](void *context, const ScalarRuntimeType &runtime_type,
                                                   void *destination, allocator &memory) {
        auto &construction = *static_cast<AlternateConstruction *>(context);
        ++construction.calls;
        static_cast<const EnumScalarRuntimeType &>(runtime_type).construct_from_bits(
            destination, construction.bits, memory);
    };
    const auto normalized_alternate = ScalarValue<>::from_construction(
        alternate_runtime, {&normalized_alternate_construction, construct_normalized_alternate});
    CHECK(Scalar<ENUM>::from(normalized_alternate).value_bits() == normalized_buy);
    CHECK(normalized_alternate_construction.calls == 1);

    auto allocation_counter = CountingMemoryResource{};
    auto counting_allocator = allocator{allocation_counter};
    auto alternate_constructions = 0;
    const auto construct_alternate = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                        allocator &memory) {
        ++*static_cast<int *>(context);
        static_cast<const EnumScalarRuntimeType &>(runtime_type).construct_from_bits(
            destination, details::enum_value_bits(Side::BUY), memory);
    };
    const auto alternate_owned = ScalarValue<>::from_construction(
        alternate_runtime, {&alternate_constructions, construct_alternate}, counting_allocator);
    CHECK(Scalar<ENUM>::from(alternate_owned).value_bits() == details::enum_value_bits(Side::BUY));
    CHECK(alternate_constructions == 1);
    CHECK(allocation_counter.allocations() == 1);
}

TEST_CASE("wide enum values format without narrowing", "[feature:scalar-api][scalar:enum]") {
    using namespace hg;

    const auto wide = ScalarValue<WideSide>{WideSide::MAX};
    CHECK(fmt::format("{}", wide.view()) == "WideSide.MAX");
    const auto unnamed_wide = ScalarValue<WideSide>{static_cast<WideSide>(UINT64_MAX - 1)};
    CHECK(fmt::format("{}", unnamed_wide.view()) == "18446744073709551614");
}

TEST_CASE("enum values pass through callable nodes", "[feature:node-api][scalar:enum]") {
    using namespace hg;

    const auto copy = node([](Side value) { return value; });
    CHECK(run_graph(copy, {Side::BUY, Side::SELL}).equals<Side>({Side::BUY, Side::SELL}));
}

TEST_CASE("native enums work as collection items, set keys, and dictionary keys",
          "[feature:scalar-api][feature:scalar-storage][scalar:enum]") {
    using namespace hg;

    const auto list = ScalarValue<List<Side>>::from_literal({Side::BUY, Side::SELL});
    CHECK(list.view()[0].value() == Side::BUY);
    CHECK(list.view()[1].value() == Side::SELL);

    const auto set = ScalarValue<Set<Side>>::from_literal({Side::BUY, Side::SELL});
    CHECK(set.view().contains(Side::BUY));
    CHECK(set.view().contains(Side::SELL));

    const auto dictionary = ScalarValue<Dict<Side, i64>>::from_literal({{Side::BUY, 10}});
    CHECK(dictionary.view().contains(Side::BUY));
    CHECK(dictionary.view().find(Side::BUY)->value() == 10);
}
