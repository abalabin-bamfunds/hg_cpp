#pragma once

#include <hg/allocator.hpp>
#include <hg/queue_mode.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/details/value_storage.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/dispatch.hpp>
#include <hg/time_series/queue_operations.hpp>
#include <hg/time_series/tick_operations.hpp>
#include <hg/time_series/tick_record.hpp>
#include <hg/time_series/time_series_input.hpp>
#include <hg/time_series/time_series_output.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/util/buffer.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace hg {
namespace details {

template <typename T> struct NativeScalarEncoding {
    static constexpr bool builtin = tp::contains<T>(builtin_scalar_declarations);
    static constexpr bool raw = builtin && std::is_trivially_copyable_v<scalar_stored_t<T>> &&
                                !scalar_uses_shared_handle<T>;

    static void write_builtin(ScalarBufferWriteContext &writer, allocator &memory, Scalar<T> value) {
        if constexpr (raw) {
            const auto stored = value.value();
            writer.write_bytes(std::as_bytes(std::span{&stored, std::size_t{1}}));
        } else {
            writer.write(ScalarValue<>{value, memory});
        }
    }

    static void write_value(ScalarBufferWriteContext &writer, allocator &memory,
                            typename scalar_storage_traits<T>::value_type value) {
        if constexpr (raw) {
            writer.write_bytes(std::as_bytes(std::span{&value, std::size_t{1}}));
        } else {
            auto owned = ScalarValue<T>{std::forward<decltype(value)>(value), memory};
            writer.write(ScalarValue<>{std::move(owned)});
        }
    }
};

} // namespace details

class NativeTickWriteContext {
  public:
    NativeTickWriteContext(ScalarBufferWriteContext &writer, allocator &memory) noexcept
        : writer_{&writer}, memory_{&memory} {}

    void write_bytes(std::span<const std::byte> bytes) { writer_->write_bytes(bytes); }

    template <std::integral T>
        requires(!std::same_as<T, bool>)
    void write_integer(T value) {
        writer_->write_bytes(std::as_bytes(std::span{&value, std::size_t{1}}));
    }

    template <typename T> void write_scalar(typename scalar_storage_traits<T>::value_type value) {
        if constexpr (details::NativeScalarEncoding<T>::builtin) {
            details::NativeScalarEncoding<T>::write_value(*writer_, *memory_, std::forward<decltype(value)>(value));
        } else {
            const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
            const auto &runtime_type = cpp_scalar_runtime_type<T>();
            const auto *operations = dispatch.find_exact(runtime_type);
            if (operations == nullptr || !operations->has_write()) {
                operations = dispatch.find_exact(cpp_scalar_type<T>());
            }
            if (operations != nullptr && operations->has_write()) {
                auto owned = ScalarValue<T>{std::forward<decltype(value)>(value), *memory_};
                operations->write(Scalar<>::from(owned), *writer_, *memory_);
                return;
            }
            using Source = typename scalar_storage_traits<T>::value_type;
            using StoredSource = std::remove_reference_t<Source>;
            using Stored = typename scalar_storage_traits<T>::stored_type;
            auto owner = ScalarValue<>::from_construction(
                cpp_scalar_runtime_type<T>(),
                ScalarConstruction{const_cast<void *>(static_cast<const void *>(std::addressof(value))),
                                   [](void *context, const ScalarRuntimeType &, void *destination, allocator &memory) {
                    auto &source = *static_cast<StoredSource *>(context);
                    scalar_storage_traits<T>::construct(static_cast<Stored *>(destination), std::move(source),
                                                        memory);
                }},
                *memory_);
            writer_->write(std::move(owner));
        }
    }

    template <typename T> void write_scalar(Scalar<T> value) {
        if constexpr (details::NativeScalarEncoding<T>::builtin) {
            details::NativeScalarEncoding<T>::write_builtin(*writer_, *memory_, value);
        } else {
            const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
            const auto *operations = dispatch.find_exact(value.runtime_type());
            if (operations == nullptr || !operations->has_write()) {
                operations = dispatch.find_exact(value.type());
            }
            if (operations != nullptr && operations->has_write()) {
                operations->write(Scalar<>::from(value), *writer_, *memory_);
                return;
            }
            writer_->write(ScalarValue<>{value, *memory_});
        }
    }

    void write_scalar(Scalar<> value, const ScalarType &type) {
        if (const auto *builtin = type_cast<BuiltinScalarType>(&type)) {
            builtin->visit_builtin_type([&]<typename T>() { write_scalar<T>(scalar_cast<T>(value)); });
            return;
        }

        const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
        const auto *operations = dispatch.find_exact(value.runtime_type());
        if (operations == nullptr || !operations->has_write()) {
            operations = dispatch.find_exact(type);
        }
        if (operations != nullptr && operations->has_write()) {
            operations->write(value, *writer_, *memory_);
            return;
        }
        writer_->write(ScalarValue<>{value, *memory_});
    }

