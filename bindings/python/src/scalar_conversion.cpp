#include <hg/python/scalar_conversion.hpp>

#include "dict_view.hpp"
#include <hg/python/type_descriptor.hpp>

#include <hg/python/object.hpp>
#include <hg/allocator.hpp>

#include <hg/scalar/dispatch.hpp>
#include <nanobind/stl/string.h>

#include <hg/scalar/builtins.hpp>
#include <hg/scalar/bytes.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/buffer.hpp>
#include <hg/scalar/details/string_storage.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/scalar/enum/runtime_type.hpp>
#include <hg/scalar/enum/scalar.hpp>
#include <hg/scalar/enum/scalar_type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/set/runtime_type.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/struct/scalar_type.hpp>
#include <hg/scalar/tuple/runtime_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/scalar/inference.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_of.hpp>
#include <hg/type/time_series_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/util/hash_dictionary.hpp>
#include <hg/util/scope_exit.hpp>

#include <hg/python/chrono.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hg::python {
namespace {

using details::SharedStorageFinalReleaseHook;
using details::SharedStorageView;
using PythonDirectScalarConstructor = void (*)(nanobind::handle, const ScalarRuntimeType &, void *, allocator &,
                                               const PythonScalarConversions &);
constexpr auto python_sequence_inference_sample_size = std::size_t{16};

ScalarValue<> from_python_enum_value(nanobind::handle value, allocator &memory,
                                     const PythonScalarConversions &conversions);

struct BytesExporter {
    ScalarValue<bytes> value;
};

int bytes_exporter_getbuffer(PyObject *self, Py_buffer *view, int flags) noexcept {
    auto *exporter = nanobind::inst_ptr<BytesExporter>(nanobind::handle{self});
    const auto value = exporter->value.view().value();
    if (value.size() > static_cast<std::size_t>(PY_SSIZE_T_MAX)) {
        PyErr_SetString(PyExc_OverflowError, "HG bytes are too large for Python");
        return -1;
    }

    return PyBuffer_FillInfo(view, self, const_cast<std::byte *>(value.data()),
                             static_cast<Py_ssize_t>(value.size()), 1, flags);
}

PyType_Slot bytes_exporter_slots[] = {
    {Py_bf_getbuffer, reinterpret_cast<void *>(bytes_exporter_getbuffer)},
    {0, nullptr},
};

class PythonObjectScalarType final : public ScalarType {
  public:
    VISITOR_SUPPORT()

    PythonObjectScalarType(std::vector<const ScalarType *> bases, bool hashable, util::symbol qualified_name,
                           const PythonObjectScalarType *generic_origin = nullptr,
                           std::vector<const Type *> template_arguments = {},
                           std::vector<std::vector<const Type *>> template_argument_constraints = {},
                           std::unique_ptr<PythonCollectionSource> source_shape = {})
        : bases_{std::move(bases)}, hashable_{hashable}, qualified_name_{qualified_name},
          generic_origin_{generic_origin},
          template_arguments_{std::move(template_arguments)},
          template_argument_constraints_{std::move(template_argument_constraints)},
          source_shape_{std::move(source_shape)} {}

    bool is_resolved() const noexcept override {
        return std::ranges::all_of(template_arguments_, [](const auto *argument) { return argument->is_resolved(); });
    }
    const Type &resolve(const TypeMap &type_map) const override {
        if (is_resolved()) {
            return *this;
        }

        auto resolved_arguments = std::vector<const Type *>{};
        resolved_arguments.reserve(template_arguments_.size());
        for (const auto *argument : template_arguments_) {
            resolved_arguments.push_back(&argument->resolve(type_map));
        }

        return scalar_conversions().resolve_python_generic_type(*this, resolved_arguments);
    }
    bool supports_value_covariance() const noexcept override { return true; }
    bool supports_equality() const noexcept override { return true; }
    bool supports_hash() const noexcept override { return hashable_; }
    void for_each_child_type(void *context, ChildVisitor visitor) const override {
        for (const auto *argument : template_arguments_) {
            visitor(context, *argument);
        }
    }

    bool accepts_type(const ScalarType &supplied) const noexcept {
        if (&supplied == this) {
            return true;
        }
        if (typeid(supplied) != typeid(PythonObjectScalarType)) {
            return false;
        }

        const auto &derived = static_cast<const PythonObjectScalarType &>(supplied);
        if (generic_origin_ != nullptr) {
            return derived.generic_origin_ == generic_origin_ &&
                   derived.template_arguments_ == template_arguments_;
        }
        return std::ranges::find(derived.bases_, this) != derived.bases_.end();
    }

    bool accepts_python_value_type(const ScalarType &supplied) const noexcept {
        if (accepts_type(supplied)) {
            return true;
        }
        return generic_origin_ != nullptr && generic_origin_->accepts_type(supplied);
    }

    bool is_specialized() const noexcept { return generic_origin_ != nullptr; }
    const PythonObjectScalarType *generic_origin() const noexcept { return generic_origin_; }
    std::span<const Type *const> template_arguments() const noexcept { return template_arguments_; }
    std::span<const std::vector<const Type *>> template_argument_constraints() const noexcept {
        return template_argument_constraints_;
    }
    const PythonCollectionSource *source_shape() const noexcept { return source_shape_.get(); }
    std::span<const ScalarType *const> bases() const noexcept { return bases_; }
    const Schema *dataclass_schema() const noexcept { return dataclass_schema_; }
    void set_dataclass_schema(const Schema &schema) const {
        if (dataclass_schema_ != nullptr && dataclass_schema_ != &schema) {
            throw std::logic_error{"a Python dataclass scalar already has a different schema"};
        }
        dataclass_schema_ = &schema;
    }

    void append_qualified_name(std::string &result) const override {
        result += qualified_name_.text();
        if (generic_origin_ == nullptr) {
            return;
        }

        result += '<';
        for (auto index = std::size_t{}; index < template_arguments_.size(); ++index) {
            if (index != 0) {
                result += ',';
            }
            result += template_arguments_[index]->format_qualified_name();
        }
        result += '>';
    }

  protected:
    bool do_match(const Type &supplied, TypeMap &type_map) const override {
        const auto *scalar = type_cast<ScalarType>(&supplied);
        if (scalar == nullptr || typeid(*scalar) != typeid(PythonObjectScalarType)) {
            return false;
        }

        if (generic_origin_ == nullptr) {
            return accepts_type(*scalar);
        }

        const auto &generic = static_cast<const PythonObjectScalarType &>(*scalar);
        const auto *supplied_origin = generic.generic_origin_ == nullptr ? &generic : generic.generic_origin_;
        if (supplied_origin != generic_origin_ || generic.template_arguments_.size() != template_arguments_.size()) {
            return false;
        }

        auto trial_type_map = type_map.overlay();
        for (auto index = std::size_t{}; index < template_arguments_.size(); ++index) {
            const auto *expected_argument = template_arguments_[index];
            const auto *supplied_argument = generic.template_arguments_[index];
            if (expected_argument->is_resolved()) {
                if (expected_argument != supplied_argument) {
                    return false;
                }
            } else if (!expected_argument->match(*supplied_argument, trial_type_map) ||
                       &expected_argument->resolve(trial_type_map) != supplied_argument) {
                return false;
            }
            const auto &constraints = template_argument_constraints_[index];
            if (!constraints.empty() && !std::ranges::any_of(constraints, [&](const auto *alternative) {
                    auto constraint_type_map = trial_type_map.overlay();
                    return alternative->match(*supplied_argument, constraint_type_map);
                })) {
                return false;
            }
        }
        type_map.apply(std::move(trial_type_map));
        return true;
    }

  private:
    std::vector<const ScalarType *> bases_;
    bool hashable_;
    util::symbol qualified_name_;
    const PythonObjectScalarType *generic_origin_;
    std::vector<const Type *> template_arguments_;
    std::vector<std::vector<const Type *>> template_argument_constraints_;
    std::unique_ptr<PythonCollectionSource> source_shape_;
    mutable const Schema *dataclass_schema_{};
};

// Use the process heap because copied scalar handles can outlive any one graph allocator.
class PythonObjectStorage {
  public:
    explicit PythonObjectStorage(PyObject *value) : value_{value} {
        auto gil = nanobind::gil_scoped_acquire{};
        Py_INCREF(value_);
    }

    PythonObjectStorage(const PythonObjectStorage &) = delete;
    PythonObjectStorage &operator=(const PythonObjectStorage &) = delete;

    PyObject *value() const noexcept { return value_; }

    void retain() noexcept {
        if (references_.fetch_add(1, std::memory_order_relaxed) == 0) {
            std::terminate();
        }
    }

    void release() noexcept {
        if (references_.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            return;
        }

        auto *value = value_;
        delete this;
        Object::release_reference(value);
    }

  private:
    std::atomic_size_t references_{1};
    PyObject *value_;
};

class PythonObjectScalarRuntimeType final : public ScalarRuntimeType {
  public:
    explicit PythonObjectScalarRuntimeType(const PythonObjectScalarType &type)
        : ScalarRuntimeType{type, sizeof(PythonObjectStorage *), alignof(PythonObjectStorage *), false, true, true,
                            shared_handle_flag},
          object_type_{type} {}

    bool accepts_input(const ScalarRuntimeType &source) const noexcept override {
        return object_type_.accepts_type(source.type());
    }

    const ScalarType &concrete_type(const details::ScalarData &value) const override {
        if (object_type_.is_specialized()) {
            return object_type_;
        }

        auto *object = python_object(value);
        if (object == nullptr) {
            return type();
        }

        auto gil = nanobind::gil_scoped_acquire{};
        return scalar_conversions().type_from_python(nanobind::handle{object}.type());
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<PythonObjectStorage **>(destination), nullptr);
    }

    void construct_from_value(void *destination, const void *value, allocator &) const override {
        std::construct_at(static_cast<PythonObjectStorage **>(destination),
                          new PythonObjectStorage{*static_cast<PyObject *const *>(value)});
    }

    void copy_construct(void *destination, const void *source, allocator &) const override {
        auto *value = *static_cast<PythonObjectStorage *const *>(source);
        if (value != nullptr) {
            value->retain();
        }
        std::construct_at(static_cast<PythonObjectStorage **>(destination), value);
    }

    void do_construct_from_input(void *destination, const details::ScalarData &source,
                                 allocator &) const override {
        auto *value = storage(source.mode(), source.data_word());
        if (value != nullptr) {
            value->retain();
        }
        std::construct_at(static_cast<PythonObjectStorage **>(destination), value);
    }

    void do_assign_from_input(void *destination, const details::ScalarData &source) const override {
        auto *replacement = storage(source.mode(), source.data_word());
        if (replacement != nullptr) {
            replacement->retain();
        }
        auto *previous = std::exchange(*static_cast<PythonObjectStorage **>(destination), replacement);
        if (previous != nullptr) {
            previous->release();
        }
    }

    std::size_t hash(ScalarDataMode mode, std::uintptr_t data) const override {
        auto *value = storage(mode, data);
        if (value == nullptr) {
            throw std::logic_error{"cannot hash an empty Python scalar"};
        }

        auto gil = nanobind::gil_scoped_acquire{};
        const auto hash = PyObject_Hash(value->value());
        if (hash == -1 && PyErr_Occurred() != nullptr) {
            nanobind::raise_python_error();
        }
        return static_cast<std::size_t>(hash);
    }

    bool equals(ScalarDataMode mode, std::uintptr_t data, const details::ScalarData &other) const override {
        const auto &other_runtime_type = other.runtime_type();
        if (typeid(other_runtime_type) != typeid(PythonObjectScalarRuntimeType)) {
            return false;
        }

        auto *left = storage(mode, data);
        auto *right = storage(other.mode(), other.data_word());
        if (left == nullptr || right == nullptr) {
            return left == right;
        }

        auto gil = nanobind::gil_scoped_acquire{};
        const auto equal = PyObject_RichCompareBool(left->value(), right->value(), Py_EQ);
        if (equal < 0) {
            nanobind::raise_python_error();
        }
        return equal != 0;
    }

    std::size_t hash(const void *value) const override {
        return hash(ScalarDataMode::stored_view, reinterpret_cast<std::uintptr_t>(value));
    }

    bool equals(const void *value, const details::ScalarData &other) const override {
        return equals(ScalarDataMode::stored_view, reinterpret_cast<std::uintptr_t>(value), other);
    }

    void destroy(void *value, allocator &) const noexcept override {
        auto *storage_value = std::exchange(*static_cast<PythonObjectStorage **>(value), nullptr);
        if (storage_value != nullptr) {
            storage_value->release();
        }
    }

    details::ScalarData borrow_shared(const void *storage) const noexcept override {
        const auto *value = static_cast<PythonObjectStorage *const *>(storage);
        return { *this, reinterpret_cast<std::uintptr_t>(*value), ScalarDataMode::shared_view };
    }

    const ScalarRuntimeType *retain_shared(const details::ScalarData &source,
                                           std::uintptr_t &data) const noexcept override {
        auto *value = storage(source.mode(), source.data_word());
        if (value == nullptr) {
            data = 0;
            return this;
        }
        value->retain();
        data = reinterpret_cast<std::uintptr_t>(value);
        return this;
    }

    void release_shared(std::uintptr_t data) const noexcept override {
        auto *value = reinterpret_cast<PythonObjectStorage *>(data);
        if (value != nullptr) {
            value->release();
        }
    }

    PyObject *python_object(const details::ScalarData &value) const noexcept {
        auto *storage_value = storage(value.mode(), value.data_word());
        return storage_value == nullptr ? nullptr : storage_value->value();
    }

  private:
    static PythonObjectStorage *storage(ScalarDataMode mode, std::uintptr_t data) noexcept {
        if (mode == ScalarDataMode::shared_view || mode == ScalarDataMode::shared_value) {
            return reinterpret_cast<PythonObjectStorage *>(data);
        }
        return *reinterpret_cast<PythonObjectStorage *const *>(data);
    }

    bool equals_same_type(const void *value, const details::ScalarData &other) const override {
        return equals(ScalarDataMode::stored_view, reinterpret_cast<std::uintptr_t>(value), other);
    }

    const PythonObjectScalarType &object_type_;
};

struct PythonCollectionSourceKey {
    const ScalarType *python_type;
    std::vector<const ScalarType *> items;
    std::vector<std::pair<const ScalarType *, const ScalarType *>> dictionary_entries;
    const ScalarType *homogeneous_item_type{};

    bool operator==(const PythonCollectionSourceKey &) const noexcept = default;
};

struct PythonCollectionSourceKeyHash {
    std::size_t operator()(const PythonCollectionSourceKey &key) const noexcept {
        const auto combine = [](std::size_t seed, std::size_t value) {
            return seed ^ (value + std::size_t{0x9e3779b9} + (seed << 6) + (seed >> 2));
        };
        auto result = std::hash<const ScalarType *>{}(key.python_type);
        for (const auto *item : key.items) {
            result = combine(result, std::hash<const ScalarType *>{}(item));
        }
        for (const auto &[key_type, value_type] : key.dictionary_entries) {
            result = combine(result, std::hash<const ScalarType *>{}(key_type));
            result = combine(result, std::hash<const ScalarType *>{}(value_type));
        }
        result = combine(result, std::hash<const ScalarType *>{}(key.homogeneous_item_type));
        return result;
    }
};

struct PythonCollectionInference {
    static const ScalarInferenceOperations &operations() noexcept;
    static void register_for_python_type(const ScalarRuntimeType &runtime_type, PyObject *python_type);

    static bool infer_value(nanobind::handle value, const Type &expected, TypeMap &type_map,
                            const PythonScalarConversions &conversions);
    static std::optional<bool> infer_source_type(const ScalarType &source_descriptor,
                                                 const PythonCollectionSource &source, const Type &expected,
                                                 TypeMap &type_map);
    static std::optional<bool> infer_scalar_source_type(const ScalarType &source_descriptor,
                                                        const ScalarType &python_type, const Type &expected,
                                                        TypeMap &type_map);
    static std::optional<bool> infer_type(const ScalarType &source, const ScalarType &target, TypeMap &type_map);
    static bool infer(Scalar<> source, const ScalarType &target, TypeMap &type_map);
    static ScalarValue<> convert(Scalar<> source, const ScalarType &target, allocator &memory);
};

