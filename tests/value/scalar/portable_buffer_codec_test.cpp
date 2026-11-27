#include "test_scalar_provider.hpp"

#include <hg/scalar/buffer.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/bundle/runtime_type.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/enum/scalar_type.hpp>
#include <hg/scalar/details/portable_buffer_codec.hpp>
#include <hg/scalar/details/portable_integer.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/time_series/tick_codec.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/buffer.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace hg;

enum class PortableBoolEnum : bool { OFF = false, ON = true };
enum class PortableByteEnum : std::int8_t { LOW = -128 };
enum class PortableShortEnum : std::uint16_t { HIGH = 0xffff };
enum class PortableWordEnum : std::int32_t { LOW = -1000000 };
enum class PortableWideEnum : std::uint64_t { HIGH = UINT64_MAX };
enum class PartialNativeEnum : std::uint32_t { VALUE = 73 };

template <> struct hg::enum_traits<PortableBoolEnum>
    : hg::enum_members<PortableBoolEnum::OFF, PortableBoolEnum::ON> {};
template <> struct hg::enum_traits<PortableByteEnum> : hg::enum_members<PortableByteEnum::LOW> {};
template <> struct hg::enum_traits<PortableShortEnum> : hg::enum_members<PortableShortEnum::HIGH> {};
template <> struct hg::enum_traits<PortableWordEnum> : hg::enum_members<PortableWordEnum::LOW> {};
template <> struct hg::enum_traits<PortableWideEnum> : hg::enum_members<PortableWideEnum::HIGH> {};
template <> struct hg::enum_traits<PartialNativeEnum> : hg::enum_members<PartialNativeEnum::VALUE> {};

namespace portable_buffer_schemas {

template <template <typename, auto...> typename Field> struct BaseBundle {
    static constexpr auto schema_name = "tests.portable_buffer.Base";
    Field<i64> value;
};

template <template <typename, auto...> typename Field>
struct DerivedBundle : schema_extends<BaseBundle, Field> {
    static constexpr auto schema_name = "tests.portable_buffer.Derived";
    Field<double> extra;
};

template <template <typename, auto...> typename Field> struct UnrelatedBundle {
    static constexpr auto schema_name = "tests.portable_buffer.Unrelated";
    Field<double> value;
};

} // namespace portable_buffer_schemas

namespace {

using portable_buffer_schemas::BaseBundle;
using portable_buffer_schemas::DerivedBundle;
using portable_buffer_schemas::UnrelatedBundle;

template <template <typename, auto...> typename Field> struct LocalBundle {
    static constexpr auto schema_name = "tests.portable_buffer.Local";
    Field<i64> value;
};

struct RuntimeValue {
    std::uint32_t number;
};

struct SemanticValue {
    std::uint32_t number;
};

struct SymbolProviderValue {
    std::uint32_t number;
    symbol name;
};

using RuntimeScalar = Opaque<RuntimeValue>;
using SemanticScalar = Opaque<SemanticValue>;
using SymbolProviderScalar = Opaque<SymbolProviderValue>;

struct ProviderCounts {
    int runtime_writes{};
    int runtime_reads{};
    int semantic_writes{};
    int semantic_reads{};
    int native_writes{};
    int native_reads{};
    int native_discards{};
    int provider_view_writes{};
};

ProviderCounts &provider_counts() {
    static auto counts = ProviderCounts{};
    return counts;
}

template <typename ScalarType, typename Value>
void read_provider(WireTickReadContext &reader, std::uint8_t marker, auto consume, int &reads) {
    ++reads;
    if (reader.read_integer<std::uint8_t>() != marker) {
        throw std::invalid_argument{"portable provider marker does not match"};
    }
    const auto number = reader.read_integer<std::uint32_t>();
    const auto value = ScalarValue<ScalarType>{Value{number}};
    consume(value.view());
}

bool register_provider_operations() {
    static const auto registered = [] {
        auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();

        auto runtime = ScalarBufferOperations{};
        runtime.set_wire_write<RuntimeScalar>([](Scalar<RuntimeScalar> value, auto &writer, allocator &) {
            ++provider_counts().runtime_writes;
            writer.write_integer(std::uint8_t{0xa1});
            writer.write_integer(value.value().number);
        });
        runtime.set_wire_read<RuntimeScalar>([](const ScalarType &, auto &reader, auto consume) {
            read_provider<RuntimeScalar, RuntimeValue>(reader, 0xa1, consume, provider_counts().runtime_reads);
        });
        runtime.set_write<RuntimeScalar>([](Scalar<RuntimeScalar> value, auto &writer, allocator &) {
            ++provider_counts().native_writes;
            writer.write(std::uint8_t{0xc1});
            writer.write(value.value().number);
        });
        runtime.set_read<RuntimeScalar>([](const ScalarType &type, auto &reader, auto consume) {
            CHECK(&type == &cpp_scalar_type<RuntimeScalar>());
            ++provider_counts().native_reads;
            if (reader.template read<std::uint8_t>() != 0xc1) {
                throw std::invalid_argument{"native provider marker does not match"};
            }
            auto value = ScalarValue<RuntimeScalar>{RuntimeValue{reader.template read<std::uint32_t>()}};
            consume(value.view());
        });

        auto semantic = ScalarBufferOperations{};
        semantic.set_wire_write<RuntimeScalar>([](Scalar<RuntimeScalar> value, auto &writer, allocator &) {
            ++provider_counts().semantic_writes;
            writer.write_integer(std::uint8_t{0xa2});
            writer.write_integer(value.value().number);
        });
        semantic.set_wire_read<RuntimeScalar>([](const ScalarType &, auto &reader, auto consume) {
            read_provider<RuntimeScalar, RuntimeValue>(reader, 0xa2, consume, provider_counts().semantic_reads);
        });

        semantic.set_discard([](const ScalarType &type, util::buffer_reader &reader) {
            CHECK(&type == &cpp_scalar_type<RuntimeScalar>());
            ++provider_counts().native_discards;
            reader.skip<std::uint8_t>();
            reader.skip<std::uint32_t>();
        });

        auto semantic_scalar = ScalarBufferOperations{};
        semantic_scalar.set_wire_write<SemanticScalar>([](Scalar<SemanticScalar> value, auto &writer, allocator &) {
            ++provider_counts().semantic_writes;
            writer.write_integer(std::uint8_t{0xb1});
            writer.write_integer(value.value().number);
        });
        semantic_scalar.set_wire_read<SemanticScalar>([](const ScalarType &, auto &reader, auto consume) {
            read_provider<SemanticScalar, SemanticValue>(reader, 0xb1, consume, provider_counts().semantic_reads);
        });

        auto provider_runtime = ScalarBufferOperations{};
        provider_runtime.set_wire_write<test_scalar_provider::value>(
            [](Scalar<test_scalar_provider::value> value, WireTickWriteContext &writer, allocator &) {
                ++provider_counts().provider_view_writes;
                writer.write_integer(std::uint8_t{0xd1});
                writer.write_integer(value.value().get());
            });

        auto symbol_provider = ScalarBufferOperations{};
        symbol_provider.set_wire_write<SymbolProviderScalar>(
            [](Scalar<SymbolProviderScalar> value, WireTickWriteContext &writer, allocator &) {
                writer.write_integer(std::uint8_t{0xe1});
                writer.write_scalar<symbol>(value.value().name);
                writer.write_integer(value.value().number);
            });
        symbol_provider.set_wire_read<SymbolProviderScalar>([](const ScalarType &, WireTickReadContext &reader,
                                                               auto consume) {
            if (reader.read_integer<std::uint8_t>() != 0xe1) {
                throw std::invalid_argument{"portable symbol provider marker does not match"};
            }
            const auto name = reader.read_scalar<symbol>();
            const auto number = reader.read_integer<std::uint32_t>();
            const auto value = ScalarValue<SymbolProviderScalar>{SymbolProviderValue{number, name}};
            consume(value.view());
        });

        return dispatch.add(cpp_scalar_type<RuntimeScalar>(), std::move(semantic)) &&
               dispatch.add(cpp_scalar_type<SemanticScalar>(), std::move(semantic_scalar)) &&
               dispatch.add<details::CppScalarRuntimeType<RuntimeScalar>>(std::move(runtime)) &&
               dispatch.add(test_scalar_provider::immutable_snapshot_runtime_type(), std::move(provider_runtime)) &&
               dispatch.add(cpp_scalar_type<SymbolProviderScalar>(), std::move(symbol_provider));
    }();
    return registered;
}

template <typename T> util::buffer encode_scalar(Scalar<T> value) {
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    auto release_symbols = util::scope_exit{[&]() noexcept { symbols.release(memory.memory_resource()); }};
    auto context = WireTickWriteContext{buffer_context, memory, symbols};
    context.write_scalar(value);
    writer.commit();
    return encoded;
}

template <typename T> util::buffer encode_scalar_as(Scalar<T> value, const ScalarType &declared_type) {
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    auto release_symbols = util::scope_exit{[&]() noexcept { symbols.release(memory.memory_resource()); }};
    auto context = WireTickWriteContext{buffer_context, memory, symbols};
    const auto erased_value = Scalar<>::from(value);
    details::WireTickEncoding::write_scalar(context, erased_value, declared_type);
    writer.commit();
    return encoded;
}

template <typename T> util::buffer encode_scalar_via_policy(Scalar<T> value) {
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    auto release_symbols = util::scope_exit{[&]() noexcept { symbols.release(memory.memory_resource()); }};
    auto context = WireTickWriteContext{buffer_context, memory, symbols};
    details::WireTickEncoding::write_scalar(context, value);
    writer.commit();
    return encoded;
}

ScalarValue<> decode_scalar(const util::buffer &encoded, const ScalarType &type,
                            std::vector<std::pair<std::uint32_t, symbol>> symbols = {}) {
    auto memory = allocator{};
    const auto symbol_resolver = SymbolResolver{
        &symbols,
        [](void *context, std::uint32_t id) {
            const auto &values = *static_cast<std::vector<std::pair<std::uint32_t, symbol>> *>(context);
            for (const auto &[sender_id, value] : values) {
                if (sender_id == id) {
                    return value;
                }
            }
            throw std::invalid_argument{"test symbol mapping does not contain the requested identifier"};
        }};
    const auto list_value = ScalarValue<List<buffer>>{std::array{encoded}};
    auto context = WireTickReadContext{Scalar<List<buffer>>::from(list_value), memory, symbol_resolver};
    context.next_field();
    return details::read_portable_scalar(context, type);
}

std::vector<std::byte> read_bytes(const util::buffer &encoded) {
    auto reader = util::buffer_reader{encoded};
    auto result = std::vector<std::byte>{};
    for (;;) {
        const auto bytes = reader.readable();
        if (bytes.empty()) {
            break;
        }
        result.insert(result.end(), bytes.begin(), bytes.end());
        reader.consume(bytes.size());
    }
    return result;
}

} // namespace

