#include <hg/scalar/list/type.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string_view>
#include <vector>

namespace {

using clock_type = std::chrono::steady_clock;
using List = hg::List<hg::i64>;
constexpr auto SampleCount = std::size_t{7};
volatile std::uint64_t benchmark_result;

#if defined(_MSC_VER)
#define HG_BENCHMARK_NOINLINE __declspec(noinline)
#else
#define HG_BENCHMARK_NOINLINE __attribute__((noinline))
#endif

void consume(std::uint64_t value) noexcept { benchmark_result = value; }

HG_BENCHMARK_NOINLINE hg::i64 read_item(List value, std::size_t index) noexcept { return value[index]; }

HG_BENCHMARK_NOINLINE std::uint64_t sum_items(List value, std::uint64_t salt) noexcept {
    auto sum = std::uint64_t{};
    for (const auto item : value) {
        sum += static_cast<std::uint64_t>(item);
    }
    return sum + salt;
}

template <typename Function> double median_nanoseconds_per_operation(Function &&function, std::size_t operations) {
    auto samples = std::array<double, SampleCount>{};
    std::invoke(function);

    for (auto &sample : samples) {
        const auto start = clock_type::now();
        std::invoke(function);
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(clock_type::now() - start).count();
        sample = static_cast<double>(elapsed) / static_cast<double>(operations);
    }

    std::ranges::sort(samples);
    return samples[SampleCount / 2];
}

void benchmark(std::size_t size, bool use_context) {
    auto *allocation_pool = use_context ? hg::details::ScalarAllocationPool::create(hg::allocator{}) : nullptr;
    const auto release_allocation_pool = hg::util::scope_exit{[&]() noexcept {
        if (allocation_pool != nullptr) {
            allocation_pool->release();
        }
    }};
    auto allocation_context = std::optional<hg::details::ScalarAllocationContext>{};
    if (allocation_pool != nullptr) {
        allocation_context.emplace(allocation_pool->memory(), *allocation_pool, nullptr, 0);
    }

    auto items = std::vector<hg::i64>(size);
    for (auto index = std::size_t{}; index < size; ++index) {
        items[index] = static_cast<hg::i64>(index);
    }

    const auto value = hg::ScalarValue<List>{items};
    const auto view = value.view();
    const auto construction_count = std::max(std::size_t{10}, std::size_t{1'000'000} / size);
    const auto construction_ns = median_nanoseconds_per_operation(
        [&] {
            auto sum = std::uint64_t{};
            for (auto index = std::size_t{}; index < construction_count; ++index) {
                const auto constructed = hg::ScalarValue<List>{items};
                sum += constructed.view().size();
            }
            consume(sum);
        },
        construction_count);

    const auto copy_count = std::max(std::size_t{100}, std::size_t{20'000'000} / size);
    const auto copies_ns = median_nanoseconds_per_operation(
        [&] {
            auto sum = std::uint64_t{};
            for (auto index = std::size_t{}; index < copy_count; ++index) {
                const auto copy = hg::ScalarValue<List>{view};
                sum += copy.view().size();
            }
            consume(sum);
        },
        copy_count);

    const auto passes = std::max(std::size_t{3}, std::size_t{30'000'000} / size);
    const auto iteration_ns = median_nanoseconds_per_operation(
        [&] {
            auto sum = std::uint64_t{};
            for (auto pass = std::size_t{}; pass < passes; ++pass) {
                for (const auto item : view.value()) {
                    sum += static_cast<std::uint64_t>(item);
                }
            }
            consume(sum);
        },
        passes);

    const auto indexed_read_ns = median_nanoseconds_per_operation(
        [&] {
            auto sum = std::uint64_t{};
            for (auto index = std::size_t{}; index < copy_count; ++index) {
                sum += static_cast<std::uint64_t>(read_item(view.value(), index % size));
            }
            consume(sum);
        },
        copy_count);

    const auto list = view.value();
    const auto cached_indexed_read_ns = median_nanoseconds_per_operation(
        [&] {
            auto sum = std::uint64_t{};
            for (auto index = std::size_t{}; index < copy_count; ++index) {
                sum += static_cast<std::uint64_t>(read_item(list, index % size));
            }
            consume(sum);
        },
        copy_count);

    const auto noinline_sum_ns = median_nanoseconds_per_operation(
        [&] {
            auto sum = std::uint64_t{};
            for (auto pass = std::size_t{}; pass < passes; ++pass) {
                std::atomic_signal_fence(std::memory_order_seq_cst);
                sum += sum_items(list, static_cast<std::uint64_t>(pass));
            }
            consume(sum);
        },
        passes);

    std::cout << std::setw(8) << size << "  " << std::setw(17) << std::fixed << std::setprecision(1)
              << construction_ns << "  " << std::setw(12) << copies_ns
              << "  " << std::setw(15) << iteration_ns << "  " << std::setw(16) << indexed_read_ns << "  "
              << std::setw(16) << cached_indexed_read_ns << "  " << std::setw(14) << noinline_sum_ns << "  "
              << std::setw(12) << copy_count << "  " << std::setw(8) << sizeof(List) << '\n';
}

} // namespace

int main(int argc, char **argv) {
    const auto use_context = argc == 2 && std::string_view{argv[1]} == "--context";
    if (argc > 2 || (argc == 2 && !use_context)) {
        std::cerr << "usage: scalar_list_benchmark [--context]\n";
        return 2;
    }

    std::cout << (use_context ? "context pool\n" : "standalone allocator\n");
    std::cout << "items  construction ns/list  owning-copy ns/copy  iteration ns/pass  uncached-index ns/call  cached-index ns/call  "
                 "noinline-sum ns/pass  copies/sample  List bytes\n";
    benchmark(8, use_context);
    benchmark(1'024, use_context);
    benchmark(65'536, use_context);
}

#undef HG_BENCHMARK_NOINLINE