bool PythonCollectionInference::infer_value(nanobind::handle value, const Type &expected, TypeMap &type_map,
                                            const PythonScalarConversions &conversions) {
    if (const auto *list = type_cast<ListScalarType>(&expected)) {
        if (PyTuple_Check(value.ptr()) == 0 && PyList_Check(value.ptr()) == 0) {
            return false;
        }
        auto candidate_type_map = type_map.overlay();
        const auto size = PySequence_Size(value.ptr());
        if (size < 0) {
            nanobind::raise_python_error();
        }
        const auto sample_size = std::min(size, static_cast<Py_ssize_t>(python_sequence_inference_sample_size));
        for (auto index = Py_ssize_t{}; index < sample_size; ++index) {
            auto item = nanobind::steal<nanobind::object>(PySequence_GetItem(value.ptr(), index));
            if (!item) {
                nanobind::raise_python_error();
            }
            if (!infer_value(item, list->item_type(), candidate_type_map, conversions)) {
                return false;
            }
        }
        type_map.apply(std::move(candidate_type_map));
        return true;
    }

    if (const auto *set = type_cast<SetScalarType>(&expected)) {
        if (PySet_Check(value.ptr()) == 0 && PyFrozenSet_Check(value.ptr()) == 0) {
            return false;
        }
        auto candidate_type_map = type_map.overlay();
        for (const auto item : nanobind::borrow<nanobind::iterable>(value)) {
            if (!infer_value(item, set->item_type(), candidate_type_map, conversions)) {
                return false;
            }
        }
        type_map.apply(std::move(candidate_type_map));
        return true;
    }

    if (const auto *dictionary = type_cast<DictScalarType>(&expected)) {
        if (PyMapping_Check(value.ptr()) == 0) {
            return false;
        }
        auto candidate_type_map = type_map.overlay();
        auto items = nanobind::steal<nanobind::object>(PyMapping_Items(value.ptr()));
        if (!items) {
            if (PyErr_ExceptionMatches(PyExc_AttributeError) != 0) {
                PyErr_Clear();
                return false;
            }
            nanobind::raise_python_error();
        }
        for (const auto item : nanobind::borrow<nanobind::iterable>(items)) {
            const auto pair = nanobind::cast<nanobind::tuple>(item);
            if (!infer_value(pair[0], dictionary->key_type(), candidate_type_map, conversions) ||
                !infer_value(pair[1], dictionary->mapped_type(), candidate_type_map, conversions)) {
                return false;
            }
        }
        type_map.apply(std::move(candidate_type_map));
        return true;
    }

    if (const auto *tuple = type_cast<TupleScalarType>(&expected)) {
        if (PyTuple_Check(value.ptr()) == 0 && PyList_Check(value.ptr()) == 0) {
            return false;
        }
        const auto size = PySequence_Size(value.ptr());
        if (size < 0) {
            nanobind::raise_python_error();
        }
        if (static_cast<std::size_t>(size) != tuple->size()) {
            return false;
        }
        auto candidate_type_map = type_map.overlay();
        for (auto index = std::size_t{}; index < tuple->size(); ++index) {
            auto item = nanobind::steal<nanobind::object>(PySequence_GetItem(value.ptr(), static_cast<Py_ssize_t>(index)));
            if (!item) {
                nanobind::raise_python_error();
            }
            if (!infer_value(item, tuple->item_type(index), candidate_type_map, conversions)) {
                return false;
            }
        }
        type_map.apply(std::move(candidate_type_map));
        return true;
    }

    const auto &actual_type = conversions.type_from_python(value.type());
    auto direct_type_map = type_map.overlay();
    if (expected.match(actual_type, direct_type_map)) {
        type_map.apply(std::move(direct_type_map));
        return true;
    }

    auto targets = std::vector<const ScalarType *>{};
    ScalarInferenceDispatch::append_scalar_destinations(expected, type_map, targets);
    if (targets.empty()) {
        return false;
    }

    const auto &source_runtime_type = resolve_default_scalar_runtime_type(actual_type);
    auto source_value = std::optional<ScalarValue<>>{};
    auto matched = std::optional<TypeMap>{};
    auto matched_shape = static_cast<const ScalarType *>(nullptr);
    for (const auto *target : targets) {
        auto candidate_type_map = type_map.overlay();
        const auto *operations = ScalarInferenceDispatch::instance().find(source_runtime_type, *target);
        if (operations != nullptr) {
            if (!source_value) {
                auto source_memory = allocator{};
                source_value.emplace(conversions.from_python(value, source_memory));
            }
            if (!operations->infer(source_value->view(), *target, candidate_type_map)) {
                continue;
            }
        } else {
            if (dynamic_cast<const Variable *>(&expected) != nullptr) {
                continue;
            }

            auto *resolved_target = target;
            try {
                resolved_target = type_cast<ScalarType>(&target->resolve(candidate_type_map));
            } catch (const TypeResolutionError &) {
                continue;
            }

            if (resolved_target == nullptr) {
                continue;
            }
            auto temporary_memory = allocator{};
            try {
                auto converted = conversions.from_python(*resolved_target, value, temporary_memory);
                (void)converted;
            } catch (const nanobind::python_error &) {
                PyErr_Clear();
                continue;
            } catch (const std::invalid_argument &) {
                continue;
            } catch (const std::out_of_range &) {
                continue;
            }
        }

        auto *resolved_target = target;
        try {
            resolved_target = type_cast<ScalarType>(&target->resolve(candidate_type_map));
        } catch (const TypeResolutionError &) {
        }
        if (resolved_target == nullptr || !resolved_target->is_resolved() ||
            !expected.match(*resolved_target, candidate_type_map)) {
            continue;
        }

        if (matched_shape != nullptr && matched_shape != resolved_target) {
            throw WiringError{"a Python collection item matches more than one destination type"};
        }
        matched_shape = resolved_target;
        if (matched) {
            if (!matched->apply_compatible(std::move(candidate_type_map))) {
                throw WiringError{"a Python collection item matches conflicting type mappings"};
            }
        } else {
            matched.emplace(std::move(candidate_type_map));
        }
    }

    if (!matched) {
        return false;
    }
    type_map.apply(std::move(*matched));
    return true;
}

std::optional<bool> PythonCollectionInference::infer_source_type(const ScalarType &source_descriptor,
                                                                 const PythonCollectionSource &source,
                                                                 const Type &expected, TypeMap &type_map) {
    auto direct_type_map = type_map.overlay();
    if (expected.match(*source.python_type, direct_type_map)) {
        type_map.apply(std::move(direct_type_map));
        return true;
    }

    const auto infer_child = [&](const ScalarType &child_type, const Type &child_expected,
                                 TypeMap &candidate_type_map) {
        if (const auto *child_source = python_collection_source(child_type)) {
            return infer_source_type(child_type, *child_source, child_expected, candidate_type_map);
        }
        if (typeid(child_type) == typeid(PythonObjectScalarType) &&
            (type_cast<ListScalarType>(&child_expected) != nullptr ||
             type_cast<SetScalarType>(&child_expected) != nullptr ||
             type_cast<DictScalarType>(&child_expected) != nullptr ||
             type_cast<TupleScalarType>(&child_expected) != nullptr)) {
            return std::optional<bool>{};
        }
        return infer_scalar_source_type(child_type, child_type, child_expected, candidate_type_map);
    };

    const auto infer_items = [&](const auto &items, const Type &item_type) -> std::optional<bool> {
        auto candidate_type_map = type_map.overlay();
        for (const auto *source_item_type : items) {
            const auto inferred = infer_child(*source_item_type, item_type, candidate_type_map);
            if (!inferred) {
                return std::nullopt;
            }
            if (!*inferred) {
                return false;
            }
        }
        type_map.apply(std::move(candidate_type_map));
        return true;
    };

    const auto infer_tuple = [&](const PythonSequenceSource &sequence,
                                 const TupleScalarType &tuple) -> std::optional<bool> {
        if (sequence.items.size() != tuple.size()) {
            return false;
        }
        auto candidate_type_map = type_map.overlay();
        for (auto index = std::size_t{}; index < tuple.size(); ++index) {
            const auto inferred = infer_child(*sequence.items[index], tuple.item_type(index), candidate_type_map);
            if (!inferred) {
                return std::optional<bool>{};
            }
            if (!*inferred) {
                return false;
            }
        }
        type_map.apply(std::move(candidate_type_map));
        return true;
    };

    const auto infer_dictionary = [&](const PythonDictionarySource &dictionary,
                                      const DictScalarType &expected_dictionary) -> std::optional<bool> {
        auto candidate_type_map = type_map.overlay();
        for (const auto &[key_type, value_type] : dictionary.entries) {
            const auto key_inferred = infer_child(*key_type, expected_dictionary.key_type(), candidate_type_map);
            if (!key_inferred) {
                return std::nullopt;
            }
            if (!*key_inferred) {
                return false;
            }
            const auto value_inferred =
                infer_child(*value_type, expected_dictionary.mapped_type(), candidate_type_map);
            if (!value_inferred) {
                return std::nullopt;
            }
            if (!*value_inferred) {
                return false;
            }
        }
        type_map.apply(std::move(candidate_type_map));
        return true;
    };

    return source.visit(
        [&](const PythonSequenceSource *sequence) -> std::optional<bool> {
            if (const auto *list = type_cast<ListScalarType>(&expected)) {
                return infer_items(sequence->items, list->item_type());
            }
            if (const auto *tuple = type_cast<TupleScalarType>(&expected)) {
                return infer_tuple(*sequence, *tuple);
            }
            if (type_cast<SetScalarType>(&expected) != nullptr || type_cast<DictScalarType>(&expected) != nullptr) {
                return false;
            }
            return infer_scalar_source_type(source_descriptor, *source.python_type, expected, type_map);
        },
        [](const PythonHomogeneousSequenceSource *) -> std::optional<bool> { return std::nullopt; },
        [&](const PythonSetSource *set) -> std::optional<bool> {
            if (const auto *expected_set = type_cast<SetScalarType>(&expected)) {
                return infer_items(set->items, expected_set->item_type());
            }
            if (type_cast<ListScalarType>(&expected) != nullptr || type_cast<TupleScalarType>(&expected) != nullptr ||
                type_cast<DictScalarType>(&expected) != nullptr) {
                return false;
            }
            return infer_scalar_source_type(source_descriptor, *source.python_type, expected, type_map);
        },
        [&](const PythonDictionarySource *dictionary) -> std::optional<bool> {
            if (const auto *expected_dictionary = type_cast<DictScalarType>(&expected)) {
                return infer_dictionary(*dictionary, *expected_dictionary);
            }
            if (type_cast<ListScalarType>(&expected) != nullptr || type_cast<SetScalarType>(&expected) != nullptr ||
                type_cast<TupleScalarType>(&expected) != nullptr) {
                return false;
            }
            return infer_scalar_source_type(source_descriptor, *source.python_type, expected, type_map);
        },
        [](const PythonCollectionSource *) -> std::optional<bool> { return std::nullopt; });
}

std::optional<bool> PythonCollectionInference::infer_scalar_source_type(const ScalarType &source_descriptor,
                                                                        const ScalarType &python_type,
                                                                        const Type &expected, TypeMap &type_map) {
    auto direct_type_map = type_map.overlay();
    if (expected.match(python_type, direct_type_map)) {
        type_map.apply(std::move(direct_type_map));
        return true;
    }
    auto targets = std::vector<const ScalarType *>{};
    ScalarInferenceDispatch::append_scalar_destinations(expected, type_map, targets);
    if (targets.empty()) {
        return false;
    }

    const auto &source_runtime_type = resolve_default_scalar_runtime_type(python_type);
    auto uncertain = false;
    auto matched = std::optional<TypeMap>{};
    auto matched_shape = static_cast<const ScalarType *>(nullptr);
    for (const auto *target : targets) {
        const auto *operations = ScalarInferenceDispatch::instance().find(source_runtime_type, *target);
        if (operations == nullptr) {
            if ((&python_type == &int64_type() && target == &string_type()) ||
                (&python_type == &string_type() && target == &int64_type())) {
                continue;
            }
            uncertain = true;
            continue;
        }
        if (operations->infer_type == nullptr) {
            uncertain = true;
            continue;
        }

        auto candidate_type_map = type_map.overlay();
        const auto inferred = operations->infer_type(source_descriptor, *target, candidate_type_map);
        if (!inferred) {
            uncertain = true;
            continue;
        }
        if (!*inferred) {
            continue;
        }

        auto *resolved_target = target;
        try {
            resolved_target = type_cast<ScalarType>(&target->resolve(candidate_type_map));
        } catch (const TypeResolutionError &) {
        }
        if (resolved_target == nullptr || !resolved_target->is_resolved() ||
            !expected.match(*resolved_target, candidate_type_map)) {
            continue;
        }

        if (matched_shape != nullptr && matched_shape != resolved_target) {
            throw WiringError{"a Python collection item matches more than one destination type"};
        }
        matched_shape = resolved_target;
        if (matched) {
            if (!matched->apply_compatible(std::move(candidate_type_map))) {
                throw WiringError{"a Python collection item matches conflicting type mappings"};
            }
        } else {
            matched.emplace(std::move(candidate_type_map));
        }
    }

    if (uncertain) {
        return std::nullopt;
    }
    if (!matched) {
        return false;
    }
    type_map.apply(std::move(*matched));
    return true;
}

std::optional<bool> PythonCollectionInference::infer_type(const ScalarType &source, const ScalarType &target,
                                                           TypeMap &type_map) {
    const auto *source_shape = python_collection_source(source);
    if (source_shape == nullptr) {
        return std::nullopt;
    }
    return infer_source_type(source, *source_shape, target, type_map);
}

bool PythonCollectionInference::infer(Scalar<> source, const ScalarType &target, TypeMap &type_map) {
    auto &runtime_type = static_cast<const PythonObjectScalarRuntimeType &>(source.runtime_type());
    auto *object = runtime_type.python_object(details::scalar_data(source));
    if (object == nullptr) {
        return false;
    }

    auto gil = nanobind::gil_scoped_acquire{};
    return infer_value(nanobind::handle{object}, target, type_map, scalar_conversions());
}

ScalarValue<> PythonCollectionInference::convert(Scalar<> source, const ScalarType &target, allocator &memory) {
    const auto &runtime_type = static_cast<const PythonObjectScalarRuntimeType &>(source.runtime_type());
    auto *object = runtime_type.python_object(details::scalar_data(source));
    if (object == nullptr) {
        throw WiringError{"an empty Python collection cannot be converted to a scalar value"};
    }

    auto gil = nanobind::gil_scoped_acquire{};
    try {
        return scalar_conversions().from_python(target, nanobind::handle{object}, memory);
    } catch (const nanobind::python_error &) {
        throw;
    } catch (const std::exception &error) {
        auto message = std::string{"cannot convert Python value to scalar type "};
        message += target.format_name();
        message += ": ";
        message += error.what();
        throw std::invalid_argument{std::move(message)};
    }
}

const ScalarInferenceOperations &PythonCollectionInference::operations() noexcept {
    static const auto operations =
        ScalarInferenceOperations{.infer = &infer, .convert = &convert, .infer_type = &infer_type};
    return operations;
}

void PythonCollectionInference::register_for_python_type(const ScalarRuntimeType &runtime_type,
                                                         PyObject *python_type) {
    auto &dispatch = ScalarInferenceDispatch::instance();
    const auto register_target = [&](const std::type_info &destination_class) {
        if (!dispatch.add(runtime_type, destination_class, operations())) {
            throw std::logic_error{"Python scalar inference operations were registered twice"};
        }
    };

    if (python_type == reinterpret_cast<PyObject *>(&PyTuple_Type) ||
        python_type == reinterpret_cast<PyObject *>(&PyList_Type)) {
        const auto &generic_scalar = SCALAR::type();
        const auto &integer_scalar = int64_type();
        const auto generic_tuple_items = std::array<const ScalarType *, 1>{&generic_scalar};
        const auto integer_tuple_items = std::array<const ScalarType *, 1>{&integer_scalar};
        register_target(typeid(list_scalar_type(generic_scalar)));
        register_target(typeid(list_scalar_type(integer_scalar)));
        register_target(typeid(tuple_scalar_type(generic_tuple_items)));
        register_target(typeid(tuple_scalar_type(integer_tuple_items)));
    } else if (python_type == reinterpret_cast<PyObject *>(&PySet_Type) ||
               python_type == reinterpret_cast<PyObject *>(&PyFrozenSet_Type)) {
        register_target(typeid(set_scalar_type(SCALAR::type())));
        register_target(typeid(set_scalar_type(int64_type())));
    } else if (python_type == reinterpret_cast<PyObject *>(&PyDict_Type)) {
        register_target(typeid(dict_scalar_type(symbol_type(), SCALAR::type())));
        register_target(typeid(dict_scalar_type(symbol_type(), int64_type())));
    }
}

class PythonEnumScalarRuntimeType final : public EnumScalarRuntimeType {
  public:
    explicit PythonEnumScalarRuntimeType(const EnumScalarType &type)
        : EnumScalarRuntimeType{type, sizeof(std::uint64_t), alignof(std::uint64_t), false, false, true} {}

    std::uint64_t value_bits(const ScalarData &value) const override {
        const auto bits = [&] {
            if (value.mode() == ScalarDataMode::inline_value || value.mode() == ScalarDataMode::shared_value) {
                return value.data_word();
            }
            if (value.mode() == ScalarDataMode::source_view) {
                return *reinterpret_cast<const std::uint64_t *>(value.data_word());
            }
            return *static_cast<const std::uint64_t *>(value.data());
        }();
        return type().normalize_value_bits(bits);
    }

    void construct_from_bits(void *destination, std::uint64_t bits, allocator &) const override {
        std::construct_at(static_cast<std::uint64_t *>(destination), type().normalize_value_bits(bits));
    }

    bool accepts_input(const ScalarRuntimeType &source) const noexcept override {
        return &source.type() == &type();
    }

    bool copy_inline(ScalarDataMode mode, std::uintptr_t source, std::uintptr_t &destination) const noexcept override {
        if (mode == ScalarDataMode::inline_value) {
            destination = source;
            return true;
        }
        const auto bits = value_bits(ScalarData{*this, source, mode});
        std::memcpy(&destination, &bits, sizeof(bits));
        return true;
    }

    bool try_construct_inline(ScalarConstruction construction, allocator &memory,
                              std::uintptr_t &destination) const override {
        alignas(std::uint64_t) std::byte staged[sizeof(std::uint64_t)];
        construction.construct(construction.context, *this, staged, memory);
        std::memcpy(&destination, staged, sizeof(std::uint64_t));
        return true;
    }

    void read_value(ScalarDataMode mode, std::uintptr_t data, void *destination) const override {
        std::construct_at(static_cast<std::uint64_t *>(destination),
                          value_bits(ScalarData{*this, data, mode}));
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<std::uint64_t *>(destination), 0);
    }

    void construct_from_value(void *destination, const void *value, allocator &) const override {
        std::construct_at(static_cast<std::uint64_t *>(destination),
                          type().normalize_value_bits(*static_cast<const std::uint64_t *>(value)));
    }

    void copy_construct(void *destination, const void *source, allocator &) const override {
        std::construct_at(static_cast<std::uint64_t *>(destination), *static_cast<const std::uint64_t *>(source));
    }

    void do_construct_from_input(void *destination, const ScalarData &source, allocator &) const override {
        const auto &source_type = static_cast<const EnumScalarRuntimeType &>(source.runtime_type());
        std::construct_at(static_cast<std::uint64_t *>(destination),
                          type().normalize_value_bits(source_type.value_bits(source)));
    }

    void do_assign_from_input(void *destination, const ScalarData &source) const override {
        const auto &source_type = static_cast<const EnumScalarRuntimeType &>(source.runtime_type());
        *static_cast<std::uint64_t *>(destination) = type().normalize_value_bits(source_type.value_bits(source));
    }

    void assign_from_value(void *destination, const void *value) const override {
        *static_cast<std::uint64_t *>(destination) =
            type().normalize_value_bits(*static_cast<const std::uint64_t *>(value));
    }

    std::size_t hash(ScalarDataMode mode, std::uintptr_t data) const override {
        return std::hash<std::uint64_t>{}(value_bits(ScalarData{*this, data, mode}));
    }

    bool equals(ScalarDataMode mode, std::uintptr_t data, const ScalarData &other) const override {
        if (&other.type() != &type()) {
            return false;
        }
        const auto &other_runtime_type = static_cast<const EnumScalarRuntimeType &>(other.runtime_type());
        return value_bits(ScalarData{*this, data, mode}) == other_runtime_type.value_bits(other);
    }

    std::size_t hash(const void *value) const override {
        return std::hash<std::uint64_t>{}(*static_cast<const std::uint64_t *>(value));
    }

    void destroy(void *, allocator &) const noexcept override {}

  private:
    bool equals_same_type(const void *value, const ScalarData &other) const override {
        return &other.type() == &type() &&
               *static_cast<const std::uint64_t *>(value) ==
                   static_cast<const EnumScalarRuntimeType &>(other.runtime_type()).value_bits(other);
    }
};

const ScalarRuntimeType &python_object_runtime_type_for_type(const ScalarType &type) {
    const auto &object_type = static_cast<const PythonObjectScalarType &>(type);
    return RuntimeTypeRegistry::instance()
        .get_or_create<PythonObjectScalarRuntimeType, const PythonObjectScalarType *,
                       std::hash<const PythonObjectScalarType *>>(
            &object_type, [&] { return std::make_unique<PythonObjectScalarRuntimeType>(object_type); },
            [](PythonObjectScalarRuntimeType &runtime_type) { register_scalar_runtime_type(runtime_type); });
}

