#include <hg/browser/cycle_outputs.hpp>

#include "browser_handles.hpp"
#include "cycle_outputs_lifetime.hpp"

#include <hg/time_series/tick_serializer.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/time_series/tss/tss_runtime_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/buffer.hpp>
#include <hg/util/scope_exit.hpp>

#include <concepts>
#include <exception>
#include <stdexcept>
#include <utility>

namespace hg::browser {

namespace {

using TickHeader = hg::details::TickHeader;
using TickOperation = hg::details::TickOperation;

BrowserPreparedValue read_scalar(util::buffer_reader &reader, const ScalarType &type,
                                 BrowserTypes &types, BrowserValues &values, std::shared_ptr<const void> borrow_owner,
                                 std::vector<BrowserValueHandle> &handles) {
    auto result = std::optional<BrowserPreparedValue>{};
    const auto *builtin = type_cast<BuiltinScalarType>(&type);
    const auto *semantic_buffer = ScalarDispatch<ScalarBufferOperations>::instance().find(
        type, [](const auto &candidate) { return candidate.has_read(); });
    const auto provider_read = builtin == nullptr && semantic_buffer != nullptr && semantic_buffer->has_read();
    const auto decoded = hg::details::TimeSeriesTickScalarRead::visit(
        reader, type,
        [&](Scalar<> scalar, ScalarValue<> *owned) {
            if (owned != nullptr) scalar = Scalar<>::from(*owned);
            result = types.view_scalar(scalar, values, handles, provider_read ? nullptr : borrow_owner);
        },
        false);
    if (!decoded || !result) {
        throw std::logic_error{"browser frame scalar payload could not be decoded"};
    }
    return std::move(*result);
}

BrowserPreparedValue read_series_payload(util::buffer_reader &reader, const TimeSeriesRuntimeType &runtime_type,
                                         BrowserTypes &types, BrowserValues &values,
                                         std::shared_ptr<const void> borrow_owner,
                                         std::vector<BrowserValueHandle> &handles) {
    const auto descriptor_id = types.describe(runtime_type.type()).id;
    return runtime_type.type().visit(
        [&](const TimeSeriesValueType *value_type) -> BrowserPreparedValue {
            return read_scalar(reader, value_type->value_type(), types, values, borrow_owner, handles);
        },
        [&]<typename Collection>(const Collection *collection) -> BrowserPreparedValue
            requires(std::same_as<Collection, TimeSeriesListType> ||
                     std::same_as<Collection, TimeSeriesBundleType>) {
            constexpr auto is_list = std::same_as<Collection, TimeSeriesListType>;
            auto result = BrowserPreparedValue{};
            result.category = is_list ? BrowserPreparedValue::Category::time_series_list
                                      : BrowserPreparedValue::Category::time_series_bundle;
            result.descriptor_id = descriptor_id;
            auto &entries = result.payload.emplace<BrowserPreparedValueEntries>();
            const auto item_count = collection->item_count();
            for (;;) {
                const auto header = TickHeader::read(reader);
                if (header.operation == TickOperation::end) break;
                if (header.operation != TickOperation::tick) {
                    throw std::logic_error{"browser frame has an invalid list or bundle entry"};
                }
                const auto index = reader.read_raw<item_id_t>();
                if (index >= item_count) {
                    throw std::logic_error{"browser frame has an invalid item index"};
                }
                const auto &child_type = runtime_type.item_runtime_type(index);
                auto child = header.valid
                                 ? read_series_payload(reader, child_type, types, values, borrow_owner, handles)
                                 : BrowserPreparedValue{.category = BrowserPreparedValue::Category::null_value,
                                                        .descriptor_id = types.describe(child_type.type()).id};
                entries.push_back({BrowserPreparedValueEntry::Operation::tick, index, {}, std::move(child)});
            }
            return result;
        },
        [&](const TimeSeriesSetType *) -> BrowserPreparedValue {
            const auto &set_runtime = static_cast<const details::TimeSeriesSetRuntimeType &>(runtime_type);
            auto result = BrowserPreparedValue{};
            result.category = BrowserPreparedValue::Category::time_series_set;
            result.descriptor_id = descriptor_id;
            auto &entries = result.payload.emplace<BrowserPreparedValueEntries>();
            for (;;) {
                const auto header = TickHeader::read(reader);
                if (header.operation == TickOperation::end) break;
                if (header.valid || (header.operation != TickOperation::add &&
                                     header.operation != TickOperation::remove)) {
                    throw std::logic_error{"browser frame has an invalid TSS entry"};
                }
                auto entry = BrowserPreparedValueEntry{};
                entry.operation = header.operation == TickOperation::add ? BrowserPreparedValueEntry::Operation::add
                                                                         : BrowserPreparedValueEntry::Operation::remove;
                entry.key = read_scalar(reader, set_runtime.key_runtime_type().type(), types, values, borrow_owner,
                                        handles);
                entries.push_back(std::move(entry));
            }
            return result;
        },
        [&](const TimeSeriesDictionaryType *) -> BrowserPreparedValue {
            const auto &dictionary = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(runtime_type);
            auto result = BrowserPreparedValue{};
            result.category = BrowserPreparedValue::Category::time_series_dictionary;
            result.descriptor_id = descriptor_id;
            auto &entries = result.payload.emplace<BrowserPreparedValueEntries>();
            for (;;) {
                const auto header = TickHeader::read(reader);
                if (header.operation == TickOperation::end) break;
                if (header.operation != TickOperation::add && header.operation != TickOperation::tick &&
                    header.operation != TickOperation::remove) {
                    throw std::logic_error{"browser frame has an invalid TSD entry"};
                }
                auto entry = BrowserPreparedValueEntry{};
                entry.operation = header.operation == TickOperation::add ? BrowserPreparedValueEntry::Operation::add
                                 : header.operation == TickOperation::remove
                                     ? BrowserPreparedValueEntry::Operation::remove
                                     : BrowserPreparedValueEntry::Operation::tick;
                entry.key = read_scalar(reader, dictionary.key_runtime_type().type(), types, values, borrow_owner,
                                        handles);
                if (header.operation != TickOperation::remove) {
                    entry.value = header.valid
                                      ? read_series_payload(reader, dictionary.item_runtime_type(), types, values,
                                                            borrow_owner, handles)
                                      : BrowserPreparedValue{.category = BrowserPreparedValue::Category::null_value,
                                                             .descriptor_id = types.describe(
                                                                 dictionary.item_runtime_type().type()).id};
                }
                entries.push_back(std::move(entry));
            }
            return result;
        },
        [&]() -> BrowserPreparedValue {
            const auto plan = types.resolve(runtime_type, BrowserTimeSeriesOperation::read);
            if (plan == nullptr || !plan->has_read()) {
                throw std::invalid_argument{"browser frame has no read operation for its time-series type"};
            }
            auto result = BrowserPreparedValue{};
            result.category = BrowserPreparedValue::Category::handle;
            result.descriptor_id = descriptor_id;
            auto context = NativeTickReadContext{reader, false};
            result.payload = internal::track_handle(handles, [&] { return plan->read(context, runtime_type, values); });
            return result;
        }).value();
}

} // namespace

CycleOutputs::CycleOutputs(std::shared_ptr<const internal::CycleOutputsLifetime> lifetime,
                           EvaluationTime evaluation_time)
    : lifetime_{std::move(lifetime)},
      memory_{[&] {
          if (lifetime_ == nullptr) {
              throw std::invalid_argument{"browser CycleOutputs requires a lifetime owner"};
          }
          return lifetime_->cycle_outputs_allocator();
      }()},
      evaluation_time_{evaluation_time} {
    lifetime_->retain_cycle_outputs();
}

CycleOutputs::~CycleOutputs() { lifetime_->release_cycle_outputs(frame_bytes_); }

void CycleOutputs::retain_frame(std::size_t frame_bytes) noexcept {
    frame_bytes_ += frame_bytes;
    lifetime_->retain_frame(frame_bytes);
}

CycleOutputs::Frame::Frame(std::uint32_t target, util::buffer buffer, std::size_t size, const TimeSeriesType &type,
                           const TimeSeriesRuntimeType &runtime_type,
                           std::shared_ptr<const internal::CycleOutputsLifetime> lifetime) noexcept
    : lifetime_{std::move(lifetime)}, target_{target}, size_{size}, buffer_{std::move(buffer)}, type_{&type},
      runtime_type_{&runtime_type} {}

CycleOutputs::Frame::Frame(Frame &&other) noexcept
    : lifetime_{std::move(other.lifetime_)}, target_{other.target_}, size_{other.size_},
      buffer_{std::move(other.buffer_)}, type_{std::exchange(other.type_, nullptr)},
      runtime_type_{std::exchange(other.runtime_type_, nullptr)} {}

CycleOutputs::Frame &CycleOutputs::Frame::operator=(Frame &&other) noexcept {
    if (this != &other) {
        discard();
        target_ = other.target_;
        size_ = other.size_;
        buffer_ = std::move(other.buffer_);
        type_ = std::exchange(other.type_, nullptr);
        runtime_type_ = std::exchange(other.runtime_type_, nullptr);
        lifetime_ = std::move(other.lifetime_);
    }
    return *this;
}

CycleOutputs::Frame::~Frame() { discard(); }

std::uint32_t CycleOutputs::Frame::type_id() const {
    if (type_ == nullptr || lifetime_ == nullptr || lifetime_->types == nullptr) {
        throw std::logic_error{"browser frame has already been consumed"};
    }
    return lifetime_->types->describe(*type_).id;
}

std::optional<BrowserFrameRead> CycleOutputs::Frame::read(const std::shared_ptr<BrowserValues> &values,
                                                          std::shared_ptr<const void> borrow_owner) const {
    if (type_ == nullptr || runtime_type_ == nullptr || lifetime_ == nullptr) {
        throw std::logic_error{"browser frame has already been consumed"};
    }
    if (values == nullptr) {
        throw std::invalid_argument{"browser frame read requires a value table"};
    }
    if (lifetime_->types == nullptr) {
        throw std::logic_error{"browser frame has no type registry"};
    }
    auto reader = util::buffer_reader{buffer_};
    const auto header = hg::details::TickHeader::read(reader);
    if (header.operation != hg::details::TickOperation::tick) {
        throw std::invalid_argument{"browser frame has no JavaScript read operation"};
    }
    if (!header.valid) {
        return std::nullopt;
    }
    auto handles = std::vector<BrowserValueHandle>{};
    auto rollback = util::scope_exit{[&]() noexcept {
        for (const auto handle : handles) static_cast<void>(values->release(handle));
    }};
    auto result = read_series_payload(reader, *runtime_type_, *lifetime_->types, *values,
                                      std::move(borrow_owner), handles);
    rollback.release();
    return BrowserFrameRead{std::move(result), std::move(handles)};
}

void CycleOutputs::Frame::discard() noexcept {
    if (type_ == nullptr) {
        return;
    }
    try {
        auto reader = util::buffer_reader{buffer_};
        hg::details::TimeSeriesTickDiscard{reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()}
            .apply(*type_);
    } catch (...) {
        std::terminate();
    }
    type_ = nullptr;
    runtime_type_ = nullptr;
}

} // namespace hg::browser
