#pragma once

#include <hg/browser/browser_types.hpp>
#include <hg/browser/browser_values.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/time_series/queue_operations.hpp>
#include <hg/time_series/tick_operations.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/util/static_storage.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>

namespace browser_test {

using namespace hg;

class BrowserProviderTimeSeriesType final : public TimeSeriesType {
  public:
    BrowserProviderTimeSeriesType() : TimeSeriesType{TimeSeriesGuarantee::ordinary} {}

    bool is_resolved() const noexcept override { return true; }
    const Type &resolve(const TypeMap &) const override { return *this; }
    void append_name(std::string &result) const override { result += "BrowserProviderTimeSeries"; }
};

const TimeSeriesRuntimeType &browser_provider_time_series_runtime_type();

inline const BrowserProviderTimeSeriesType &browser_provider_time_series_type() {
    static auto type = util::static_storage<BrowserProviderTimeSeriesType>{};
    type.get().set_default_runtime_type_factory([](const TimeSeriesType &) -> const TimeSeriesRuntimeType & {
        return browser_provider_time_series_runtime_type();
    });
    return type.get();
}

class BrowserProviderTimeSeriesRuntimeType final : public TimeSeriesRuntimeType {
  public:
    explicit BrowserProviderTimeSeriesRuntimeType(const TimeSeriesType &type)
        : TimeSeriesRuntimeType{type, sizeof(i64), alignof(i64), false, false, true} {}

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<i64 *>(destination));
    }
    void destroy_value(void *value, allocator &) const noexcept override { std::destroy_at(static_cast<i64 *>(value)); }
};

inline const TimeSeriesRuntimeType &browser_provider_time_series_runtime_type() {
    static auto runtime = util::static_storage<BrowserProviderTimeSeriesRuntimeType>{
        browser_provider_time_series_type()};
    register_time_series_runtime_type(runtime.get());
    return runtime.get();
}

inline void register_browser_provider_time_series_operations() {
    static const auto registered = [] {
        const auto &type = browser_provider_time_series_type();
        const auto &runtime_type = browser_provider_time_series_runtime_type();

        auto browser = browser::BrowserTimeSeriesOperations{};
        browser.codec_id = "test.browser-provider-series";
        browser.set_describe([](const TimeSeriesType &, browser::BrowserTypeDescriptor &descriptor,
                                browser::BrowserTypes &) {
            descriptor.category = browser::BrowserTypeCategory::integer64;
        });
        browser.set_construct([](const TimeSeriesType &, const browser::BrowserPreparedValue &value,
                                 browser::BrowserLiteralBuilder &builder, browser::BrowserValues &,
                                 allocator &memory) {
            return builder.scalar(
                ScalarValue<>{ScalarValue<i64>{std::get<std::int64_t>(value.payload), memory}, memory});
        });
        browser.set_read([](NativeTickReadContext &reader, const TimeSeriesRuntimeType &,
                            browser::BrowserValues &values) {
            if (reader.read_integer<std::uint8_t>() != 0xa7) {
                throw std::logic_error{"browser provider tick marker is invalid"};
            }
            const auto scalar = ScalarValue<i64>{reader.read_integer<i64>()};
            return values.retain(Scalar<>::from(scalar));
        });

        auto queue_runtime = TimeSeriesQueueOperations::for_runtime(
            [](const TimeSeriesRuntimeType &, const literal::TimeSeriesLiteral &,
               ScalarBufferProjectionContext &projection) {
                projection.write_bytes(sizeof(i64));
            },
            [](const TimeSeriesRuntimeType &, const literal::TimeSeriesLiteral &literal,
               ScalarBufferWriteContext &writer, allocator &memory) {
                const auto owner = ScalarValue<i64>::from_literal(literal, memory);
                const auto value = owner.view().value();
                writer.write_bytes(std::as_bytes(std::span{&value, std::size_t{1}}));
            },
            [](const TimeSeriesRuntimeType::ConstItem &, EvaluationTime, bool incoming_valid,
               util::buffer_reader &reader) {
                if (incoming_valid) {
                    static_cast<void>(reader.read_raw<i64>());
                }
                return false;
            },
            [](util::buffer_reader &reader, OutputState &output) {
                *static_cast<i64 *>(output.mutable_data()) = reader.read_raw<i64>();
                output.publish();
            });
        auto queue_semantic = TimeSeriesQueueOperations::for_type([](const TimeSeriesType &, util::buffer_reader &reader) {
            static_cast<void>(reader.read_raw<i64>());
        });

        auto tick = TimeSeriesTickOperations::for_type<TS_T>(
            [](const In<TS_T> &input, auto &writer, allocator &) {
                writer.write_integer(std::uint8_t{0xa7});
                writer.write_integer(*static_cast<const i64 *>(input.data()));
            },
            [](auto &reader, const Out<TS_T> &output) {
                if (reader.template read_integer<std::uint8_t>() != 0xa7) {
                    throw std::logic_error{"browser provider tick marker is invalid"};
                }
                *static_cast<i64 *>(output.output_state().mutable_data()) = reader.template read_integer<i64>();
                output.output_state().publish();
            },
            [](const TimeSeriesType &, NativeTickReadContext &reader) {
                if (reader.read_integer<std::uint8_t>() != 0xa7) {
                    throw std::logic_error{"browser provider tick marker is invalid"};
                }
                static_cast<void>(reader.read_integer<i64>());
            });

        auto &browser_dispatch = browser::browser_time_series_dispatch();
        auto &queue_dispatch = TimeSeriesDispatch<TimeSeriesQueueOperations>::instance();
        auto &tick_dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>::instance();
        return browser_dispatch.add(type, std::move(browser)) &&
               queue_dispatch.add(runtime_type, std::move(queue_runtime)) &&
               queue_dispatch.add(type, std::move(queue_semantic)) && tick_dispatch.add(type, std::move(tick));
    }();
    if (!registered) {
        throw std::logic_error{"browser provider time-series operations could not be registered"};
    }
}

} // namespace browser_test