  private:
    ScalarBufferWriteContext *writer_;
    allocator *memory_;
};

class NativeTickReadContext {
  public:
    NativeTickReadContext(util::buffer_reader &reader, bool consume) noexcept : reader_{&reader}, consume_{consume} {}

    bool consuming() const noexcept { return consume_; }

    void read_bytes(std::span<std::byte> bytes) { reader_->read_bytes(bytes); }

    template <std::integral T>
        requires(!std::same_as<T, bool>)
    T read_integer() {
        return reader_->template read_raw<T>();
    }

    template <typename T>
        requires(!std::is_reference_v<typename scalar_storage_traits<T>::value_type> &&
                 !details::scalar_uses_shared_handle<T> && !details::scalar_storage_has_borrow_value<T> &&
                 std::copy_constructible<std::remove_cvref_t<typename scalar_storage_traits<T>::value_type>>)
    std::remove_cvref_t<typename scalar_storage_traits<T>::value_type> read_scalar() {
        using Value = std::remove_cvref_t<typename scalar_storage_traits<T>::value_type>;
        auto result = std::optional<Value>{};
        visit_scalar<T>([&](Scalar<T> value, auto *) { result.emplace(value.value()); });
        return std::move(*result);
    }

    template <typename T> void discard_scalar() {
        if constexpr (details::NativeScalarEncoding<T>::raw) {
            reader_->consume(sizeof(details::scalar_stored_t<T>));
            return;
        }

        if constexpr (!details::NativeScalarEncoding<T>::builtin) {
            const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
            const auto *operations = dispatch.find_exact(cpp_scalar_runtime_type<T>());
            if (operations == nullptr || !operations->has_discard()) {
                operations = dispatch.find_exact(cpp_scalar_type<T>());
            }
            if (operations != nullptr && operations->has_discard()) {
                operations->discard(*reader_);
                return;
            }
        }
        reader_->skip<ScalarValue<>>();
    }

    template <typename T, typename Function> void visit_scalar(Function &&function) {
        if constexpr (details::NativeScalarEncoding<T>::raw) {
            using Stored = details::scalar_stored_t<T>;
            auto stored = reader_->template read_raw<Stored>();
            const auto scalar = Scalar<T>::from(stored);
            std::invoke(function, scalar, static_cast<ScalarValue<T> *>(nullptr));
            return;
        }

        if constexpr (!details::NativeScalarEncoding<T>::builtin) {
            const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
            const auto &runtime_type = cpp_scalar_runtime_type<T>();
            const auto *operations = dispatch.find_exact(runtime_type);
            if (operations == nullptr || !operations->has_read()) {
                operations = dispatch.find_exact(cpp_scalar_type<T>());
            }
            if (operations != nullptr && operations->has_read()) {
                visit_registered_scalar<T>(*operations, std::forward<Function>(function));
                return;
            }
        }

        if (consume_) {
            auto owned = reader_->template read<ScalarValue<>>();
            const auto scalar = scalar_cast<T>(owned.view());
            std::invoke(function, scalar, std::addressof(owned));
            return;
        }

        [[maybe_unused]] auto value_reader = reader_->fork();
        const auto &owned = reader_->template peek<ScalarValue<>>();
        reader_->template consume<ScalarValue<>>();
        const auto scalar = scalar_cast<T>(owned.view());
        std::invoke(function, scalar, static_cast<ScalarValue<> *>(nullptr));
    }

  private:
    template <typename T, typename Function>
    void visit_registered_scalar(const ScalarBufferOperations &operations, Function &&function) {
        using FunctionType = std::remove_reference_t<Function>;
        if (!consume_) {
            auto state = std::addressof(function);
            auto consume = details::ScalarBufferValueConsumer{
                state,
                [](void *context, Scalar<> value) {
                    auto &callback = *static_cast<FunctionType *>(context);
                    std::invoke(callback, scalar_cast<T>(value), static_cast<ScalarValue<T> *>(nullptr));
                }};
            operations.read(*reader_, consume);
            return;
        }

        auto decoded_reader = reader_->fork();
        auto scalar_start_reader = reader_->fork();
        auto callback_called = false;
        struct State {
            FunctionType *function;
            util::buffer_reader *decoded_reader;
            util::buffer_reader *original_reader;
            bool *callback_called;

            static void consume(void *context, Scalar<> value) {
                auto &state = *static_cast<State *>(context);
                *state.callback_called = true;
                state.original_reader->resume_from(*state.decoded_reader);
                std::invoke(*state.function, scalar_cast<T>(value), static_cast<ScalarValue<T> *>(nullptr));
            }
        };
        auto state = State{std::addressof(function), std::addressof(decoded_reader), reader_,
                           std::addressof(callback_called)};
        auto consume = details::ScalarBufferValueConsumer{std::addressof(state), &State::consume};
        auto read_failure = std::exception_ptr{};
        try {
            operations.read(decoded_reader, consume);
        } catch (...) {
            read_failure = std::current_exception();
        }

        try {
            operations.discard(scalar_start_reader);
        } catch (...) {
            std::terminate();
        }
        if (!callback_called) {
            reader_->resume_from(scalar_start_reader);
        }
        if (read_failure) {
            std::rethrow_exception(read_failure);
        }
        if (!callback_called) {
            throw std::invalid_argument{"native scalar read handler did not supply a value"};
        }
    }