struct PythonEnumConstruction {
    std::uint64_t bits;

    static void construct(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                          allocator &memory) {
        const auto bits = static_cast<const PythonEnumConstruction *>(context)->bits;
        static_cast<const EnumScalarRuntimeType &>(runtime_type).construct_from_bits(destination, bits, memory);
    }
};

ScalarValue<> from_python_enum_value(nanobind::handle value, allocator &memory,
                                     const PythonScalarConversions &conversions) {
    const auto &semantic_type = conversions.type_from_python(value.type());
    const auto *enum_type = type_cast<EnumScalarType>(&semantic_type);
    if (enum_type == nullptr) {
        throw std::invalid_argument{"Python enum value has no registered enum scalar type"};
    }

    auto python_value = nanobind::steal<nanobind::object>(PyObject_GetAttrString(value.ptr(), "value"));
    if (!python_value) {
        nanobind::raise_python_error();
    }
    if (!PyLong_Check(python_value.ptr()) || PyBool_Check(python_value.ptr())) {
        PyErr_SetString(PyExc_TypeError, "native enum values require an integer-valued Python enum member");
        nanobind::raise_python_error();
    }

    auto bits = std::uint64_t{};
    if (enum_type->underlying_is_signed()) {
        const auto number = PyLong_AsLongLong(python_value.ptr());
        if (number == -1 && PyErr_Occurred() != nullptr) {
            nanobind::raise_python_error();
        }
        if (!enum_type->accepts_integer(number)) {
            throw std::overflow_error{"Python enum value exceeds its native underlying range"};
        }
        bits = static_cast<std::uint64_t>(number);
    } else {
        const auto number = PyLong_AsUnsignedLongLong(python_value.ptr());
        if (number == static_cast<unsigned long long>(-1) && PyErr_Occurred() != nullptr) {
            nanobind::raise_python_error();
        }
        bits = static_cast<std::uint64_t>(number);
        if (enum_type->normalize_value_bits(bits) != bits) {
            throw std::overflow_error{"Python enum value exceeds its native underlying range"};
        }
    }
    bits = enum_type->normalize_value_bits(bits);

    const auto &runtime_type = static_cast<const EnumScalarRuntimeType &>(
        resolve_default_scalar_runtime_type(*enum_type));
    auto construction = PythonEnumConstruction{bits};
    return ScalarValue<>::from_construction(runtime_type, {&construction, &PythonEnumConstruction::construct}, memory);
}

nanobind::object to_python_python_object(Scalar<> value, const PythonScalarConversions &) {
    const auto &runtime_type = static_cast<const PythonObjectScalarRuntimeType &>(value.runtime_type());
    auto *python_object = runtime_type.python_object(details::scalar_data(value));
    if (python_object == nullptr) {
        throw std::logic_error{"cannot convert an empty Python scalar"};
    }
    return nanobind::borrow<nanobind::object>(python_object);
}

template <typename T, typename Source> ScalarValue<> make_scalar(Source &&value, allocator &memory) {
    auto typed_value = ScalarValue<T>{std::forward<Source>(value), memory};
    return ScalarValue<>{typed_value, memory};
}

struct ScalarIdentityKey {
    PyObject *python_object;
    const ScalarRuntimeType *runtime_type;

    bool operator==(const ScalarIdentityKey &) const noexcept = default;
};

struct ScalarIdentityKeyHash {
    std::size_t operator()(const ScalarIdentityKey &key) const noexcept {
        auto result = std::hash<PyObject *>{}(key.python_object);
        result ^= std::hash<const ScalarRuntimeType *>{}(key.runtime_type) + 0x9e3779b9 + (result << 6) +
                  (result >> 2);
        return result;
    }
};

class ScalarIdentityCache {
  public:
    std::optional<ScalarValue<>> retain_python_value(nanobind::handle python_object,
        const ScalarRuntimeType &runtime_type) {
        const auto key = ScalarIdentityKey{python_object.ptr(), &runtime_type};
        const std::lock_guard lock{mutex_};
        auto *const *found = by_python_object_.find(key);
        if (found == nullptr) {
            return std::nullopt;
        }

        auto *entry = *found;
        if (!entry->storage.lifetime->try_retain()) {
            by_python_object_.erase(key, memory_);
            return std::nullopt;
        }

        return ScalarValue<>::from_retained_shared(entry->storage);
    }

    // The caller must hold the GIL while acquiring a Python reference.
    // The caller must keep the source storage live while this reads its hook.
    nanobind::object python_object(const SharedStorageView &storage) {
        auto *entry = entry_for(storage);
        return entry == nullptr ? nanobind::object{} : nanobind::borrow<nanobind::object>(entry->python_object);
    }

    // The caller must hold the GIL while acquiring Python references.
    nanobind::object remember(const SharedStorageView &storage, nanobind::handle python_object) {
        if (!storage) {
            return {};
        }

        const auto key = ScalarIdentityKey{python_object.ptr(), storage.runtime_type};
        const std::lock_guard lock{mutex_};
        if (auto *entry = entry_for(storage); entry != nullptr) {
            return nanobind::borrow<nanobind::object>(entry->python_object);
        }

        auto *entry = entries_.new_object<Entry>();
        auto release_entry = util::scope_exit{[&]() noexcept { entries_.delete_object(entry); }};
        entry->owner = this;
        entry->storage = storage;
        entry->hook = {&ScalarIdentityCache::release_storage, entry};

        const auto inserted = by_python_object_.try_emplace(key, memory_, entry).second;
        auto rollback_index = util::scope_exit{[&]() noexcept {
            if (inserted) {
                by_python_object_.erase(key, memory_);
            }
        }};

        Py_INCREF(python_object.ptr());
        entry->python_object = python_object.ptr();
        if (storage.lifetime->install_final_release_hook(&entry->hook) != &entry->hook) {
            Py_DECREF(std::exchange(entry->python_object, nullptr));
            return {};
        }

        release_entry.release();
        rollback_index.release();
        return nanobind::borrow<nanobind::object>(python_object);
    }

    void remember(const ScalarValue<> &value, nanobind::handle python_object) {
        const auto storage = value.runtime_type().shared_storage(details::scalar_data(value));
        if (storage) {
            (void)remember(storage, python_object);
        }
    }

    template <typename T, typename Materialize>
    nanobind::object materialize(const Scalar<T> &value, Materialize &&materialize) {
        const auto storage = value.runtime_type().shared_storage(details::scalar_data(value));
        if (!storage) {
            return std::forward<Materialize>(materialize)();
        }
        if (auto cached = python_object(storage); cached) {
            return cached;
        }
        if (!storage.lifetime->try_retain()) {
            return std::forward<Materialize>(materialize)();
        }
        auto release_storage = util::scope_exit{[&]() noexcept {
            storage.runtime_type->release_shared(storage.data);
        }};

        auto result = std::forward<Materialize>(materialize)();
        if (auto cached = remember(storage, result); cached) {
            return cached;
        }
        return result;
    }

    template <typename T, typename Materialize>
    nanobind::object materialize(const Scalar<T> &value, const PythonScalarConversions &conversions,
                                 Materialize &&materialize) {
        if (!conversions.identity_cache_enabled() || conversions.context_affects(value.type())) {
            return std::forward<Materialize>(materialize)();
        }
        return this->materialize(value, std::forward<Materialize>(materialize));
    }

  private:
    struct Entry {
        ScalarIdentityCache *owner{};
        SharedStorageView storage{};
        PyObject *python_object{};
        SharedStorageFinalReleaseHook hook{};
    };

    static void release_storage(void *context, const void *storage) noexcept {
        auto *entry = static_cast<Entry *>(context);
        entry->owner->release(entry, storage);
    }

    Entry *entry_for(const SharedStorageView &storage) const noexcept {
        auto *hook = storage.lifetime->final_release_hook();
        if (hook == nullptr || hook->callback != &ScalarIdentityCache::release_storage) {
            return nullptr;
        }

        auto *entry = static_cast<Entry *>(hook->context);
        assert(entry->storage.identity == storage.identity);
        return entry;
    }

    void release(Entry *entry, const void *storage) noexcept {
        assert(entry->storage.identity == storage);
        auto *released_python_object = static_cast<PyObject *>(nullptr);
        {
            const std::lock_guard lock{mutex_};
            const auto key = ScalarIdentityKey{entry->python_object, entry->storage.runtime_type};
            auto *const *indexed = by_python_object_.find(key);
            if (indexed != nullptr && *indexed == entry) {
                by_python_object_.erase(key, memory_);
            }
            released_python_object = std::exchange(entry->python_object, nullptr);
            entries_.delete_object(entry);
        }
        Object::release_reference(released_python_object);
    }

    std::mutex mutex_;
    std::pmr::unsynchronized_pool_resource memory_{std::pmr::new_delete_resource()};
    allocator entries_{memory_};
    util::hash_dictionary<ScalarIdentityKey, Entry *, ScalarIdentityKeyHash> by_python_object_;
};

ScalarIdentityCache &scalar_identity_cache() {
    // Shared native storage hooks may outlive PythonScalarConversions, so the cache must remain valid.
    static auto *cache = new ScalarIdentityCache{};
    return *cache;
}

ScalarValue<> from_python_bytes(const ScalarType &, nanobind::handle value, allocator &,
                                const PythonScalarConversions &) {
    if (PyBytes_Check(value.ptr())) {
        char *data{};
        Py_ssize_t size{};
        if (PyBytes_AsStringAndSize(value.ptr(), &data, &size) < 0) {
            nanobind::raise_python_error();
        }
        const auto bytes = std::span{reinterpret_cast<const std::byte *>(data), static_cast<std::size_t>(size)};
        return ScalarValue<>{ScalarValue<hg::bytes>{bytes}};
    }

    if (!PyMemoryView_Check(value.ptr())) {
        PyErr_SetString(PyExc_TypeError, "expected bytes or a contiguous memoryview for hgraph.bytes");
        nanobind::raise_python_error();
    }

    Py_buffer buffer{};
    if (PyObject_GetBuffer(value.ptr(), &buffer, PyBUF_CONTIG_RO) < 0) {
        if (PyErr_ExceptionMatches(PyExc_BufferError)) {
            PyErr_Clear();
            PyErr_SetString(PyExc_TypeError, "hgraph.bytes requires a contiguous memoryview");
        }
        nanobind::raise_python_error();
    }
    auto release_buffer = util::scope_exit{[&]() noexcept { PyBuffer_Release(&buffer); }};

    const auto base = nanobind::getattr(value, "obj");
    if (nanobind::isinstance<BytesExporter>(base)) {
        auto *exporter = nanobind::inst_ptr<BytesExporter>(base);
        const auto owned = exporter->value.view().value();
        if (buffer.buf == owned.data() && static_cast<std::size_t>(buffer.len) == owned.size()) {
            return ScalarValue<>{ScalarValue<hg::bytes>{exporter->value.view()}};
        }
    }

    const auto bytes = std::span{static_cast<const std::byte *>(buffer.buf), static_cast<std::size_t>(buffer.len)};
    return ScalarValue<>{ScalarValue<hg::bytes>{bytes}};
}

ScalarValue<> from_python_buffer(const ScalarType &, nanobind::handle value, allocator &memory,
                                const PythonScalarConversions &) {
    return make_scalar<hg::buffer>(nanobind::cast<hg::buffer>(value), memory);
}

nanobind::object decode_string(std::string_view text) {
    if (text.size() > static_cast<std::size_t>(PY_SSIZE_T_MAX)) {
        PyErr_SetString(PyExc_OverflowError, "HG string is too large for Python");
        nanobind::raise_python_error();
    }

    const auto *bytes = text.empty() ? "" : text.data();
    auto result = nanobind::steal<nanobind::object>(
        PyUnicode_DecodeUTF8(bytes, static_cast<Py_ssize_t>(text.size()), "strict"));
    if (!result) {
        nanobind::raise_python_error();
    }
    return result;
}

bool read_python_bool(nanobind::handle value, const PythonScalarConversions &) {
    if (!PyBool_Check(value.ptr())) {
        PyErr_SetString(PyExc_TypeError, "expected bool");
        nanobind::raise_python_error();
    }
    return value.ptr() == Py_True;
}

byte read_python_byte(nanobind::handle value, const PythonScalarConversions &) {
    const auto converted = nanobind::cast<int>(value);
    if (converted < 0 || converted > 255) {
        throw std::out_of_range{"a Python integer for hgraph.byte must be in [0, 255]"};
    }
    return static_cast<byte>(converted);
}

i64 read_python_i64(nanobind::handle value, const PythonScalarConversions &) {
    if (!PyLong_Check(value.ptr())) {
        PyErr_SetString(PyExc_TypeError, "expected an integer for hgraph.i64");
        nanobind::raise_python_error();
    }

    const auto converted = PyLong_AsLongLong(value.ptr());
    if (converted == -1 && PyErr_Occurred() != nullptr) {
        nanobind::raise_python_error();
    }
    return static_cast<i64>(converted);
}

double read_python_double(nanobind::handle value, const PythonScalarConversions &) {
    return nanobind::cast<double>(value);
}

date_time_t read_python_date_time(nanobind::handle value, const PythonScalarConversions &) {
    auto converted = EvaluationTime{};
    if (read_evaluation_time(value, converted, true) != TimestampReadResult::converted) {
        nanobind::raise_python_error();
    }
    return converted;
}

date_t read_python_date(nanobind::handle value, const PythonScalarConversions &) {
    auto converted = date_t{};
    if (read_date(value, converted, true) != TimestampReadResult::converted) {
        nanobind::raise_python_error();
    }
    return converted;
}

time_of_day_t read_python_time_of_day(nanobind::handle value, const PythonScalarConversions &) {
    auto converted = time_of_day_t{};
    if (read_time_of_day(value, converted, true) != TimestampReadResult::converted) {
        nanobind::raise_python_error();
    }
    return converted;
}

timedelta_t read_python_timedelta(nanobind::handle value, const PythonScalarConversions &) {
    auto converted = std::chrono::microseconds{};
    if (read_timedelta(value, converted, true) != TimestampReadResult::converted) {
        nanobind::raise_python_error();
    }
    return timedelta_t{converted.count()};
}

symbol read_python_symbol(nanobind::handle value, const PythonScalarConversions &conversions) {
    if (!PyUnicode_Check(value.ptr())) {
        PyErr_SetString(PyExc_TypeError, "expected text for a HG symbol");
        nanobind::raise_python_error();
    }

    const auto &python_type = conversions.type_from_python(value.type());
    if (&python_type == &symbol_type()) {
        return conversions.symbol_from_python(value);
    }

    Py_ssize_t length{};
    const auto *text = PyUnicode_AsUTF8AndSize(value.ptr(), &length);
    if (text == nullptr) {
        nanobind::raise_python_error();
    }
    return symbol{std::string_view{text, static_cast<std::size_t>(length)}};
}

template <typename T, T (*read)(nanobind::handle, const PythonScalarConversions &)>
void construct_python_scalar(nanobind::handle value, const ScalarRuntimeType &runtime_type,
                             void *destination, allocator &memory, const PythonScalarConversions &conversions) {
    const auto converted = read(value, conversions);
    runtime_type.construct_from_value(destination, &converted, memory);
}

void construct_python_schema_enum_field(nanobind::handle value, const ScalarRuntimeType &runtime_type,
                                         void *destination, allocator &memory,
                                         const PythonScalarConversions &conversions) {
    auto converted = conversions.from_python(runtime_type.type(), value, memory);
    runtime_type.construct_from_input(destination, details::scalar_data(converted), memory);
}

template <typename T, T (*read)(nanobind::handle, const PythonScalarConversions &)>
ScalarValue<> from_python_primitive(const ScalarType &, nanobind::handle value, allocator &memory,
                                    const PythonScalarConversions &conversions) {
    return make_scalar<T>(read(value, conversions), memory);
}

ScalarValue<> from_python_string(const ScalarType &, nanobind::handle value, allocator &,
                                const PythonScalarConversions &conversions) {
    auto string_value = nanobind::object{};
    const auto python_type = value.type();
    if (&conversions.type_from_python(python_type) == &string_type()) {
        string_value = nanobind::borrow<nanobind::object>(value);
    } else {
        string_value = nanobind::steal<nanobind::object>(PyUnicode_FromObject(value.ptr()));
        if (!string_value) {
            nanobind::raise_python_error();
        }
    }

    const auto &runtime_type = cpp_scalar_runtime_type<string>();
    if (conversions.identity_cache_enabled()) {
        auto cached = scalar_identity_cache().retain_python_value(string_value, runtime_type);
        if (cached) {
            return std::move(*cached);
        }
    }

    Py_ssize_t length{};
    const auto *bytes = PyUnicode_AsUTF8AndSize(string_value.ptr(), &length);
    if (bytes == nullptr) {
        nanobind::raise_python_error();
    }

    // Wiring may retain shared string storage after the conversion allocator expires.
    auto result = ScalarValue<>{ScalarValue<string>{std::string_view{bytes, static_cast<std::size_t>(length)}}};
    if (conversions.identity_cache_enabled()) {
        scalar_identity_cache().remember(result, string_value);
    }
    return result;
}

PythonDirectScalarConstructor direct_python_scalar_constructor(PythonToScalar conversion) noexcept {
    if (conversion == &from_python_primitive<bool, &read_python_bool>) {
        return &construct_python_scalar<bool, &read_python_bool>;
    }
    if (conversion == &from_python_primitive<byte, &read_python_byte>) {
        return &construct_python_scalar<byte, &read_python_byte>;
    }
    if (conversion == &from_python_primitive<i64, &read_python_i64>) {
        return &construct_python_scalar<i64, &read_python_i64>;
    }
    if (conversion == &from_python_primitive<double, &read_python_double>) {
        return &construct_python_scalar<double, &read_python_double>;
    }
    if (conversion == &from_python_primitive<date_time_t, &read_python_date_time>) {
        return &construct_python_scalar<date_time_t, &read_python_date_time>;
    }
    if (conversion == &from_python_primitive<date_t, &read_python_date>) {
        return &construct_python_scalar<date_t, &read_python_date>;
    }
    if (conversion == &from_python_primitive<time_of_day_t, &read_python_time_of_day>) {
        return &construct_python_scalar<time_of_day_t, &read_python_time_of_day>;
    }
    if (conversion == &from_python_primitive<timedelta_t, &read_python_timedelta>) {
        return &construct_python_scalar<timedelta_t, &read_python_timedelta>;
    }
    if (conversion == &from_python_primitive<symbol, &read_python_symbol>) {
        return &construct_python_scalar<symbol, &read_python_symbol>;
    }
    return nullptr;
}

