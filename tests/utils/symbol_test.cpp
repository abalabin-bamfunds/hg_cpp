#include <hg/util/compile_time_string.hpp>
#include <hg/util/symbol.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <barrier>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <thread>

using namespace hg;

namespace {

template <util::compile_time_string Text> inline constexpr auto text = Text.view();

static_assert(text<"value"> == std::string_view{"value"});
static_assert(sizeof(util::symbol) == sizeof(void *));

} // namespace

TEST_CASE("symbols with the same text compare equal", "[symbol][coverage-exempt]") {
    using namespace util::literals;

    const auto literal = "value"_sym;
    const util::symbol constructed{"value"};
    const util::symbol different{"other"};

    CHECK(literal == constructed);
    CHECK(literal != different);
    CHECK(literal.text() == "value");
}

TEST_CASE("symbol IDs distinguish interned text from null", "[symbol][coverage-exempt]") {
    const auto null = util::symbol{};
    const auto empty = util::symbol{std::string_view{}};
    const auto first = util::symbol{"symbol-id-first"};
    const auto repeated = util::symbol{"symbol-id-first"};
    const auto different = util::symbol{"symbol-id-different"};

    CHECK(null.id() == std::numeric_limits<std::uint32_t>::max());
    CHECK(empty.id() != null.id());
    CHECK(empty.id() != first.id());
    CHECK(first.id() == repeated.id());
    CHECK(first.id() != different.id());
    CHECK(null != empty);
    CHECK(empty.text().empty());
}

TEST_CASE("symbol IDs and text pointers remain stable as the table grows", "[symbol][coverage-exempt]") {
    const auto original = util::symbol{"symbol-retained-across-growth"};
    const auto id = original.id();
    const auto *text = original.text().data();

    for (auto index = 0; index < 1024; ++index) {
        [[maybe_unused]] const auto value = util::symbol{"symbol-growth-" + std::to_string(index)};
    }

    const auto repeated = util::symbol{"symbol-retained-across-growth"};
    CHECK(repeated.id() == id);
    CHECK(repeated.text().data() == text);
    CHECK(repeated.text() == "symbol-retained-across-growth");
}

TEST_CASE("concurrent symbol interning keeps IDs and text stable", "[symbol][coverage-exempt]") {
    constexpr auto worker_count = std::size_t{8};
    auto names = std::array<std::string, worker_count>{};
    auto shared_ids = std::array<std::uint32_t, worker_count>{};
    auto unique_ids = std::array<std::uint32_t, worker_count>{};
    auto shared_text = std::array<const char *, worker_count>{};
    auto unique_text = std::array<const char *, worker_count>{};
    auto start = std::barrier{static_cast<std::ptrdiff_t>(worker_count)};
    auto workers = std::array<std::thread, worker_count>{};

    for (auto index = std::size_t{}; index < worker_count; ++index) {
        names[index] = "symbol-concurrent-" + std::to_string(index);
    }

    for (auto index = std::size_t{}; index < worker_count; ++index) {
        workers[index] = std::thread{[&, index] {
            start.arrive_and_wait();
            const auto shared = util::symbol{"symbol-concurrent-shared"};
            const auto unique = util::symbol{names[index]};
            shared_ids[index] = shared.id();
            unique_ids[index] = unique.id();
            shared_text[index] = shared.text().data();
            unique_text[index] = unique.text().data();
        }};
    }

    for (auto &worker : workers) {
        worker.join();
    }

    for (auto index = std::size_t{}; index < worker_count; ++index) {
        CHECK(shared_ids[index] == shared_ids[0]);
        CHECK(shared_text[index] == shared_text[0]);
        CHECK(std::string_view{shared_text[index]} == "symbol-concurrent-shared");
        CHECK(unique_ids[index] != shared_ids[0]);
        CHECK(std::string_view{unique_text[index]} == names[index]);

        for (auto other = index + 1; other < worker_count; ++other) {
            CHECK(unique_ids[index] != unique_ids[other]);
        }
    }

    CHECK(util::symbol{"symbol-concurrent-shared"}.id() == shared_ids[0]);
}
