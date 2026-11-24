#pragma once

#include <hg/allocator.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/mutable_collection.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/hash_dictionary.hpp>
#include <hg/util/symbol.hpp>

#include <concepts>
#include <cstddef>
#include <functional>
#include <memory_resource>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string_view>
#include <typeinfo>
#include <utility>

namespace hg {

class GlobalState {
    struct SymbolHash {
        using is_transparent = void;

        std::size_t operator()(util::symbol value) const noexcept {
            return std::hash<std::string_view>{}(value.text());
        }

        std::size_t operator()(std::string_view value) const noexcept { return std::hash<std::string_view>{}(value); }
    };

    struct SymbolEqual {
        using is_transparent = void;

        bool operator()(util::symbol left, util::symbol right) const noexcept { return left == right; }

        bool operator()(util::symbol left, std::string_view right) const noexcept { return left.text() == right; }

        bool operator()(std::string_view left, util::symbol right) const noexcept { return left == right.text(); }
    };

    using Values = util::hash_dictionary<util::symbol, ScalarValue<>, SymbolHash, SymbolEqual>;

  public:
    class ReadAccess {
      public:
        ReadAccess(const ReadAccess &) = delete;
        ReadAccess &operator=(const ReadAccess &) = delete;

        bool contains(util::symbol key) const noexcept { return state_->contains(key); }
        bool contains(std::string_view key) const noexcept { return state_->contains(key); }

        Scalar<> at(util::symbol key) const & { return state_->at(key); }
        Scalar<> at(std::string_view key) const & { return state_->at(key); }
        Scalar<> at(util::symbol) const && = delete;
        Scalar<> at(std::string_view) const && = delete;

      private:
        friend GlobalState;

        explicit ReadAccess(const GlobalState &state) : state_{&state}, lock_{state.mutex_} {}

        const GlobalState *state_;
        std::shared_lock<std::shared_mutex> lock_;
    };

    class WriteAccess {
      public:
        WriteAccess(const WriteAccess &) = delete;
        WriteAccess &operator=(const WriteAccess &) = delete;

        bool contains(util::symbol key) const noexcept { return state_->contains(key); }
        bool contains(std::string_view key) const noexcept { return state_->contains(key); }

        Scalar<> at(util::symbol key) const & { return state_->at(key); }
        Scalar<> at(std::string_view key) const & { return state_->at(key); }
        Scalar<> at(util::symbol) const && = delete;
        Scalar<> at(std::string_view) const && = delete;

        template <typename T>
            requires details::mutable_scalar<T>
        auto mutable_at(util::symbol key) const & {
            return state_->template mutable_at<T>(key);
        }

        template <typename T>
            requires details::mutable_scalar<T>
        auto mutable_at(std::string_view key) const & {
            return state_->template mutable_at<T>(key);
        }

        template <typename T>
            requires details::mutable_scalar<T>
        auto mutable_at(util::symbol) const && = delete;

        template <typename T>
            requires details::mutable_scalar<T>
        auto mutable_at(std::string_view) const && = delete;

        template <details::ScalarHandle Value> void set(util::symbol key, const Value &value) {
            state_->set(key, value);
        }

        bool erase(util::symbol key) { return state_->erase(key); }
        bool erase(std::string_view key) { return state_->erase(key); }

      private:
        friend GlobalState;

        explicit WriteAccess(GlobalState &state)
            : state_{&state}, lock_{state.mutex_},
              allocation_context_{state.allocator_, *state.scalar_allocation_pool_, &state, 0} {}

        GlobalState *state_;
        std::unique_lock<std::shared_mutex> lock_;
        details::ScalarAllocationContext allocation_context_;
    };

    GlobalState();
    explicit GlobalState(allocator upstream);

    GlobalState(const GlobalState &) = delete;
    GlobalState &operator=(const GlobalState &) = delete;
    GlobalState(GlobalState &&) = delete;
    GlobalState &operator=(GlobalState &&) = delete;

    ~GlobalState();

    details::ScalarAllocationPool &scalar_allocation_pool() noexcept { return *scalar_allocation_pool_; }

    template <typename Function>
        requires std::invocable<Function, const ReadAccess &> &&
                 std::same_as<std::invoke_result_t<Function, const ReadAccess &>, void>
    void read(Function &&function) const {
        const auto access = ReadAccess{*this};
        std::invoke(std::forward<Function>(function), access);
    }

    template <typename Function>
        requires std::invocable<Function, WriteAccess &> &&
                 std::same_as<std::invoke_result_t<Function, WriteAccess &>, void>
    void write(Function &&function) {
        auto access = WriteAccess{*this};
        std::invoke(std::forward<Function>(function), access);
    }

  private:
    bool contains(util::symbol key) const noexcept { return values_.contains(key); }
    bool contains(std::string_view key) const noexcept { return values_.contains(key); }

    const ScalarValue<> *find(util::symbol key) const noexcept { return values_.find(key); }

    const ScalarValue<> *find(std::string_view key) const noexcept { return values_.find(key); }

    ScalarValue<> *find(util::symbol key) noexcept { return values_.find(key); }

    ScalarValue<> *find(std::string_view key) noexcept { return values_.find(key); }

    Scalar<> at(util::symbol key) const {
        const auto *value = find(key);
        if (value == nullptr) {
            throw std::out_of_range{"global state key was not found"};
        }

        return value->view();
    }

    Scalar<> at(std::string_view key) const {
        const auto *value = find(key);
        if (value == nullptr) {
            throw std::out_of_range{"global state key was not found"};
        }

        return value->view();
    }

    template <details::ScalarHandle Value> void set(util::symbol key, const Value &value) {
        const auto &source = details::scalar_data(value);
        const auto &owning_runtime = source.runtime_type().runtime_type_for_copy(source);
        const auto &runtime_type = owning_runtime.runtime_type_for_mutation();
        if (&runtime_type == &owning_runtime) {
            values_.insert_or_assign(key, ScalarValue<>{value, allocator_}, allocator_.memory_resource());
            return;
        }

        struct Context {
            const ScalarData *source;
        } context{std::addressof(source)};
        const auto construction = ScalarConstruction{
            &context, [](void *context, const ScalarRuntimeType &destination_type, void *destination, allocator &memory) {
                const auto &source = *static_cast<const Context *>(context)->source;
                destination_type.construct_from_input(destination, source, memory);
            }};
        auto copy = ScalarValue<>::from_construction(runtime_type, construction, allocator_);
        values_.insert_or_assign(key, std::move(copy), allocator_.memory_resource());
    }

    template <typename T, typename Key>
        requires details::mutable_scalar<T>
    auto mutable_at(Key key) {
        auto *value = find(key);
        if (value == nullptr) {
            throw std::out_of_range{"global state key was not found"};
        }
        if (&value->type() != &cpp_scalar_type<T>()) {
            throw std::bad_cast{};
        }

        auto view = value->view();
        using Stored = typename details::scalar_mutable_traits<T>::storage_type;
        auto &storage = *static_cast<Stored *>(const_cast<void *>(view.data()));
        return details::mutable_scalar_view<T>(view.runtime_type(), storage);
    }

    bool erase(util::symbol key) { return values_.erase(key, allocator_.memory_resource()); }
    bool erase(std::string_view key) { return values_.erase(key, allocator_.memory_resource()); }

    std::pmr::unsynchronized_pool_resource memory_;
    allocator allocator_;
    Values values_;
    mutable std::shared_mutex mutex_;
    details::ScalarAllocationPool *scalar_allocation_pool_;
};

} // namespace hg
