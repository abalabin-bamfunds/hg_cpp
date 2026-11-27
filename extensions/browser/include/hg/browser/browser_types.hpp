#pragma once

#include <hg/allocator.hpp>
#include <hg/evaluation_time.hpp>
#include <hg/browser/browser_literal.hpp>
#include <hg/browser/export.hpp>
#include <hg/queue_mode.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/dispatch.hpp>
#include <hg/time_series/queue_operations.hpp>
#include <hg/util/buffer.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace hg {
class NativeTickReadContext;
}

namespace hg::browser {

class BrowserValues;
class BrowserTypes;

enum class BrowserTypeCategory : std::uint8_t {
    boolean,
    byte,
    integer,
    integer64,
    float32,
    float64,
    time,
    duration,
    string,
    bytes,
    symbol,
    list,
    set,
    dictionary,
    tuple,
    structure,
    record,
    time_series,
    time_series_bundle,
    time_series_list,
    time_series_set,
    time_series_dictionary,
    reference,
    opaque,
};

struct BrowserTypeField {
    std::string name;
    std::uint32_t type_id;
    bool optional{};
};

struct BrowserTypeDescriptor {
    std::uint32_t id{};
    std::uint32_t encoding_version{1};
    std::string codec_id;
    BrowserTypeCategory category{BrowserTypeCategory::opaque};
    bool time_series{};
    std::string name;
    std::optional<std::size_t> extent;
    std::vector<std::uint32_t> children;
    std::vector<BrowserTypeField> fields;
    std::vector<std::uint32_t> key_fields;
};

struct BrowserValueHandle {
    std::uint32_t slot{};

    bool operator==(const BrowserValueHandle &) const noexcept = default;
};

struct BrowserPreparedValue;
struct BrowserPreparedValueEntry;

using BrowserPreparedValueItems = std::vector<BrowserPreparedValue>;
using BrowserPreparedValueEntries = std::vector<BrowserPreparedValueEntry>;
using BrowserPreparedValuePayload = std::variant<std::monostate, bool, std::int64_t, double, std::string,
                                                 std::vector<std::byte>, BrowserValueHandle,
                                                 BrowserPreparedValueItems, BrowserPreparedValueEntries>;

struct BrowserPreparedValue {
    enum class Category : std::uint8_t {
        null_value,
        missing,
        boolean,
        byte,
        integer,
        integer64,
        float32,
        float64,
        time,
        duration,
        string,
        bytes,
        symbol,
        list,
        set,
        dictionary,
        tuple,
        structure,
        record,
        time_series_list,
        time_series_bundle,
        time_series_set,
        time_series_dictionary,
        handle,
    };

    Category category{Category::null_value};
    std::uint32_t descriptor_id{};
    BrowserPreparedValuePayload payload;
};

struct BrowserPreparedValueEntry {
    enum class Operation : std::uint8_t { add, tick, remove };

    Operation operation{Operation::tick};
    std::uint32_t index{};
    BrowserPreparedValue key;
    BrowserPreparedValue value;
};

struct BrowserScalarOperations {
    using Describe = std::function<void(const ScalarType &, BrowserTypeDescriptor &, BrowserTypes &)>;
    using Construct = std::function<ScalarValue<>(const ScalarRuntimeType &, const BrowserPreparedValue &,
                                                  BrowserValues &, allocator &)>;
    using View = std::function<BrowserValueHandle(Scalar<>, BrowserValues &)>;

    std::uint32_t encoding_version{1};
    std::string codec_id;

    template <typename Function> bool set_describe(Function &&function) {
        if (describe_) return false;
        describe_ = Describe{std::forward<Function>(function)};
        return true;
    }
    template <typename Function> bool set_construct(Function &&function) {
        if (construct_) return false;
        construct_ = Construct{std::forward<Function>(function)};
        return true;
    }
    template <typename Function> bool set_view(Function &&function) {
        if (view_) return false;
        view_ = View{std::forward<Function>(function)};
        return true;
    }