template <typename E> void check_portable_enum_roundtrip(E input) {
    const auto value = ScalarValue<E>{input};
    const auto encoded = encode_scalar(value.view());
    CHECK(read_bytes(encoded).size() == sizeof(E));

    const auto decoded = decode_scalar(encoded, cpp_scalar_type<E>());
    CHECK(scalar_cast<E>(decoded.view()).value() == input);
    CHECK(decoded.hash() == value.hash());
}

TEST_CASE("portable bool-backed enums reject bits outside their numeric width", "[feature:scalar-storage][scalar:enum]") {
    auto encoded = util::buffer::chain(1);
    auto writer = util::buffer_writer{encoded};
    writer.write(std::uint8_t{2});
    writer.commit();

    CHECK_THROWS_AS(decode_scalar(encoded, cpp_scalar_type<PortableBoolEnum>()), std::invalid_argument);
}

TEST_CASE("portable enum codecs preserve signed values at each underlying width",
          "[feature:scalar-storage][scalar:enum]") {
    check_portable_enum_roundtrip(PortableByteEnum::LOW);
    check_portable_enum_roundtrip(PortableShortEnum::HIGH);
    check_portable_enum_roundtrip(PortableWordEnum::LOW);
    check_portable_enum_roundtrip(PortableWideEnum::HIGH);
}

TEST_CASE("portable scalar integers use little-endian bytes across buffer blocks",
          "[feature:scalar-storage][scalar:i64]") {
    const auto value = ScalarValue<i64>{0x0102030405060708};
    const auto encoded = encode_scalar(value.view());
    const auto expected = std::array{std::byte{0x08}, std::byte{0x07}, std::byte{0x06}, std::byte{0x05},
                                     std::byte{0x04}, std::byte{0x03}, std::byte{0x02}, std::byte{0x01}};

    CHECK(read_bytes(encoded) == std::vector<std::byte>(expected.begin(), expected.end()));
    const auto decoded = decode_scalar(encoded, int64_type());
    CHECK(scalar_cast<i64>(decoded.view()).value() == value.view().value());
}