    util::buffer_reader *reader_;
    bool consume_;
};


namespace details {

class TimeSeriesTickScalarRead {
  public:
    template <typename Function>
    static bool visit(util::buffer_reader &reader, const ScalarType &type, Function &&function, bool consume = false,
                      std::exception_ptr *failure = nullptr) {
        if (const auto *builtin = type_cast<BuiltinScalarType>(&type)) {
            builtin->visit_builtin_type([&]<typename Builtin>() {
                using Stored = details::scalar_stored_t<Builtin>;
                if constexpr (details::NativeScalarEncoding<Builtin>::raw) {
                    const auto stored = reader.template read_raw<Stored>();
                    const auto value = Scalar<Builtin>::from(stored);
                    invoke(function, Scalar<>::from(value));
                } else if (consume) {
                    auto value = reader.template read<ScalarValue<>>();
                    invoke(function, value.view(), std::addressof(value));
                } else {
                    const auto &value = reader.template peek<ScalarValue<>>();
                    [[maybe_unused]] const auto value_reader = reader.fork();
                    reader.template consume<ScalarValue<>>();
                    invoke(function, value.view());
                }
            });
            return true;
        }

        const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
        const auto *operations = dispatch.find_exact(type);
        if (operations != nullptr && operations->has_read()) {
            using FunctionType = std::remove_reference_t<Function>;
            if (!consume) {
                const auto consumer = details::ScalarBufferValueConsumer{
                    const_cast<void *>(static_cast<const void *>(std::addressof(function))),
                    [](void *context, Scalar<> value) { invoke(*static_cast<FunctionType *>(context), value); }};
                operations->read(reader, consumer);
                return true;
            }

            auto decoded_reader = reader.fork();
            auto scalar_start_reader = reader.fork();
            auto callback_called = false;
            struct State {
                FunctionType *function;
                util::buffer_reader *reader;
                util::buffer_reader *original;
                bool &callback_called;
            };
            const auto state = State{std::addressof(function), std::addressof(decoded_reader),
                                     std::addressof(reader), callback_called};
            const auto consumer = details::ScalarBufferValueConsumer{
                const_cast<State *>(std::addressof(state)),
                [](void *context, Scalar<> value) {
                    auto &state = *static_cast<State *>(context);
                    state.callback_called = true;
                    state.original->resume_from(*state.reader);
                    invoke(*state.function, value);
                }};
            auto read_failure = std::exception_ptr{};
            try {
                operations->read(decoded_reader, consumer);
            } catch (...) {
                read_failure = std::current_exception();
            }

            try {
                operations->discard(scalar_start_reader);
            } catch (...) {
                std::terminate();
            }
            if (!callback_called) {
                reader.resume_from(scalar_start_reader);
            }
            if (read_failure) {
                if (failure != nullptr) {
                    if (!*failure) {
                        *failure = read_failure;
                    }
                    return callback_called;
                }
                std::rethrow_exception(read_failure);
            }
            return callback_called;
        }

        if (consume) {
            auto value = reader.template read<ScalarValue<>>();
            invoke(function, value.view(), std::addressof(value));
            return true;
        }
        const auto &value = reader.template peek<ScalarValue<>>();
        [[maybe_unused]] const auto value_reader = reader.fork();
        reader.template consume<ScalarValue<>>();
        invoke(function, value.view());
        return true;
    }

  private:
    template <typename Function>
    static void invoke(Function &function, Scalar<> value, ScalarValue<> *owned_value = nullptr) {
        if constexpr (std::invocable<Function &, Scalar<>, ScalarValue<> *>) {
            std::invoke(function, value, owned_value);
        } else {
            std::invoke(function, value);
        }
    }
};

class TimeSeriesTickDiscard {
  public:
    TimeSeriesTickDiscard(util::buffer_reader &reader,
                          const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch,
                          QueueMode mode = QueueMode::standard,
                          const TimeSeriesDispatch<TimeSeriesQueueOperations> *queue_dispatch = nullptr);
    void apply(const TimeSeriesType &type);
    void discard_child(const TimeSeriesType &type, TickHeader header);
    void discard_scalar(const ScalarType &type);