    bool has_describe() const noexcept { return static_cast<bool>(describe_); }
    bool has_construct() const noexcept { return static_cast<bool>(construct_); }
    bool has_view() const noexcept { return static_cast<bool>(view_); }
    void describe_type(const ScalarType &type, BrowserTypeDescriptor &descriptor, BrowserTypes &types) const {
        describe_(type, descriptor, types);
    }
    ScalarValue<> construct_value(const ScalarRuntimeType &type, const BrowserPreparedValue &value,
                                  BrowserValues &values, allocator &memory) const {
        return construct_(type, value, values, memory);
    }
    BrowserValueHandle make_view(Scalar<> value, BrowserValues &values) const { return view_(value, values); }

  private:
    Describe describe_;
    Construct construct_;
    View view_;
};

struct BrowserTimeSeriesOperations {
    using Describe = std::function<void(const TimeSeriesType &, BrowserTypeDescriptor &, BrowserTypes &)>;
    using Construct = std::function<literal::TimeSeriesLiteral(const TimeSeriesType &, const BrowserPreparedValue &,
                                                               BrowserLiteralBuilder &, BrowserValues &, allocator &)>;
    using Read = std::function<BrowserValueHandle(NativeTickReadContext &, const TimeSeriesRuntimeType &,
                                                  BrowserValues &)>;

    std::uint32_t encoding_version{1};
    std::string codec_id;

    template <typename Function> bool set_describe(Function &&function) {
        if (describe_) return false;
        describe_ = Describe{std::forward<Function>(function)};
        return true;
    }
    template <typename Function> bool set_construct(Function &&function) {
        if (construct_) return false;
        construct_ = Construct{std::forward<Function>(function)};
        return true;
    }
    template <typename Function> bool set_read(Function &&function) {
        if (read_) return false;
        read_ = Read{std::forward<Function>(function)};
        return true;
    }

    bool has_describe() const noexcept { return static_cast<bool>(describe_); }
    bool has_construct() const noexcept { return static_cast<bool>(construct_); }
    bool has_read() const noexcept { return static_cast<bool>(read_); }
    void describe_type(const TimeSeriesType &type, BrowserTypeDescriptor &descriptor, BrowserTypes &types) const {
        describe_(type, descriptor, types);
    }
    literal::TimeSeriesLiteral construct(const TimeSeriesType &type, const BrowserPreparedValue &value,
                                         BrowserLiteralBuilder &builder, BrowserValues &values,
                                         allocator &memory) const {
        return construct_(type, value, builder, values, memory);
    }
    BrowserValueHandle read(NativeTickReadContext &reader, const TimeSeriesRuntimeType &type,
                            BrowserValues &values) const {
        return read_(reader, type, values);
    }

  private:
    Describe describe_;
    Construct construct_;
    Read read_;
};

enum class BrowserScalarOperation : std::uint8_t { describe, construct, view };
enum class BrowserTimeSeriesOperation : std::uint8_t { describe, construct, read };

class BrowserTypes {
  public:
    BrowserTypes() = default;
    BrowserTypes(const BrowserTypes &) = delete;
    BrowserTypes &operator=(const BrowserTypes &) = delete;

    const BrowserTypeDescriptor &describe(const Type &type);
    const BrowserTypeDescriptor &describe_queue_input(const Type &type, QueueMode mode);
    const BrowserTypeDescriptor &descriptor(std::uint32_t id) const;
    const Type &type(std::uint32_t id) const;
    std::size_t descriptor_count() const noexcept { return descriptors_.size(); }
    // Queue binding calls validate_queue before constructing literals. Returned literals borrow builder storage.
    literal::TimeSeriesLiteral construct_literal(const TimeSeriesRuntimeType &runtime_type,
                                                 const BrowserPreparedValue &value, BrowserLiteralBuilder &builder,
                                                 BrowserValues &values, allocator &memory) const;
    literal::TimeSeriesLiteral construct_literal(const ScalarRuntimeType &runtime_type,
                                                 const BrowserPreparedValue &value, BrowserLiteralBuilder &builder,
                                                 BrowserValues &values, allocator &memory) const;
    ScalarValue<> construct_scalar(const ScalarRuntimeType &runtime_type, const BrowserPreparedValue &value,
                                   BrowserValues &values, allocator &memory) const;
    BrowserPreparedValue view_scalar(Scalar<> value, BrowserValues &values,
                                     std::vector<BrowserValueHandle> &handles,
                                     std::shared_ptr<const void> borrow_owner = {},
                                     bool apply_provider_view = true);
    const BrowserScalarOperations *resolve(const ScalarRuntimeType &runtime_type,
                                           BrowserScalarOperation operation) const;
    const BrowserTimeSeriesOperations *resolve(const TimeSeriesRuntimeType &runtime_type,
                                               BrowserTimeSeriesOperation browser_operation) const;
    void validate_queue(const TimeSeriesRuntimeType &runtime_type, QueueMode mode);
    void validate_sink(const TimeSeriesRuntimeType &runtime_type);