PythonDirectScalarConstructor schema_field_constructor(PythonToScalar conversion, const ScalarType &type) noexcept {
    if (type_cast<EnumScalarType>(&type) != nullptr) {
        return &construct_python_schema_enum_field;
    }
    return direct_python_scalar_constructor(conversion);
}

ScalarValue<> from_python_dict(const DictScalarType &type, nanobind::handle value, allocator &,
                               const PythonScalarConversions &conversions) {
    if (PyMapping_Check(value.ptr()) == 0) {
        PyErr_SetString(PyExc_TypeError, "expected a mapping for a scalar dictionary");
        nanobind::raise_python_error();
    }

    const auto &runtime_type = static_cast<const ScalarDictRuntimeType &>(resolve_default_scalar_runtime_type(type));
    if (conversions.identity_cache_enabled() && !conversions.context_affects(type)) {
        if (auto cached = scalar_identity_cache().retain_python_value(value, runtime_type)) {
            return std::move(*cached);
        }
    }

    auto items = nanobind::steal<nanobind::object>(PyMapping_Items(value.ptr()));
    if (!items) {
        nanobind::raise_python_error();
    }

    struct Construction {
        nanobind::handle items;
        const DictScalarType *type;
        const PythonScalarConversions *conversions;
    } construction{items, &type, &conversions};
    const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                              allocator &memory) {
        const auto &input = *static_cast<const Construction *>(context);
        const auto &dict_runtime = static_cast<const ScalarDictRuntimeType &>(runtime_type);
        dict_runtime.construct_runtime_value(destination, memory);
        auto rollback = util::scope_exit{[&]() noexcept { dict_runtime.destroy(destination, memory); }};

        for (const auto item : nanobind::borrow<nanobind::iterable>(input.items)) {
            const auto pair = nanobind::cast<nanobind::tuple>(item);
            auto key = input.conversions->from_python(input.type->key_type(), pair[0], memory);
            auto mapped = input.conversions->from_python(input.type->mapped_type(), pair[1], memory);
            dict_runtime.insert_or_assign(destination, details::scalar_data(key), details::scalar_data(mapped), memory);
        }
        rollback.release();
    };
    return ScalarValue<>::from_construction(runtime_type, {&construction, construct});
}

ScalarValue<> from_python_list(const ListScalarType &type, nanobind::handle value, allocator &,
                               const PythonScalarConversions &conversions) {
    if (PyTuple_Check(value.ptr()) == 0 && PyList_Check(value.ptr()) == 0) {
        PyErr_SetString(PyExc_TypeError, "expected a tuple or list for a scalar list");
        nanobind::raise_python_error();
    }

    const auto &runtime_type = static_cast<const ScalarListRuntimeType &>(resolve_default_scalar_runtime_type(type));
    if (conversions.identity_cache_enabled() && !conversions.context_affects(type)) {
        if (auto cached = scalar_identity_cache().retain_python_value(value, runtime_type)) {
            return std::move(*cached);
        }
    }

    const auto size = PySequence_Size(value.ptr());
    if (size < 0) {
        nanobind::raise_python_error();
    }

    const auto item_constructor = direct_python_scalar_constructor(conversions.from_python_handler(type.item_type()));
    struct Construction {
        nanobind::handle value;
        const PythonScalarConversions *conversions;
        PythonDirectScalarConstructor item_constructor;
        std::size_t size;
    } construction{value, &conversions, item_constructor, static_cast<std::size_t>(size)};
    const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                              allocator &memory) {
        auto &input = *static_cast<Construction *>(context);
        const auto &list_runtime = static_cast<const ScalarListRuntimeType &>(runtime_type);
        const auto construct_item = [](void *item_context, std::size_t index,
                                       const ScalarRuntimeType &item_runtime, void *item_destination,
                                       allocator &item_memory) {
            const auto &input = *static_cast<const Construction *>(item_context);
            auto item = nanobind::steal<nanobind::object>(
                PySequence_GetItem(input.value.ptr(), static_cast<Py_ssize_t>(index)));
            if (!item) {
                nanobind::raise_python_error();
            }
            if (input.item_constructor != nullptr) {
                input.item_constructor(item, item_runtime, item_destination, item_memory, *input.conversions);
                return true;
            }
            auto converted = input.conversions->from_python(item_runtime.type(), item, item_memory);
            details::scalar_data(converted).copy_construct(item_destination, item_runtime, item_memory);
            return true;
        };
        list_runtime.construct_items_with(destination, memory, input.size, {&input, construct_item});
    };
    return ScalarValue<>::from_construction(runtime_type, {&construction, construct});
}

ScalarValue<> from_python_set(const SetScalarType &type, nanobind::handle value, allocator &,
                              const PythonScalarConversions &conversions) {
    if (PySet_Check(value.ptr()) == 0 && PyFrozenSet_Check(value.ptr()) == 0) {
        PyErr_SetString(PyExc_TypeError, "expected a set or frozenset for a scalar set");
        nanobind::raise_python_error();
    }

    const auto &runtime_type = static_cast<const ScalarSetRuntimeType &>(resolve_default_scalar_runtime_type(type));
    if (conversions.identity_cache_enabled() && !conversions.context_affects(type)) {
        if (auto cached = scalar_identity_cache().retain_python_value(value, runtime_type)) {
            return std::move(*cached);
        }
    }

    struct Construction {
        nanobind::handle value;
        const PythonScalarConversions *conversions;
    } construction{value, &conversions};
    const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                              allocator &memory) {
        const auto &input = *static_cast<const Construction *>(context);
        const auto &set_runtime = static_cast<const ScalarSetRuntimeType &>(runtime_type);
        set_runtime.construct_runtime_value(destination, memory);
        auto rollback = util::scope_exit{[&]() noexcept { set_runtime.destroy(destination, memory); }};

        const auto construct_item = [](void *item_context, const ScalarRuntimeType &item_runtime,
                                       void *item_destination, allocator &item_memory) {
            const auto &item_input = *static_cast<const Construction *>(item_context);
            auto converted = item_input.conversions->from_python(item_runtime.type(), item_input.value, item_memory);
            details::scalar_data(converted).copy_construct(item_destination, item_runtime, item_memory);
        };

        for (const auto item : nanobind::borrow<nanobind::iterable>(input.value)) {
            auto item_construction = Construction{item, input.conversions};
            (void)set_runtime.insert_with(destination, memory, {&item_construction, +construct_item});
        }
        rollback.release();
    };
    return ScalarValue<>::from_construction(runtime_type, {&construction, construct});
}

ScalarValue<> from_python_tuple(const TupleScalarType &type, nanobind::handle value, allocator &,
                               const PythonScalarConversions &conversions) {
    if (PyTuple_Check(value.ptr()) == 0 && PyList_Check(value.ptr()) == 0) {
        PyErr_SetString(PyExc_TypeError, "expected a tuple or list for a fixed tuple scalar");
        nanobind::raise_python_error();
    }

    const auto size = PySequence_Size(value.ptr());
    if (size != static_cast<Py_ssize_t>(type.size())) {
        PyErr_Format(PyExc_TypeError, "expected a fixed tuple scalar with %zu items, got %zd", type.size(), size);
        nanobind::raise_python_error();
    }

    const auto &runtime_type = static_cast<const ScalarTupleRuntimeType &>(resolve_default_scalar_runtime_type(type));
    if (conversions.identity_cache_enabled() && !conversions.context_affects(type)) {
        if (auto cached = scalar_identity_cache().retain_python_value(value, runtime_type)) {
            return std::move(*cached);
        }
    }
    struct Construction {
        nanobind::handle value;
        const PythonScalarConversions *conversions;
    } construction{value, &conversions};
    const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                              allocator &memory) {
        const auto &tuple_runtime = static_cast<const ScalarTupleRuntimeType &>(runtime_type);
        const auto construct_item = [](void *item_context, std::size_t index, const ScalarRuntimeType &item_runtime,
                                       void *item_destination, allocator &item_memory) {
            const auto &item_input = *static_cast<const Construction *>(item_context);
            auto item = nanobind::steal<nanobind::object>(
                PySequence_GetItem(item_input.value.ptr(), static_cast<Py_ssize_t>(index)));
            if (!item) {
                nanobind::raise_python_error();
            }
            auto converted = item_input.conversions->from_python(item_runtime.type(), item, item_memory);
            details::scalar_data(converted).copy_construct(item_destination, item_runtime, item_memory);
            return true;
        };
        tuple_runtime.construct_fields_with(destination, memory, {context, +construct_item});
    };
    // Tuple storage can outlive the temporary allocator used to convert a wiring argument.
    return ScalarValue<>::from_construction(runtime_type, {&construction, construct});
}

nanobind::object to_python_list(const Scalar<List<SCALAR>> &value, const PythonScalarConversions &conversions) {
    return scalar_identity_cache().materialize(value, conversions, [&] {
        auto result = nanobind::tuple_builder{value.size()};
        const auto item_to_python = conversions.to_python_handler(value.runtime_type().item_runtime_type());
        for (auto index = std::size_t{}; index < value.size(); ++index) {
            const auto item = value[index];
            result.put(item_to_python(Scalar<>::from(item), conversions));
        }
        return result.commit();
    });
}

nanobind::object to_python_tuple(const Scalar<TUPLE> &value, const PythonScalarConversions &conversions) {
    return scalar_identity_cache().materialize(value, conversions, [&] {
        auto result = nanobind::tuple_builder{value.size()};
        for (auto index = std::size_t{}; index < value.size(); ++index) {
            const auto item = value[index];
            result.put(conversions.to_python(Scalar<>::from(item)));
        }
        return result.commit();
    });
}

nanobind::object to_python_set(const Scalar<Set<SCALAR>> &value, const PythonScalarConversions &conversions) {
    return scalar_identity_cache().materialize(value, conversions, [&] {
        auto result = nanobind::steal<nanobind::object>(PyFrozenSet_New(nullptr));
        if (!result) {
            nanobind::raise_python_error();
        }

        const auto item_to_python = conversions.to_python_handler(value.runtime_type().item_runtime_type());
        value.for_each([&](Scalar<SCALAR> item) {
            const auto converted = item_to_python(Scalar<>::from(item), conversions);
            if (PySet_Add(result.ptr(), converted.ptr()) < 0) {
                nanobind::raise_python_error();
            }
        });
        return result;
    });
}

nanobind::object to_python_dict(const Scalar<Dict<SCALAR, SCALAR>> &value,
                               const PythonScalarConversions &conversions) {
    return scalar_identity_cache().materialize(value, conversions, [&] {
        auto result = nanobind::dict{};
        const auto &runtime_type = value.runtime_type();
        const auto key_to_python = conversions.to_python_handler(runtime_type.key_runtime_type());
        const auto mapped_to_python = conversions.to_python_handler(runtime_type.mapped_runtime_type());
        value.for_each([&](Scalar<SCALAR> key, Scalar<SCALAR> item) {
            const auto converted_key = key_to_python(Scalar<>::from(key), conversions);
            const auto converted_value = mapped_to_python(Scalar<>::from(item), conversions);
            if (PyDict_SetItem(result.ptr(), converted_key.ptr(), converted_value.ptr()) < 0) {
                nanobind::raise_python_error();
            }
        });
        return result;
    });
}

nanobind::object to_python_struct(const Scalar<STRUCT> &value, const PythonScalarConversions &conversions) {
    auto result = nanobind::dict{};
    for (auto index = std::size_t{}; index < value.field_count(); ++index) {
        const auto name = value.field_name(index);
        const auto key = nanobind::str{name.data(), name.size()};
        const auto item = value[index];
        const auto field = conversions.to_python(Scalar<>::from(item));
        if (PyDict_SetItem(result.ptr(), key.ptr(), field.ptr()) < 0) {
            nanobind::raise_python_error();
        }
    }
    return result;
}

struct PythonSchemaField {
    Object name;
    std::string_view text;
    const ScalarType *type;
    bool optional;
    PythonToScalar conversion;
    PythonDirectScalarConstructor construct;
};

struct PythonSchemaMetadata {
    std::vector<PythonSchemaField> fields;
    const HierarchicalScalarRuntimeType *runtime_type{};
};

nanobind::object to_python_hierarchical(const Scalar<HIERARCHICAL> &value,
                                       std::span<const PythonSchemaField> schema_fields,
                                       bool frozen_dataclass,
                                       const PythonScalarConversions &conversions) {
    auto python_type = conversions.python_schema_class(value.type().schema());
    auto result = nanobind::object{};
    if (python_type) {
        const auto object_new = reinterpret_cast<newfunc>(PyType_GetSlot(&PyBaseObject_Type, Py_tp_new));

        const auto arguments = nanobind::tuple{};
        result = nanobind::steal<nanobind::object>(object_new(
            reinterpret_cast<PyTypeObject *>(python_type.ptr()), arguments.ptr(), nullptr));
        if (!result) {
            nanobind::raise_python_error();
        }
    } else {
        result = nanobind::dict{};
    }

    for (auto index = std::size_t{}; index < value.field_count(); ++index) {
        const auto key = schema_fields[index].name.get();
        auto field = nanobind::object{nanobind::none()};
        if (value.present(index)) {
            const auto item = value[index];
            field = conversions.to_python(Scalar<>::from(item));
        }
        if (python_type) {
            const auto set_attribute = frozen_dataclass ? PyObject_GenericSetAttr : PyObject_SetAttr;
            if (set_attribute(result.ptr(), key.ptr(), field.ptr()) < 0) {
                nanobind::raise_python_error();
            }
        } else if (PyDict_SetItem(result.ptr(), key.ptr(), field.ptr()) < 0) {
            nanobind::raise_python_error();
        }
    }

    return result;
}

ScalarValue<> from_python_hierarchical(const Schema &schema, std::span<const PythonSchemaField> schema_fields,
                                      nanobind::handle value, const PythonScalarConversions &conversions) {

    struct Construction {
        nanobind::handle value;
        std::span<const PythonSchemaField> schema_fields;
        const PythonScalarConversions *conversions;
    } construction{value, schema_fields, &conversions};
    const auto construct_field = [](void *context, std::size_t index, const ScalarRuntimeType &runtime_type,
                                    void *destination, allocator &memory) {
        const auto &input = *static_cast<const Construction *>(context);
        const auto &field = input.schema_fields[index];
        auto field_value = nanobind::steal<nanobind::object>(
            PyObject_GetAttr(input.value.ptr(), field.name.get().ptr()));
        if (!field_value) {
            nanobind::raise_python_error();
        }
        if (field_value.is_none()) {
            if (!field.optional) {
                PyErr_Format(PyExc_TypeError, "required schema field '%s' cannot be None", field.text.data());
                nanobind::raise_python_error();
            }
            return false;
        }

        if (field.construct != nullptr) {
            field.construct(field_value, runtime_type, destination, memory, *input.conversions);
            return true;
        }

        auto converted = field.conversion != nullptr
                             ? field.conversion(*field.type, field_value, memory, *input.conversions)
                             : input.conversions->from_python(*field.type, field_value, memory);
        runtime_type.construct_from_input(destination, details::scalar_data(converted), memory);
        return true;
    };
    const auto fields = ScalarFieldConstruction{&construction, +construct_field};

    if (details::current_scalar_allocation_pool() != nullptr) {
        return ScalarValue<>{details::HierarchicalScalarValueFactory::make(schema, fields)};
    }

    auto shared_memory = details::scalar_value_allocator(nullptr);
    return ScalarValue<>{details::HierarchicalScalarValueFactory::make(schema, fields, &shared_memory)};
}

nanobind::object to_python_byte(Scalar<> value, const PythonScalarConversions &) {
    return nanobind::int_{std::to_integer<unsigned int>(unchecked_scalar_cast<byte>(value).value())};
}

nanobind::object to_python_bool(Scalar<> value, const PythonScalarConversions &) {
    return nanobind::bool_{unchecked_scalar_cast<bool>(value).value()};
}

nanobind::object to_python_i64(Scalar<> value, const PythonScalarConversions &) {
    return nanobind::int_{unchecked_scalar_cast<i64>(value).value()};
}

nanobind::object to_python_double(Scalar<> value, const PythonScalarConversions &) {
    return nanobind::float_{unchecked_scalar_cast<double>(value).value()};
}

nanobind::object to_python_date_time(Scalar<> value, const PythonScalarConversions &) {
    return nanobind::cast(unchecked_scalar_cast<date_time_t>(value).value());
}

nanobind::object to_python_date(Scalar<> value, const PythonScalarConversions &) {
    const auto days = unchecked_scalar_cast<date_t>(value).value();
    constexpr auto first_day = date_t{std::chrono::year{1} / std::chrono::January / std::chrono::day{1}};
    constexpr auto last_day = date_t{std::chrono::year{9999} / std::chrono::December / std::chrono::day{31}};
    if (days < first_day || days > last_day) {
        PyErr_SetString(PyExc_OverflowError, "hgraph.date_t is outside the datetime.date range");
        nanobind::raise_python_error();
    }

    const auto date = std::chrono::year_month_day{days};
    const auto year = static_cast<int>(date.year());
    const auto date_type = nanobind::module_::import_("datetime").attr("date");
    return date_type(year, static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()));
}

nanobind::object to_python_time_of_day(Scalar<> value, const PythonScalarConversions &) {
    const auto time = unchecked_scalar_cast<time_of_day_t>(value).value().time_since_midnight();
    const auto clock = std::chrono::hh_mm_ss{time};
    const auto time_type = nanobind::module_::import_("datetime").attr("time");
    return time_type(clock.hours().count(), clock.minutes().count(), clock.seconds().count(),
                     clock.subseconds().count());
}

