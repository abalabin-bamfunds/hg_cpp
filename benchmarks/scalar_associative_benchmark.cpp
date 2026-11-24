#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/dict/mutable.hpp>
#include <hg/scalar/dict/type.hpp>
#include <hg/scalar/set/mutable.hpp>
#include <hg/scalar/set/type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory_resource>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using clock_type = std::chrono::steady_clock;
using Set = hg::Set<hg::i64>;
using Dict = hg::Dict<hg::i64, hg::i64>;
volatile std::uint64_t benchmark_result;

#if defined(_MSC_VER)
#define HG_BENCHMARK_NOINLINE __declspec(noinline)
#else
#define HG_BENCHMARK_NOINLINE __attribute__((noinline))
#endif

struct CountingResource : std::pmr::memory_resource {
    std::size_t allocations{};
    std::size_t live_bytes{};
    std::size_t peak_bytes{};

    void *do_allocate(std::size_t size, std::size_t alignment) override {
        auto *result = std::pmr::new_delete_resource()->allocate(size, alignment);
        ++allocations;
        live_bytes += size;
        peak_bytes = std::max(peak_bytes, live_bytes);
        return result;
    }

    void do_deallocate(void *data, std::size_t size, std::size_t alignment) override {
        live_bytes -= size;
        std::pmr::new_delete_resource()->deallocate(data, size, alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }
};

HG_BENCHMARK_NOINLINE bool lookup(Set values, hg::i64 key) { return values.contains(key); }
HG_BENCHMARK_NOINLINE hg::i64 lookup(Dict values, hg::i64 key) { return values.at(key); }

template <typename Collection>
HG_BENCHMARK_NOINLINE std::uint64_t sum_items(Collection values, std::uint64_t salt) {
    auto result = salt;
    for (const auto item : values) {
        if constexpr (std::same_as<Collection, Set>) {
            result += static_cast<std::uint64_t>(item);
        } else {
            result += static_cast<std::uint64_t>(item.key + item.value);
        }
    }
    return result;
}

template <typename Collection>
HG_BENCHMARK_NOINLINE std::size_t hash_items(hg::Scalar<Collection> values) {
    return values.hash();
}

template <typename Function> double median_ns(Function &&function, std::size_t operations) {
    auto samples = std::array<double, 7>{};
    std::invoke(function);
    for (auto &sample : samples) {
        const auto start = clock_type::now();
        std::invoke(function);
        const auto elapsed = std::chrono::duration<double, std::nano>(clock_type::now() - start).count();
        sample = elapsed / static_cast<double>(operations);
    }
    std::ranges::sort(samples);
    return samples[samples.size() / 2];
}

template <typename Collection, typename Items>
auto benchmark_mutation(const Items &items, std::size_t snapshot_count) {
    using Traits = hg::details::scalar_mutable_traits<Collection>;
    auto storage = typename Traits::storage_type{};
    auto values = typename Traits::view_type{storage};
    const auto release = hg::util::scope_exit{[&]() noexcept { values.clear(); }};
    for (const auto &item : items) {
        if constexpr (std::same_as<Collection, Set>) {
            (void)values.insert(item);
        } else {
            values.insert_or_assign(item.first, item.second);
        }
    }
    constexpr auto operations = std::size_t{100'000};
    const auto mutation = median_ns([&] {
        for (auto index = std::size_t{}; index < operations; ++index) {
            const auto key = static_cast<hg::i64>(index % items.size());
            if constexpr (std::same_as<Collection, Set>) {
                if (!values.erase(key) || !values.insert(key)) {
                    throw std::runtime_error{"incorrect set mutation"};
                }
            } else {
                values.insert_or_assign(key, key + 1);
            }
        }
        benchmark_result = values.size();
    }, operations);
    const auto snapshot = median_ns([&] {
        auto sum = std::uint64_t{};
        for (auto index = std::size_t{}; index < snapshot_count; ++index) {
            const auto copy = hg::ScalarValue<Collection>{static_cast<const Collection &>(values)};
            sum += copy.view().size();
        }
        benchmark_result = sum;
    }, snapshot_count);
    return std::pair{mutation, snapshot};
}

template <typename Collection, typename Items>
void benchmark(std::string_view name, const Items &items, bool use_context) {
    auto *pool = use_context ? hg::details::ScalarAllocationPool::create(hg::allocator{}) : nullptr;
    const auto release_pool = hg::util::scope_exit{[&]() noexcept {
        if (pool != nullptr) {
            pool->release();
        }
    }};
    auto context = std::optional<hg::details::ScalarAllocationContext>{};
    auto direct_memory = hg::allocator{};
    if (pool != nullptr) {
        context.emplace(pool->memory(), *pool, nullptr, 0);
    } else {
        context.emplace(direct_memory, nullptr, nullptr, 0);
    }

    const auto value = hg::ScalarValue<Collection>{items};
    const auto view = value.view();
    const auto borrowed = view.value();
    const auto size = static_cast<std::uint64_t>(items.size());
    const auto expected_sum = std::same_as<Collection, Set> ? size * (size - 1) / 2 : size * size;
    if (borrowed.size() != items.size() || sum_items(borrowed, 0) != expected_sum) {
        throw std::runtime_error{"incorrect collection contents"};
    }
    const auto count = std::max(std::size_t{32}, std::size_t{2'000'000} / items.size());
    const auto construction = median_ns([&] {
        auto sum = std::uint64_t{};
        for (auto index = std::size_t{}; index < count; ++index) {
            const auto created = hg::ScalarValue<Collection>{items};
            sum += created.view().size();
        }
        benchmark_result = sum;
    }, count);
    const auto copies = median_ns([&] {
        auto sum = std::uint64_t{};
        for (auto index = std::size_t{}; index < count; ++index) {
            const auto copy = hg::ScalarValue<Collection>{view};
            sum += copy.view().size();
        }
        benchmark_result = sum;
    }, count);
    const auto destruction_count = std::min(count, std::size_t{1'024});
    auto destruction_samples = std::array<double, 7>{};
    for (auto &sample : destruction_samples) {
        auto owners = std::vector<hg::ScalarValue<Collection>>{};
        owners.reserve(destruction_count);
        for (auto index = std::size_t{}; index < destruction_count; ++index) {
            owners.emplace_back(items);
        }
        const auto start = clock_type::now();
        owners.clear();
        sample = std::chrono::duration<double, std::nano>(clock_type::now() - start).count() /
                 static_cast<double>(destruction_count);
    }
    std::ranges::sort(destruction_samples);
    const auto destruction = destruction_samples[destruction_samples.size() / 2];
    constexpr auto lookups = std::size_t{500'000};
    const auto cached_lookup = median_ns([&] {
        auto sum = std::uint64_t{};
        for (auto index = std::size_t{}; index < lookups; ++index) {
            sum += static_cast<std::uint64_t>(lookup(borrowed, static_cast<hg::i64>(index % items.size())));
        }
        benchmark_result = sum;
    }, lookups);
    const auto uncached_lookup = median_ns([&] {
        auto sum = std::uint64_t{};
        for (auto index = std::size_t{}; index < lookups; ++index) {
            sum += static_cast<std::uint64_t>(lookup(view.value(), static_cast<hg::i64>(index % items.size())));
        }
        benchmark_result = sum;
    }, lookups);
    const auto iteration = median_ns([&] {
        auto sum = std::uint64_t{};
        for (auto index = std::size_t{}; index < count; ++index) {
            std::atomic_signal_fence(std::memory_order_seq_cst);
            sum += sum_items(borrowed, index);
        }
        benchmark_result = sum;
    }, count);

    const auto hashing = median_ns([&] {
        auto sum = std::size_t{};
        for (auto index = std::size_t{}; index < count; ++index) {
            std::atomic_signal_fence(std::memory_order_seq_cst);
            sum += hash_items(view);
        }
        benchmark_result = sum;
    }, count);

    const auto [mutation, snapshot] = benchmark_mutation<Collection>(items, count);

    auto resource = CountingResource{};
    auto memory = hg::allocator{resource};
    auto peak = std::size_t{};
    auto allocations = std::size_t{};
    auto copy_allocations = std::size_t{};
    {
        const auto allocated = hg::ScalarValue<Collection>{items, memory};
        peak = resource.peak_bytes;
        allocations = resource.allocations;
        const auto copied = hg::ScalarValue<Collection>{allocated.view(), memory};
        copy_allocations = resource.allocations - allocations;
        if (copied.view().size() != items.size()) {
            throw std::runtime_error{"incorrect copied collection size"};
        }
    }
    if (resource.live_bytes != 0) {
        throw std::runtime_error{"collection allocations outlive their owners"};
    }

    std::cout << name << ' ' << items.size() << ' ' << std::fixed << std::setprecision(1)
              << construction << ' ' << destruction << ' ' << copies << ' ' << cached_lookup << ' '
              << uncached_lookup << ' ' << iteration << ' ' << hashing << ' ' << mutation << ' ' << snapshot << ' '
              << sizeof(Collection) << ' ' << sizeof(hg::details::scalar_stored_t<Collection>) << ' '
              << peak << ' ' << allocations << ' ' << copy_allocations << '\n';
}

} // namespace

int main(int argc, char **argv) {
    const auto use_context = argc == 2 && std::string_view{argv[1]} == "--context";
    if (argc > 2 || (argc == 2 && !use_context)) {
        std::cerr << "usage: scalar_associative_benchmark [--context]\n";
        return 2;
    }
    std::cout << (use_context ? "context pool\n" : "standalone allocator\n");
    std::cout << "type items construct+destroy_ns destroy_ns copy+destroy_ns cached_lookup_ns uncached_lookup_ns "
                 "iteration_ns hash_ns mutation_ns snapshot_ns "
                 "view_bytes stored_bytes construction_peak_bytes construction_allocations copy_allocations\n";
    for (const auto size : {std::size_t{8}, std::size_t{1'024}, std::size_t{65'536}}) {
        auto keys = std::vector<hg::i64>{};
        auto entries = std::vector<std::pair<hg::i64, hg::i64>>{};
        keys.reserve(size);
        entries.reserve(size);
        for (auto index = std::size_t{}; index < size; ++index) {
            keys.push_back(static_cast<hg::i64>(index));
            entries.emplace_back(static_cast<hg::i64>(index), static_cast<hg::i64>(index + 1));
        }
        benchmark<Set>("Set", keys, use_context);
        benchmark<Dict>("Dict", entries, use_context);
    }
}

#undef HG_BENCHMARK_NOINLINE
