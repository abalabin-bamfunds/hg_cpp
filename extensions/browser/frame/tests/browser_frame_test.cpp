#include <hg/browser/browser_values.hpp>
#include <hg/browser/browser_types.hpp>
#include <hg/browser_frame/register.hpp>
#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <memory>
#include <memory_resource>
#include <optional>
#include <string_view>
#include <vector>

namespace {

using namespace hg;

template <template <typename, auto...> typename Field> struct FlatFrame {
    Field<i64> value;
};

template <template <typename, auto...> typename Field> struct DateFrame {
    Field<date_t> value;
};

template <template <typename, auto...> typename Field> struct DateTimeFrame {
    Field<date_time_t> value;
};

template <template <typename, auto...> typename Field> struct GroupedFrame {
    Field<i64> id;
    Field<Dict<symbol, Bundle<FlatFrame>>> groups;
};

template <template <typename, auto...> typename Field> struct BrowserFrameBase {
    Field<i64> id;
};

template <template <typename, auto...> typename Field>
struct BrowserFrameDerived : schema_extends<BrowserFrameBase, Field> {
    Field<double> value;
};

void write_u32(std::vector<std::byte> &bytes, std::uint32_t value) {
    for (auto index = std::size_t{}; index != sizeof(value); ++index)
        bytes.push_back(static_cast<std::byte>((value >> (index * 8)) & 0xff));
}

void align_i64(std::vector<std::byte> &bytes) {
    while (bytes.size() % alignof(i64) != 0) bytes.push_back(std::byte{});
}

void write_i64(std::vector<std::byte> &bytes, i64 value) {
    const auto bits = static_cast<std::uint64_t>(value);
    for (auto index = std::size_t{}; index != sizeof(value); ++index)
        bytes.push_back(static_cast<std::byte>((bits >> (index * 8)) & 0xff));
}

auto browser_values() {
    auto lifetime = std::make_shared<int>(1);
    auto upstream = std::make_shared<std::pmr::synchronized_pool_resource>();
    auto memory = std::make_shared<browser::BrowserAllocationResource>(upstream, 1024 * 1024);
    return std::tuple{std::move(lifetime), std::move(memory)};
}

TEST_CASE("browser frame scalar codecs round trip i64 columns and flat frames", "[coverage-exempt]") {
    browser_frame::register_codecs();
    auto types = browser::BrowserTypes{};
    auto [lifetime, resource] = browser_values();
    auto values = browser::BrowserValues{lifetime, resource};
    auto memory = allocator{*resource};

    const auto &column_type = cpp_scalar_type<frame::Column<i64>>();
    const auto &column_runtime = cpp_scalar_runtime_type<frame::Column<i64>>();
    auto column_bytes = std::vector<std::byte>{};
    write_u32(column_bytes, 0x31434648);
    write_u32(column_bytes, 3);
    column_bytes.insert(column_bytes.end(), {std::byte{1}, std::byte{0}, std::byte{1}});
    align_i64(column_bytes);
    write_i64(column_bytes, i64{-4});
    write_i64(column_bytes, 0);
    write_i64(column_bytes, std::numeric_limits<i64>::max());
    auto column_input = browser::BrowserPreparedValue{};
    column_input.category = browser::BrowserPreparedValue::Category::bytes;
    column_input.descriptor_id = types.describe(column_type).id;
    column_input.payload = column_bytes;

    auto column = types.construct_scalar(column_runtime, column_input, values, memory);
    const auto column_handle_value = column.view();
    const auto column_view = Scalar<frame::Column<i64>>::from(column_handle_value).value();
    REQUIRE(column_view.size() == 3);
    CHECK(column_view.cell(0) == -4);
    CHECK_FALSE(column_view.cell(1).has_value());
    CHECK(column_view.cell(2) == std::numeric_limits<i64>::max());

    auto handles = std::vector<browser::BrowserValueHandle>{};
    const auto column_output = types.view_scalar(column.view(), values, handles);
    REQUIRE(column_output.category == browser::BrowserPreparedValue::Category::handle);
    const auto column_handle = std::get<browser::BrowserValueHandle>(column_output.payload);
    CHECK(scalar_cast<bytes>(values.get(column_handle)).value().size() == column_bytes.size());
    CHECK(values.release(column_handle));

    const auto &frame_type = cpp_scalar_type<frame::Frame<FlatFrame>>();
    const auto &frame_runtime = cpp_scalar_runtime_type<frame::Frame<FlatFrame>>();
    auto frame_bytes = std::vector<std::byte>{};
    write_u32(frame_bytes, 0x31464648);
    write_u32(frame_bytes, 2);
    write_u32(frame_bytes, 1);
    frame_bytes.insert(frame_bytes.end(), {std::byte{1}, std::byte{1}});
    align_i64(frame_bytes);
    write_i64(frame_bytes, i64{8});
    write_i64(frame_bytes, i64{13});
    auto frame_input = browser::BrowserPreparedValue{};
    frame_input.category = browser::BrowserPreparedValue::Category::bytes;
    frame_input.descriptor_id = types.describe(frame_type).id;
    frame_input.payload = frame_bytes;

    auto flat = types.construct_scalar(frame_runtime, frame_input, values, memory);
    const auto flat_handle_value = flat.view();
    const auto frame_view = Scalar<frame::Frame<FlatFrame>>::from(flat_handle_value).value();
    REQUIRE(frame_view.size() == 2);
    CHECK(frame_view.columns().value.cell(0) == 8);
    CHECK(frame_view.columns().value.cell(1) == 13);

    handles.clear();
    const auto frame_output = types.view_scalar(flat.view(), values, handles);
    REQUIRE(frame_output.category == browser::BrowserPreparedValue::Category::handle);
    const auto frame_handle = std::get<browser::BrowserValueHandle>(frame_output.payload);
    CHECK(scalar_cast<bytes>(values.get(frame_handle)).value().size() == frame_bytes.size());
    CHECK(values.release(frame_handle));
}

TEST_CASE("browser frame scalar output keeps the actual derived schema", "[coverage-exempt]") {
    browser_frame::register_codecs();
    auto types = browser::BrowserTypes{};
    auto [lifetime, resource] = browser_values();
    auto values = browser::BrowserValues{lifetime, resource};

    auto frame_value = frame::Frame<BrowserFrameDerived>{BrowserFrameDerived<frame::Column>{
        BrowserFrameBase<frame::Column>{frame::Column<i64>{{i64{7}}}}, frame::Column<double>{{2.5}}}};
    auto frame_view = frame::FrameView<BrowserFrameDerived>{frame_value};
    const auto source = Scalar<frame::Frame<BrowserFrameDerived>>::from(
        frame::details::frame_view_scalar_runtime_type<BrowserFrameDerived>(), std::addressof(frame_view));
    auto base = Scalar<frame::Frame<BrowserFrameBase>>::from(source);
    auto handles = std::vector<browser::BrowserValueHandle>{};

    const auto output = types.view_scalar(Scalar<>::from(base), values, handles);
    REQUIRE(output.category == browser::BrowserPreparedValue::Category::handle);
    const auto &actual_type = types.type(output.descriptor_id);
    const auto &actual_frame_type = static_cast<const frame::FrameType &>(actual_type);
    const auto &actual_schema = static_cast<const Schema &>(actual_frame_type.schema_type());
    CHECK(actual_schema.field_count() == 2);
    CHECK(actual_schema.field(1).name.text() == "value");

    const auto handle = std::get<browser::BrowserValueHandle>(output.payload);
    const auto encoded = scalar_cast<bytes>(values.get(handle)).value();
    REQUIRE(encoded.size() >= 12);
    CHECK(std::to_integer<std::uint32_t>(encoded[8]) == 2);
    CHECK(values.release(handle));
}

TEST_CASE("browser frame scalar reader rejects invalid Boolean payloads", "[coverage-exempt]") {
    browser_frame::register_codecs();
    auto types = browser::BrowserTypes{};
    auto [lifetime, resource] = browser_values();
    auto values = browser::BrowserValues{lifetime, resource};
    auto memory = allocator{*resource};

    auto input = browser::BrowserPreparedValue{};
    input.category = browser::BrowserPreparedValue::Category::bytes;
    input.descriptor_id = types.describe(cpp_scalar_type<frame::Column<bool>>()).id;
    auto &payload = input.payload.emplace<std::vector<std::byte>>(17, std::byte{});
    payload[0] = std::byte{0x48};
    payload[1] = std::byte{0x46};
    payload[2] = std::byte{0x43};
    payload[3] = std::byte{0x31};
    payload[4] = std::byte{1};
    payload[8] = std::byte{1};
    payload[16] = std::byte{2};

    CHECK_THROWS_AS(types.construct_scalar(cpp_scalar_runtime_type<frame::Column<bool>>(), input, values, memory),
                    std::invalid_argument);
}

TEST_CASE("browser frame descriptors reject grouped schemas", "[coverage-exempt]") {
    browser_frame::register_codecs();
    auto types = browser::BrowserTypes{};

    for (auto attempt = 0; attempt != 2; ++attempt) {
        CHECK_THROWS_AS(types.describe(frame::TSF<GroupedFrame>::type()), std::invalid_argument);
        CHECK(types.descriptor_count() == 0);
    }
}

TEST_CASE("browser frame descriptors reject date and datetime cells", "[coverage-exempt]") {
    browser_frame::register_codecs();
    auto types = browser::BrowserTypes{};
    constexpr auto error =
        "browser frame codec supports only Boolean, i64, double, string, and symbol cells";
    const auto reject = [&](const Type &type) {
        auto rejected = false;
        try {
            static_cast<void>(types.describe(type));
        } catch (const std::invalid_argument &exception) {
            rejected = true;
            CHECK(std::string_view{exception.what()} == error);
        }
        CHECK(rejected);
        CHECK(types.descriptor_count() == 0);
    };

    reject(cpp_scalar_type<frame::Column<date_t>>());
    reject(cpp_scalar_type<frame::Column<date_time_t>>());
    reject(cpp_scalar_type<frame::Frame<DateFrame>>());
    reject(cpp_scalar_type<frame::Frame<DateTimeFrame>>());
    reject(frame::TSC<date_t>::type());
    reject(frame::TSC<date_time_t>::type());
    reject(frame::TSF<DateFrame>::type());
    reject(frame::TSF<DateTimeFrame>::type());
}

} // namespace