TEST_CASE("portable time of day scalars round trip their microseconds",
          "[feature:scalar-storage][scalar:time-of-day]") {
    const auto value = ScalarValue<time_of_day_t>{time_of_day_t{std::chrono::microseconds{45'296'123'456}}};
    const auto encoded = encode_scalar(value.view());
    const auto decoded = decode_scalar(encoded, time_of_day_type());

    CHECK(scalar_cast<time_of_day_t>(decoded.view()).value() == value.view().value());

    auto invalid_encoded = util::buffer::chain(2);
    auto invalid_writer = util::buffer_writer{invalid_encoded};
    auto invalid_context = ScalarBufferWriteContext{invalid_writer};
    details::write_little_endian(invalid_context, std::uint64_t{86'400'000'000});
    invalid_writer.commit();

    CHECK_THROWS_AS(decode_scalar(invalid_encoded, time_of_day_type()), std::out_of_range);
}

TEST_CASE("portable dictionaries retain date key types and values",
          "[feature:scalar-storage][scalar:date][scalar:dict]") {
    const auto leap_day = date_t{std::chrono::year{2024} / std::chrono::February / std::chrono::day{29}};
    const auto source = ScalarValue<Dict<date_t, i64>>{std::array{std::pair{leap_day, i64{29}}}};
    const auto &type = cpp_scalar_type<Dict<date_t, i64>>();
    const auto *dictionary_type = type_cast<DictScalarType>(&type);

    REQUIRE(dictionary_type != nullptr);
    CHECK(&dictionary_type->key_type() == &date_type());
    CHECK(type.supports_hash());

    const auto encoded = encode_scalar(source.view());
    const auto decoded = decode_scalar(encoded, type);
    const auto dictionary = scalar_cast<Dict<date_t, i64>>(decoded.view());

    REQUIRE(dictionary.contains(leap_day));
    CHECK(dictionary.at(leap_day).value() == 29);
}

TEST_CASE("portable buffer scalars retain their bytes across chained blocks",
          "[feature:scalar-storage]") {
    const auto payload = std::array{std::byte{0x00}, std::byte{0x7f}, std::byte{0xff}, std::byte{0x31}};
    auto buffer = util::buffer::chain(2);
    auto writer = util::buffer_writer{buffer};
    writer.write_bytes(payload);
    writer.commit();
    const auto source = ScalarValue<hg::buffer>{buffer};
    const auto encoded = encode_scalar(source.view());
    const auto decoded = decode_scalar(encoded, cpp_scalar_type<hg::buffer>());
    const auto value = scalar_cast<hg::buffer>(decoded.view()).value();

    CHECK(read_bytes(value) == std::vector<std::byte>(payload.begin(), payload.end()));
}

TEST_CASE("portable empty buffer scalars round trip without allocating storage", "[feature:scalar-storage]") {
    const auto source = ScalarValue<hg::buffer>{util::buffer{}};
    const auto encoded = encode_scalar(source.view());
    const auto decoded = decode_scalar(encoded, cpp_scalar_type<hg::buffer>());
    const auto value = scalar_cast<hg::buffer>(decoded.view()).value();

    CHECK(read_bytes(encoded) == std::vector<std::byte>(sizeof(std::uint32_t)));
    CHECK(value.empty());
    CHECK(read_bytes(value).empty());
}

TEST_CASE("portable hierarchical scalars preserve derived values under base declarations",
          "[feature:scalar-storage][scalar:hierarchical][scalar:list][scalar:dict][schema:named]") {
    auto memory = allocator{};
    const auto derived = bundle<DerivedBundle>(memory, i64{42}, 2.5);
    const auto &base_type = cpp_scalar_type<Bundle<BaseBundle>>();
    const auto &derived_type = static_cast<const ResolvedHierarchicalScalarType &>(
        cpp_scalar_type<Bundle<DerivedBundle>>());
    const auto derived_name = derived_type.schema().qualified_name();
    const auto symbols = std::vector<std::pair<std::uint32_t, symbol>>{{derived_name.id(), derived_name}};

    const auto base = ScalarValue<Bundle<BaseBundle>>{derived.view()};
    const auto encoded_base = encode_scalar_as(base.view(), base_type);
    const auto typed_encoded_base = encode_scalar(base.view());
    CHECK(read_bytes(typed_encoded_base) == read_bytes(encoded_base));
    const auto typed_derived_as_base = encode_scalar_as(derived.view(), base_type);
    CHECK(read_bytes(typed_derived_as_base) == read_bytes(encoded_base));
    const auto encoded_bytes = read_bytes(encoded_base);
    auto prefix_reader = util::buffer_reader{encoded_base};
    CHECK(details::read_little_endian<std::uint32_t>(prefix_reader) == derived_name.id());

    const auto decoded_base = decode_scalar(encoded_base, base_type, symbols);
    CHECK(&decoded_base.view().concrete_type() == &derived_type);
    const auto decoded_derived = scalar_cast<Bundle<DerivedBundle>>(decoded_base.view());
    CHECK(scalar_cast<i64>(decoded_derived[0]).value() == 42);
    CHECK(scalar_cast<double>(decoded_derived[1]).value() == 2.5);
    CHECK(encoded_bytes.size() > sizeof(std::uint32_t));

    const auto derived_list = ScalarValue<List<Bundle<DerivedBundle>>>{
        std::array<Scalar<Bundle<DerivedBundle>>, 1>{derived.view()}};
    const auto derived_list_view = derived_list.view();
    const auto base_list = Scalar<List<Bundle<BaseBundle>>>::from(derived_list_view);
    const auto encoded_list = encode_scalar_as(base_list, cpp_scalar_type<List<Bundle<BaseBundle>>>());
    const auto decoded_list = decode_scalar(encoded_list, cpp_scalar_type<List<Bundle<BaseBundle>>>(),
                                           symbols);
    const auto decoded_list_value = scalar_cast<List<Bundle<BaseBundle>>>(decoded_list.view());
    const auto decoded_list_item = decoded_list_value[0];
    const auto decoded_list_hierarchical = Scalar<HIERARCHICAL>::from(decoded_list_item);
    CHECK(&decoded_list_hierarchical.type() == &derived_type);
    CHECK(scalar_cast<i64>(decoded_list_hierarchical[0]).value() == 42);
    CHECK(scalar_cast<double>(decoded_list_hierarchical[1]).value() == 2.5);

    const auto derived_dictionary = ScalarValue<Dict<i64, Bundle<DerivedBundle>>>{
        std::array{std::pair{i64{1}, derived.view()}}};
    const auto derived_dictionary_view = derived_dictionary.view();
    const auto base_dictionary = Scalar<Dict<i64, Bundle<BaseBundle>>>::from(derived_dictionary_view);
    const auto encoded_dictionary =
        encode_scalar_as(base_dictionary, cpp_scalar_type<Dict<i64, Bundle<BaseBundle>>>());
    const auto decoded_dictionary = decode_scalar(
        encoded_dictionary, cpp_scalar_type<Dict<i64, Bundle<BaseBundle>>>(), symbols);
    const auto decoded_dictionary_value = scalar_cast<Dict<i64, Bundle<BaseBundle>>>(decoded_dictionary.view());
    const auto dictionary_value = decoded_dictionary_value.at(1);
    const auto dictionary_hierarchical = Scalar<HIERARCHICAL>::from(dictionary_value);
    CHECK(&dictionary_hierarchical.type() == &derived_type);
    CHECK(scalar_cast<i64>(dictionary_hierarchical[0]).value() == 42);
    CHECK(scalar_cast<double>(dictionary_hierarchical[1]).value() == 2.5);

    const auto &time_series_schema = TSB<DerivedBundle>::type().schema();
    CHECK(time_series_schema.qualified_name() == derived_name);
    CHECK(TypeRegistry::instance().find_scalar_schema(time_series_schema.qualified_name()) == &derived_type);
}

TEST_CASE("wire tick traversal preserves a derived scalar under a base time-series declaration",
          "[feature:time-series-storage][scalar:hierarchical][series:value][schema:named]") {
    auto memory = allocator{};
    auto *allocation_pool = details::ScalarAllocationPool::create(memory);
    auto release_allocation_pool = util::scope_exit{[&]() noexcept { allocation_pool->release(); }};
    const auto time = EvaluationTime{std::chrono::microseconds{1}};
    auto last_updated = TimeSeriesState{};
    last_updated.publish(time);
    const auto derived = bundle<DerivedBundle>(memory, i64{42}, 2.5);
    const auto derived_view = derived.view();
    const auto &base_type = TS<Bundle<BaseBundle>>::type();
    const auto &derived_type = static_cast<const ResolvedHierarchicalScalarType &>(
        cpp_scalar_type<Bundle<DerivedBundle>>());
    const auto &scalar_runtime = resolve_default_scalar_runtime_type(derived_type);
    const auto &input_runtime = time_series_value_runtime_type(base_type, scalar_runtime);
    auto *input_storage = memory.allocate_bytes(input_runtime.value_size(), input_runtime.value_alignment());
    auto release_input_storage = util::scope_exit{[&]() noexcept {
        memory.deallocate_bytes(input_storage, input_runtime.value_size(), input_runtime.value_alignment());
    }};
    input_runtime.construct_runtime_value(input_storage, memory);
    auto destroy_input_value = util::scope_exit{[&]() noexcept { input_runtime.destroy_value(input_storage, memory); }};
    {
        const auto allocation_context = details::ScalarAllocationContext{memory, *allocation_pool, &input_storage, 0};
        scalar_runtime.assign_from_input(input_storage, details::scalar_data(derived_view));
    }
    const auto input = In<TS<Bundle<BaseBundle>>>{last_updated, input_storage, input_runtime, true};
    const auto generic_input = In<TS<SCALAR>>{input.input_data()};
    auto encoded = util::buffer::chain(2);
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    auto release_symbols = util::scope_exit{[&]() noexcept { symbols.release(memory.memory_resource()); }};
    auto writer = WireTimeSeriesTickWriter{encoded, memory};

    REQUIRE(writer.write(generic_input, time, symbols));
    const auto derived_name = derived_type.schema().qualified_name();
    CHECK(symbols.contains(derived_name));

    auto reader = util::buffer_reader{encoded};
    CHECK(details::TickHeader::read(reader).operation == details::TickOperation::tick);
    CHECK(details::read_little_endian<std::uint32_t>(reader) == derived_name.id());

    auto symbol_mapping = std::vector<std::pair<std::uint32_t, symbol>>{{derived_name.id(), derived_name}};
    const auto resolver = SymbolResolver{
        &symbol_mapping,
        [](void *context, std::uint32_t id) {
            const auto &mapping = *static_cast<std::vector<std::pair<std::uint32_t, symbol>> *>(context);
            for (const auto &[sender_id, local] : mapping) {
                if (sender_id == id) {
                    return local;
                }
            }
            throw std::invalid_argument{"test symbol mapping does not contain the requested identifier"};
        }};
    const auto wire_buffers = ScalarValue<List<buffer>>{std::array{encoded}};
    auto read_context = WireTickReadContext{Scalar<List<buffer>>::from(wire_buffers), memory, resolver};
    auto output_time = TimeSeriesState{};
    const auto &output_runtime = cpp_time_series_runtime_type<TS<Bundle<BaseBundle>>>();
    auto *output_storage = memory.allocate_bytes(output_runtime.value_size(), output_runtime.value_alignment());
    auto release_output_storage = util::scope_exit{[&]() noexcept {
        memory.deallocate_bytes(output_storage, output_runtime.value_size(), output_runtime.value_alignment());
    }};
    output_runtime.construct_runtime_value(output_storage, memory);
    auto destroy_output_value =
        util::scope_exit{[&]() noexcept { output_runtime.destroy_value(output_storage, memory); }};
    auto output_state = OutputState{output_runtime};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    output_state.bind(output_time, output_storage, evaluation_time);
    auto output = Out<TS<Bundle<BaseBundle>>>{TimeSeriesOutputBinding{output_state}};
    auto replay = details::TimeSeriesTickReplay<details::WireTickEncoding>{
        read_context, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};

    {
        const auto allocation_context = details::ScalarAllocationContext{memory, *allocation_pool, &output_state, 0};
        replay.apply_erased(base_type, output);
    }
    CHECK_FALSE(read_context.has_remaining());
    const auto &base_scalar_runtime =
        static_cast<const TimeSeriesValueRuntimeType &>(output_runtime).scalar_runtime_type();
    const auto decoded_base = Scalar<Bundle<BaseBundle>>::from(base_scalar_runtime, output_storage);
    CHECK(&decoded_base.type() == &derived_type);
    const auto decoded = scalar_cast<Bundle<DerivedBundle>>(decoded_base);
    CHECK(scalar_cast<i64>(decoded[0]).value() == 42);
    CHECK(scalar_cast<double>(decoded[1]).value() == 2.5);
}

TEST_CASE("portable hierarchical scalar names accept only registered compatible schemas",
          "[feature:scalar-storage][scalar:hierarchical][schema:named]") {
    auto memory = allocator{};
    const auto derived = bundle<DerivedBundle>(memory, i64{42}, 2.5);
    const auto &base_type = cpp_scalar_type<Bundle<BaseBundle>>();
    const auto &derived_type = static_cast<const ResolvedHierarchicalScalarType &>(
        cpp_scalar_type<Bundle<DerivedBundle>>());
    const auto derived_name = derived_type.schema().qualified_name();

    const auto base = ScalarValue<Bundle<BaseBundle>>{derived.view()};
    const auto encoded = encode_scalar_as(base.view(), base_type);
    const auto unknown_name = symbol{"tests.portable_buffer.Unknown"};
    const auto unknown_symbols = std::vector<std::pair<std::uint32_t, symbol>>{{derived_name.id(), unknown_name}};
    CHECK_THROWS_AS(decode_scalar(encoded, base_type, unknown_symbols), std::invalid_argument);

    const auto &unrelated_type = cpp_scalar_type<Bundle<UnrelatedBundle>>();
    const auto registered_symbols = std::vector<std::pair<std::uint32_t, symbol>>{{derived_name.id(), derived_name}};
    CHECK_THROWS_AS(decode_scalar(encoded, unrelated_type, registered_symbols), std::invalid_argument);
}

TEST_CASE("portable hierarchical scalars use a null name for exact and anonymous types",
          "[feature:scalar-storage][scalar:hierarchical][schema:unnamed]") {
    auto memory = allocator{};
    const auto exact = bundle<DerivedBundle>(memory, i64{42}, 2.5);
    const auto &exact_type = static_cast<const ResolvedHierarchicalScalarType &>(
        cpp_scalar_type<Bundle<DerivedBundle>>());
    const auto exact_encoded = encode_scalar(exact.view());
    auto exact_prefix_reader = util::buffer_reader{exact_encoded};
    CHECK(details::read_little_endian<std::uint32_t>(exact_prefix_reader) ==
          std::numeric_limits<std::uint32_t>::max());
    const auto exact_decoded = decode_scalar(exact_encoded, exact_type);
    CHECK(&exact_decoded.view().concrete_type() == &exact_type);

    const auto anonymous_fields = std::array{SchemaField{symbol{"value"}, &int64_type()}};
    const auto &anonymous_type = hierarchical_scalar_type(anonymous_schema(anonymous_fields));
    const auto &anonymous_runtime = static_cast<const HierarchicalScalarRuntimeType &>(
        resolve_default_scalar_runtime_type(anonymous_type));
    const auto source_value = ScalarValue<i64>{42};
    const auto source_view = source_value.view();
    auto erased_field = Scalar<>::from(source_view);
    const auto anonymous_value = ScalarValue<>::from_construction(
        anonymous_runtime,
        ScalarConstruction{&erased_field, [](void *context, const ScalarRuntimeType &runtime_type,
                                             void *destination, allocator &resource) {
            const auto &hierarchical = static_cast<const HierarchicalScalarRuntimeType &>(runtime_type);
            hierarchical.construct_fields_with(
                destination, resource,
                ScalarFieldConstruction{context, [](void *field_context, std::size_t,
                                                    const ScalarRuntimeType &field_runtime_type,
                                                    void *field_destination, allocator &field_resource) {
                    const auto &field = *static_cast<const Scalar<> *>(field_context);
                    field_runtime_type.construct_from_input(field_destination, details::scalar_data(field),
                                                            field_resource);
                    return true;
                }});
        }},
        memory);
    const auto anonymous_encoded = encode_scalar(anonymous_value.view());
    auto anonymous_prefix_reader = util::buffer_reader{anonymous_encoded};
    CHECK(details::read_little_endian<std::uint32_t>(anonymous_prefix_reader) ==
          std::numeric_limits<std::uint32_t>::max());
    const auto anonymous_decoded = decode_scalar(anonymous_encoded, anonymous_type);
    CHECK(&anonymous_decoded.view().concrete_type() == &anonymous_type);
    const auto anonymous_decoded_view = anonymous_decoded.view();
    const auto anonymous_decoded_value = Scalar<HIERARCHICAL>::from(anonymous_decoded_view);
    CHECK(scalar_cast<i64>(anonymous_decoded_value[0]).value() == 42);
}

TEST_CASE("local C++ schemas keep diagnostic names but cannot use portable serialization",
          "[feature:scalar-storage][scalar:hierarchical][schema:local]") {
    CHECK(details::cpp_schema_is_local<LocalBundle>());
    CHECK_FALSE(details::cpp_schema_is_local<BaseBundle>());

    auto memory = allocator{};
    const auto value = bundle<LocalBundle>(memory, i64{42});
    const auto &scalar_type = cpp_scalar_type<Bundle<LocalBundle>>();
    const auto &schema = static_cast<const ResolvedHierarchicalScalarType &>(scalar_type).schema();

    CHECK(schema.is_local_cpp_type());
    CHECK(schema.qualified_name() == symbol{"tests.portable_buffer.Local"});
    CHECK(TSB<LocalBundle>::type().schema().is_local_cpp_type());
    CHECK(TypeRegistry::instance().find_scalar_schema(schema.qualified_name()) == nullptr);
    CHECK_THROWS_AS(encode_scalar(value.view()), std::invalid_argument);

    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    auto release_symbols = util::scope_exit{[&]() noexcept { symbols.release(memory.memory_resource()); }};
    auto context = WireTickWriteContext{buffer_context, memory, symbols};
    context.write_scalar<symbol>(symbol{});
    context.write_scalar<i64>(42);
    writer.commit();

    CHECK_THROWS_AS(decode_scalar(encoded, scalar_type), std::invalid_argument);
}

TEST_CASE("native scalar visits retain and transfer owned values across chained blocks",
          "[feature:scalar-storage][scalar:string][storage:variable]") {
    constexpr auto prefix = std::array{std::byte{0x11}, std::byte{0x22}, std::byte{0x33}};
    const auto source = ScalarValue<string>{"native value in a later block"};

    auto buffer = util::buffer::chain(2);
    {
        auto writer = util::buffer_writer{buffer};
        auto context = ScalarBufferWriteContext{writer};
        context.write_bytes(prefix);
        context.write(ScalarValue<>{source.view()});
        writer.commit();
    }

    auto borrow_reader = util::buffer_reader{buffer};
    borrow_reader.consume(prefix.size());
    auto borrowed_text = std::string{};
    auto borrow_context = NativeTickReadContext{borrow_reader, false};
    borrow_context.visit_scalar<string>([&](Scalar<string> value, auto *) { borrowed_text = value.value(); });
    CHECK(borrowed_text == source.view().value());

    auto consume_reader = util::buffer_reader{buffer};
    consume_reader.consume(prefix.size());
    auto consumed_value = std::optional<ScalarValue<>>{};
    auto consume_context = NativeTickReadContext{consume_reader, true};
    consume_context.visit_scalar<string>([&](Scalar<string> value, auto *owned) {
        REQUIRE(owned != nullptr);
        CHECK(value.value() == source.view().value());
        consumed_value.emplace(std::move(*owned));
    });
    REQUIRE(consumed_value.has_value());
    CHECK(scalar_cast<string>(consumed_value->view()).value() == source.view().value());
}

TEST_CASE("portable symbols preserve null and empty values",
          "[feature:scalar-storage][scalar:symbol]") {
    const auto null_symbol = ScalarValue<symbol>{symbol{}};
    const auto empty_symbol = ScalarValue<symbol>{symbol{""}};
    const auto encoded_null = encode_scalar(null_symbol.view());
    const auto encoded_empty = encode_scalar(empty_symbol.view());

    const auto encode_id = [](std::uint32_t id) {
        return std::vector<std::byte>{static_cast<std::byte>(id), static_cast<std::byte>(id >> 8),
                                      static_cast<std::byte>(id >> 16), static_cast<std::byte>(id >> 24)};
    };
    CHECK(read_bytes(encoded_null) == encode_id(std::numeric_limits<std::uint32_t>::max()));
    CHECK(read_bytes(encoded_empty) == encode_id(symbol{""}.id()));
    const auto decoded_null = decode_scalar(encoded_null, symbol_type());
    const auto decoded_empty_value =
        decode_scalar(encoded_empty, symbol_type(), {{symbol{""}.id(), symbol{""}}});
    CHECK_FALSE(scalar_cast<symbol>(decoded_null.view()).value().has_value());
    const auto decoded_empty = scalar_cast<symbol>(decoded_empty_value.view()).value();
    CHECK(decoded_empty.has_value());
    CHECK(decoded_empty.text().empty());
}

TEST_CASE("portable scalar composites recursively encode nested tuple and list values",
          "[feature:scalar-storage][scalar:tuple][scalar:list][scalar:symbol]") {
    using Item = Tuple<i64, symbol>;
    using Value = List<Item>;
    const auto source = ScalarValue<Value>{std::array{std::pair{i64{7}, symbol{"alpha"}},
                                                      std::pair{i64{9}, symbol{"beta"}}}};
    const auto context_encoded = encode_scalar(source.view());
    const auto policy_encoded = encode_scalar_via_policy(source.view());
    CHECK(read_bytes(context_encoded) == read_bytes(policy_encoded));
    const auto decoded = decode_scalar(context_encoded, source.view().type(),
                                       {{symbol{"alpha"}.id(), symbol{"alpha"}},
                                        {symbol{"beta"}.id(), symbol{"beta"}}});
    const auto values = scalar_cast<Value>(decoded.view());

    REQUIRE(values.size() == 2);
    CHECK(values[0].get<0>().value() == 7);
    CHECK(values[0].get<1>().value() == symbol{"alpha"});
    CHECK(values[1].get<0>().value() == 9);
    CHECK(values[1].get<1>().value() == symbol{"beta"});
}

TEST_CASE("portable symbols resolve sender identifiers to local symbols",
          "[feature:scalar-storage][scalar:symbol][transition:replay]") {
    const auto sender = symbol{"wire.sender.symbol"};
    const auto local = symbol{"wire.receiver.symbol"};
    const auto sender_value = ScalarValue<symbol>{sender};
    const auto encoded = encode_scalar(sender_value.view());

    const auto decoded = decode_scalar(encoded, symbol_type(), {{sender.id(), local}});
    CHECK(scalar_cast<symbol>(decoded.view()).value() == local);
    CHECK_THROWS_AS(decode_scalar(encoded, symbol_type()), std::invalid_argument);
}

TEST_CASE("wire scalar provider hooks collect and resolve nested symbols",
          "[feature:scalar-storage][scalar:symbol][declaration:provider][transition:replay]") {
    REQUIRE(register_provider_operations());
    const auto sender = symbol{"wire.provider.sender"};
    const auto local = symbol{"wire.provider.receiver"};
    const auto value = ScalarValue<SymbolProviderScalar>{SymbolProviderValue{91, sender}};
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    auto release_symbols = util::scope_exit{[&]() noexcept { symbols.release(memory.memory_resource()); }};
    auto context = WireTickWriteContext{buffer_context, memory, symbols};
    context.write_scalar(value.view());
    writer.commit();

    REQUIRE(symbols.size() == 1);
    CHECK(symbols.contains(sender));
    const auto decoded = decode_scalar(encoded, cpp_scalar_type<SymbolProviderScalar>(), {{sender.id(), local}});
    const auto result = scalar_cast<SymbolProviderScalar>(decoded.view()).value();
    CHECK(result.number == 91);
    CHECK(result.name == local);
}

TEST_CASE("wire replay advances between list entries at field boundaries",
          "[feature:time-series-storage][scalar:buffer][transition:replay]") {
    const auto make_entry = [](std::span<const std::byte> bytes) {
        auto entry = util::buffer::contiguous(bytes.size());
        auto writer = util::buffer_writer{entry};
        writer.write_bytes(bytes);
        writer.commit();
        return entry;
    };
    const auto time = EvaluationTime{std::chrono::microseconds{1}};
    auto input_time = TimeSeriesState{};
    input_time.publish(time);
    const auto input_value = i64{0x12345678};
    const auto input = In<TS<i64>>{input_time, &input_value, true};
    auto encoded = util::buffer::contiguous(32);
    auto memory = allocator{};
    auto symbol_set = util::hash_set<symbol, details::SymbolIdHash>{};
    auto writer = WireTimeSeriesTickWriter{encoded, memory};
    REQUIRE(writer.write(input, time, symbol_set));
    const auto encoded_bytes = encoded.bytes();
    REQUIRE(encoded_bytes.size() == 1 + sizeof(std::uint64_t));
    const auto fields = ScalarValue<List<buffer>>{
        std::array{make_entry(encoded_bytes.first(1)), make_entry(encoded_bytes.subspan(1))}};
    const auto resolver = SymbolResolver{nullptr, [](void *, std::uint32_t) -> symbol {
                                             throw std::invalid_argument{"unexpected symbol resolution"};
                                         }};
    auto context = WireTickReadContext{Scalar<List<buffer>>::from(fields), memory, resolver};
    auto output_time = TimeSeriesState{};
    auto output_value = i64{};
    auto output_state = OutputState{cpp_time_series_runtime_type<TS<i64>>()};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_value, evaluation_time);
    auto output = Out<TS<i64>>{TimeSeriesOutputBinding{output_state}};
    auto replay = details::TimeSeriesTickReplay<details::WireTickEncoding>{
        context, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};

    replay.apply_erased(TS<i64>::type(), output);
    CHECK(output_value == input_value);
    CHECK_FALSE(context.has_remaining());
}

TEST_CASE("wire scalar payloads cannot cross list entries",
          "[feature:time-series-storage][scalar:buffer][transition:replay]") {
    const auto make_entry = [](std::span<const std::byte> bytes) {
        auto entry = util::buffer::contiguous(bytes.size());
        auto writer = util::buffer_writer{entry};
        writer.write_bytes(bytes);
        writer.commit();
        return entry;
    };
    const auto time = EvaluationTime{std::chrono::microseconds{1}};
    auto input_time = TimeSeriesState{};
    input_time.publish(time);
    const auto input_value = i64{0x12345678};
    const auto input = In<TS<i64>>{input_time, &input_value, true};
    auto encoded = util::buffer::contiguous(32);
    auto memory = allocator{};
    auto symbol_set = util::hash_set<symbol, details::SymbolIdHash>{};
    auto writer = WireTimeSeriesTickWriter{encoded, memory};
    REQUIRE(writer.write(input, time, symbol_set));
    const auto encoded_bytes = encoded.bytes();
    REQUIRE(encoded_bytes.size() == 1 + sizeof(std::uint64_t));
    const auto scalar_bytes = encoded_bytes.subspan(1);
    const auto entries = ScalarValue<List<buffer>>{
        std::array{make_entry(encoded_bytes.first(1)), make_entry(scalar_bytes.first(4)),
                   make_entry(scalar_bytes.subspan(4))}};
    const auto resolver = SymbolResolver{nullptr, [](void *, std::uint32_t) -> symbol {
                                             throw std::invalid_argument{"unexpected symbol resolution"};
                                         }};
    auto context = WireTickReadContext{Scalar<List<buffer>>::from(entries), memory, resolver};
    auto output_time = TimeSeriesState{};
    auto output_value = i64{};
    auto output_state = OutputState{cpp_time_series_runtime_type<TS<i64>>()};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_value, evaluation_time);
    auto output = Out<TS<i64>>{TimeSeriesOutputBinding{output_state}};
    auto replay = details::TimeSeriesTickReplay<details::WireTickEncoding>{
        context, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};

    CHECK_THROWS_AS(replay.apply_erased(TS<i64>::type(), output), std::out_of_range);
}

TEST_CASE("portable scalar codecs use runtime-class handlers before semantic handlers",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    provider_counts() = {};

    using Nested = Tuple<RuntimeScalar, SemanticScalar>;
    const auto source = ScalarValue<Nested>{std::tuple{RuntimeValue{42}, SemanticValue{84}}};
    const auto decoded = decode_scalar(encode_scalar(source.view()), source.view().type());
    const auto result = scalar_cast<Nested>(decoded.view());

    CHECK(result.get<0>().value().number == 42);
    CHECK(result.get<1>().value().number == 84);
    CHECK(provider_counts().runtime_writes == 1);
    CHECK(provider_counts().runtime_reads == 1);
    CHECK(provider_counts().semantic_writes == 1);
    CHECK(provider_counts().semantic_reads == 1);
}

TEST_CASE("wire typed extension views preserve their runtime representation",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    provider_counts() = {};

    using ProviderValue = test_scalar_provider::value;
    const auto storage = test_scalar_provider::immutable_snapshot_storage{.number = 57};
    const auto source = Scalar<ProviderValue>::from(test_scalar_provider::immutable_snapshot_runtime_type(), &storage);
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    auto context = WireTickWriteContext{buffer_context, memory, symbols};
    context.write_scalar(source);
    writer.commit();

    auto list_value = ScalarValue<List<buffer>>{std::array{encoded}};
    const auto resolver = SymbolResolver{nullptr, [](void *, std::uint32_t) -> symbol {
                                             throw std::invalid_argument{"unexpected symbol resolution"};
                                         }};
    auto read_context = WireTickReadContext{Scalar<List<buffer>>::from(list_value), memory, resolver};
    read_context.next_field();
    CHECK(read_context.read_integer<std::uint8_t>() == 0xd1);
    CHECK(read_context.read_integer<int>() == 57);
    CHECK(read_context.reader().readable().empty());
    CHECK(provider_counts().provider_view_writes == 1);
}

TEST_CASE("wire raw extension values use registered wire handlers",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    provider_counts() = {};

    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
    auto context = WireTickWriteContext{buffer_context, memory, symbols};
    context.write_scalar<RuntimeScalar>(RuntimeValue{73});
    writer.commit();

    const auto decoded = decode_scalar(encoded, cpp_scalar_type<RuntimeScalar>());
    CHECK(scalar_cast<RuntimeScalar>(decoded.view()).value().number == 73);
    CHECK(provider_counts().runtime_writes == 1);
    CHECK(provider_counts().runtime_reads == 1);
    CHECK(provider_counts().semantic_writes == 0);
    CHECK(provider_counts().semantic_reads == 0);
}

TEST_CASE("native raw extension values use registered native handlers",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    provider_counts() = {};

    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto context = NativeTickWriteContext{buffer_context, memory};
    context.write_scalar<RuntimeScalar>(RuntimeValue{91});
    writer.commit();

    auto reader = util::buffer_reader{encoded};
    auto read_context = NativeTickReadContext{reader, false};
    auto decoded_number = std::uint32_t{};
    read_context.visit_scalar<RuntimeScalar>([&](Scalar<RuntimeScalar> value, auto *) {
        decoded_number = value.value().number;
    });

    CHECK(decoded_number == 91);
    CHECK(reader.readable().empty());
    CHECK(provider_counts().native_writes == 1);
    CHECK(provider_counts().native_reads == 1);
}

TEST_CASE("consuming native scalar reads select semantic discard after a runtime-class read",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    provider_counts() = {};

    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto write_context = NativeTickWriteContext{buffer_context, memory};
    write_context.write_scalar<RuntimeScalar>(RuntimeValue{91});
    writer.commit();

    auto reader = util::buffer_reader{encoded};
    auto read_context = NativeTickReadContext{reader, true};
    read_context.visit_scalar<RuntimeScalar>([](Scalar<RuntimeScalar> value, auto *) {
        CHECK(value.value().number == 91);
    });

    CHECK(reader.readable().empty());
    CHECK(provider_counts().native_reads == 1);
    CHECK(provider_counts().native_discards == 1);
}

TEST_CASE("native enum reads select class discard after an exact read-only record",
          "[feature:scalar-storage][scalar:enum][declaration:runtime]") {
    static const auto registered = [] {
        auto operations = ScalarBufferOperations::for_read<PartialNativeEnum>(
            [](const ScalarType &type, util::buffer_reader &reader, auto consume) {
                CHECK(&type == &cpp_scalar_type<PartialNativeEnum>());
                const auto value = static_cast<PartialNativeEnum>(reader.read<std::uint32_t>());
                consume(Scalar<PartialNativeEnum>::from(value));
            });
        return ScalarDispatch<ScalarBufferOperations>::instance().add(
            cpp_scalar_type<PartialNativeEnum>(), std::move(operations));
    }();
    REQUIRE(registered);

    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto write_context = NativeTickWriteContext{buffer_context, memory};
    write_context.write_scalar<PartialNativeEnum>(PartialNativeEnum::VALUE);
    writer.commit();

    auto reader = util::buffer_reader{encoded};
    SECTION("typed read") {
        auto read_context = NativeTickReadContext{reader, true};
        read_context.visit_scalar<PartialNativeEnum>([](Scalar<PartialNativeEnum> value, auto *) {
            CHECK(value.value() == PartialNativeEnum::VALUE);
        });
    }
    SECTION("erased read") {
        CHECK(details::TimeSeriesTickScalarRead::visit(
            reader, cpp_scalar_type<PartialNativeEnum>(), [](Scalar<> value) {
                CHECK(scalar_cast<PartialNativeEnum>(value).value() == PartialNativeEnum::VALUE);
            }, true));
    }
    CHECK(reader.readable().empty());
}

TEST_CASE("scalar encoding preserves the declared type after partial runtime registrations",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    class EncodingType final : public ScalarType {
      public:
        explicit EncodingType(const EncodingType *base = nullptr) : base_{base} {}
        bool is_resolved() const noexcept override { return true; }
        const Type &resolve(const TypeMap &) const override { return *this; }
        bool do_match(const Type &supplied, TypeMap &) const override {
            const auto *actual = dynamic_cast<const EncodingType *>(&supplied);
            return actual != nullptr && (actual == this || actual->base_ == this);
        }

      private:
        const EncodingType *base_;
    };
    using Runtime = details::CppScalarRuntimeTypeBase<SemanticScalar, ScalarRuntimeType>;
    static const auto &declared = TypeRegistry::instance().register_owned(std::make_unique<EncodingType>());
    static const auto &actual = TypeRegistry::instance().register_owned(std::make_unique<EncodingType>(&declared));
    static const auto runtime = Runtime{actual};
    static const auto registered = [] {
        auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
        auto partial = ScalarBufferOperations{};
        partial.set_project([](Scalar<>, ScalarBufferProjectionContext &) {});
        auto declared_operations = ScalarBufferOperations{};
        declared_operations.set_write([](Scalar<>, ScalarBufferWriteContext &writer, allocator &) {
            writer.write(std::uint8_t{0xb1});
        });
        declared_operations.set_wire_write([](Scalar<>, WireTickWriteContext &writer, allocator &) {
            writer.write_integer(std::uint8_t{0xb2});
        });
        auto actual_operations = ScalarBufferOperations{};
        actual_operations.set_write([](Scalar<>, ScalarBufferWriteContext &writer, allocator &) {
            writer.write(std::uint8_t{0xa1});
        });
        actual_operations.set_wire_write([](Scalar<>, WireTickWriteContext &writer, allocator &) {
            writer.write_integer(std::uint8_t{0xa2});
        });
        return dispatch.add(runtime, ScalarBufferOperations{}) && dispatch.add<Runtime>(std::move(partial)) &&
               dispatch.add(declared, std::move(declared_operations)) &&
               dispatch.add(actual, std::move(actual_operations));
    }();
    REQUIRE(registered);
    REQUIRE(declared.accepts(actual));
    CHECK_FALSE(actual.accepts(declared));

    const auto storage = SemanticValue{73};
    const auto value = Scalar<>::from(runtime, &storage);
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    SECTION("native") {
        auto context = NativeTickWriteContext{buffer_context, memory};
        context.write_scalar(value, declared);
        writer.commit();
        CHECK(read_bytes(encoded) == std::vector{std::byte{0xb1}});
    }
    SECTION("wire") {
        auto symbols = util::hash_set<symbol, details::SymbolIdHash>{};
        auto release_symbols = util::scope_exit{[&]() noexcept { symbols.release(memory.memory_resource()); }};
        auto context = WireTickWriteContext{buffer_context, memory, symbols};
        context.write_scalar(value, declared);
        writer.commit();
        CHECK(read_bytes(encoded) == std::vector{std::byte{0xb2}});
    }
}

TEST_CASE("native scalar discard rejects a custom encoding without cleanup before advancing",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    struct ReadValue { i64 number; };
    struct WriteValue { i64 number; };
    using ReadScalar = Opaque<ReadValue>;
    using WriteScalar = Opaque<WriteValue>;
    static const auto registered = [] {
        auto read = ScalarBufferOperations::for_read<ReadScalar>(
            [](const ScalarType &, util::buffer_reader &reader, auto consume) {
                const auto value = ReadValue{reader.read_raw<i64>()};
                consume(Scalar<ReadScalar>::from(value));
            });
        auto write = ScalarBufferOperations{};
        write.set_write<WriteScalar>([](Scalar<WriteScalar> value, ScalarBufferWriteContext &writer, allocator &) {
            const auto number = value.value().number;
            writer.write_bytes(std::as_bytes(std::span{&number, std::size_t{1}}));
        });
        auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
        return dispatch.add(cpp_scalar_type<ReadScalar>(), std::move(read)) &&
               dispatch.add(cpp_scalar_type<WriteScalar>(), std::move(write));
    }();
    REQUIRE(registered);

    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    const auto number = i64{73};
    writer.write_bytes(std::as_bytes(std::span{&number, std::size_t{1}}));
    writer.commit();
    auto reader = util::buffer_reader{encoded};

    SECTION("typed read-only encoding") {
        auto context = NativeTickReadContext{reader, true};
        CHECK_THROWS_AS(context.discard_scalar<ReadScalar>(), std::invalid_argument);
    }
    SECTION("typed write-only encoding") {
        auto context = NativeTickReadContext{reader, true};
        CHECK_THROWS_AS(context.discard_scalar<WriteScalar>(), std::invalid_argument);
    }
    SECTION("erased read-only encoding") {
        auto discard = details::TimeSeriesTickDiscard{reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};
        CHECK_THROWS_AS(discard.discard_scalar(cpp_scalar_type<ReadScalar>()), std::invalid_argument);
    }
    SECTION("erased write-only encoding") {
        auto discard = details::TimeSeriesTickDiscard{reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};
        CHECK_THROWS_AS(discard.discard_scalar(cpp_scalar_type<WriteScalar>()), std::invalid_argument);
    }
    CHECK(reader.read_raw<i64>() == 73);
    CHECK(reader.readable().empty());
}

TEST_CASE("native scalar discard retains owning fallback when only wire actions are registered",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    const auto source = ScalarValue<SemanticScalar>{SemanticValue{73}};
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto write_context = NativeTickWriteContext{buffer_context, memory};
    write_context.write_scalar(source.view());
    writer.commit();

    auto reader = util::buffer_reader{encoded};
    SECTION("typed") {
        auto context = NativeTickReadContext{reader, true};
        context.discard_scalar<SemanticScalar>();
    }
    SECTION("erased") {
        auto discard = details::TimeSeriesTickDiscard{reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};
        discard.discard_scalar(cpp_scalar_type<SemanticScalar>());
    }
    CHECK(reader.readable().empty());
}

TEST_CASE("portable scalar decoding rejects truncated and invalid payloads",
          "[feature:scalar-storage][scalar:i64]") {
    auto short_payload = util::buffer::chain(2);
    auto short_writer = util::buffer_writer{short_payload};
    const auto short_bytes = std::array{std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
    short_writer.write_bytes(short_bytes);
    short_writer.commit();
    CHECK_THROWS(decode_scalar(short_payload, int64_type()));

    auto invalid_bool = util::buffer::chain(1);
    auto bool_writer = util::buffer_writer{invalid_bool};
    const auto invalid_value = std::array{std::byte{0x02}};
    bool_writer.write_bytes(invalid_value);
    bool_writer.commit();
    CHECK_THROWS_AS(decode_scalar(invalid_bool, bool_type()), std::invalid_argument);

    auto truncated_text = util::buffer::chain(2);
    auto text_writer = util::buffer_writer{truncated_text};
    auto text_buffer_writer = ScalarBufferWriteContext{text_writer};
    details::write_little_endian(text_buffer_writer, std::uint32_t{4});
    text_writer.write_bytes(std::array{std::byte{0x78}});
    text_writer.commit();
    CHECK_THROWS_AS(decode_scalar(truncated_text, string_type()), std::invalid_argument);

    auto oversized_list = util::buffer::chain(2);
    auto list_writer = util::buffer_writer{oversized_list};
    auto list_buffer_writer = ScalarBufferWriteContext{list_writer};
    details::write_little_endian(list_buffer_writer, std::numeric_limits<std::uint32_t>::max());
    list_writer.commit();
    CHECK_THROWS_AS(decode_scalar(oversized_list, cpp_scalar_type<List<i64>>()), std::invalid_argument);
}