nanobind::object to_python_timedelta(Scalar<> value, const PythonScalarConversions &) {
    const auto count = unchecked_scalar_cast<timedelta_t>(value).value().count();
    constexpr auto microseconds_per_day = std::int64_t{86'400'000'000};
    const auto days = count / microseconds_per_day;
    const auto within_day = count % microseconds_per_day;
    const auto seconds = within_day / 1'000'000;
    const auto microseconds = within_day % 1'000'000;
    const auto timedelta = nanobind::module_::import_("datetime").attr("timedelta");
    return timedelta(days, seconds, microseconds);
}

nanobind::object to_python_string(Scalar<> value, const PythonScalarConversions &conversions) {
    const auto text = unchecked_scalar_cast<string>(value).value();
    return scalar_identity_cache().materialize(value, conversions, [&] { return decode_string(text); });
}

nanobind::object to_python_symbol(Scalar<> value, const PythonScalarConversions &conversions) {
    return conversions.symbol_to_python(unchecked_scalar_cast<symbol>(value).value());
}

nanobind::object to_python_type_scalar(Scalar<> value, const PythonScalarConversions &conversions) {
    const auto *type = type_cast<TypeScalarType>(&value.type());
    if (type == nullptr) {
        throw std::logic_error{"a TypeScalar runtime value has no TypeScalarType"};
    }
    const auto &data = details::scalar_data(value);
    const auto *target = static_cast<const Type *>(nullptr);
    data.runtime_type().read_value(data.mode(), data.data_word(), &target);
    if (target == nullptr) {
        throw std::logic_error{"a TypeScalar runtime value has no descriptor"};
    }
    return conversions.python_type_annotation(*target, TypeMap{});
}

nanobind::object to_python_view_default(Scalar<> value, const PythonScalarConversions &conversions,
                                        const std::shared_ptr<CallbackLifetime> &lifetime,
                                        std::uint64_t generation) {
    auto result = value.visit(
        [&](const Scalar<Dict<SCALAR, SCALAR>> *dictionary) -> nanobind::object {
            return nanobind::cast(PythonDictView{*dictionary, conversions, lifetime, generation});
        },
        [&]<typename T>(const Scalar<T> *scalar) -> nanobind::object {
            return conversions.to_python(Scalar<>::from(*scalar));
        },
        ddv::noop);
    if (!result) {
        throw std::invalid_argument{"no Python view conversion is registered for this scalar value"};
    }

    return std::move(*result);
}

nanobind::object to_python_bytes(Scalar<> value, const PythonScalarConversions &) {
    auto exporter = nanobind::cast(BytesExporter{ScalarValue<hg::bytes>{unchecked_scalar_cast<hg::bytes>(value)}});
    auto *result = PyMemoryView_FromObject(exporter.ptr());
    if (result == nullptr) {
        nanobind::raise_python_error();
    }
    return nanobind::steal<nanobind::object>(result);
}

bool is_frozen_dataclass(nanobind::handle python_type) {
    auto parameters = nanobind::steal<nanobind::object>(
        PyObject_GetAttrString(python_type.ptr(), "__dataclass_params__"));
    if (!parameters) {
        if (PyErr_ExceptionMatches(PyExc_AttributeError)) {
            PyErr_Clear();
            return false;
        }
        nanobind::raise_python_error();
    }

    auto frozen = nanobind::steal<nanobind::object>(PyObject_GetAttrString(parameters.ptr(), "frozen"));
    if (!frozen) {
        if (PyErr_ExceptionMatches(PyExc_AttributeError)) {
            PyErr_Clear();
            return false;
        }
        nanobind::raise_python_error();
    }

    const auto result = PyObject_IsTrue(frozen.ptr());
    if (result < 0) {
        nanobind::raise_python_error();
    }
    return result != 0;
}

nanobind::object to_python_buffer(Scalar<> value, const PythonScalarConversions &) {
    return nanobind::cast(unchecked_scalar_cast<hg::buffer>(value).value());
}

} // namespace

const PythonCollectionSource *python_collection_source(const ScalarType &type) noexcept {
    if (typeid(type) != typeid(PythonObjectScalarType)) {
        return nullptr;
    }
    return static_cast<const PythonObjectScalarType &>(type).source_shape();
}

void bind_bytes_exporter(nanobind::module_ &module) {
    nanobind::class_<BytesExporter>(module, "_BytesExporter", nanobind::type_slots{bytes_exporter_slots});
}

struct NB_HIDDEN PythonScalarConversions::Impl {
    struct PythonSymbol {
        symbol native_value;
        PyObject *python_object{};
    };

    struct PythonType {
        Object type;
        const ScalarType *scalar_type;
        bool explicit_mapping;
    };

    struct PythonSchemaTemplate {
        Object python_type;
        const Schema *scalar_schema;
        const Schema *time_series_schema;
        bool frozen_dataclass;
    };

    struct PythonSchemaClass {
        Object python_type;
        bool frozen_dataclass;
    };

    struct PythonGenericScalarKey {
        const ScalarType *origin;
        std::vector<const Type *> arguments;

        bool operator==(const PythonGenericScalarKey &) const noexcept = default;
    };

    struct PythonGenericScalarKeyHash {
        std::size_t operator()(const PythonGenericScalarKey &key) const noexcept {
            auto result = std::hash<const ScalarType *>{}(key.origin);
            for (const auto *argument : key.arguments) {
                result ^= std::hash<const Type *>{}(argument) + 0x9e3779b9 + (result << 6) + (result >> 2);
            }
            return result;
        }
    };

    ScalarDispatch<PythonScalarOperations> operations;
    std::unordered_map<PyObject *, PythonType> python_types;
    std::unordered_map<const EnumScalarType *, Object> python_enum_classes;
    std::unordered_map<PythonGenericScalarKey, const ScalarType *, PythonGenericScalarKeyHash> python_generic_types;
    std::unordered_map<PythonCollectionSourceKey, const PythonObjectScalarType *, PythonCollectionSourceKeyHash>
        python_collection_source_types;
    std::unordered_map<const ScalarType *, const PythonObjectScalarRuntimeType *> python_object_types;
    std::unordered_map<const ScalarType *, Object> python_object_classes;
    std::unordered_map<const ScalarType *, Object> python_type_by_scalar_type;
    std::unordered_map<const ScalarType *, Object> python_generic_type_annotations;
    std::unordered_map<const Type *, Object> python_type_annotations;
    std::unordered_map<const ScalarType *, PythonSchemaClass> python_schemas;
    std::unordered_map<const Schema *, Object> python_time_series_schemas;
    std::unordered_map<const Schema *, PythonSchemaMetadata> python_schema_fields;
    std::unordered_map<std::uint64_t, PythonSchemaTemplate> python_schema_templates;
    Object symbol_python_type;
    Object symbol_id_attribute;
    Object symbol_null_attribute;
    std::vector<PythonSymbol> symbols_by_id;
    PyObject *null_symbol{};

    PythonToScalar from_python_handler(const ScalarType &type) const noexcept {
        const auto *registered = operations.find(type, &PythonScalarOperations::from_python);
        return registered == nullptr ? nullptr : registered->from_python;
    }

    void release_python_references() noexcept {
        auto python_types = std::exchange(this->python_types, {});
        auto python_enum_classes = std::exchange(this->python_enum_classes, {});
        auto python_object_classes = std::exchange(this->python_object_classes, {});
        auto python_type_by_scalar_type = std::exchange(this->python_type_by_scalar_type, {});
        auto python_generic_type_annotations = std::exchange(this->python_generic_type_annotations, {});
        auto python_schemas = std::exchange(this->python_schemas, {});
        auto python_time_series_schemas = std::exchange(this->python_time_series_schemas, {});
        auto python_schema_fields = std::exchange(this->python_schema_fields, {});
        auto python_schema_templates = std::exchange(this->python_schema_templates, {});
        auto symbol_python_type = std::exchange(this->symbol_python_type, {});
        auto symbol_id_attribute = std::exchange(this->symbol_id_attribute, {});
        auto symbol_null_attribute = std::exchange(this->symbol_null_attribute, {});
        auto symbols_by_id = std::exchange(this->symbols_by_id, {});
        const auto null_symbol = std::exchange(this->null_symbol, nullptr);

        for (const auto &entry : symbols_by_id) {
            if (entry.python_object != nullptr) {
                Object::release_reference(entry.python_object);
            }
        }
        if (null_symbol != nullptr) {
            Object::release_reference(null_symbol);
        }
    }

    ~Impl() { release_python_references(); }

    nanobind::object make_symbol(nanobind::handle value) {
        if (value.is_none()) {
            return symbol_to_python(symbol{});
        }
        if (symbol_python_type && value.type().ptr() == symbol_python_type.get().ptr()) {
            return symbol_to_python(symbol_from_python(value));
        }

        auto text = nanobind::steal<nanobind::object>(PyObject_Str(value.ptr()));
        if (!text) {
            nanobind::raise_python_error();
        }

        Py_ssize_t length{};
        const auto *utf8 = PyUnicode_AsUTF8AndSize(text.ptr(), &length);
        if (utf8 == nullptr) {
            nanobind::raise_python_error();
        }
        return symbol_to_python(symbol{std::string_view{utf8, static_cast<std::size_t>(length)}});
    }

    nanobind::object symbol_to_python(symbol value) {
        if (!symbol_python_type) {
            throw std::logic_error{"hgraph.Symbol must be registered before converting a symbol"};
        }

        if (value.has_value()) {
            const auto id = value.id();
            if (id >= symbols_by_id.size()) {
                symbols_by_id.resize(static_cast<std::size_t>(id) + 1);
            }

            if (const auto python_object = symbols_by_id[id].python_object; python_object != nullptr) {
                return nanobind::borrow<nanobind::object>(nanobind::handle{python_object});
            }

            auto result = new_python_symbol(value);
            auto &entry = symbols_by_id[id];
            if (entry.python_object == nullptr) {
                entry.native_value = value;
                entry.python_object = result.release().ptr();
            }
            return nanobind::borrow<nanobind::object>(nanobind::handle{entry.python_object});
        }

        if (null_symbol != nullptr) {
            return nanobind::borrow<nanobind::object>(nanobind::handle{null_symbol});
        }

        auto result = new_python_symbol(value);
        if (null_symbol == nullptr) {
            null_symbol = result.release().ptr();
        }
        return nanobind::borrow<nanobind::object>(nanobind::handle{null_symbol});
    }

    symbol symbol_from_python(nanobind::handle value) const {
        if (!symbol_python_type || value.type().ptr() != symbol_python_type.get().ptr()) {
            throw std::invalid_argument{"expected the registered hgraph.Symbol type"};
        }

        auto id_object = nanobind::steal<nanobind::object>(
            PyObject_GetAttr(value.ptr(), symbol_id_attribute.get().ptr()));
        if (!id_object) {
            nanobind::raise_python_error();
        }
        const auto id = PyLong_AsUnsignedLong(id_object.ptr());
        if (id == static_cast<unsigned long>(-1) && PyErr_Occurred() != nullptr) {
            nanobind::raise_python_error();
        }
        if (id > std::numeric_limits<std::uint32_t>::max()) {
            throw std::invalid_argument{"hgraph.Symbol has an invalid symbol id"};
        }

        const auto native_id = static_cast<std::uint32_t>(id);
        if (native_id == std::numeric_limits<std::uint32_t>::max()) {
            if (null_symbol != value.ptr()) {
                throw std::invalid_argument{"hgraph.Symbol has an invalid symbol id"};
            }
            return {};
        }
        if (native_id >= symbols_by_id.size()) {
            throw std::invalid_argument{"hgraph.Symbol has an invalid symbol id"};
        }

        const auto &entry = symbols_by_id[native_id];
        if (entry.python_object != value.ptr()) {
            throw std::invalid_argument{"hgraph.Symbol has an invalid symbol id"};
        }
        return entry.native_value;
    }

    nanobind::object new_python_symbol(symbol value) const {
        auto symbol_class = nanobind::borrow<nanobind::object>(symbol_python_type.get());
        auto string_type = nanobind::module_::import_("builtins").attr("str");
        auto text = decode_string(value.text());
        auto result = string_type.attr("__new__")(symbol_class, text);
        const auto id_value = nanobind::int_{value.id()};
        const auto null_value = nanobind::bool_{!value.has_value()};
        if (PyObject_GenericSetAttr(result.ptr(), symbol_id_attribute.get().ptr(), id_value.ptr()) < 0 ||
            PyObject_GenericSetAttr(result.ptr(), symbol_null_attribute.get().ptr(), null_value.ptr()) < 0) {
            nanobind::raise_python_error();
        }
        return result;
    }

    PythonSchemaMetadata &schema_metadata(const Schema &schema) {
        if (const auto found = python_schema_fields.find(&schema); found != python_schema_fields.end()) {
            return found->second;
        }

        auto fields = std::vector<PythonSchemaField>{};
        fields.reserve(schema.field_count());
        for (const auto &field : schema.fields()) {
            const auto *field_type = type_cast<ScalarType>(field.type);
            if (field_type == nullptr) {
                throw std::invalid_argument{"Python bundle schemas require scalar fields"};
            }

            const auto conversion = type_cast<HierarchicalScalarType>(field_type) == nullptr &&
                                            !python_object_types.contains(field_type)
                                        ? from_python_handler(*field_type)
                                        : nullptr;

            const auto name = field.name.text();
            auto python_name = nanobind::str{name.data(), name.size()};
            fields.push_back(PythonSchemaField{Object{python_name}, name, field_type, field.optional, conversion,
                                               schema_field_constructor(conversion, *field_type)});
        }
        return python_schema_fields.emplace(&schema, PythonSchemaMetadata{std::move(fields)}).first->second;
    }

    bool frozen_dataclass(const Schema &schema) const noexcept {
        const auto &scalar_type = hierarchical_scalar_type(schema);
        if (const auto found = python_schemas.find(&scalar_type); found != python_schemas.end()) {
            return found->second.frozen_dataclass;
        }

        const auto *identity = std::get_if<TemplateSchemaIdentity>(&schema.identity());
        const auto *declaration = identity == nullptr ? nullptr : std::get_if<RuntimeSchemaId>(&identity->primary);
        if (declaration == nullptr) {
            return false;
        }
        const auto family = python_schema_templates.find(declaration->value());
        return family != python_schema_templates.end() && family->second.frozen_dataclass;
    }

    bool is_python_schema(const ScalarType &type) const noexcept {
        if (python_schemas.contains(&type)) {
            return true;
        }

        const auto *hierarchical = type_cast<HierarchicalScalarType>(&type);
        if (hierarchical == nullptr) {
            return false;
        }
        const auto &schema = static_cast<const Schema &>(hierarchical->schema_type());
        const auto *identity = std::get_if<TemplateSchemaIdentity>(&schema.identity());
        const auto *declaration = identity == nullptr ? nullptr : std::get_if<RuntimeSchemaId>(&identity->primary);
        return declaration != nullptr && python_schema_templates.contains(declaration->value());
    }

    static nanobind::object to_python_structural(Scalar<> value, const PythonScalarConversions &conversions) {
        auto result = value.visit(
            [&conversions](const Scalar<List<SCALAR>> *scalar) -> nanobind::object {
                return to_python_list(*scalar, conversions);
            },
            [&conversions](const Scalar<TUPLE> *scalar) -> nanobind::object {
                return to_python_tuple(*scalar, conversions);
            },
            [&conversions](const Scalar<Set<SCALAR>> *scalar) -> nanobind::object {
                return to_python_set(*scalar, conversions);
            },
            [&conversions](const Scalar<Dict<SCALAR, SCALAR>> *scalar) -> nanobind::object {
                return to_python_dict(*scalar, conversions);
            },
            [&conversions](const Scalar<STRUCT> *scalar) -> nanobind::object {
                return to_python_struct(*scalar, conversions);
            },
            [&conversions](const Scalar<HIERARCHICAL> *scalar) -> nanobind::object {
                const auto &schema = scalar->type().schema();
                return scalar_identity_cache().materialize(*scalar, conversions, [&] {
                    return to_python_hierarchical(*scalar, conversions.impl_->schema_metadata(schema).fields,
                                                  conversions.impl_->frozen_dataclass(schema), conversions);
                });
            },
            [](const auto *) -> nanobind::object {
                throw std::invalid_argument{"no Python conversion is registered for this scalar runtime type"};
            },
            ddv::noop);
        if (!result) {
            throw std::invalid_argument{"no Python conversion is registered for this scalar value"};
        }
        return std::move(*result);
    }
};

void PythonScalarConversionContext::merge(const PythonScalarConversionContext &other) {
    for (const auto &registration : other.registrations_) {
        add(*registration.semantic_class, registration.operations);
    }
}

void PythonScalarConversionContext::add(const std::type_info &semantic_class,
                                        PythonScalarOperations operations) {
    if (std::ranges::any_of(registrations_, [&](const auto &registration) {
            return *registration.semantic_class == semantic_class;
        })) {
        throw std::invalid_argument{"Python scalar conversion contexts contain the same scalar type"};
    }

    registrations_.push_back({&semantic_class, std::move(operations)});
    rebuild_dispatch();
}

void PythonScalarConversionContext::rebuild_dispatch() {
    auto dispatch = std::make_shared<ScalarDispatch<PythonScalarOperations>>();
    for (const auto &registration : registrations_) {
        if (!dispatch->add(*registration.semantic_class, registration.operations)) {
            throw std::logic_error{"a Python scalar conversion context contains a duplicate registration"};
        }
    }
    dispatch_ = std::move(dispatch);
}

bool PythonScalarConversionContext::affects(const Type &type) const {
    if (dispatch_ == nullptr) {
        return false;
    }

    if (type.is_scalar() && dispatch_->find(static_cast<const ScalarType &>(type), [](const auto &operations) {
            return operations.to_python != nullptr || operations.to_python_view != nullptr;
        })) {
        return true;
    }

    struct ChildSearch {
        const PythonScalarConversionContext &context;
        bool affected{};
    } search{*this};
    type.for_each_child_type(&search, [](void *context, const Type &child) {
        auto &search = *static_cast<ChildSearch *>(context);
        if (!search.affected) {
            search.affected = search.context.affects(child);
        }
    });
    return search.affected;
}

ScalarToPython PythonScalarConversionContext::to_python_handler(
    const ScalarRuntimeType &runtime_type) const noexcept {
    if (dispatch_ == nullptr) {
        return nullptr;
    }
    const auto *operations = dispatch_->find(runtime_type, [](const auto &candidate) {
        return candidate.to_python != nullptr;
    });
    return operations == nullptr ? nullptr : operations->to_python;
}

ScalarToPythonView PythonScalarConversionContext::to_python_view_handler(
    const ScalarRuntimeType &runtime_type) const noexcept {
    if (dispatch_ == nullptr) {
        return nullptr;
    }
    const auto *operations = dispatch_->find(runtime_type, [](const auto &candidate) {
        return candidate.to_python_view != nullptr;
    });
    return operations == nullptr ? nullptr : operations->to_python_view;
}

