#include <hg/scalar/details/string_storage.hpp>
#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/value.hpp>
#include <hg/scalar/string_builder.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <stdexcept>
#include <string_view>

using namespace hg;

namespace {

void count_final_release(void *context, const void *) noexcept {
    ++*static_cast<int *>(context);
}

} // namespace

TEST_CASE("a stored string view retains its canonical storage",
          "[feature:scalar-storage][scalar:string][storage:variable]") {
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};
    const auto &runtime_type = cpp_scalar_runtime_type<string>();
    const auto source = std::string_view{"stored string"};
    auto *stored = allocator.allocate_bytes(runtime_type.size(), runtime_type.alignment());
    runtime_type.construct_from_input(stored, details::ScalarData{runtime_type, &source, ScalarDataMode::source_view},
                                      allocator);

    const auto *original = *static_cast<details::StringStorage **>(stored);
    const auto view = Scalar<string>::from(*static_cast<details::StringStorage **>(stored));
    auto copy = ScalarValue<string>{view};

    CHECK(details::StringStorage::from(details::scalar_data(copy.view())) == original);
    CHECK(copy.view().value() == source);

    runtime_type.destroy(stored, allocator);
    allocator.deallocate_bytes(stored, runtime_type.size(), runtime_type.alignment());
    CHECK(copy.view().value() == source);
}

TEST_CASE("a string storage hook runs after its last retained value",
          "[feature:scalar-storage][scalar:string][storage:variable]") {
    auto release_count = 0;
    auto hook = details::SharedStorageFinalReleaseHook{count_final_release, &release_count};

    {
        auto value = ScalarValue<string>{"shared string"};
        auto *storage = details::StringStorage::from(details::scalar_data(value.view()));
        REQUIRE(storage != nullptr);
        CHECK(storage->lifetime().install_final_release_hook(&hook) == &hook);
        CHECK(storage->lifetime().install_final_release_hook(&hook) == &hook);

        {
            auto copy = ScalarValue<string>{value.view()};
            CHECK(details::StringStorage::from(details::scalar_data(copy.view())) == storage);
        }
        CHECK(release_count == 0);
    }

    CHECK(release_count == 1);
}

TEST_CASE("shared storage rejects retention after final release and preserves its first hook",
          "[feature:scalar-storage][storage:shared]") {
    auto release_count = 0;
    auto other_release_count = 0;
    auto hook = details::SharedStorageFinalReleaseHook{count_final_release, &release_count};
    auto other_hook = details::SharedStorageFinalReleaseHook{count_final_release, &other_release_count};
    auto lifetime = details::SharedStorageLifetime{};

    CHECK(lifetime.install_final_release_hook(&hook) == &hook);
    CHECK(lifetime.install_final_release_hook(&other_hook) == &hook);
    CHECK(lifetime.try_retain());
    CHECK_FALSE(lifetime.release(&lifetime));
    CHECK(lifetime.release(&lifetime));
    CHECK_FALSE(lifetime.try_retain());
    CHECK(release_count == 1);
    CHECK(other_release_count == 0);
}

TEST_CASE("a string builder grows and appends a view of its own value", "[coverage-exempt]") {
    auto memory = std::pmr::unsynchronized_pool_resource{};
    auto allocator = hg::allocator{memory};
    {
        auto builder = StringBuilder{allocator, 4};
        builder.append("abc");
        builder.append(builder.view());
        builder.append("defghijklmnopqrstuvwxyz");

        auto value = std::move(builder).finish();
        CHECK(value.view().value() == "abcabcdefghijklmnopqrstuvwxyz");
    }
}

TEST_CASE("a string builder rejects values larger than 4 GiB", "[coverage-exempt]") {
    if constexpr (sizeof(std::size_t) > sizeof(std::uint32_t)) {
        auto builder = StringBuilder{};
        const auto too_large = static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max()) + 1;
        CHECK_THROWS_AS(builder.reserve(too_large), std::length_error);
    }
}