  private:
    void apply_payload(const TimeSeriesType &type);

    util::buffer_reader *reader_;
    const TimeSeriesDispatch<TimeSeriesTickOperations> *dispatch_;
    QueueMode mode_;
    const TimeSeriesDispatch<TimeSeriesQueueOperations> *queue_dispatch_;
};

struct NativeTickEncoding {
    static void write_integer(ScalarBufferWriteContext &writer, std::uint32_t value) {
        writer.write_bytes(std::as_bytes(std::span{&value, std::size_t{1}}));
    }

    static item_id_t read_integer(util::buffer_reader &reader) { return reader.read_raw<item_id_t>(); }

    template <typename T>
        requires(!std::same_as<T, SCALAR>)
    static void write_scalar(ScalarBufferWriteContext &writer, allocator &memory, const Scalar<T> &value) {
        if constexpr (NativeScalarEncoding<T>::builtin) {
            NativeScalarEncoding<T>::write_builtin(writer, memory, value);
        } else {
            auto context = NativeTickWriteContext{writer, memory};
            context.write_scalar<T>(value);
        }
    }

    static void write_scalar(ScalarBufferWriteContext &writer, allocator &memory, const Scalar<SCALAR> &value) {
        const auto &type = value.type();
        if (const auto *builtin = type_cast<BuiltinScalarType>(&type)) {
            builtin->visit_builtin_type([&]<typename T>() {
                write_scalar<T>(writer, memory, scalar_cast<T>(value));
            });
            return;
        }

        auto context = NativeTickWriteContext{writer, memory};
        context.write_scalar(Scalar<>::from(value), type);
    }

    template <typename Input>
    static void write_time_series(const Input &input, ScalarBufferWriteContext &writer, allocator &memory,
                                  const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch) {
        const auto &runtime_type = input.runtime_type();
        const auto *type_operations = dispatch.find_exact(runtime_type.type());
        if (type_operations == nullptr || !type_operations->has_discard()) {
            throw std::invalid_argument{"no tick discard operation is registered for this time series type"};
        }

        auto context = NativeTickWriteContext{writer, memory};
        if (const auto *runtime_operations = dispatch.find_exact(runtime_type);
            runtime_operations != nullptr && runtime_operations->has_write()) {
            runtime_operations->write(input, context, memory);
            return;
        }
        if (type_operations->has_write()) {
            type_operations->write(input, context, memory);
            return;
        }
        throw std::invalid_argument{"no tick write operation is registered for this time series type"};
    }

    static bool visit_scalar(util::buffer_reader &reader, allocator *, const ScalarType &type, auto &&function,
                             bool consume, std::exception_ptr *failure) {
        return TimeSeriesTickScalarRead::visit(reader, type, std::forward<decltype(function)>(function), consume,
                                               failure);
    }

    static void discard_child(util::buffer_reader &reader,
                              const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch, QueueMode mode,
                              const TimeSeriesDispatch<TimeSeriesQueueOperations> *queue_dispatch,
                              const TimeSeriesType &type, TickHeader header) {
        TimeSeriesTickDiscard{reader, dispatch, mode, queue_dispatch}.discard_child(type, header);
    }

    static void discard_scalar(util::buffer_reader &reader,
                               const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch, QueueMode mode,
                               const TimeSeriesDispatch<TimeSeriesQueueOperations> *queue_dispatch,
                               const ScalarType &type) {
        TimeSeriesTickDiscard{reader, dispatch, mode, queue_dispatch}.discard_scalar(type);
    }

    static bool replay_time_series(util::buffer_reader &reader, allocator *,
                                   const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch,
                                   const TimeSeriesRuntimeType &runtime_type, OutputState &state) {
        const auto *operations = dispatch.find_exact(runtime_type);
        if (operations != nullptr && operations->has_replay()) {
            auto context = NativeTickReadContext{reader, false};
            operations->replay(context, state);
            return true;
        }
        const auto *type_operations = dispatch.find_exact(runtime_type.type());
        if (type_operations != nullptr && type_operations->has_replay()) {
            auto context = NativeTickReadContext{reader, false};
            type_operations->replay(context, state);
            return true;
        }
        return false;
    }

    static void rollback(util::buffer_writer &writer, const TimeSeriesType &type,
                         const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch) {
        writer.rollback([&](util::buffer_reader &reader) {
            if (reader.readable().empty()) {
                return;
            }
            try {
                TimeSeriesTickDiscard{reader, dispatch}.apply(type);
            } catch (const std::out_of_range &) {
                // Completed typed values are released by the discard walk before a partial raw field.
            }
        });
    }
};

} // namespace details
} // namespace hg