PythonScalarConversions::PythonScalarConversions() : impl_{std::make_shared<Impl>()} {
    impl_->symbol_id_attribute = Object{nanobind::str{"_symbol_id"}};
    impl_->symbol_null_attribute = Object{nanobind::str{"_is_null"}};

    const auto add_builtin = [this](const ScalarType &type, PythonScalarOperations operations) {
        if (!impl_->operations.add(type, std::move(operations))) {
            throw std::logic_error{"a built-in Python scalar conversion was registered twice"};
        }
    };

    add_builtin(byte_type(),
                {.from_python = &from_python_primitive<byte, &read_python_byte>, .to_python = &to_python_byte});
    add_builtin(bool_type(),
                {.from_python = &from_python_primitive<bool, &read_python_bool>, .to_python = &to_python_bool});
    add_builtin(int64_type(),
                {.from_python = &from_python_primitive<i64, &read_python_i64>, .to_python = &to_python_i64});
    add_builtin(double_type(),
        {.from_python = &from_python_primitive<double, &read_python_double>, .to_python = &to_python_double});
    add_builtin(date_type(),
                {.from_python = &from_python_primitive<date_t, &read_python_date>, .to_python = &to_python_date});
    add_builtin(time_of_day_type(),
        {.from_python = &from_python_primitive<time_of_day_t, &read_python_time_of_day>,
         .to_python = &to_python_time_of_day});
    add_builtin(evaluation_time_type(),
        {.from_python = &from_python_primitive<date_time_t, &read_python_date_time>,
         .to_python = &to_python_date_time});
    add_builtin(timedelta_type(),
        {.from_python = &from_python_primitive<timedelta_t, &read_python_timedelta>,
         .to_python = &to_python_timedelta});
    add_builtin(string_type(), {.from_python = &from_python_string, .to_python = &to_python_string});
    add_builtin(bytes_type(), {.from_python = &from_python_bytes, .to_python = &to_python_bytes});
    add_builtin(hg::details::scalar_type_for<hg::buffer>(),
                {.from_python = &from_python_buffer, .to_python = &to_python_buffer});
    add_builtin(symbol_type(),
        {.from_python = &from_python_primitive<symbol, &read_python_symbol>, .to_python = &to_python_symbol});

    (void)add<EnumScalarType>(PythonScalarOperations{.to_python = &to_python_enum});
    (void)add<PythonObjectScalarType>(PythonScalarOperations{.to_python = &to_python_python_object});

    const auto add_python_builtin = [this](nanobind::handle python_type, const ScalarType &scalar_type) {
        impl_->python_types.emplace(python_type.ptr(), Impl::PythonType{Object{python_type}, &scalar_type, true});
        impl_->python_type_by_scalar_type.try_emplace(&scalar_type, Object{python_type});
    };

    const auto builtins = nanobind::module_::import_("builtins");
    add_python_builtin(builtins.attr("bool"), bool_type());
    add_python_builtin(builtins.attr("int"), int64_type());
    add_python_builtin(builtins.attr("float"), double_type());
    add_python_builtin(builtins.attr("str"), string_type());
    add_python_builtin(builtins.attr("bytes"), bytes_type());
    add_python_builtin(builtins.attr("memoryview"), bytes_type());
    const auto datetime = nanobind::module_::import_("datetime");
    add_python_builtin(datetime.attr("date"), date_type());
    add_python_builtin(datetime.attr("time"), time_of_day_type());
    add_python_builtin(datetime.attr("datetime"), evaluation_time_type());
    add_python_builtin(datetime.attr("timedelta"), timedelta_type());
}

PythonScalarConversions PythonScalarConversions::with_context(PythonScalarConversionContext context) const {
    auto result = *this;
    result.context_ = std::make_shared<const PythonScalarConversionContext>(std::move(context));
    return result;
}

PythonScalarConversions PythonScalarConversions::with_identity_cache(bool enabled) const {
    auto result = *this;
    result.identity_cache_enabled_ = enabled;
    return result;
}

void PythonScalarConversions::merge_default_context(const PythonScalarConversionContext &context) {
    auto merged = std::make_shared<PythonScalarConversionContext>();
    if (default_context_ != nullptr) {
        merged->merge(*default_context_);
    }
    merged->merge(context);
    default_context_ = std::move(merged);
}

bool PythonScalarConversions::context_affects(const Type &type) const {
    return (context_ != nullptr && context_->affects(type)) ||
           (default_context_ != nullptr && default_context_->affects(type));
}

PythonScalarConversions::~PythonScalarConversions() = default;

void PythonScalarConversions::release_python_references() noexcept { impl_->release_python_references(); }

ScalarDispatch<PythonScalarOperations> &PythonScalarConversions::operation_dispatch() noexcept {
    return impl_->operations;
}

bool PythonScalarConversions::add_python_type(nanobind::handle python_type, const ScalarType &type) {
    if (!PyType_Check(python_type.ptr())) {
        throw std::invalid_argument{"a Python scalar type registration requires a Python type"};
    }

    auto *type_key = python_type.ptr();
    const auto added =
        impl_->python_types.emplace(type_key, Impl::PythonType{Object{python_type}, &type, true}).second;
    if (added && &type == &symbol_type()) {
        impl_->symbol_python_type = Object{python_type};
    }
    if (added) {
        impl_->python_type_by_scalar_type.try_emplace(&type, Object{python_type});
    }
    return added;
}

const ScalarType &PythonScalarConversions::add_python_schema(nanobind::handle python_type, const hg::Schema &schema) {
    if (!PyType_Check(python_type.ptr())) {
        throw std::invalid_argument{"a Python schema registration requires a Python type"};
    }

    const auto &scalar_type = hierarchical_scalar_type(schema);
    auto *type_key = python_type.ptr();
    if (const auto found = impl_->python_types.find(type_key); found != impl_->python_types.end()) {
        if (found->second.scalar_type != &scalar_type) {
            throw std::invalid_argument{"a Python schema class already has a different scalar type"};
        }
        return scalar_type;
    }

    const auto frozen_dataclass = is_frozen_dataclass(python_type);
    impl_->python_types.emplace(type_key, Impl::PythonType{Object{python_type}, &scalar_type, true});
    impl_->python_schemas.emplace(&scalar_type, Impl::PythonSchemaClass{Object{python_type}, frozen_dataclass});
    return scalar_type;
}

void PythonScalarConversions::add_python_time_series_schema(nanobind::handle python_type,
                                                            const hg::Schema &schema) {
    if (!PyType_Check(python_type.ptr())) {
        throw std::invalid_argument{"a Python time-series schema registration requires a Python type"};
    }
    if (!schema.is_resolved()) {
        return;
    }

    impl_->python_time_series_schemas.try_emplace(&schema, Object{python_type});
}

const ScalarType &PythonScalarConversions::add_python_enum(nanobind::handle python_type) {
    if (!PyType_Check(python_type.ptr())) {
        throw std::invalid_argument{"a Python scalar type registration requires a Python type"};
    }

    const auto enum_module = nanobind::module_::import_("enum");
    const auto enum_base = enum_module.attr("Enum");
    const auto is_enum = PyObject_IsSubclass(python_type.ptr(), enum_base.ptr());
    if (is_enum < 0) {
        nanobind::raise_python_error();
    }
    if (is_enum == 0) {
        return add_python_type(python_type);
    }

    const auto flag_base = enum_module.attr("Flag");
    const auto is_flag = PyObject_IsSubclass(python_type.ptr(), flag_base.ptr());
    if (is_flag < 0) {
        nanobind::raise_python_error();
    }
    if (is_flag != 0) {
        return add_python_type(python_type);
    }

    const auto python_members = nanobind::steal<nanobind::object>(
        PyObject_GetAttrString(python_type.ptr(), "__members__"));
    if (!python_members) {
        nanobind::raise_python_error();
    }
    const auto member_count = PyMapping_Size(python_members.ptr());
    if (member_count <= 0) {
        if (member_count < 0) {
            nanobind::raise_python_error();
        }
        return add_python_type(python_type);
    }

    struct PythonMember {
        std::string name;
        std::int64_t signed_value;
        std::uint64_t unsigned_value;
    };
    auto members = std::vector<PythonMember>{};
    members.reserve(static_cast<std::size_t>(member_count));
    auto has_negative_value = false;
    auto has_unsigned_only_value = false;
    auto has_non_integer_value = false;
    auto minimum_signed_value = std::int64_t{};
    auto maximum_signed_value = std::int64_t{};
    auto maximum_unsigned_value = std::uint64_t{};

    const auto python_items = nanobind::steal<nanobind::object>(PyMapping_Items(python_members.ptr()));
    if (!python_items) {
        nanobind::raise_python_error();
    }
    for (auto index = Py_ssize_t{}; index < member_count; ++index) {
        auto *entry = PyList_GetItem(python_items.ptr(), index);
        if (entry == nullptr) {
            nanobind::raise_python_error();
        }
        auto *name_object = PyTuple_GetItem(entry, 0);
        auto *member_object = PyTuple_GetItem(entry, 1);
        if (name_object == nullptr || member_object == nullptr) {
            nanobind::raise_python_error();
        }
        Py_ssize_t name_length{};
        const auto *name_text = PyUnicode_AsUTF8AndSize(name_object, &name_length);
        if (name_text == nullptr) {
            nanobind::raise_python_error();
        }
        auto python_value = nanobind::steal<nanobind::object>(PyObject_GetAttrString(member_object, "value"));
        if (!python_value) {
            nanobind::raise_python_error();
        }
        if (!PyLong_Check(python_value.ptr()) || PyBool_Check(python_value.ptr())) {
            has_non_integer_value = true;
            continue;
        }

        auto overflow = 0;
        const auto signed_value = static_cast<std::int64_t>(PyLong_AsLongLongAndOverflow(python_value.ptr(), &overflow));
        if (overflow == 0) {
            if (PyErr_Occurred() != nullptr) {
                nanobind::raise_python_error();
            }
            has_negative_value = has_negative_value || signed_value < 0;
            if (members.empty()) {
                minimum_signed_value = signed_value;
                maximum_signed_value = signed_value;
            } else {
                minimum_signed_value = std::min(minimum_signed_value, signed_value);
                maximum_signed_value = std::max(maximum_signed_value, signed_value);
            }
            maximum_unsigned_value = std::max(maximum_unsigned_value, static_cast<std::uint64_t>(signed_value));
            members.push_back(PythonMember{std::string{name_text, static_cast<std::size_t>(name_length)},
                                           signed_value, static_cast<std::uint64_t>(signed_value)});
            continue;
        }

        PyErr_Clear();
        if (overflow < 0) {
            throw std::overflow_error{"Python enum integer values must fit a 64-bit underlying type"};
        }
        const auto unsigned_value = PyLong_AsUnsignedLongLong(python_value.ptr());
        if (unsigned_value == static_cast<unsigned long long>(-1) && PyErr_Occurred() != nullptr) {
            PyErr_Clear();
            throw std::overflow_error{"Python enum integer values must fit a 64-bit underlying type"};
        }
        has_unsigned_only_value = true;
        maximum_unsigned_value = std::max(maximum_unsigned_value, static_cast<std::uint64_t>(unsigned_value));
        members.push_back(PythonMember{std::string{name_text, static_cast<std::size_t>(name_length)}, 0,
                                       static_cast<std::uint64_t>(unsigned_value)});
    }

    if (has_non_integer_value) {
        if (!members.empty()) {
            throw std::invalid_argument{"Python enum members must all have integer values"};
        }
        return add_python_type(python_type);
    }

    if (has_negative_value && has_unsigned_only_value) {
        throw std::overflow_error{"Python enum integer values must fit one signed or unsigned 64-bit type"};
    }

    const auto is_signed = has_negative_value;
    auto underlying_size = std::size_t{8};
    for (const auto size : {std::size_t{1}, std::size_t{2}, std::size_t{4}}) {
        const auto fits = [&] {
            if (!is_signed) {
                const auto maximum = size == 8 ? std::numeric_limits<std::uint64_t>::max()
                                               : (std::uint64_t{1} << (size * 8)) - 1;
                return maximum_unsigned_value <= maximum;
            }
            const auto limit = std::int64_t{1} << (size * 8 - 1);
            return minimum_signed_value >= -limit && maximum_signed_value < limit;
        }();
        if (fits) {
            underlying_size = size;
            break;
        }
    }
    auto enum_members = std::vector<EnumScalarMember>{};
    enum_members.reserve(members.size());
    for (const auto &member : members) {
        auto value = is_signed ? static_cast<std::uint64_t>(member.signed_value) : member.unsigned_value;
        if (underlying_size != 8) {
            value &= (std::uint64_t{1} << (underlying_size * 8)) - 1;
        }
        enum_members.push_back(EnumScalarMember{util::symbol{member.name}, value});
    }

    const auto name = nanobind::cast<std::string>(nanobind::getattr(python_type, "__name__"));
    const auto module = nanobind::cast<std::string>(nanobind::getattr(python_type, "__module__"));
    const auto qualified_name = nanobind::cast<std::string>(nanobind::getattr(python_type, "__qualname__"));
    auto full_name = module;
    if (!full_name.empty()) {
        full_name.push_back('.');
    }
    full_name.append(qualified_name);
    auto scalar_type = std::make_unique<EnumScalarType>(util::symbol{full_name}, util::symbol{name}, underlying_size,
                                                        underlying_size * 8, is_signed, std::move(enum_members));
    scalar_type->set_default_runtime_type_factory(&PythonScalarConversions::python_enum_runtime_type_for_type);
    const auto &registered_type = static_cast<const EnumScalarType &>(
        TypeRegistry::instance().register_owned(std::move(scalar_type)));
    return add_python_enum(python_type, registered_type);
}

const EnumScalarType &PythonScalarConversions::add_python_enum(nanobind::handle python_type,
                                                               const EnumScalarType &type) {
    if (!PyType_Check(python_type.ptr())) {
        throw std::invalid_argument{"a Python enum registration requires a Python type"};
    }

    const auto enum_base = nanobind::module_::import_("enum").attr("Enum");
    const auto is_enum = PyObject_IsSubclass(python_type.ptr(), enum_base.ptr());
    if (is_enum < 0) {
        nanobind::raise_python_error();
    }
    if (is_enum == 0) {
        throw std::invalid_argument{"a Python enum registration requires an enum.Enum subclass"};
    }

    const auto members = nanobind::steal<nanobind::object>(PyObject_GetAttrString(python_type.ptr(), "__members__"));
    if (!members) {
        nanobind::raise_python_error();
    }
    const auto member_count = PyMapping_Size(members.ptr());
    if (member_count < 0) {
        nanobind::raise_python_error();
    }

    const auto python_values = nanobind::steal<nanobind::object>(PyMapping_Items(members.ptr()));
    if (!python_values) {
        nanobind::raise_python_error();
    }
    for (auto index = Py_ssize_t{}; index < member_count; ++index) {
        auto *entry = PyList_GetItem(python_values.ptr(), index);
        if (entry == nullptr) {
            nanobind::raise_python_error();
        }
        auto *python_member = PyTuple_GetItem(entry, 1);
        if (python_member == nullptr) {
            nanobind::raise_python_error();
        }
        auto value = nanobind::steal<nanobind::object>(PyObject_GetAttrString(python_member, "value"));
        if (!value) {
            nanobind::raise_python_error();
        }
        if (!PyLong_Check(value.ptr()) || PyBool_Check(value.ptr())) {
            throw std::invalid_argument{"native enum mappings require integer-valued Python enum members"};
        }

        auto matches_native_value = false;
        for (const auto &native_member : type.members()) {
            auto expected_value = nanobind::steal<nanobind::object>(type.underlying_is_signed()
                ? PyLong_FromLongLong(type.signed_value(native_member.value))
                : PyLong_FromUnsignedLongLong(type.normalize_value_bits(native_member.value)));
            if (!expected_value) {
                nanobind::raise_python_error();
            }
            const auto equal = PyObject_RichCompareBool(value.ptr(), expected_value.ptr(), Py_EQ);
            if (equal < 0) {
                nanobind::raise_python_error();
            }
            if (equal != 0) {
                matches_native_value = true;
                break;
            }
        }
        if (!matches_native_value) {
            throw std::invalid_argument{"the Python enum members do not match the native enum members"};
        }
    }

    for (const auto &member : type.members()) {
        const auto name = member.name.text();
        auto python_name = nanobind::steal<nanobind::object>(
            PyUnicode_FromStringAndSize(name.data(), static_cast<Py_ssize_t>(name.size())));
        if (!python_name) {
            nanobind::raise_python_error();
        }
        auto python_member = nanobind::steal<nanobind::object>(PyObject_GetItem(members.ptr(), python_name.ptr()));
        if (!python_member) {
            PyErr_Clear();
            throw std::invalid_argument{"the Python enum members do not match the native enum members"};
        }
        auto python_value = nanobind::steal<nanobind::object>(PyObject_GetAttrString(python_member.ptr(), "value"));
        if (!python_value) {
            PyErr_Clear();
            throw std::invalid_argument{"the Python enum members do not match the native enum members"};
        }
        if (!PyLong_Check(python_value.ptr()) || PyBool_Check(python_value.ptr())) {
            throw std::invalid_argument{"native enum mappings require integer-valued Python enum members"};
        }

        auto expected_value = nanobind::steal<nanobind::object>(type.underlying_is_signed()
            ? PyLong_FromLongLong(type.signed_value(member.value))
            : PyLong_FromUnsignedLongLong(type.normalize_value_bits(member.value)));
        if (!expected_value) {
            nanobind::raise_python_error();
        }
        const auto equal = PyObject_RichCompareBool(python_value.ptr(), expected_value.ptr(), Py_EQ);
        if (equal < 0) {
            nanobind::raise_python_error();
        }
        if (equal == 0) {
            throw std::invalid_argument{"the Python enum members do not match the native enum members"};
        }
    }

    auto *type_key = python_type.ptr();
    const auto python_type_entry = impl_->python_types.find(type_key);
    if (python_type_entry != impl_->python_types.end() && python_type_entry->second.scalar_type != &type) {
        throw std::invalid_argument{"a Python enum class already has a different scalar type"};
    }
    const auto enum_class_entry = impl_->python_enum_classes.find(&type);
    if (enum_class_entry != impl_->python_enum_classes.end() &&
        enum_class_entry->second.get().ptr() != python_type.ptr()) {
        throw std::invalid_argument{"a native enum type already has a different Python enum class"};
    }

    type.set_default_runtime_type_factory(&PythonScalarConversions::python_enum_runtime_type_for_type);
    if (python_type_entry != impl_->python_types.end()) {
        python_type_entry->second.explicit_mapping = true;
    } else {
        impl_->python_types.emplace(type_key, Impl::PythonType{Object{python_type}, &type, true});
    }
    if (enum_class_entry == impl_->python_enum_classes.end()) {
        impl_->python_enum_classes.emplace(&type, Object{python_type});
    }
    return type;
}

void PythonScalarConversions::add_python_schema_template(nanobind::handle python_type, const hg::Schema &scalar_schema,
                                                         const hg::Schema &time_series_schema) {
    if (!PyType_Check(python_type.ptr())) {
        throw std::invalid_argument{"a Python schema template registration requires a Python type"};
    }

    const auto *scalar_identity = std::get_if<TemplateSchemaIdentity>(&scalar_schema.identity());
    const auto *time_series_identity = std::get_if<TemplateSchemaIdentity>(&time_series_schema.identity());
    if (scalar_identity == nullptr || time_series_identity == nullptr ||
        scalar_identity->primary != time_series_identity->primary ||
        scalar_identity->arguments != time_series_identity->arguments) {
        throw std::invalid_argument{"Python schema projections must share one template identity"};
    }
    const auto *declaration_id = std::get_if<RuntimeSchemaId>(&scalar_identity->primary);
    if (declaration_id == nullptr) {
        throw std::invalid_argument{"a Python schema template requires a runtime declaration identity"};
    }

    const auto [entry, inserted] = impl_->python_schema_templates.try_emplace(
        declaration_id->value(),
        Impl::PythonSchemaTemplate{Object{python_type}, &scalar_schema, &time_series_schema,
                                   is_frozen_dataclass(python_type)});
    if (!inserted && (entry->second.python_type.get().ptr() != python_type.ptr() ||
                      entry->second.scalar_schema != &scalar_schema ||
                      entry->second.time_series_schema != &time_series_schema)) {
        throw std::invalid_argument{"a Python schema declaration identity is already registered"};
    }
}