  private:
    struct ScalarOperationKey {
        const ScalarRuntimeType *runtime_type;
        BrowserScalarOperation browser_operation;

        bool operator==(const ScalarOperationKey &) const noexcept = default;
    };
    struct ScalarOperationHash {
        std::size_t operator()(const ScalarOperationKey &key) const noexcept;
    };
    struct TimeSeriesOperationKey {
        const TimeSeriesRuntimeType *runtime_type;
        BrowserTimeSeriesOperation browser_operation;

        bool operator==(const TimeSeriesOperationKey &) const noexcept = default;
    };
    struct TimeSeriesOperationHash {
        std::size_t operator()(const TimeSeriesOperationKey &key) const noexcept;
    };
    struct DescriptorKey {
        const Type *type;
        bool batch_input;

        bool operator==(const DescriptorKey &) const noexcept = default;
    };
    struct DescriptorHash {
        std::size_t operator()(const DescriptorKey &key) const noexcept;
    };

    const BrowserTypeDescriptor &describe(const Type &type, bool batch_input);
    const BrowserTypeDescriptor &describe_new(const Type &type, bool batch_input);
    void describe_children(const Type &type, BrowserTypeDescriptor &descriptor, bool batch_input);
    const ScalarRuntimeType &source_scalar_runtime(std::uint32_t descriptor_id) const;
    void validate_scalar_browser(const ScalarRuntimeType &runtime_type, BrowserScalarOperation operation,
                                 std::unordered_set<const ScalarRuntimeType *> &visited);
    void validate_scalar_queue(const ScalarRuntimeType &runtime_type);
    ScalarValue<> construct_scalar_leaf(const ScalarRuntimeType &runtime_type, const BrowserPreparedValue &value,
                                        const BrowserScalarOperations *operations, BrowserValues &values,
                                        allocator &memory) const;
    void construct_scalar_leaf_into(const ScalarRuntimeType &runtime_type, const BrowserPreparedValue &value,
                                    const BrowserScalarOperations *operations, BrowserValues &values,
                                    void *destination, allocator &memory) const;
    literal::TimeSeriesLiteral construct_scalar_literal(const ScalarRuntimeType &runtime_type,
                                                       const BrowserPreparedValue &value,
                                                       BrowserLiteralBuilder &builder, BrowserValues &values,
                                                       allocator &memory) const;
    void rollback_descriptors(std::size_t first_id) noexcept;

    std::unordered_map<DescriptorKey, std::uint32_t, DescriptorHash> descriptor_ids_;
    std::deque<BrowserTypeDescriptor> descriptors_;
    std::vector<const Type *> descriptor_types_;
    mutable std::vector<const ScalarRuntimeType *> scalar_runtimes_;
    mutable std::unordered_map<ScalarOperationKey, const BrowserScalarOperations *, ScalarOperationHash>
        scalar_operations_;
    mutable std::unordered_map<TimeSeriesOperationKey, const BrowserTimeSeriesOperations *, TimeSeriesOperationHash>
        time_series_operations_;
};

} // namespace hg::browser

namespace hg {

namespace browser {

HG_BROWSER_EXPORT ScalarDispatch<BrowserScalarOperations> &browser_scalar_dispatch() noexcept;
HG_BROWSER_EXPORT TimeSeriesDispatch<BrowserTimeSeriesOperations> &browser_time_series_dispatch() noexcept;

} // namespace browser

} // namespace hg