nanobind::object PythonScalarConversions::python_schema_class(const hg::Schema &schema) const {
    if (!schema.is_resolved()) {
        return {};
    }

    if (const auto found = impl_->python_time_series_schemas.find(&schema);
        found != impl_->python_time_series_schemas.end()) {
        return nanobind::borrow<nanobind::object>(found->second.get());
    }

    const auto *template_identity = std::get_if<TemplateSchemaIdentity>(&schema.identity());
    const auto *declaration_id = template_identity == nullptr
                                     ? nullptr
                                     : std::get_if<RuntimeSchemaId>(&template_identity->primary);
    const auto family = declaration_id == nullptr
                            ? impl_->python_schema_templates.end()
                            : impl_->python_schema_templates.find(declaration_id->value());
    if (family != impl_->python_schema_templates.end()) {
        auto scalar_type_map = TypeMap{};
        const auto scalar_match = family->second.scalar_schema->match(schema, scalar_type_map);
        auto time_series_type_map = TypeMap{};
        const auto time_series_match = family->second.time_series_schema->match(schema, time_series_type_map);
        if (!scalar_match && !time_series_match) {
            return {};
        }

        auto matching_type_map = std::optional<TypeMap>{};
        if (time_series_match && &family->second.time_series_schema->resolve(time_series_type_map) == &schema) {
            matching_type_map.emplace(std::move(time_series_type_map));
        } else if (scalar_match && &family->second.scalar_schema->resolve(scalar_type_map) == &schema) {
            matching_type_map.emplace(std::move(scalar_type_map));
        } else {
            return {};
        }

        const auto &resolved_scalar_schema = family->second.scalar_schema->resolve(*matching_type_map);
        const auto &time_series_schema = family->second.time_series_schema->resolve(*matching_type_map);
        if (!resolved_scalar_schema.is_resolved() || !time_series_schema.is_resolved()) {
            return {};
        }

        const auto hgraph = nanobind::module_::import_("hgraph");
        return hgraph.attr("_make_schema_specialization")(
            nanobind::borrow<nanobind::object>(family->second.python_type.get()),
            TypeDescriptor{resolved_scalar_schema}, TypeDescriptor{time_series_schema});
    }

    if (std::ranges::any_of(schema.fields(), [](const auto &field) {
            return type_cast<ScalarType>(field.type) == nullptr;
        })) {
        return {};
    }
    const auto &scalar_type = hierarchical_scalar_type(schema);
    if (const auto found = impl_->python_schemas.find(&scalar_type); found != impl_->python_schemas.end()) {
        return nanobind::borrow<nanobind::object>(found->second.python_type.get());
    }
    return {};
}

nanobind::object PythonScalarConversions::python_object_class(const ScalarType &type) const {
    const auto found = impl_->python_object_classes.find(&type);
    if (found == impl_->python_object_classes.end()) {
        return {};
    }
    return nanobind::borrow<nanobind::object>(found->second.get());
}

void PythonScalarConversions::register_python_dataclass_schema(const ScalarType &type, const Schema &schema) {
    if (typeid(type) != typeid(PythonObjectScalarType)) {
        throw std::invalid_argument{"a Python dataclass schema requires Python-object scalar storage"};
    }

    static_cast<const PythonObjectScalarType &>(type).set_dataclass_schema(schema);
}

const Schema *PythonScalarConversions::python_dataclass_schema(const ScalarType &type,
                                                               const TypeMap &type_map) const {
    const auto &resolved_type = type.is_resolved() ? type : type.resolve(type_map);
    const auto *scalar_type = type_cast<ScalarType>(&resolved_type);
    if (scalar_type == nullptr || typeid(*scalar_type) != typeid(PythonObjectScalarType)) {
        return nullptr;
    }

    const auto &python_type = static_cast<const PythonObjectScalarType &>(*scalar_type);
    if (const auto *schema = python_type.dataclass_schema()) {
        return schema->is_resolved() ? schema : &schema->resolve(type_map);
    }

    const auto annotation = python_type_annotation(resolved_type, type_map);
    const auto typing = nanobind::module_::import_("typing");
    const auto origin = typing.attr("get_origin")(annotation);
    const auto dataclass_type = origin.is_none() ? annotation : origin;
    if (!nanobind::cast<bool>(nanobind::module_::import_("dataclasses").attr("is_dataclass")(dataclass_type))) {
        return nullptr;
    }

    nanobind::module_::import_("hgraph.reflection").attr("_dataclass_schema")(annotation);
    const auto *schema = python_type.dataclass_schema();
    if (schema == nullptr) {
        throw std::logic_error{"dataclass reflection did not attach its native schema"};
    }
    return schema->is_resolved() ? schema : &schema->resolve(type_map);
}

const Schema *PythonScalarConversions::cached_python_dataclass_schema(const ScalarType &type) const {
    if (!type.is_resolved() || typeid(type) != typeid(PythonObjectScalarType)) {
        return nullptr;
    }

    const auto *schema = static_cast<const PythonObjectScalarType &>(type).dataclass_schema();
    if (schema == nullptr) {
        return nullptr;
    }
    if (!schema->is_resolved()) {
        throw std::logic_error{"a Python dataclass schema must be resolved during wiring"};
    }
    return schema;
}

nanobind::object PythonScalarConversions::python_type_annotation(const Type &type, const TypeMap &type_map) const {
    const Type *resolved_type_pointer = &type;
    if (!type.is_resolved()) {
        try {
            resolved_type_pointer = &type.resolve(type_map);
        } catch (const TypeResolutionError &error) {
            const auto *scalar_type = type_cast<ScalarType>(&type);
            if (error.code() == TypeResolutionErrorCode::unmapped_variable && scalar_type != nullptr &&
                typeid(*scalar_type) == typeid(PythonObjectScalarType)) {
                if (const auto found = impl_->python_generic_type_annotations.find(scalar_type);
                    found != impl_->python_generic_type_annotations.end()) {
                    return nanobind::borrow<nanobind::object>(found->second.get());
                }
            }
            throw;
        }
    }
    const auto &resolved_type = *resolved_type_pointer;
    if (const auto found = impl_->python_type_annotations.find(&resolved_type);
        found != impl_->python_type_annotations.end()) {
        return nanobind::borrow<nanobind::object>(found->second.get());
    }
    const auto remember = [&](nanobind::object annotation) {
        impl_->python_type_annotations.try_emplace(&resolved_type, Object{annotation});
        return annotation;
    };
    const auto apply_type_arguments = [](nanobind::handle origin, std::span<const nanobind::object> arguments) {
        auto tuple = nanobind::tuple_builder{arguments.size()};
        for (auto index = std::size_t{}; index < arguments.size(); ++index) {
            tuple.put(arguments[index]);
        }
        auto key = tuple.commit();
        auto result = nanobind::steal<nanobind::object>(PyObject_GetItem(origin.ptr(), key.ptr()));
        if (!result) {
            nanobind::raise_python_error();
        }
        return result;
    };
    if (const auto *scalar_type = type_cast<ScalarType>(&resolved_type)) {
        if (const auto *type_scalar = type_cast<TypeScalarType>(scalar_type)) {
            const auto argument = python_type_annotation(type_scalar->type(), type_map);
            const auto arguments = std::array{argument};
            return remember(apply_type_arguments(nanobind::module_::import_("builtins").attr("type"), arguments));
        }
        if (const auto found = impl_->python_generic_type_annotations.find(scalar_type);
            found != impl_->python_generic_type_annotations.end()) {
            return remember(nanobind::borrow<nanobind::object>(found->second.get()));
        }
        if (typeid(*scalar_type) == typeid(PythonObjectScalarType)) {
            const auto &python_object_type = static_cast<const PythonObjectScalarType &>(*scalar_type);
            if (!python_object_type.is_specialized()) {
                return remember(python_object_class(*scalar_type));
            }

            auto origin = python_object_class(*python_object_type.generic_origin());
            auto arguments = nanobind::list{};
            for (const auto *argument : python_object_type.template_arguments()) {
                arguments.append(python_type_annotation(*argument, type_map));
            }
            auto argument = nanobind::object{};
            if (arguments.size() == 1) {
                argument = nanobind::borrow<nanobind::object>(arguments[0]);
            } else {
                argument = nanobind::tuple{arguments};
            }
            auto result = nanobind::steal<nanobind::object>(PyObject_GetItem(origin.ptr(), argument.ptr()));
            if (!result) {
                nanobind::raise_python_error();
            }
            return remember(std::move(result));
        }

        if (const auto *hierarchical = type_cast<HierarchicalScalarType>(scalar_type)) {
            const auto *schema = dynamic_cast<const Schema *>(&hierarchical->schema_type());
            if (schema != nullptr) {
                auto annotation = python_schema_class(*schema);
                if (!annotation) {
                    throw std::invalid_argument{"a native schema has no registered Python class"};
                }
                return remember(std::move(annotation));
            }
        }

        if (const auto *dictionary = type_cast<DictScalarType>(scalar_type)) {
            const auto arguments = std::array{
                python_type_annotation(dictionary->key_type(), type_map),
                python_type_annotation(dictionary->mapped_type(), type_map),
            };
            return remember(apply_type_arguments(nanobind::module_::import_("builtins").attr("dict"), arguments));
        }

        if (const auto *tuple = type_cast<TupleScalarType>(scalar_type)) {
            auto arguments = std::vector<nanobind::object>{};
            arguments.reserve(tuple->size());
            for (const auto *item_type : tuple->item_types()) {
                arguments.push_back(python_type_annotation(*item_type, type_map));
            }
            return remember(apply_type_arguments(nanobind::module_::import_("builtins").attr("tuple"), arguments));
        }

        if (const auto *list = type_cast<ListScalarType>(scalar_type)) {
            const auto arguments = std::array{
                python_type_annotation(list->item_type(), type_map), nanobind::cast(nanobind::ellipsis()),
            };
            return remember(apply_type_arguments(nanobind::module_::import_("builtins").attr("tuple"), arguments));
        }

        if (const auto *set = type_cast<SetScalarType>(scalar_type)) {
            const auto arguments = std::array{python_type_annotation(set->item_type(), type_map)};
            return remember(
                apply_type_arguments(nanobind::module_::import_("builtins").attr("frozenset"), arguments));
        }

        if (const auto found = impl_->python_type_by_scalar_type.find(scalar_type);
            found != impl_->python_type_by_scalar_type.end()) {
            return remember(nanobind::borrow<nanobind::object>(found->second.get()));
        }
    }

    if (resolved_type.is_time_series()) {
        const auto *time_series = type_cast<TimeSeriesType>(&resolved_type);
        const auto guarantee = time_series->guarantee().resolve(type_map).value();
        if (!guarantee || *guarantee == TimeSeriesGuarantee::ordinary) {
            return remember(nanobind::cast(TypeDescriptor{resolved_type}));
        }

        const auto &ordinary_type = time_series->with_guarantee(TimeSeriesGuarantee::ordinary);
        auto annotation = nanobind::module_::import_("hgraph").attr("_with_guarantee")(
            nanobind::cast(TypeDescriptor{ordinary_type}), nanobind::cast(*guarantee));
        return remember(std::move(annotation));
    }
    if (const auto *schema = dynamic_cast<const Schema *>(&resolved_type)) {
        auto annotation = python_schema_class(*schema);
        if (!annotation) {
            throw std::invalid_argument{"a native schema has no registered Python class"};
        }
        return remember(std::move(annotation));
    }
    throw std::invalid_argument{"a native type has no Python annotation representation"};
}

void PythonScalarConversions::clear_python_type_annotations() noexcept {
    impl_->python_type_annotations.clear();
}

const ScalarType &PythonScalarConversions::python_object_root_type() const {
    return type_from_python(nanobind::module_::import_("builtins").attr("object"));
}

const ScalarRuntimeType &PythonScalarConversions::python_enum_runtime_type_for_type(const ScalarType &type) {
    const auto &enum_type = static_cast<const EnumScalarType &>(type);
    return RuntimeTypeRegistry::instance()
        .get_or_create<PythonEnumScalarRuntimeType, const EnumScalarType *, std::hash<const EnumScalarType *>>(
            &enum_type, [&] { return std::make_unique<PythonEnumScalarRuntimeType>(enum_type); },
            [](PythonEnumScalarRuntimeType &runtime_type) { register_scalar_runtime_type(runtime_type); });
}

nanobind::object PythonScalarConversions::to_python_enum(Scalar<> value,
                                                         const PythonScalarConversions &conversions) {
    const auto &enum_type = static_cast<const EnumScalarType &>(value.type());
    const auto python_class = conversions.impl_->python_enum_classes.find(&enum_type);
    if (python_class == conversions.impl_->python_enum_classes.end()) {
        throw std::invalid_argument{"no Python enum class is registered for this native enum type"};
    }

    const auto bits = enum_type.normalize_value_bits(static_cast<const EnumScalarRuntimeType &>(value.runtime_type())
                                                         .value_bits(details::scalar_data(value)));
    auto number = nanobind::steal<nanobind::object>(enum_type.underlying_is_signed()
        ? PyLong_FromLongLong(enum_type.signed_value(bits))
        : PyLong_FromUnsignedLongLong(bits));
    if (!number) {
        nanobind::raise_python_error();
    }
    auto python_enum_class = nanobind::borrow<nanobind::object>(python_class->second.get());
    return python_enum_class(number);
}

const ScalarType &PythonScalarConversions::add_python_type(nanobind::handle python_type) {
    if (!PyType_Check(python_type.ptr())) {
        throw std::invalid_argument{"a Python scalar type registration requires a Python type"};
    }

    auto *python_type_key = python_type.ptr();
    if (const auto found = impl_->python_types.find(python_type_key); found != impl_->python_types.end()) {
        return *found->second.scalar_type;
    }

    auto method_resolution_order =
        nanobind::steal<nanobind::object>(PyObject_GetAttrString(python_type.ptr(), "__mro__"));
    if (!method_resolution_order) {
        nanobind::raise_python_error();
    }

    auto bases = std::vector<const ScalarType *>{};
    const auto count = PyTuple_Size(method_resolution_order.ptr());
    for (auto index = Py_ssize_t{1}; index < count; ++index) {
        auto *base = PyTuple_GetItem(method_resolution_order.ptr(), index);
        const auto found = impl_->python_types.find(base);
        if (found != impl_->python_types.end()) {
            bases.push_back(found->second.scalar_type);
        } else {
            bases.push_back(&add_python_type(nanobind::handle{base}));
        }
    }

    const auto hash = nanobind::getattr(python_type, "__hash__");
    auto qualified_name = nanobind::cast<std::string>(nanobind::getattr(python_type, "__module__"));
    if (!qualified_name.empty()) {
        qualified_name.push_back('.');
    }
    qualified_name += nanobind::cast<std::string>(nanobind::getattr(python_type, "__qualname__"));
    auto scalar_type = std::make_unique<PythonObjectScalarType>(std::move(bases), !hash.is_none(),
                                                                util::symbol{qualified_name});
    scalar_type->set_default_runtime_type_factory(&python_object_runtime_type_for_type);
    const auto &registered_type = TypeRegistry::instance().register_owned(std::move(scalar_type));
    const auto &runtime_type = static_cast<const PythonObjectScalarRuntimeType &>(
        python_object_runtime_type_for_type(registered_type));
    PythonCollectionInference::register_for_python_type(runtime_type, python_type_key);
    impl_->python_object_types.emplace(&registered_type, &runtime_type);
    impl_->python_types.emplace(python_type_key, Impl::PythonType{Object{python_type}, &registered_type, false});
    impl_->python_object_classes.emplace(&registered_type, Object{python_type});
    return registered_type;
}

const ScalarType &PythonScalarConversions::add_python_generic_type(nanobind::handle python_type,
                                                                  std::span<const Type *const> arguments,
                                                                  std::span<const std::vector<const Type *>> constraints,
                                                                  nanobind::handle python_annotation) {
    const auto &origin_type = add_python_type(python_type);
    if (typeid(origin_type) != typeid(PythonObjectScalarType)) {
        return origin_type;
    }
    const auto *origin = static_cast<const PythonObjectScalarType *>(&origin_type);
    if (constraints.size() != arguments.size()) {
        throw std::invalid_argument{"Python generic scalar type arguments do not match its declared parameters"};
    }
    auto key = Impl::PythonGenericScalarKey{&origin_type, {arguments.begin(), arguments.end()}};
    if (const auto found = impl_->python_generic_types.find(key); found != impl_->python_generic_types.end()) {
        if (python_annotation.ptr() != nullptr) {
            impl_->python_generic_type_annotations.try_emplace(found->second, Object{python_annotation});
        }
        return *found->second;
    }

    auto bases = std::vector<const ScalarType *>{};
    bases.reserve(origin->bases().size() + 1);
    bases.push_back(origin);
    bases.insert(bases.end(), origin->bases().begin(), origin->bases().end());
    auto argument_constraints = std::vector<std::vector<const Type *>>{constraints.begin(), constraints.end()};
    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        if (argument_constraints[index].empty() || !arguments[index]->is_resolved()) {
            continue;
        }
        auto matched = false;
        for (const auto *alternative : argument_constraints[index]) {
            auto type_map = TypeMap{};
            if (alternative->match(*arguments[index], type_map)) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            throw std::invalid_argument{"a Python generic scalar type argument violates its parameter constraints"};
        }
    }

    auto scalar_type = std::make_unique<PythonObjectScalarType>(
        std::move(bases), origin->supports_hash(), util::symbol{origin->format_qualified_name()}, origin,
        key.arguments, std::move(argument_constraints));
    scalar_type->set_default_runtime_type_factory(&python_object_runtime_type_for_type);
    const auto &registered_type = TypeRegistry::instance().register_owned(std::move(scalar_type));
    const auto &runtime_type = static_cast<const PythonObjectScalarRuntimeType &>(
        python_object_runtime_type_for_type(registered_type));
    impl_->python_object_types.emplace(&registered_type, &runtime_type);
    impl_->python_object_classes.emplace(&registered_type, Object{python_type});
    if (python_annotation.ptr() != nullptr) {
        impl_->python_generic_type_annotations.emplace(&registered_type, Object{python_annotation});
    }
    impl_->python_generic_types.emplace(std::move(key), &registered_type);
    return registered_type;
}

const ScalarType &PythonScalarConversions::resolve_python_generic_type(const ScalarType &source,
                                                                       std::span<const Type *const> arguments) {
    const auto &generic_type = static_cast<const PythonObjectScalarType &>(source);
    const auto &origin = generic_type.generic_origin() == nullptr ? generic_type : *generic_type.generic_origin();
    const auto python_type = python_object_class(origin);
    auto python_annotation = nanobind::object{};
    if (const auto found = impl_->python_generic_type_annotations.find(&source);
        found != impl_->python_generic_type_annotations.end()) {
        const auto source_annotation = nanobind::borrow<nanobind::object>(found->second.get());
        const auto copy_with = nanobind::getattr(source_annotation, "copy_with", nanobind::none());
        auto annotation_arguments = nanobind::tuple_builder{arguments.size()};
        for (const auto *argument : arguments) {
            annotation_arguments.put(python_type_annotation(*argument, TypeMap{}));
        }
        const auto argument_tuple = annotation_arguments.commit();
        if (!copy_with.is_none()) {
            python_annotation = copy_with(argument_tuple);
        } else {
            python_annotation =
                nanobind::steal<nanobind::object>(PyObject_GetItem(python_type.ptr(), argument_tuple.ptr()));
            if (!python_annotation) {
                nanobind::raise_python_error();
            }
        }
    }
    return add_python_generic_type(python_type, arguments, generic_type.template_argument_constraints(),
                                   python_annotation);
}

ScalarToPython PythonScalarConversions::to_python_handler(const ScalarRuntimeType &runtime_type) const noexcept {
    if (context_ != nullptr) {
        if (const auto operation = context_->to_python_handler(runtime_type); operation != nullptr) {
            return operation;
        }
    }
    if (default_context_ != nullptr) {
        if (const auto operation = default_context_->to_python_handler(runtime_type); operation != nullptr) {
            return operation;
        }
    }
    if (const auto *operations = impl_->operations.find(runtime_type, &PythonScalarOperations::to_python)) {
        return operations->to_python;
    }
    if (type_cast<TypeScalarType>(&runtime_type.type()) != nullptr) {
        return &to_python_type_scalar;
    }
    return &Impl::to_python_structural;
}

nanobind::object PythonScalarConversions::to_python(Scalar<> value) const {
    return to_python_handler(value.runtime_type())(value, *this);
}

nanobind::object PythonScalarConversions::make_symbol(nanobind::handle value) const {
    return impl_->make_symbol(value);
}

util::symbol PythonScalarConversions::symbol_from_python(nanobind::handle value) const {
    return impl_->symbol_from_python(value);
}

nanobind::object PythonScalarConversions::symbol_to_python(util::symbol value) const {
    return impl_->symbol_to_python(value);
}

nanobind::object PythonScalarConversions::to_python_view(
    Scalar<> value, const std::shared_ptr<CallbackLifetime> &lifetime, std::uint64_t generation) const {
    if (context_ != nullptr) {
        if (const auto operation = context_->to_python_view_handler(value.runtime_type()); operation != nullptr) {
            return operation(value, *this, lifetime, generation);
        }
        if (const auto operation = context_->to_python_handler(value.runtime_type()); operation != nullptr) {
            return operation(value, *this);
        }
    }
    if (default_context_ != nullptr) {
        if (const auto operation = default_context_->to_python_view_handler(value.runtime_type());
            operation != nullptr) {
            return operation(value, *this, lifetime, generation);
        }
        if (const auto operation = default_context_->to_python_handler(value.runtime_type()); operation != nullptr) {
            return operation(value, *this);
        }
    }
    if (const auto *operations =
            impl_->operations.find(value.runtime_type(), &PythonScalarOperations::to_python_view)) {
        return operations->to_python_view(value, *this, lifetime, generation);
    }
    if (const auto *operations = impl_->operations.find(value.runtime_type(), &PythonScalarOperations::to_python)) {
        return operations->to_python(value, *this);
    }
    if (type_cast<TypeScalarType>(&value.type()) != nullptr) {
        return to_python_type_scalar(value, *this);
    }

    return to_python_view_default(value, *this, lifetime, generation);
}

bool PythonScalarConversions::has_explicit_python_type(nanobind::handle python_type) const {
    const auto found = impl_->python_types.find(python_type.ptr());
    return found != impl_->python_types.end() && found->second.explicit_mapping;
}

const ScalarType &PythonScalarConversions::type_from_python(nanobind::handle python_type) const {
    if (!PyType_Check(python_type.ptr())) {
        throw std::invalid_argument{"Python scalar type inference requires a Python type"};
    }

    auto *python_type_key = python_type.ptr();
    if (const auto found = impl_->python_types.find(python_type_key); found != impl_->python_types.end()) {
        return *found->second.scalar_type;
    }

    auto method_resolution_order =
        nanobind::steal<nanobind::object>(PyObject_GetAttrString(python_type_key, "__mro__"));
    if (!method_resolution_order) {
        nanobind::raise_python_error();
    }

    const auto class_dict = nanobind::getattr(python_type, "__dict__");
    if (PyMapping_HasKeyString(class_dict.ptr(), "_schema_template_parameters") > 0) {
        const auto name = nanobind::getattr(python_type, "__qualname__");
        PyErr_Format(PyExc_TypeError, "generic schema '%s' requires concrete type arguments",
                     nanobind::cast<std::string>(name).c_str());
        nanobind::raise_python_error();
    }

    const auto enum_base = nanobind::module_::import_("enum").attr("Enum");
    const auto is_enum = PyObject_IsSubclass(python_type.ptr(), enum_base.ptr());
    if (is_enum < 0) {
        nanobind::raise_python_error();
    }
    if (is_enum != 0) {
        return const_cast<PythonScalarConversions *>(this)->add_python_enum(python_type);
    }

    const auto count = PyTuple_Size(method_resolution_order.ptr());
    for (auto index = Py_ssize_t{1}; index < count; ++index) {
        auto *type = PyTuple_GetItem(method_resolution_order.ptr(), index);
        const auto found = impl_->python_types.find(type);
        if (found != impl_->python_types.end() && found->second.explicit_mapping) {
            return *found->second.scalar_type;
        }
    }

    return const_cast<PythonScalarConversions *>(this)->add_python_type(python_type);
}

const ScalarType &PythonScalarConversions::concrete_source_type(nanobind::handle value) const {
    struct SourceTypeResult {
        const ScalarType *type;
        bool cycle_detected;
    };
    auto active_values = std::vector<PyObject *>{};
    const auto source_type = [&](auto &&self, nanobind::handle source_value) -> SourceTypeResult {
        const auto &origin = type_from_python(source_value.type());
        if (has_explicit_python_type(source_value.type())) {
            return {&origin, false};
        }

        auto *object = source_value.ptr();
        const auto *python_class = Py_TYPE(object);
        const auto sequence = python_class == &PyTuple_Type || python_class == &PyList_Type;
        const auto set = python_class == &PySet_Type || python_class == &PyFrozenSet_Type;
        const auto dictionary = python_class == &PyDict_Type;
        if (!sequence && !set && !dictionary) {
            return {&origin, false};
        }
        if (std::ranges::find(active_values, object) != active_values.end()) {
            return {&origin, true};
        }

        active_values.push_back(object);
        auto release_active_value = util::scope_exit{[&]() noexcept { active_values.pop_back(); }};
        auto key = PythonCollectionSourceKey{.python_type = &origin};
        auto cycle_detected = false;
        const auto append_item = [&](nanobind::handle item) {
            const auto child = self(self, item);
            cycle_detected = cycle_detected || child.cycle_detected;
            key.items.push_back(child.type);
        };

        if (sequence) {
            const auto size = PySequence_Size(object);
            if (size < 0) {
                nanobind::raise_python_error();
            }
            const auto sample_size = std::min(size, static_cast<Py_ssize_t>(python_sequence_inference_sample_size));
            key.items.reserve(static_cast<std::size_t>(sample_size));
            for (auto index = Py_ssize_t{}; index < sample_size; ++index) {
                auto item = nanobind::steal<nanobind::object>(PySequence_GetItem(object, index));
                if (!item) {
                    nanobind::raise_python_error();
                }
                append_item(item);
            }
            if (size > sample_size) {
                if (std::ranges::all_of(key.items, [&](const auto *item_type) {
                        return item_type == key.items.front();
                    })) {
                    key.homogeneous_item_type = key.items.front();
                    key.items = std::vector<const ScalarType *>{};
                } else {
                    return {&origin, cycle_detected};
                }
            }
        } else if (set) {
            for (const auto item : nanobind::borrow<nanobind::iterable>(source_value)) {
                append_item(item);
            }
            std::ranges::sort(key.items, std::less<const ScalarType *>{});
            key.items.erase(std::unique(key.items.begin(), key.items.end()), key.items.end());
        } else {
            auto position = Py_ssize_t{};
            auto *python_key = static_cast<PyObject *>(nullptr);
            auto *value = static_cast<PyObject *>(nullptr);
            while (PyDict_Next(object, &position, &python_key, &value) != 0) {
                const auto key_type = self(self, nanobind::handle{python_key});
                const auto value_type = self(self, nanobind::handle{value});
                cycle_detected = cycle_detected || key_type.cycle_detected || value_type.cycle_detected;
                key.dictionary_entries.emplace_back(key_type.type, value_type.type);
            }
            std::ranges::sort(key.dictionary_entries, [](const auto &lhs, const auto &rhs) {
                const auto less = std::less<const ScalarType *>{};
                return lhs.first != rhs.first ? less(lhs.first, rhs.first) : less(lhs.second, rhs.second);
            });
            key.dictionary_entries.erase(
                std::unique(key.dictionary_entries.begin(), key.dictionary_entries.end()),
                key.dictionary_entries.end());
        }

        if (cycle_detected) {
            return {&origin, true};
        }
        if (const auto found = impl_->python_collection_source_types.find(key);
            found != impl_->python_collection_source_types.end()) {
            return {found->second, false};
        }

        auto collection_source = std::unique_ptr<PythonCollectionSource>{};
        if (sequence) {
            if (key.homogeneous_item_type != nullptr) {
                collection_source =
                    std::make_unique<PythonHomogeneousSequenceSource>(origin, *key.homogeneous_item_type);
            } else {
                collection_source = std::make_unique<PythonSequenceSource>(origin, key.items);
            }
        } else if (set) {
            collection_source = std::make_unique<PythonSetSource>(origin, key.items);
        } else {
            collection_source = std::make_unique<PythonDictionarySource>(origin, key.dictionary_entries);
        }
        auto bases = std::vector<const ScalarType *>{&origin};
        if (typeid(origin) == typeid(PythonObjectScalarType)) {
            const auto &python_object_type = static_cast<const PythonObjectScalarType &>(origin);
            bases.insert(bases.end(), python_object_type.bases().begin(), python_object_type.bases().end());
        }
        auto descriptor = std::make_unique<PythonObjectScalarType>(
            std::move(bases), origin.supports_hash(), util::symbol{origin.format_qualified_name()}, nullptr,
            std::vector<const Type *>{}, std::vector<std::vector<const Type *>>{}, std::move(collection_source));
        const auto &registered = static_cast<const PythonObjectScalarType &>(
            TypeRegistry::instance().register_owned(std::move(descriptor)));
        impl_->python_collection_source_types.emplace(std::move(key), &registered);
        return {&registered, false};
    };

    const auto result = source_type(source_type, value);
    return *result.type;
}

ScalarValue<> PythonScalarConversions::from_python(nanobind::handle value, allocator &memory) const {
    if (value.ptr() == nullptr) {
        throw std::invalid_argument{"a Python scalar value cannot be null"};
    }

    const auto &type = type_from_python(value.type());
    return from_python(type, value, memory);
}

ScalarValue<> PythonScalarConversions::from_python(const ScalarType &type, nanobind::handle value,
                                                   allocator &memory) const {
    if (const auto *type_scalar = type_cast<TypeScalarType>(&type)) {
        const auto hgraph = nanobind::module_::import_("hgraph");
        const auto expected = nanobind::cast(TypeDescriptor{type_scalar->type()});
        const auto descriptor = nanobind::cast<TypeDescriptor>(
            hgraph.attr("_native_type_argument")(value, expected));
        const auto *target = &descriptor.type();
        if (!type_scalar->type().accepts(*target)) {
            throw std::invalid_argument{"Python type value is not compatible with the annotated type[T]"};
        }

        const auto &runtime_type = resolve_default_scalar_runtime_type(type);
        const auto scalar = Scalar<>::from(runtime_type, std::addressof(target));
        return ScalarValue<>{scalar, memory};
    }

    if (impl_->is_python_schema(type)) {
        const auto &actual = type_from_python(value.type());
        if (!type.accepts(actual)) {
            PyErr_SetString(PyExc_TypeError, "Python schema value is not compatible with the annotated bundle type");
            nanobind::raise_python_error();
        }

        const auto *actual_type = type_cast<HierarchicalScalarType>(&actual);
        if (actual_type == nullptr) {
            throw std::invalid_argument{"Python schema value has no registered hierarchical scalar schema"};
        }
        const auto &schema = static_cast<const Schema &>(actual_type->schema_type());
        auto &metadata = impl_->schema_metadata(schema);
        if (metadata.runtime_type == nullptr) {
            metadata.runtime_type = &static_cast<const HierarchicalScalarRuntimeType &>(
                resolve_default_scalar_runtime_type(actual));
        }
        const auto &runtime_type = *metadata.runtime_type;
        if (identity_cache_enabled_ && !context_affects(type)) {
            auto cached = scalar_identity_cache().retain_python_value(value, runtime_type);
            if (cached) {
                return std::move(*cached);
            }
        }

        auto converted = from_python_hierarchical(schema, metadata.fields, value, *this);
        if (identity_cache_enabled_ && !context_affects(type)) {
            scalar_identity_cache().remember(converted, value);
        }
        return converted;
    }

    if (const auto *enum_type = type_cast<EnumScalarType>(&type); enum_type != nullptr || &type == &ENUM::type()) {
        const auto &actual_type = type_from_python(value.type());
        if (!type.accepts(actual_type)) {
            PyErr_SetString(PyExc_TypeError, "Python enum value is not compatible with the annotated enum type");
            nanobind::raise_python_error();
        }
        (void)enum_type;
        return from_python_enum_value(value, memory, *this);
    }

    if (const auto found = impl_->python_object_types.find(&type); found != impl_->python_object_types.end()) {
        const auto &actual_type = type_from_python(value.type());
        const auto *expected_object_type = static_cast<const PythonObjectScalarType *>(&type);
        const auto actual_is_python_object_type = typeid(actual_type) == typeid(PythonObjectScalarType);
        auto accepts_value = false;
        if (actual_is_python_object_type) {
            accepts_value = expected_object_type->accepts_python_value_type(actual_type);
        } else {
            const auto expected_python_class = python_object_class(type);
            const auto is_instance = PyObject_IsInstance(value.ptr(), expected_python_class.ptr());
            if (is_instance < 0) {
                nanobind::raise_python_error();
            }
            accepts_value = is_instance != 0;
        }
        if (!accepts_value) {
            PyErr_SetString(PyExc_TypeError, "Python object is not an instance of the annotated scalar class");
            nanobind::raise_python_error();
        }

        const auto runtime = actual_is_python_object_type && !expected_object_type->is_specialized()
                                 ? impl_->python_object_types.find(&actual_type)
                                 : found;
        if (runtime == impl_->python_object_types.end()) {
            PyErr_SetString(PyExc_TypeError, "Python object has no compatible scalar storage");
            nanobind::raise_python_error();
        }

        auto *storage = new PythonObjectStorage{value.ptr()};
        auto release_storage = util::scope_exit{[storage]() noexcept { storage->release(); }};
        auto *handle = storage;
        const auto scalar = Scalar<>::from(*runtime->second, &handle);
        return ScalarValue<>{scalar};
    }

    if (const auto conversion = impl_->from_python_handler(type); conversion != nullptr) {
        return conversion(type, value, memory, *this);
    }

    if (const auto *dictionary = type_cast<DictScalarType>(&type)) {
        return from_python_dict(*dictionary, value, memory, *this);
    }
    if (const auto *list = type_cast<ListScalarType>(&type)) {
        return from_python_list(*list, value, memory, *this);
    }
    if (const auto *set = type_cast<SetScalarType>(&type)) {
        return from_python_set(*set, value, memory, *this);
    }
    if (const auto *tuple = type_cast<TupleScalarType>(&type)) {
        return from_python_tuple(*tuple, value, memory, *this);
    }

    const auto &source_type = type_from_python(value.type());
    const auto &source_runtime_type = resolve_default_scalar_runtime_type(source_type);
    const auto *operations = ScalarInferenceDispatch::instance().find(source_runtime_type, type);
    if (operations != nullptr) {
        auto source = from_python(source_type, value, memory);
        auto type_map = TypeMap{};
        if (operations->infer(source.view(), type, type_map)) {
            try {
                const auto *resolved_type = type_cast<ScalarType>(&type.resolve(type_map));
                if (resolved_type != nullptr) {
                    return operations->convert(source.view(), *resolved_type, memory);
                }
            } catch (const TypeResolutionError &) {
            }
        }
    }

    throw std::invalid_argument{"no Python-to-scalar conversion is registered for this scalar type"};
}

bool PythonScalarConversions::can_from_python(const ScalarType &type) const noexcept {
    if (type_cast<EnumScalarType>(&type) != nullptr || &type == &ENUM::type() ||
        type_cast<TypeScalarType>(&type) != nullptr) {
        return true;
    }
    if (impl_->is_python_schema(type)) {
        return true;
    }
    if (impl_->python_object_types.contains(&type)) {
        return true;
    }
    if (impl_->from_python_handler(type) != nullptr) {
        return true;
    }
    if (const auto *dictionary = type_cast<DictScalarType>(&type)) {
        return can_from_python(dictionary->key_type()) && can_from_python(dictionary->mapped_type());
    }
    if (const auto *list = type_cast<ListScalarType>(&type)) {
        return can_from_python(list->item_type());
    }
    if (const auto *set = type_cast<SetScalarType>(&type)) {
        return can_from_python(set->item_type());
    }
    if (const auto *tuple = type_cast<TupleScalarType>(&type)) {
        return std::ranges::all_of(tuple->item_types(), [&](const auto *item) { return can_from_python(*item); });
    }
    return ScalarInferenceDispatch::instance().has_destination(type);
}

bool PythonScalarConversions::accepts_python_value(const ScalarType &type, nanobind::handle value) const {
    const auto *operation = impl_->operations.find(type, &PythonScalarOperations::accepts_python_value);
    return operation == nullptr || operation->accepts_python_value(type, value);
}

PythonToScalar PythonScalarConversions::from_python_handler(const ScalarType &type) const noexcept {
    return impl_->from_python_handler(type);
}

PythonScalarConversions &scalar_conversions() {
    static auto conversions = PythonScalarConversions{};
    return conversions;
}

} // namespace hg::python
