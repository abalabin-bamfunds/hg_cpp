"""Python graph authoring for the hg engine."""

from __future__ import annotations

import atexit
from contextlib import ExitStack
from contextvars import ContextVar
from dataclasses import is_dataclass as _is_dataclass
import inspect
import keyword
import sys
import types
import unicodedata
from collections.abc import (
    Callable,
    Iterable as IterableABC,
    Mapping as MappingABC,
    MutableMapping as MutableMappingABC,
)
from dataclasses import dataclass
from datetime import datetime, timedelta
from enum import Enum as _PythonEnum
from itertools import count
from functools import update_wrapper
from typing import Annotated, Any, Generic, Iterable, Tuple, TypeVar, Union, get_args, get_origin, get_type_hints
from weakref import WeakKeyDictionary

from . import reflection
from . import operators
from . import logging
DivideByZero = operators.DivideByZero
from ._hg import (
    Feedback,
    EvaluationEngine,
    EvaluationClock,
    Buffer,
    Queue,
    QueueMode,
    Dict,
    EvaluationProfiler,
    EvaluationProfilerReport,
    EvaluationProfilerInterval,
    EvaluationProfilerGraphView,
    EvaluationProfilerGraphRange,
    EvaluationProfilerNodeView,
    EvaluationProfilerNodeRange,
    EvaluationProfilerRecorder as _EvaluationProfilerRecorder,
    MIN_DT,
    StopSource,
    StopToken,
    Scheduler,
    ScheduleHandle,
    _TimeSeriesGuarantee,
    WiringPoint as _WiringPoint,
    _Operator,
    _Type,
    _make_graph,
    _make_node,
    _make_operator,
    _make_schema,
    _make_schema_group,
    _snapshot_schema_metadata,
    _bundle_scalar_type,
    _specialize_python_schema,
    _register_python_schema,
    _register_python_time_series_schema,
    _register_python_dataclass_schema,
    _python_dataclass_schema,
    _register_python_schema_template,
    _dict_scalar_type,
    _dispatch,
    _list_scalar_type,
    _set_scalar_type,
    _tuple_scalar_type,
    _map,
    _filter_by,
    _mesh,
    _mesh_dependency,
    _mesh_selection_exists,
    _reduce,
    _node_input_type,
    _optional_type,
    _register_key_value_schema,
    _register_if_result_schema,
    _register_node_error_schema,
    _reference_type,
    _register_delta_types,
    _register_symbol_type,
    _make_symbol,
    _register_buffer_type,
    _run_graph,
    _shutdown as _native_shutdown,
    _scalar_type,
    _generic_python_scalar_type,
    _scalar_variable_type,
    _schema_variable_type,
    _enum_scalar_type,
    _enum_scalar_variable_type,
    _make_service,
    _specialize_service_parameters,
    _same_service_definition,
    _make_service_catalogue,
    _feedback_service_implementation,
    feedback,
    _register_multiservice,
    _register_multiservice_impl,
    _register_service_impl,
    _service_implementation_requests,
    _service_implementation_replies,
    _service_client_id,
    _service_client_requests,
    _service_client_replies,
    _wire_service,
    _time_series_dict_type,
    _time_series_bundle_type,
    _time_series_list_type,
    _variadic_time_series_list_type,
    _time_series_set_type,
    _time_series_type,
    _time_series_window_type,
    _time_series_variable_type,
    _switch,
    _specialize_graph,
    _parsed_signature,
    _wire_graph,
    _wire_node,
    _try_except_graph,
    _try_except_node,
    _with_time_series_guarantee,
    _clear_python_type_annotations,
    _type_scalar_type,
    _signature_type_variables,
    _type_variables_in_type,
    _resolve_types,
    _type_variable_type,
    _type_accepts,
    _specialize_graph_parameters,
    _with_context_input,
    _with_valid_items,
    version,
    _PythonScalarConversionContext,
    _merge_default_python_scalar_conversion_context,
)

_node_option_parsers: dict[str, Callable[[Any], Any]] = {}
_NO_NODE_OPTION_DEFAULT = object()
_reserved_node_options = {
    "function", "active", "valid", "all_valid", "deduplicate", "overloads", "requires", "mode",
}


def _register_node_option_parser(
    name: str, parser: Callable[[Any], Any], *, default: Any = _NO_NODE_OPTION_DEFAULT,
) -> None:
    """Register a Python node decorator option and its optional global default."""
    if not isinstance(name, str) or not name.isidentifier():
        raise TypeError("a Python node option name must be an identifier")
    if not callable(parser):
        raise TypeError("a Python node option parser must be callable")
    if name in _reserved_node_options:
        raise ValueError(f"Python node option {name!r} is already used by a node decorator")
    if name in _node_option_parsers:
        raise ValueError(f"Python node option {name!r} is already registered")

    if default is not _NO_NODE_OPTION_DEFAULT:
        context = parser(default)
        if not isinstance(context, _PythonScalarConversionContext):
            raise TypeError(f"Python node option {name!r} parser must return a conversion context")
        _merge_default_python_scalar_conversion_context(context)
    _node_option_parsers[name] = parser


def _node_conversion_context(callback: Any, options: dict[str, Any]) -> Any:
    callback_globals = callback.__globals__
    module_options = callback_globals.get("__hg_node_options__", {})
    if not isinstance(module_options, dict):
        raise TypeError("__hg_node_options__ must be a dictionary")

    selected_options = dict(module_options)
    selected_options.update(options)
    if not selected_options:
        return None

    context = _PythonScalarConversionContext()
    for name, value in selected_options.items():
        registration = _node_option_parsers.get(name)
        if registration is None:
            raise TypeError(f"Python node option {name!r} has no registered parser")
        parsed = registration(value)
        if not isinstance(parsed, _PythonScalarConversionContext):
            raise TypeError(f"Python node option {name!r} parser must return a conversion context")
        context.merge(parsed)

    return context

class Symbol(str):
    """An interned engine symbol represented as Python text."""

    __slots__ = ("_symbol_id", "_is_null")

    def __new__(cls, value: str | None = None):
        return _make_symbol(value)

    def __init_subclass__(cls, **kwargs: Any) -> None:
        raise TypeError("hgraph.Symbol cannot be subclassed")

    def __setattr__(self, name: str, value: Any) -> None:
        if name in {"_symbol_id", "_is_null"}:
            raise AttributeError("hgraph.Symbol identity is immutable")
        object.__setattr__(self, name, value)

    def __delattr__(self, name: str) -> None:
        if name in {"_symbol_id", "_is_null"}:
            raise AttributeError("hgraph.Symbol identity is immutable")
        object.__delattr__(self, name)

    def __str__(self) -> str:
        return str.__str__(self)

    def __repr__(self) -> str:
        if self._is_null:
            return "symbol()"
        return f"symbol({str.__repr__(self)})"

    def __eq__(self, other: Any) -> bool:
        if not isinstance(other, str):
            return NotImplemented
        if self._is_null:
            return isinstance(other, Symbol) and other._is_null
        if isinstance(other, Symbol) and other._is_null:
            return False
        return str.__eq__(self, other)

    def __ne__(self, other: Any) -> bool:
        result = self.__eq__(other)
        return NotImplemented if result is NotImplemented else not result

    def __hash__(self) -> int:
        return hash((Symbol, None)) if self._is_null else str.__hash__(self)


_register_symbol_type(Symbol)
_register_buffer_type(Buffer)
symbol = Symbol


class RangeClosed:
    """Symbol values selecting which interval endpoints ``in_range`` includes."""

    BOTH = Symbol("both")
    LEFT = Symbol("left")
    RIGHT = Symbol("right")
    NEITHER = Symbol("neither")


operators.RangeClosed = RangeClosed


class KeyValue:
    """Native key/value time-series schema used by dictionary ``emit``."""


_register_key_value_schema(KeyValue)


# Release the module-owned wrapper before nanobind checks for leaked instances.
atexit.register(delattr, KeyValue, "_native_time_series_schema")


class IfResult:
    """Native branch-selection schema used by ``operators.if_``."""


_register_if_result_schema(IfResult)
atexit.register(delattr, IfResult, "_native_time_series_schema")


class _Invalid:
    def __repr__(self) -> str:
        return "INVALID"


INVALID = _Invalid()


_NO_CLEAR_VALUE = object()


class _Clear:
    __slots__ = ("value", "has_value")

    def __init__(self, value: Any = _NO_CLEAR_VALUE):
        self.has_value = value is not _NO_CLEAR_VALUE
        self.value = None if not self.has_value else value

    def __call__(self, value: Any) -> _Clear:
        return _Clear(value)

    def __repr__(self) -> str:
        return "CLEAR" if not self.has_value else f"CLEAR({self.value!r})"


CLEAR = _Clear()


class _Remove:
    def __repr__(self) -> str:
        return "REMOVE"


REMOVE = _Remove()


class SetDelta:
    __slots__ = ("added", "removed")

    def __init__(self, added: Any = (), removed: Any = ()):
        self.added = frozenset(added)
        self.removed = frozenset(removed)
        overlap = self.added & self.removed
        if overlap:
            raise ValueError(f"a set delta cannot add and remove the same values: {overlap!r}")

    def __repr__(self) -> str:
        return f"SetDelta(added={self.added!r}, removed={self.removed!r})"

    def __eq__(self, other: Any) -> bool:
        if not isinstance(other, SetDelta):
            return NotImplemented
        return self.added == other.added and self.removed == other.removed


class Removed:
    """Mark a TSS item for removal in a set or frozenset output delta."""

    __slots__ = ("item",)

    def __init__(self, item: Any):
        self.item = item

    def __hash__(self) -> int:
        return hash(self.item)

    def __eq__(self, other: Any) -> bool:
        return self.item == other.item if type(other) is Removed else self.item == other

    def __repr__(self) -> str:
        return f"Removed({self.item!r})"


_register_delta_types(SetDelta, Removed, REMOVE, INVALID, _Clear, CLEAR)


ordinary = _TimeSeriesGuarantee.ordinary
deduplicated = _TimeSeriesGuarantee.deduplicated
final = _TimeSeriesGuarantee.final
const_ = _TimeSeriesGuarantee.const_


class _ValidItems:
    def __repr__(self) -> str:
        return "hgraph.valid_items"

    def __call__(self, point: Any) -> Any:
        if not isinstance(point, _WiringPoint):
            raise TypeError("valid_items expects a time-series wiring point")
        return point._as_valid_items()


valid_items = _ValidItems()


class TimeSeries:
    """Typing marker for TypeVars that represent any time-series type."""


SIGNAL = TypeVar("SIGNAL", bound=TimeSeries)
_SCALAR_T = TypeVar("_SCALAR_T")
_TIME_SERIES_T = TypeVar("_TIME_SERIES_T", bound=TimeSeries)
_ITEM_T = TypeVar("_ITEM_T")
_SIZE_T = TypeVar("_SIZE_T")
_SCHEMA_T = TypeVar("_SCHEMA_T")
_STATE_T = TypeVar("_STATE_T")

_type_variables: WeakKeyDictionary[TypeVar, _Type] = WeakKeyDictionary()
_schema_type_variables: WeakKeyDictionary[TypeVar, dict[str, _Type]] = WeakKeyDictionary()
_schema_marker: _Type | None = None
_type_variable_annotations: dict[_Type, Any] = {}
_callable_output_ids = count()


def _shutdown() -> None:
    reflection._clear_python_schema_caches()
    _type_variables.clear()
    _schema_type_variables.clear()
    global _schema_marker
    _schema_marker = None
    _type_variable_annotations.clear()
    _clear_python_type_annotations()
    _native_shutdown()


# User callbacks registered after importing hgraph run before registry cleanup.
atexit.register(_shutdown)


class _StateAnnotation:
    __slots__ = ("factory",)

    def __init__(self, factory: Any):
        if not callable(factory):
            raise TypeError("State[...] requires a zero-argument callable or class")
        self.factory = factory


class State(Generic[_STATE_T]):
    """Inject one lazily created, per-runtime-node Python state object."""

    def __class_getitem__(cls, factory: Any) -> _StateAnnotation:
        return _StateAnnotation(factory)


class LOGGER:
    """Request the node logger; callers omit this parameter."""


STATE = State


class Output:
    """Inject a read-only, callback-scoped view of a node's current output."""


class _TSBOutputAnnotation:
    __slots__ = ("type",)

    def __init__(self, output_type: _Type):
        if not output_type.is_tsb:
            raise TypeError("TSB_OUT requires a TSB schema")
        self.type = output_type


class TSB_OUT:
    """Inject a read-only, callback-scoped view of a node's TSB output."""

    def __class_getitem__(cls, schema: Any) -> _TSBOutputAnnotation:
        return _TSBOutputAnnotation(TSB[schema])


def _is_injectable_annotation(annotation: Any) -> bool:
    return (
        annotation is LOGGER
        or annotation is EvaluationClock
        or annotation is Scheduler
        or annotation is Output
        or annotation is Queue
        or isinstance(annotation, _StateAnnotation)
        or isinstance(annotation, _TSBOutputAnnotation)
    )


def _annotation_arguments(arguments: Any, required: int, name: str) -> tuple[Any, Any]:
    if isinstance(arguments, tuple):
        if len(arguments) not in (required, required + 1):
            raise TypeError(f"{name}[...] accepts {required} type argument(s) and an optional guarantee")
        return arguments[0], arguments[1] if len(arguments) == required + 1 else None
    return arguments, None


def _with_guarantee(annotation: Any, guarantee: Any) -> Any:
    if guarantee is None:
        return annotation
    if not isinstance(guarantee, _TimeSeriesGuarantee):
        raise TypeError("time-series guarantees must be hgraph.ordinary, hgraph.deduplicated, hgraph.final, or hgraph.const_")
    return Annotated[annotation, guarantee]


class TS(TimeSeries, Generic[_SCALAR_T]):
    """A time-series type annotation."""

    def __class_getitem__(cls, arguments: Any) -> Any:
        scalar_type, guarantee = _annotation_arguments(arguments, 1, "TS")
        native_type = _native_type(scalar_type)
        return _with_guarantee(_time_series_type(native_type), guarantee)


class _ContextInput:
    pass


class CONTEXT:
    """Declare a named context time-series input on a Python node or graph."""

    def __class_getitem__(cls, time_series_type: Any) -> Any:
        return Annotated[time_series_type, _ContextInput]


class _ScalarAnnotation:
    __slots__ = ("type",)

    def __init__(self, scalar_type: Any):
        self.type = scalar_type


class _ScalarOnly:
    pass


class Scalar(Generic[_SCALAR_T]):
    """A scalar-only input annotation for nodes and graphs."""

    def __class_getitem__(cls, scalar_type: type) -> Any:
        return Annotated[scalar_type, _ScalarOnly]


class REF(TimeSeries, Generic[_TIME_SERIES_T]):
    """A time-series reference type annotation."""

    def __class_getitem__(cls, arguments: Any) -> Any:
        target_type, guarantee = _annotation_arguments(arguments, 1, "REF")
        return _with_guarantee(_reference_type(_native_type(target_type)), guarantee)


class TSS(TimeSeries, Generic[_SCALAR_T]):
    """A time-series set type annotation."""

    def __class_getitem__(cls, arguments: Any) -> Any:
        item_type, guarantee = _annotation_arguments(arguments, 1, "TSS")
        return _with_guarantee(_time_series_set_type(_native_type(item_type)), guarantee)


class WindowSize:
    """A concrete or generic period used to declare a TSW window."""

    def __class_getitem__(cls, size: Any) -> Any:
        if size is PERIOD or size is MIN_PERIOD:
            return size
        if isinstance(size, timedelta):
            if size < timedelta(0):
                raise ValueError("a TSW duration cannot be negative")
            return size
        if isinstance(size, bool) or not isinstance(size, int):
            raise TypeError("WindowSize[...] requires an integer count or datetime.timedelta")
        if size < 0:
            raise ValueError("a TSW count cannot be negative")
        return int(size)


class TSW(TimeSeries, Generic[_SCALAR_T, _SIZE_T]):
    """A time-series window with a count or duration period."""

    def __class_getitem__(cls, arguments: Any) -> Any:
        if not isinstance(arguments, tuple) or len(arguments) not in (2, 3, 4):
            raise TypeError("TSW[...] requires an item type, period, and optional minimum and guarantee")
        item_type, period, *options = arguments
        guarantee = options[-1] if options and isinstance(options[-1], _TimeSeriesGuarantee) else None
        if guarantee is not None:
            options.pop()
        if len(options) > 1:
            raise TypeError("TSW[...] accepts one minimum period and an optional guarantee")
        minimum = options[0] if options else period
        time_series_type = _time_series_window_type(_native_type(item_type), period, minimum)
        return _with_guarantee(time_series_type, guarantee)


class TSL(TimeSeries, Generic[_TIME_SERIES_T, _SIZE_T]):
    """A fixed or sparse time-series list type annotation."""

    def __class_getitem__(cls, arguments: Any) -> Any:
        if isinstance(arguments, tuple):
            if len(arguments) not in (1, 2, 3):
                raise TypeError("TSL[...] requires an item type and optional size and guarantee")
            item_type, *options = arguments
        else:
            item_type, options = arguments, []
        guarantee = options[-1] if options and isinstance(options[-1], _TimeSeriesGuarantee) else None
        if guarantee is not None:
            options.pop()
        if len(options) > 1:
            raise TypeError("TSL[...] accepts one size and an optional time-series guarantee")
        size = options[0] if options else None
        if size is SIZE:
            if guarantee is not None:
                raise ValueError("a time-series guarantee requires a concrete time-series type")
            time_series_type = _variadic_time_series_list_type(_native_type(item_type))
        elif size is None:
            time_series_type = _time_series_list_type(_native_type(item_type))
        else:
            time_series_type = _time_series_list_type(_native_type(item_type), size)
        return _with_guarantee(time_series_type, guarantee)


class TSD(TimeSeries, Generic[_SCALAR_T, _TIME_SERIES_T]):
    """A time-series dictionary type annotation."""

    def __class_getitem__(cls, arguments: Any) -> Any:
        if not isinstance(arguments, tuple) or len(arguments) not in (2, 3):
            raise TypeError("TSD[...] requires key and item types, with an optional guarantee")
        key_type, item_type, *guarantee = arguments
        time_series_type = _time_series_dict_type(_native_type(key_type), _native_type(item_type))
        return _with_guarantee(time_series_type, guarantee[0] if guarantee else None)


def _schema_constructor(field_names: tuple[str, ...], optional_fields: dict[str, bool]):
    if any(
        not name.isidentifier()
        or keyword.iskeyword(name)
        or name == "self"
        or name == "__debug__"
        or unicodedata.normalize("NFKC", name) != name
        for name in field_names
    ):

        def initialize(self: Any, *args: Any, **kwargs: Any) -> None:
            if len(args) > len(field_names):
                raise TypeError(f"expected at most {len(field_names)} positional values, received {len(args)}")

            values = dict(zip(field_names, args))
            for name, value in kwargs.items():
                if name not in optional_fields:
                    raise TypeError(f"unexpected schema field {name!r}")
                if name in values:
                    raise TypeError(f"schema field {name!r} received more than once")
                values[name] = value

            for name in field_names:
                if name in values:
                    continue
                if optional_fields[name]:
                    values[name] = None
                    continue
                raise TypeError(f"missing required schema field {name!r}")

            for name in field_names:
                setattr(self, name, values[name])
    else:
        missing_name = "_schema_missing"
        while missing_name in field_names:
            missing_name += "_"
        type_error_name = "_schema_TypeError"
        while type_error_name in field_names:
            type_error_name += "_"

        parameters = ["self"]
        required_defaults = []
        optional_seen = False
        for name in field_names:
            if optional_fields[name]:
                optional_seen = True
                parameters.append(f"{name}=None")
            elif optional_seen:
                parameters.append(f"{name}={missing_name}")
                required_defaults.append(name)
            else:
                parameters.append(name)

        lines = [f"def initialize({', '.join(parameters)}):"]
        for name in required_defaults:
            lines.extend(
                (
                    f"    if {name} is {missing_name}:",
                    f"        raise {type_error_name}({f'missing required schema field {name!r}'!r})",
                )
            )
        if field_names:
            lines.extend(f"    self.{name} = {name}" for name in field_names)
        else:
            lines.append("    pass")
        namespace = {"__name__": __name__, missing_name: object(), type_error_name: TypeError}
        exec("\n".join(lines), namespace)
        initialize = namespace["initialize"]
    initialize.__qualname__ = f"{_schema_constructor.__qualname__}.<locals>.initialize"
    return initialize


_schema_resolution_context: ContextVar[dict[type, tuple[_Type | None, _Type | None]] | None] = ContextVar(
    "hgraph_schema_resolution_context", default=None
)
_schema_resolution_pending: ContextVar[set[type] | None] = ContextVar("hgraph_schema_resolution_pending", default=None)


def _schema_descriptors(schema_type: type) -> tuple[_Type | None, _Type | None] | None:
    provisional = _schema_resolution_context.get()
    if provisional is not None and schema_type in provisional:
        return provisional[schema_type]
    scalar_schema = schema_type.__dict__.get("_native_schema")
    time_series_schema = schema_type.__dict__.get("_native_time_series_schema")
    if isinstance(time_series_schema, _Type):
        return scalar_schema, time_series_schema
    return None


def _ensure_schema_resolved(schema_type: type) -> tuple[_Type | None, _Type | None]:
    descriptors = _schema_descriptors(schema_type)
    if descriptors is not None:
        return descriptors
    resolve_schemas(schema_type)
    descriptors = _schema_descriptors(schema_type)
    if descriptors is None:
        raise RuntimeError(f"schema {schema_type.__qualname__} did not produce native descriptors")
    return descriptors


def _specialize_python_schema_alias(cls: type, arguments: tuple[Any, ...]) -> type:
    parameters = cls.__dict__.get("_schema_template_parameters", ())
    if len(arguments) != len(parameters):
        raise TypeError(f"{cls.__qualname__} requires {len(parameters)} schema type arguments, received {len(arguments)}")

    _ensure_schema_resolved(cls)
    native_arguments = tuple(
        _schema_type(argument)
        if _schema_typevar_alternatives(parameter) is not None
        else _native_type(argument)
        for parameter, argument in zip(parameters, arguments)
    )
    if any(isinstance(argument, _ScalarAnnotation) for argument in native_arguments):
        raise TypeError("schema type arguments cannot use Scalar[...] annotations")
    return _specialize_python_schema(cls, native_arguments)


def _schema_base(cls: type) -> type | None:
    base_specs = cls.__dict__.get("__orig_bases__", cls.__bases__)
    schema_bases = []
    for base_spec in base_specs:
        base_origin = get_origin(base_spec)
        if base_spec is object or base_spec is Generic or base_origin is Generic:
            continue
        if base_origin is not None:
            if not _is_schema_declaration(base_origin):
                raise TypeError("a schema subclass requires a schema class base")
            arguments = get_args(base_spec)
            base = base_origin[arguments[0] if len(arguments) == 1 else arguments]
        else:
            base = base_spec
        if not isinstance(base, type) or not _is_schema_declaration(base):
            raise TypeError("a schema subclass requires a schema class base")
        schema_bases.append(base)

    if len(schema_bases) > 1:
        raise TypeError("schemas support one schema base")
    return schema_bases[0] if schema_bases else None


def _schema_class_getitem(cls: type, arguments: Any) -> type:
    if "_schema_origin" in cls.__dict__:
        raise TypeError("a schema specialization cannot be specialized again")

    arguments = arguments if isinstance(arguments, tuple) else (arguments,)

    provisional = _schema_resolution_context.get()
    pending = _schema_resolution_pending.get()
    if (provisional is not None and cls in provisional) or pending is not None:
        parameters = cls.__dict__.get("_schema_template_parameters", ())
        if len(arguments) != len(parameters):
            raise TypeError(
                f"{cls.__qualname__} requires {len(parameters)} schema type arguments, received {len(arguments)}"
            )
        return types.GenericAlias(cls, arguments)
    return _specialize_python_schema_alias(cls, arguments)


def _register_native_schema_template(cls: type, argument_count: int) -> None:
    if "_schema_origin" in cls.__dict__:
        return

    parameters = tuple(getattr(cls, "__parameters__", ()))
    if len(parameters) != argument_count:
        raise TypeError(
            f"native schema {cls.__qualname__} requires {argument_count} generic type parameters, "
            f"found {len(parameters)}"
        )
    cls._schema_template_parameters = parameters
    cls.__class_getitem__ = classmethod(_schema_class_getitem)


def _make_schema_specialization(origin: type, scalar_schema: _Type | None, time_series_schema: _Type) -> type:
    cache = origin.__dict__.get("_schema_specialization_cache_by_type")
    if cache is None:
        cache = {}
        origin._schema_specialization_cache_by_type = cache
    cache_key = scalar_schema if scalar_schema is not None else time_series_schema
    if cache_key in cache:
        return cache[cache_key]

    identity_schema = scalar_schema if scalar_schema is not None else time_series_schema
    qualified_name = identity_schema.qualified_name
    declaration_name = identity_schema.declaration_qualified_name
    if not qualified_name.startswith(declaration_name):
        raise RuntimeError("a specialized schema name must extend its declaration name")
    specialization_name = qualified_name[len(declaration_name) :]
    class_name = f"{origin.__name__}{specialization_name}"
    namespace = {
        "__module__": origin.__module__,
        "__qualname__": f"{origin.__qualname__}{specialization_name}",
        "_schema_origin": origin,
        "_native_time_series_schema": time_series_schema,
        "_schema_field_names": origin._schema_field_names,
        "_schema_optional_fields": origin._schema_optional_fields,
        "_bundle_compatible": scalar_schema is not None and origin._bundle_compatible,
    }
    if scalar_schema is not None:
        namespace["_native_schema"] = scalar_schema
    specialization = type(class_name, (origin,), namespace)
    if scalar_schema is not None and origin._bundle_compatible:
        specialization._native_bundle_type = (
            _register_python_schema(specialization, scalar_schema)
            if scalar_schema.is_resolved
            else _bundle_scalar_type(scalar_schema)
        )
    _register_python_time_series_schema(specialization, time_series_schema)
    cache[cache_key] = specialization
    return specialization


def _validate_schema_annotation(schema_type: Any, name: str) -> type:
    schema_type = reflection._resolve_type_alias(schema_type)
    origin = get_origin(schema_type)
    pending = _schema_resolution_pending.get()
    if isinstance(origin, type) and "_hg_schema_declaration" in origin.__dict__:
        if pending is not None and origin in pending:
            raise TypeError(
                "recursive schema fields must reference the schema class directly; "
                "explicit Bundle[...] and TSB[...] recursion are not supported"
            )
        schema_type = _specialize_python_schema_alias(origin, get_args(schema_type))
    if (
        name == "TSB"
        and _is_dataclass_schema_annotation(schema_type)
    ):
        return schema_type
    if not isinstance(schema_type, type) or not _is_schema_declaration(schema_type):
        raise TypeError(f"{name}[...] requires a @schema declaration")
    if "_schema_template_parameters" in schema_type.__dict__ and "_schema_origin" not in schema_type.__dict__:
        raise TypeError(f"generic schema {schema_type.__qualname__} requires concrete type arguments")
    return schema_type


def _schema_annotation_hints(schema_type: type, namespace: MappingABC[str, Any] | None) -> dict[str, Any]:
    module = sys.modules.get(schema_type.__module__)
    globalns = vars(module) if module is not None else {}
    localns = dict(vars(schema_type))
    localns.update(namespace or {})
    localns[schema_type.__name__] = schema_type
    for parameter in schema_type.__dict__.get("_schema_template_parameters", ()):
        localns[parameter.__name__] = parameter
    annotation_holder = type(
        "_SchemaAnnotationHolder",
        (),
        {"__module__": schema_type.__module__, "__annotations__": schema_type.__dict__["_schema_raw_annotations"]},
    )
    try:
        return get_type_hints(annotation_holder, globalns=globalns, localns=localns, include_extras=True)
    except NameError as error:
        raise TypeError("schema field annotations must resolve before native schema resolution") from error


def _schema_references(annotation: Any) -> Iterable[type]:
    annotation = reflection._resolve_type_alias(annotation)
    if isinstance(annotation, type):
        if "_hg_schema_declaration" in annotation.__dict__:
            yield annotation
            return
        origin = annotation.__dict__.get("_schema_origin")
        if isinstance(origin, type) and "_hg_schema_declaration" in origin.__dict__:
            yield origin
            return
    origin = get_origin(annotation)
    if isinstance(origin, type) and "_hg_schema_declaration" in origin.__dict__:
        yield origin
    for argument in get_args(annotation):
        yield from _schema_references(argument)


def resolve_schemas(*schemas: type, namespace: MappingABC[str, Any] | None = None) -> None:
    """Resolve native schema descriptors for declarations and their reachable schema fields."""
    if not schemas:
        return

    pending = _schema_resolution_pending.get()
    for schema_type in schemas:
        if not isinstance(schema_type, type) or "_hg_schema_declaration" not in schema_type.__dict__:
            if _is_schema_declaration(schema_type) and "_native_time_series_schema" in schema_type.__dict__:
                continue
            raise TypeError("resolve_schemas requires @schema declarations")
        if pending is not None and schema_type in pending:
            raise TypeError(
                "recursive schema fields must reference the schema class directly; "
                "explicit Bundle[...] and TSB[...] recursion are not supported"
            )

    declarations = []
    annotations = {}
    visiting = []
    visited = set()

    def add_declaration(schema_type: type) -> None:
        if "_native_time_series_schema" in schema_type.__dict__:
            return
        if schema_type in visited:
            return
        if schema_type in visiting:
            return
        active_pending = _schema_resolution_pending.get()
        if active_pending is not None and schema_type in active_pending:
            raise TypeError(
                "recursive schema fields must reference the schema class directly; "
                "explicit Bundle[...] and TSB[...] recursion are not supported"
            )

        visiting.append(schema_type)
        base = schema_type.__dict__.get("_schema_base_class")
        if (
            isinstance(base, type)
            and "_hg_schema_declaration" in base.__dict__
            and base not in visiting
        ):
            add_declaration(base)

        active_pending = set(_schema_resolution_pending.get() or ())
        active_pending.add(schema_type)
        pending_token = _schema_resolution_pending.set(active_pending)
        try:
            hints = _schema_annotation_hints(schema_type, namespace)
        finally:
            _schema_resolution_pending.reset(pending_token)

        direct = {
            name: hints[name]
            for name in schema_type.__dict__["_schema_raw_annotations"]
            if name in hints
        }
        annotations[schema_type] = direct
        declarations.append(schema_type)
        for annotation in direct.values():
            for dependency in _schema_references(annotation):
                add_declaration(dependency)

        visiting.pop()
        visited.add(schema_type)

    for schema_type in schemas:
        if "_hg_schema_declaration" in schema_type.__dict__:
            add_declaration(schema_type)

    if not declarations:
        return

    specifications = []
    declaration_indices = {schema_type: index for index, schema_type in enumerate(declarations)}
    for schema_type in declarations:
        base = schema_type.__dict__.get("_schema_base_class")
        base_index = declaration_indices.get(base) if isinstance(base, type) else None
        if base_index is not None:
            base_scalar = base_time_series = None
        elif isinstance(base, type):
            base_descriptors = _schema_descriptors(base)
            base_scalar, base_time_series = base_descriptors if base_descriptors is not None else (None, None)
        else:
            base_scalar = base_time_series = None

        template_arguments = tuple(
            _native_type(parameter) for parameter in schema_type.__dict__.get("_schema_template_parameters", ())
        )
        specifications.append((
            schema_type.__dict__["_schema_name"],
            schema_type.__dict__["_schema_qualified_name"],
            base_scalar,
            base_time_series,
            template_arguments,
            None,
            base_index,
            schema_type.__dict__["_schema_metadata"],
        ))

    optional_fields_by_schema = {}

    def build_fields(provisional_scalars: list[_Type]) -> list[list[tuple[str, _Type]]]:
        descriptor_map = {
            schema_type: (scalar_schema, None)
            for schema_type, scalar_schema in zip(declarations, provisional_scalars)
        }
        descriptor_token = _schema_resolution_context.set(descriptor_map)
        try:
            fields_by_schema = []
            for schema_type in declarations:
                native_fields = []
                base = schema_type.__dict__.get("_schema_base_class")
                inherited_optional_fields = optional_fields_by_schema.get(
                    base, getattr(base, "_schema_optional_fields", {})
                )
                optional_fields = dict(inherited_optional_fields)
                for field_name, annotation in annotations[schema_type].items():
                    field_type = _native_type(annotation)
                    if isinstance(field_type, _ScalarAnnotation):
                        raise TypeError("schema fields cannot use Scalar[...] annotations")
                    native_fields.append((field_name, field_type))
                    optional_fields[field_name] = field_type.accepts_absent_scalar
                fields_by_schema.append(native_fields)
                optional_fields_by_schema[schema_type] = optional_fields
            return fields_by_schema
        finally:
            _schema_resolution_context.reset(descriptor_token)

    provisional = _make_schema_group(specifications, build_fields)

    for schema_type, (scalar_schema, time_series_schema) in zip(declarations, provisional):
        schema_type._native_schema = scalar_schema
        schema_type._native_time_series_schema = time_series_schema
        schema_type._bundle_compatible = all(
            not field.is_time_series for field in scalar_schema.fields.values()
        )
        schema_type._schema_optional_fields = optional_fields_by_schema[schema_type]
        if schema_type.__dict__.get("_schema_template_parameters"):
            _register_python_schema_template(schema_type, scalar_schema, time_series_schema)
        elif schema_type._bundle_compatible:
            schema_type._native_bundle_type = _register_python_schema(schema_type, scalar_schema)
        _register_python_time_series_schema(schema_type, time_series_schema)
        if schema_type.__dict__.get("_schema_generated_init"):
            schema_type.__init__ = _schema_constructor(
                schema_type._schema_field_names, schema_type._schema_optional_fields
            )


def schema(
    cls: type | None = None, *, name: str | None = None, metadata: dict[str, Any] | None = None
) -> type | Callable[[type], type]:
    """Declare one scalar and time-series schema from an annotated class."""
    if cls is None:
        return lambda schema_type: schema(schema_type, name=name, metadata=metadata)

    base = _schema_base(cls)
    template_parameters = tuple(getattr(cls, "__parameters__", ()))
    display_name = f"{cls.__module__}.{cls.__qualname__}"
    cls._hg_schema_declaration = True
    cls._schema_name = display_name
    cls._schema_qualified_name = name if name is not None else display_name
    cls._schema_base_class = base
    cls._schema_raw_annotations = inspect.get_annotations(cls, eval_str=False)
    cls._schema_metadata = _snapshot_schema_metadata(metadata)
    if base is None:
        field_names = []
        optional_fields = {}
    else:
        field_names = list(base._schema_field_names)
        optional_fields = dict(base._schema_optional_fields)
    for field_name, annotation in cls._schema_raw_annotations.items():
        if field_name not in field_names:
            field_names.append(field_name)

    cls._schema_field_names = tuple(field_names)
    cls._schema_optional_fields = optional_fields
    cls._bundle_compatible = None
    if template_parameters:
        cls._schema_template_parameters = template_parameters
        cls.__class_getitem__ = classmethod(_schema_class_getitem)

    if "__init__" not in cls.__dict__:
        def initialize(self: Any, *args: Any, **kwargs: Any) -> None:
            schema_type = type(self)
            _ensure_schema_resolved(schema_type)
            schema_type.__init__(self, *args, **kwargs)

        cls.__init__ = initialize
        cls._schema_generated_init = True
    return cls


@dataclass(frozen=True)
class NodeError:
    message: str
    wiring_path: str
    evaluation_time: datetime


_register_node_error_schema(NodeError)


def _release_node_error_schema() -> None:
    del NodeError._native_bundle_type
    del NodeError._native_time_series_schema
    del NodeError._native_schema


atexit.register(_release_node_error_schema)


class Bundle(Generic[_SCHEMA_T]):
    """A hierarchical scalar type declared by ``@schema``."""

    def __class_getitem__(cls, schema_type: Any) -> Any:
        if schema_type is TS_SCHEMA or isinstance(schema_type, TypeVar):
            return _bundle_scalar_type(_schema_projection(schema_type, "scalar"))
        schema_type = _validate_schema_annotation(schema_type, "Bundle")
        _ensure_schema_resolved(schema_type)
        if "_native_schema" not in schema_type.__dict__:
            raise TypeError("Bundle[...] requires a schema class")
        if not schema_type._bundle_compatible:
            raise TypeError("Bundle[...] requires a scalar Bundle schema")
        if "_native_bundle_type" not in schema_type.__dict__:
            schema_type._native_bundle_type = _bundle_scalar_type(schema_type._native_schema)
        return schema_type._native_bundle_type


class TSB(TimeSeries, Generic[_SCHEMA_T]):
    """A time-series bundle type annotation."""

    def __class_getitem__(cls, arguments: Any) -> Any:
        schema, guarantee = _annotation_arguments(arguments, 1, "TSB")
        if schema is TS_SCHEMA:
            if guarantee is not None:
                raise ValueError("a time-series guarantee requires a concrete time-series type")
            return _with_guarantee(_time_series_bundle_type(_schema_projection(schema, "time_series")), guarantee)
        if isinstance(schema, TypeVar):
            native_schema = _schema_projection(schema, "time_series")
            result = _time_series_bundle_type(native_schema)
            return _with_guarantee(result, guarantee)
        schema = _validate_schema_annotation(schema, "TSB")
        if _is_dataclass_schema_annotation(schema):
            metadata = reflection._dataclass_schema(schema)
            result = _with_guarantee(_time_series_bundle_type(metadata.time_series_schema), guarantee)
            reflection._register_time_series_bundle_type(result, metadata)
            return result
        _ensure_schema_resolved(schema)
        return _with_guarantee(_time_series_bundle_type(schema._native_time_series_schema), guarantee)


class _TypeVariable:
    __slots__ = ("name",)

    def __init__(self, name: str):
        self.name = name

    def __repr__(self) -> str:
        return self.name


SIZE = _TypeVariable("SIZE")
TS_SCHEMA = _TypeVariable("TS_SCHEMA")
PERIOD = _TypeVariable("PERIOD")
MIN_PERIOD = _TypeVariable("MIN_PERIOD")


class _AutoResolve:
    __slots__ = ()

    def __repr__(self) -> str:
        return "AUTO_RESOLVE"


AUTO_RESOLVE = _AutoResolve()


def _is_auto_resolve(value: Any) -> bool:
    return value is AUTO_RESOLVE


def _is_type_argument_value(value: Any) -> bool:
    value = reflection._resolve_type_alias(value)
    return value is AUTO_RESOLVE or isinstance(value, (_Type, type)) or get_origin(value) is not None


def _has_type_argument_modifiers(value: _Type) -> bool:
    return (
        value.accepts_absent_scalar
        or value.accepts_time_series_value
        or value.valid_items
        or value.context
    )


def _has_type_argument_annotation_modifiers(value: Any) -> bool:
    value = reflection._resolve_type_alias(value)
    if get_origin(value) is Annotated:
        arguments = get_args(value)
        metadata = arguments[1:]
        if metadata and all(isinstance(item, _TimeSeriesGuarantee) for item in metadata):
            try:
                native_type = _native_type(arguments[0])
            except TypeError:
                return True
            return not (isinstance(native_type, _Type) and native_type.is_time_series)
        return True
    return any(_has_type_argument_annotation_modifiers(argument) for argument in get_args(value))


class _PassThrough:
    __slots__ = ("value",)

    def __init__(self, value: Any):
        self.value = value


def pass_through(value: Any) -> Any:
    """Keep a time series as one shared input to every map or mesh branch."""
    return _PassThrough(value)


def opt(point: Any) -> Any:
    """Require an optional time-series input at the receiving parameter."""
    if not isinstance(point, _WiringPoint):
        raise TypeError("opt expects a time-series wiring point")
    return point._as_optional()


def passive(point: Any) -> Any:
    """Make a time-series input passive at the receiving parameter."""
    if not isinstance(point, _WiringPoint):
        raise TypeError("passive expects a time-series wiring point")
    return point._as_passive()


def _map_arguments(args: tuple[Any, ...], kwargs: dict[str, Any]) -> tuple[Any, Any]:
    positional = tuple(
        (argument.value, True) if isinstance(argument, _PassThrough) else (argument, False)
        for argument in args
    )
    named = tuple(
        (name, argument.value, True) if isinstance(argument, _PassThrough) else (name, argument, False)
        for name, argument in kwargs.items()
    )
    return positional, named


def map(function: GraphDefinition, *args: Any, **kwargs: Any) -> Any:
    """Create one inner graph for every selected key."""
    if not isinstance(function, GraphDefinition):
        function = _callable_graph(function)
    positional, named = _map_arguments(args, kwargs)
    return _map(function._native_definition, positional, named)


def try_except(
    definition: NodeDefinition | GraphDefinition | Callable[..., Any],
    /,
    *args: Any,
    invalidate_output: bool | None = None,
    keep_running: bool | None = None,
    **kwargs: Any,
) -> Any:
    """Capture exceptions; wire callables as graphs; None selects node- or graph-specific defaults."""
    if not isinstance(definition, (NodeDefinition, GraphDefinition)):
        definition = _callable_graph(definition)
    if isinstance(definition, NodeDefinition) and keep_running is not None:
        raise TypeError("keep_running is supported only for graph definitions")
    if invalidate_output is not None and not isinstance(invalidate_output, bool):
        raise TypeError("invalidate_output must be a bool")
    if keep_running is not None and not isinstance(keep_running, bool):
        raise TypeError("keep_running must be a bool")

    fixed, positional, named = _bind_definition_arguments(
        definition.signature, definition._fixed_parameters, args, kwargs, definition._context_parameters
    )
    if isinstance(definition, NodeDefinition):
        return _try_except_node(definition._native_definition, fixed, positional, named, invalidate_output)

    return _try_except_graph(definition._native_definition, fixed, positional, named, invalidate_output, keep_running)


_REDUCE_OMITTED = object()


def reduce(function: Any, values: Any, default: Any = _REDUCE_OMITTED) -> Any:
    """Reduce the valid values in a time-series dictionary with a graph or callable."""
    if isinstance(function, GraphDefinition):
        reducer = function._native_definition
    elif callable(function):
        def reducer(left: Any, right: Any) -> Any:
            return function(left, right)

    else:
        raise TypeError("reduce expects a decorated @graph definition or callable")
    if default is None:
        raise ValueError("reduce default cannot be None; omit it to leave an empty reduction invalid")
    return _reduce(reducer, values, default is not _REDUCE_OMITTED, default)


class _MeshSelector:
    __slots__ = ("name",)

    def __init__(self, name: str = ""):
        self.name = name

    def __getitem__(self, key: Any) -> Any:
        return _mesh_dependency(key, self.name)

    def __bool__(self) -> bool:
        return _mesh_selection_exists(self.name)


def mesh(function: GraphDefinition | str | None = None, *args: Any, name: str | None = None, **kwargs: Any) -> Any:
    """Create dependent inner graphs or select a mesh branch by key."""
    if function is None:
        if args or kwargs or name is not None:
            raise TypeError("mesh() does not accept arguments when selecting the current mesh")
        return _MeshSelector()
    if isinstance(function, str):
        if args or kwargs or name is not None:
            raise TypeError("mesh(name) does not accept other arguments")
        return _MeshSelector(function)
    if not isinstance(function, GraphDefinition):
        function = _callable_graph(function)

    positional, named = _map_arguments(args, kwargs)
    return _mesh(function._native_definition, positional, named, name)


class _Default:
    def __repr__(self) -> str:
        return "DEFAULT"


DEFAULT = _Default()


def switch_(key: Any, cases: dict[Any, GraphDefinition], *args: Any, **kwargs: Any) -> Any:
    """Run the graph selected by the current key value."""
    if not isinstance(cases, dict):
        raise TypeError("switch_ cases must be a dictionary")

    prepared_cases = []
    native_cases = []
    for case_key, function in cases.items():
        if not isinstance(function, GraphDefinition):
            function = _callable_graph(function)
        prepared_cases.append(function)
        if case_key is DEFAULT:
            native_cases.append((True, (), function._native_definition))
        elif isinstance(case_key, tuple):
            native_cases.append((False, case_key, function._native_definition))
        else:
            native_cases.append((False, (case_key,), function._native_definition))

    named = tuple(kwargs.items())
    return _switch(key, tuple(native_cases), args, named)


class NodeDefinition:
    def __init__(
        self,
        function: Any,
        native_definition: Any,
        fixed_parameters: tuple[str, ...],
        callback: Any,
        injected_parameters: tuple[str, ...],
        lifecycle_registrar: Any,
        callback_references: dict[str, Any],
        context_parameters: tuple[str, ...],
        type_parameters: tuple[TypeVar, ...] = (),
        type_arguments: tuple[Any, ...] = (),
        requires: Any = None,
        native_type_parameters: tuple[_Type, ...] | None = None,
    ):
        self.function = function
        self._callback = callback
        self._native_definition = native_definition
        self._fixed_parameters = fixed_parameters
        self._context_parameters = context_parameters
        self._injected_parameters = injected_parameters
        self._type_parameters = type_parameters
        self._type_arguments = type_arguments
        self._native_type_parameters = (
            tuple(_native_type(parameter) for parameter in type_parameters)
            if native_type_parameters is None
            else native_type_parameters
        )
        self._requires = requires
        self._lifecycle_registrar = lifecycle_registrar
        self._callback_references = callback_references
        update_wrapper(self, function)
        signature = inspect.signature(function)
        if injected_parameters:
            signature = signature.replace(
                parameters=tuple(
                    parameter for parameter in signature.parameters.values()
                    if parameter.name not in injected_parameters
                )
            )
        self.signature = _contextual_signature(signature, context_parameters)
        self.__signature__ = self.signature

    def __call__(self, *args: Any, **kwargs: Any) -> Any:
        fixed, positional, named = _bind_definition_arguments(
            self.signature, self._fixed_parameters, args, kwargs, self._context_parameters
        )
        return _wire_node(
            self._native_definition,
            fixed,
            positional,
            named,
            self._native_type_parameters,
            self._type_arguments,
        )

    def __getitem__(self, input_types: Any) -> NodeDefinition:
        if not self._type_parameters:
            raise TypeError(f"{self.__name__} does not declare type parameters")
        arguments = input_types if isinstance(input_types, tuple) else (input_types,)
        if len(arguments) != len(self._type_parameters):
            raise TypeError(
                f"{self.__name__} requires {len(self._type_parameters)} type arguments, received {len(arguments)}"
            )
        native_type_parameters = self._native_type_parameters
        native_arguments = tuple(
            _native_type_argument(value, parameter)
            for value, parameter in zip(arguments, native_type_parameters)
        )
        return NodeDefinition(
            self.function,
            self._native_definition,
            self._fixed_parameters,
            self._callback,
            self._injected_parameters,
            self._lifecycle_registrar,
            self._callback_references,
            self._context_parameters,
            self._type_parameters,
            native_arguments,
            self._requires,
            native_type_parameters,
        )

    def start(self, function: Any) -> Any:
        """Register the node start callback using selected definition arguments."""
        self._lifecycle_registrar(self, "start", function)
        return function

    def stop(self, function: Any) -> Any:
        """Register the node stop callback using selected definition arguments."""
        self._lifecycle_registrar(self, "stop", function)
        return function

    def on_invalidation(self, function: Any) -> Any:
        """Register the node invalidation callback using selected definition arguments."""
        self._lifecycle_registrar(self, "invalidation", function)
        return function

class GraphDefinition:
    def __init__(
        self,
        function: Any,
        native_definition: Any,
        fixed_parameters: tuple[str, ...],
        callback: Any,
        context_parameters: tuple[str, ...],
        type_parameters: tuple[TypeVar, ...] = (),
        requires: Any = None,
        service_interfaces: tuple[Any, ...] | None = None,
        native_type_parameters: tuple[_Type, ...] | None = None,
    ):
        self.function = function
        self._callback = callback
        self._native_definition = native_definition
        self._fixed_parameters = fixed_parameters
        self._context_parameters = context_parameters
        self._type_parameters = type_parameters
        self._requires = requires
        self._service_interfaces = None if service_interfaces is None else tuple(service_interfaces)
        self._native_type_parameters = (
            tuple(_native_type(parameter) for parameter in type_parameters)
            if native_type_parameters is None
            else native_type_parameters
        )
        update_wrapper(self, function)
        self.signature = _contextual_signature(inspect.signature(function), context_parameters)
        self.__signature__ = self.signature

    def _with_service_interfaces(self, interfaces: tuple[Any, ...]) -> GraphDefinition:
        if self._service_interfaces is not None:
            raise ValueError("a graph can have only one service_impl declaration")
        if len(interfaces) > 1 and _parsed_signature(self._native_definition)[1] is not None:
            raise TypeError("a multiservice implementation graph cannot have an output")

        return GraphDefinition(
            self.function,
            self._native_definition,
            self._fixed_parameters,
            self._callback,
            self._context_parameters,
            self._type_parameters,
            self._requires,
            interfaces,
            self._native_type_parameters,
        )

    def __call__(self, *args: Any, **kwargs: Any) -> Any:
        fixed, positional, named = _bind_definition_arguments(
            self.signature, self._fixed_parameters, args, kwargs, self._context_parameters
        )
        return _wire_graph(self._native_definition, fixed, positional, named)

    def __getitem__(self, input_types: Any) -> GraphDefinition:
        if not isinstance(input_types, tuple):
            input_types = (input_types,)
        if self._type_parameters:
            if len(input_types) != len(self._type_parameters):
                raise TypeError(
                    f"{self.__name__} requires {len(self._type_parameters)} type arguments, "
                    f"received {len(input_types)}"
                )
            native_type_parameters = self._native_type_parameters
            native_arguments = tuple(
                _native_type_argument(value, parameter)
                for value, parameter in zip(input_types, native_type_parameters)
            )
            native = _specialize_graph_parameters(
                self._native_definition,
                native_type_parameters,
                native_arguments,
            )
            return GraphDefinition(
                self.function, native, self._fixed_parameters, self._callback, self._context_parameters,
                self._type_parameters, self._requires, self._service_interfaces, native_type_parameters,
            )
        native = _specialize_graph(
            self._native_definition,
            tuple(_native_type_argument(input_type, None) for input_type in input_types),
        )
        return GraphDefinition(
            self.function, native, self._fixed_parameters, self._callback, self._context_parameters,
            self._type_parameters, self._requires, self._service_interfaces, self._native_type_parameters,
        )


def _callable_graph(function: Any) -> GraphDefinition:
    if not callable(function):
        raise TypeError("higher-order graph functions must be decorated graphs or callables")

    signature = inspect.signature(function)
    parameters = tuple(signature.parameters.values())
    if any(parameter.kind in (parameter.VAR_POSITIONAL, parameter.VAR_KEYWORD) for parameter in parameters):
        raise TypeError("plain higher-order graph callables cannot declare variadic parameters")

    try:
        annotations = get_type_hints(function, include_extras=True)
    except (NameError, TypeError):
        annotations = getattr(function, "__annotations__", {})

    function_name = getattr(function, "__name__", type(function).__name__)
    native_parameters = []
    for index, parameter in enumerate(parameters):
        annotation = annotations.get(parameter.name, parameter.annotation)
        if annotation is inspect.Parameter.empty:
            native_type = _type_variable_type(f"{function_name}_{id(function):x}_{index}_{parameter.name}")
        else:
            native_type = _native_type(annotation)
            if isinstance(native_type, _ScalarAnnotation):
                native_type = native_type.type
            elif not native_type.is_time_series and not native_type.is_type_scalar:
                native_type = _node_input_type(native_type)
        native_parameters.append((parameter.name, native_type, ""))

    output_annotation = annotations.get("return", signature.return_annotation)
    output = None
    lift_scalar_output = False
    allow_output_inference = output_annotation is inspect.Signature.empty
    if allow_output_inference:
        output = _time_series_variable_type(f"_PY_CALLABLE_OUTPUT_{next(_callable_output_ids)}", [])
    elif output_annotation is not None and output_annotation is not type(None):
        output = _native_type(output_annotation)
        if isinstance(output, _ScalarAnnotation):
            raise TypeError("Scalar[...] cannot annotate a higher-order graph result")
        if not output.is_time_series:
            output = _time_series_type(output)
            lift_scalar_output = True

    def invoke(*arguments: Any) -> Any:
        positional = []
        named = {}
        for parameter, argument in zip(parameters, arguments):
            if parameter.kind is parameter.KEYWORD_ONLY:
                named[parameter.name] = argument
            else:
                positional.append(argument)
        return function(*positional, **named)

    invoke.__name__ = function_name
    invoke.__qualname__ = getattr(function, "__qualname__", invoke.__name__)
    invoke.__module__ = getattr(function, "__module__", __name__)
    invoke.__doc__ = getattr(function, "__doc__", None)
    invoke.__annotations__ = annotations
    invoke.__signature__ = signature
    defaults = _definition_defaults(signature, native_parameters)
    native = _make_graph(
        invoke.__name__, native_parameters, output, invoke, lift_scalar_output, defaults, None,
        allow_output_inference,
    )
    fixed_parameters = tuple(parameter.name for parameter in parameters)
    return GraphDefinition(invoke, native, fixed_parameters, invoke, (), ())


def _contextual_signature(signature: inspect.Signature, context_parameters: tuple[str, ...]) -> inspect.Signature:
    if not context_parameters:
        return signature

    context_names = set(context_parameters)
    parameters = tuple(signature.parameters.values())
    positional_only = [p for p in parameters if p.kind is p.POSITIONAL_ONLY and p.name not in context_names]
    positional_or_keyword = [
        p for p in parameters if p.kind is p.POSITIONAL_OR_KEYWORD and p.name not in context_names
    ]
    variadic_positional = [p for p in parameters if p.kind is p.VAR_POSITIONAL]
    keyword_only = [p for p in parameters if p.kind is p.KEYWORD_ONLY and p.name not in context_names]
    context_only = [
        p.replace(kind=inspect.Parameter.KEYWORD_ONLY)
        for p in parameters if p.name in context_names
    ]
    variadic_keyword = [p for p in parameters if p.kind is p.VAR_KEYWORD]
    return signature.replace(
        parameters=tuple(positional_only + positional_or_keyword + variadic_positional + keyword_only +
                         context_only + variadic_keyword)
    )


class _Ticks:
    __slots__ = ("values",)

    def __init__(self, values: IterableABC[Any]):
        if not isinstance(values, IterableABC):
            raise TypeError("hgraph.ticks expects an iterable")
        self.values = tuple(values)


def ticks(values: IterableABC[Any]) -> _Ticks:
    """Force an iterable graph input to be interpreted as a tick sequence."""
    return _Ticks(values)


class GraphRunResult:
    """Sparse graph output events with lazy dense access by microsecond offset."""

    __slots__ = ("_start_time", "_events", "_values", "_size")

    def __init__(self, start_time: datetime, events: Iterable[tuple[datetime, Any]], size: int):
        self._start_time = start_time
        self._events = tuple(events)
        self._values = {}
        self._size = size
        for time, value in self._events:
            offset = self._offset(time)
            self._values[offset] = value
            self._size = max(self._size, offset + 1)

    @property
    def start_time(self) -> datetime:
        return self._start_time

    @property
    def events(self) -> tuple[tuple[datetime, Any], ...]:
        return self._events

    @property
    def event_count(self) -> int:
        return len(self._events)

    def _offset(self, time: datetime) -> int:
        elapsed = time - self._start_time
        return elapsed.days * 86_400_000_000 + elapsed.seconds * 1_000_000 + elapsed.microseconds

    def __len__(self) -> int:
        return self._size

    def __getitem__(self, index: int | slice) -> Any:
        if isinstance(index, slice):
            return [self[position] for position in range(*index.indices(self._size))]
        if not isinstance(index, int):
            raise TypeError("GraphRunResult indices must be integers or slices")
        if index < 0:
            index += self._size
        if index < 0 or index >= self._size:
            raise IndexError("GraphRunResult index out of range")
        return self._values.get(index)

    def __iter__(self):
        for index in range(self._size):
            yield self._values.get(index)

    def __eq__(self, other: Any) -> bool:
        if isinstance(other, GraphRunResult):
            return self.events == other.events and self.start_time == other.start_time and len(self) == len(other)
        if isinstance(other, (list, tuple)):
            if len(self) != len(other):
                return False
            return all(value == other[index] for index, value in enumerate(self))
        return NotImplemented

    def __repr__(self) -> str:
        if self._size <= 32:
            return repr(list(self))
        return (
            f"GraphRunResult(start_time={self._start_time!r}, "
            f"event_count={self.event_count}, size={self._size})"
        )


class DispatchDefinition:
    """A typed runtime dispatch over Python graph and node definitions."""

    def __init__(self, function: Any, implementations: Iterable[GraphDefinition | NodeDefinition] = ()):
        self.function = function
        self._contract = graph(function)
        self._implementations: list[GraphDefinition | NodeDefinition] = []
        update_wrapper(self, function)
        self.signature = self._contract.signature
        self.__signature__ = self.signature
        for implementation in implementations:
            self.overload(implementation)

    def overload(self, implementation: GraphDefinition | NodeDefinition) -> GraphDefinition | NodeDefinition:
        if not isinstance(implementation, (GraphDefinition, NodeDefinition)):
            raise TypeError("dispatch implementations must be decorated @graph or Python node definitions")
        self._implementations.append(implementation)
        return implementation

    def __call__(self, *args: Any, **kwargs: Any) -> Any:
        fixed, positional, named = _bind_definition_arguments(
            self.signature, self._contract._fixed_parameters, args, kwargs, self._contract._context_parameters
        )
        return _dispatch(
            self._contract._native_definition, tuple(self._implementations), fixed, positional, named
        )

    def __getitem__(self, input_types: Any) -> DispatchDefinition:
        result = object.__new__(DispatchDefinition)
        result.function = self.function
        result._contract = self._contract[input_types]
        result._implementations = self._implementations
        update_wrapper(result, self.function)
        result.signature = self.signature
        return result


class OperatorDefinition:
    """A wiring-time operator with implementations resolved by the engine."""

    def __init__(self, function: Any, native_operator: Any):
        self.function = function
        self._native_operator = native_operator
        self._implementations: list[GraphDefinition | NodeDefinition] = []
        update_wrapper(self, function)
        self.signature = inspect.signature(function)
        self.__signature__ = self.signature
        self._native_operator._set_owner(self)

    def __call__(self, *args: Any, **kwargs: Any) -> Any:
        return self._native_operator(*args, **kwargs)

    def __getitem__(self, type_arguments: Any) -> Any:
        return _OperatorSpecialization(self, self._native_operator[type_arguments])

    def overload(self, implementation: GraphDefinition | NodeDefinition) -> GraphDefinition | NodeDefinition:
        if not isinstance(implementation, (GraphDefinition, NodeDefinition)):
            raise TypeError("operator overloads must be decorated @graph or Python node definitions")
        self._native_operator._register_overload(implementation)
        self._implementations.append(implementation)
        return implementation


def filter_by(values: Any, function: GraphDefinition, *args: Any, **kwargs: Any) -> Any:
    if not isinstance(function, GraphDefinition):
        raise TypeError("filter_by expects a decorated @graph predicate")
    positional, named = _map_arguments(args, kwargs)
    return _filter_by(operators._native.filter_by, values, function._native_definition, positional, named)


def _validate_overload_operator(overloads: Any) -> None:
    if overloads is not None and not isinstance(overloads, (OperatorDefinition, _Operator)):
        raise TypeError("overloads must be a Python @operator definition or an exported native operator")


def _register_operator_overload(
    overloads: OperatorDefinition | _Operator, definition: GraphDefinition | NodeDefinition
) -> None:
    if isinstance(overloads, OperatorDefinition):
        overloads.overload(definition)
    else:
        overloads._register_overload(definition)
        atexit.register(overloads._release_overload_owners)


class _OperatorSpecialization:
    def __init__(self, owner: OperatorDefinition, native_operator: Any):
        self._owner = owner
        self._native_operator = native_operator
        self.signature = owner.signature
        self.__signature__ = owner.__signature__
        update_wrapper(self, owner.function)

    def __call__(self, *args: Any, **kwargs: Any) -> Any:
        return self._native_operator(*args, **kwargs)

    def __getitem__(self, type_arguments: Any) -> _OperatorSpecialization:
        return _OperatorSpecialization(self._owner, self._native_operator[type_arguments])


class _FeedbackServiceImplementation:
    def __init__(self, service: _ServiceDefinition, implementation: GraphDefinition, native_definition: Any):
        self._service = service
        self._implementation = implementation
        self._native_definition = native_definition


class _ServiceDefinition:
    def __init__(
        self,
        function: Any,
        native_definition: Any,
        scalar_parameters: tuple[str, ...],
        type_parameters: tuple[TypeVar, ...] = (),
        native_type_parameters: tuple[_Type, ...] | None = None,
    ):
        self.function = function
        self._native_definition = native_definition
        self._type_parameters = type_parameters
        self._native_type_parameters = (
            tuple(_native_type(parameter) for parameter in type_parameters)
            if native_type_parameters is None
            else native_type_parameters
        )
        update_wrapper(self, function)
        self.signature = inspect.signature(function)
        self.scalar_signature = inspect.Signature(
            [self.signature.parameters[name] for name in scalar_parameters]
        )

    def __call__(self, *args: Any, **kwargs: Any) -> Any:
        bound = self.signature.bind(*args, **kwargs)
        bound.apply_defaults()
        arguments = tuple(bound.arguments[parameter] for parameter in self.signature.parameters)
        return _wire_service(self._native_definition, arguments)

    def client_requests(self, client_id: Any, *args: Any, **kwargs: Any) -> None:
        bound = self.signature.bind(*args, **kwargs)
        bound.apply_defaults()
        arguments = tuple(bound.arguments[parameter] for parameter in self.signature.parameters)
        _service_client_requests(self._native_definition, client_id, arguments)

    def client_replies(self, client_id: Any, *args: Any, **kwargs: Any) -> Any:
        bound = self.scalar_signature.bind(*args, **kwargs)
        bound.apply_defaults()
        arguments = tuple(bound.arguments[name] for name in self.scalar_signature.parameters)
        return _service_client_replies(self._native_definition, client_id, arguments)

    def implementation_requests(self, *args: Any, **kwargs: Any) -> Any:
        return _service_implementation_requests(self._native_definition, args, kwargs)

    def implementation_replies(self, reply: Any, *args: Any, **kwargs: Any) -> None:
        _service_implementation_replies(self._native_definition, reply, args, kwargs)

    def __getitem__(self, type_arguments: Any) -> _ServiceDefinition:
        if not self._type_parameters:
            raise TypeError(
                f"{self.__name__} does not declare type parameters; use Python 3.13 generic function syntax "
                "to specialize a service"
            )
        arguments = type_arguments if isinstance(type_arguments, tuple) else (type_arguments,)
        if len(arguments) != len(self._type_parameters):
            raise TypeError(
                f"{self.__name__} requires {len(self._type_parameters)} type arguments, received {len(arguments)}"
            )
        native_parameters = self._native_type_parameters
        native_arguments = tuple(
            _native_type_argument(argument, parameter)
            for argument, parameter in zip(arguments, native_parameters)
        )
        native_definition = _specialize_service_parameters(
            self._native_definition, native_parameters, native_arguments
        )
        return _ServiceDefinition(
            self.function,
            native_definition,
            tuple(self.scalar_signature.parameters),
            self._type_parameters,
            self._native_type_parameters,
        )


class MultiserviceRegistration:
    def __init__(self, catalogue: ServiceCatalogue, native_registration: Any):
        self._catalogue = catalogue
        self._native_registration = native_registration

    def register_impl(self, service: _ServiceDefinition, **scalar_filters: Any) -> None:
        if not isinstance(service, _ServiceDefinition):
            raise TypeError("register_impl expects a Python service declaration")
        _register_multiservice_impl(
            self._catalogue._native_catalogue, self._native_registration, service, scalar_filters
        )


_SERVICE_IMPL_OMITTED = object()


class ServiceCatalogue:
    """Register Python graph implementations for service declarations."""

    def __init__(self):
        self._native_catalogue = _make_service_catalogue()

    def _implementation_filters(
        self, implementation: GraphDefinition, args: tuple[Any, ...], kwargs: dict[str, Any]
    ) -> tuple[tuple[_ServiceDefinition, dict[str, Any]], ...]:
        bound = implementation.signature.bind(*args, **kwargs)
        bound.apply_defaults()
        input_types, _ = _parsed_signature(implementation._native_definition)

        registrations = []
        for interface in implementation._service_interfaces or ():
            filters = {}
            for name in interface.scalar_signature.parameters:
                parameter_type = input_types.get(name)
                if (
                    name in bound.arguments
                    and parameter_type is not None
                    and not parameter_type.is_time_series
                    and not parameter_type.context
                ):
                    filters[name] = bound.arguments[name]
            registrations.append((interface, filters))

        return tuple(registrations)

    def register_impl(
        self,
        service: _ServiceDefinition | GraphDefinition,
        implementation: GraphDefinition | _FeedbackServiceImplementation | object = _SERVICE_IMPL_OMITTED,
        *args: Any,
        **kwargs: Any,
    ) -> None:
        if isinstance(service, GraphDefinition) and service._service_interfaces is not None:
            installation_args = (() if implementation is _SERVICE_IMPL_OMITTED else (implementation,)) + args
            if len(service._service_interfaces) == 1:
                self.register_impl(service._service_interfaces[0], service, *installation_args, **kwargs)
                return

            filters = self._implementation_filters(service, installation_args, kwargs)
            registration = self.register_multiservice(service, *installation_args, **kwargs)
            for interface, scalar_filters in filters:
                registration.register_impl(interface, **scalar_filters)
            return

        if implementation is _SERVICE_IMPL_OMITTED:
            raise TypeError("register_impl expects a service and implementation, or a @service_impl graph")
        if not isinstance(service, _ServiceDefinition):
            raise TypeError("register_impl expects a Python service declaration")
        if not isinstance(implementation, (GraphDefinition, _FeedbackServiceImplementation)):
            raise TypeError("register_impl expects a decorated @graph or feedback service implementation")
        if isinstance(implementation, _FeedbackServiceImplementation) and not _same_service_definition(
            implementation._service._native_definition, service._native_definition
        ):
            raise ValueError("feedback service implementation was created for a different service")
        _register_service_impl(self._native_catalogue, service, implementation, args, kwargs)

    def register_multiservice(
        self, implementation: GraphDefinition, *installation_args: Any, **installation_kwargs: Any
    ) -> MultiserviceRegistration:
        if not isinstance(implementation, GraphDefinition):
            raise TypeError("register_multiservice expects a decorated @graph implementation")
        native = _register_multiservice(
            self._native_catalogue, implementation, installation_args, installation_kwargs
        )
        return MultiserviceRegistration(self, native)


def _bind_definition_arguments(
    signature: inspect.Signature,
    fixed_parameters: tuple[str, ...],
    args: tuple[Any, ...],
    kwargs: dict[str, Any],
    context_parameters: tuple[str, ...] = (),
) -> tuple[tuple[Any, ...], tuple[Any, ...], dict[str, Any]]:
    positional_pack = next(
        (
            parameter
            for parameter in signature.parameters.values()
            if parameter.kind is parameter.VAR_POSITIONAL
        ),
        None,
    )
    direct_positional = {}
    if positional_pack is not None and positional_pack.name in kwargs:
        kwargs = dict(kwargs)
        direct_positional[positional_pack.name] = kwargs.pop(positional_pack.name)

    bound = signature.bind(*args, **kwargs)
    bound.apply_defaults()

    fixed = tuple(bound.arguments[name] for name in fixed_parameters)
    positional = next(
        (
            tuple(bound.arguments[parameter.name])
            for parameter in signature.parameters.values()
            if parameter.kind is parameter.VAR_POSITIONAL
        ),
        (),
    )
    named = next(
        (
            dict(bound.arguments[parameter.name])
            for parameter in signature.parameters.values()
            if parameter.kind is parameter.VAR_KEYWORD
        ),
        {},
    )
    context_values = {name: kwargs[name] for name in context_parameters if name in kwargs}
    named = direct_positional | named | context_values

    return fixed, positional, named


def _validate_runner_options(
    engine: EvaluationEngine,
    start_time: datetime | None,
    stop_time: datetime | None,
    run_time: timedelta | None,
) -> None:
    if not isinstance(engine, EvaluationEngine):
        raise TypeError("engine must be a hgraph.EvaluationEngine")
    if start_time is not None and not isinstance(start_time, datetime):
        raise TypeError("start_time must be a datetime or None")
    if start_time is not None and start_time.utcoffset() is not None:
        raise ValueError("start_time must be a timezone-naive datetime")
    if stop_time is not None and not isinstance(stop_time, datetime):
        raise TypeError("stop_time must be a datetime or None")
    if stop_time is not None and stop_time.utcoffset() is not None:
        raise ValueError("stop_time must be a timezone-naive datetime")
    if run_time is not None and not isinstance(run_time, timedelta):
        raise TypeError("run_time must be a datetime.timedelta or None")
    if run_time is not None and run_time <= timedelta(0):
        raise ValueError("run_time must be positive")
    if run_time is not None and run_time > timedelta(microseconds=(1 << 63) - 1):
        raise OverflowError("run_time is outside the EvaluationTime::duration range")


def _definition_signature(
    function: Any,
    *,
    scalar_or_time_series_inputs: bool = False,
    promote_plain_graph_inputs: bool = False,
    allow_injectables: bool = False,
    allow_queue: bool = False,
) -> tuple[
    list[tuple[str, Any, str]],
    tuple[str, ...],
    Any,
    tuple[str, ...],
    Any,
    tuple[str, ...],
    dict[str, Any],
    dict[Any, _Type],
]:
    signature = inspect.signature(function)
    annotations = get_type_hints(function, include_extras=True)
    fixed = []
    variadic = []
    injected_parameters = []
    context_parameters = []
    state_factory = None

    native_annotations = {}
    for parameter in signature.parameters.values():
        annotation = annotations.get(parameter.name, parameter.annotation)
        if annotation is not inspect.Parameter.empty and not _is_injectable_annotation(annotation):
            native_annotations[parameter.name] = _native_type(annotation)
    output_annotation = annotations.get("return", signature.return_annotation)
    if (
        output_annotation is not inspect.Signature.empty
        and output_annotation is not None
        and output_annotation is not type(None)
    ):
        native_annotations["return"] = _native_type(output_annotation)
    native_annotations, schema_bindings = _normalize_signature_type_variables(native_annotations)

    for parameter in signature.parameters.values():
        annotation = annotations.get(parameter.name, parameter.annotation)
        if annotation is inspect.Parameter.empty:
            raise TypeError(f"Python definition parameter {parameter.name!r} requires a type annotation")

        if isinstance(annotation, _StateAnnotation):
            injected_parameter = "state"
            if state_factory is not None:
                raise TypeError("a Python node can declare only one State parameter")
            state_factory = annotation.factory
        elif annotation is LOGGER:
            injected_parameter = "logger"
        elif annotation is EvaluationClock:
            injected_parameter = "evaluation_clock"
        elif annotation is Scheduler:
            injected_parameter = "scheduler"
        elif annotation is Output or isinstance(annotation, _TSBOutputAnnotation):
            injected_parameter = "output"
        elif annotation is Queue:
            if not allow_queue:
                raise TypeError("hgraph.Queue can only annotate a hgraph.queue start parameter")
            injected_parameter = "queue"
        else:
            injected_parameter = None
        if injected_parameter is not None:
            if not allow_injectables:
                raise TypeError("injectables can only annotate Python node parameters")
            if parameter.kind not in (
                parameter.POSITIONAL_ONLY,
                parameter.POSITIONAL_OR_KEYWORD,
                parameter.KEYWORD_ONLY,
            ):
                raise TypeError("Python node injectables cannot annotate variadic parameters")
            if parameter.default is not None:
                raise TypeError("Python node injectables must use '= None' as their default")
            injected_parameters.append(parameter.name)
            continue

        if parameter.kind in (
            parameter.POSITIONAL_ONLY,
            parameter.POSITIONAL_OR_KEYWORD,
            parameter.KEYWORD_ONLY,
        ):
            native_type = native_annotations[parameter.name]
            scalar_only = isinstance(native_type, _ScalarAnnotation)
            if scalar_only:
                native_type = native_type.type
                if native_type.is_time_series:
                    raise TypeError("Scalar[...] parameters must use scalar annotations, not TS[...] annotations")
            is_context = native_type.context
            if is_context:
                if parameter.default is not None:
                    raise TypeError("Python context inputs must use '= None' as their default")
                if native_type.is_time_series and native_type.accepts_absent_scalar:
                    raise TypeError("optional time-series context inputs are not supported")
                context_parameters.append(parameter.name)
                if not native_type.is_time_series and not scalar_only:
                    native_type = _node_input_type(native_type)
            if scalar_or_time_series_inputs:
                if native_type.is_time_series and not is_context:
                    raise TypeError("@node parameters must use scalar annotations, not TS[...] annotations")
                if (
                    not native_type.is_time_series
                    and not scalar_only
                    and not (isinstance(native_type, _Type) and native_type.is_type_scalar)
                ):
                    native_type = _node_input_type(native_type)
            elif (
                promote_plain_graph_inputs
                and not scalar_only
                and not native_type.is_time_series
                and not (isinstance(native_type, _Type) and native_type.is_type_scalar)
            ):
                native_type = _node_input_type(native_type)
            fixed.append((parameter.name, native_type, ""))
        elif parameter.kind is parameter.VAR_POSITIONAL:
            if scalar_or_time_series_inputs:
                raise TypeError("@node does not currently support variadic parameters")
            native_type = native_annotations[parameter.name]
            if native_type.context:
                raise TypeError("Python context inputs cannot be variadic")
            variadic.append((parameter.name, native_type, "positional"))
        elif parameter.kind is parameter.VAR_KEYWORD:
            if scalar_or_time_series_inputs:
                raise TypeError("@node does not currently support variadic parameters")
            native_type = native_annotations[parameter.name]
            if native_type.context:
                raise TypeError("Python context inputs cannot be variadic")
            variadic.append((parameter.name, native_type, "named"))
        else:
            raise TypeError(f"unsupported Python parameter kind for {parameter.name!r}")

    parameters = fixed + variadic
    fixed_names = tuple(name for name, native_type, _ in fixed if not native_type.context)
    needs_positional_callback = variadic or any(
        parameter.kind is parameter.KEYWORD_ONLY for parameter in signature.parameters.values()
    )
    callback = _positional_callback(function) if needs_positional_callback else function
    return (
        parameters,
        fixed_names,
        callback,
        tuple(injected_parameters),
        state_factory,
        tuple(context_parameters),
        native_annotations,
        schema_bindings,
    )


def _definition_defaults(
    signature: inspect.Signature, parameters: list[tuple[str, Any, str]]
) -> dict[str, Any]:
    return {
        name: signature.parameters[name].default
        for name, parameter_type, variadic in parameters
        if not variadic
        and not parameter_type.context
        and not parameter_type.is_time_series
        and signature.parameters[name].default is not inspect.Signature.empty
    }


def _context_callback(function: Any, argument_indices: tuple[int, ...]) -> Any:
    if not argument_indices:
        return function

    def invoke(*arguments: Any) -> Any:
        with ExitStack() as stack:
            for index in argument_indices:
                value = arguments[index]
                value_type = type(value)
                if callable(getattr(value_type, "__enter__", None)) and callable(
                    getattr(value_type, "__exit__", None)
                ):
                    stack.enter_context(value)
            return function(*arguments)

    return invoke


def _positional_callback(function: Any) -> Any:
    code = function.__code__
    argument_count = (
        code.co_argcount
        + code.co_kwonlyargcount
        + bool(code.co_flags & inspect.CO_VARARGS)
        + bool(code.co_flags & inspect.CO_VARKEYWORDS)
    )
    code = code.replace(
        co_flags=code.co_flags & ~(inspect.CO_VARARGS | inspect.CO_VARKEYWORDS),
        co_argcount=argument_count,
        co_posonlyargcount=0,
        co_kwonlyargcount=0,
    )
    return types.FunctionType(code, function.__globals__, function.__name__, closure=function.__closure__)


def _callback_arguments(function: Any, base_function: Any) -> tuple[Any, tuple[tuple[str, int], ...]]:
    base_signature = inspect.signature(base_function)
    base_annotations = get_type_hints(base_function, include_extras=True)
    base_arguments = {}
    input_parameters = []
    for parameter in base_signature.parameters.values():
        annotation = base_annotations.get(parameter.name, parameter.annotation)
        if annotation is LOGGER:
            base_arguments[parameter.name] = ("logger", 0)
        elif annotation is EvaluationClock:
            base_arguments[parameter.name] = ("evaluation_clock", 0)
        elif annotation is Scheduler:
            base_arguments[parameter.name] = ("scheduler", 0)
        elif annotation is Output or isinstance(annotation, _TSBOutputAnnotation):
            base_arguments[parameter.name] = ("output", 0)
        elif annotation is Queue:
            base_arguments[parameter.name] = ("queue", 0)
        elif isinstance(annotation, _StateAnnotation):
            base_arguments[parameter.name] = ("state", 0)
        else:
            input_parameters.append(parameter)

    fixed_inputs = [
        parameter for parameter in input_parameters
        if parameter.kind not in (parameter.VAR_POSITIONAL, parameter.VAR_KEYWORD)
    ]
    variadic_inputs = [
        parameter for parameter in input_parameters
        if parameter.kind in (parameter.VAR_POSITIONAL, parameter.VAR_KEYWORD)
    ]
    for input_index, parameter in enumerate(fixed_inputs + variadic_inputs):
        base_arguments[parameter.name] = ("input", input_index)

    if function is base_function:
        callback_function = function
        if any(
            parameter.kind in (parameter.KEYWORD_ONLY, parameter.VAR_POSITIONAL, parameter.VAR_KEYWORD)
            for parameter in base_signature.parameters.values()
        ):
            callback_function = _positional_callback(function)
        selected_arguments = tuple(base_arguments[parameter.name] for parameter in base_signature.parameters.values())
    else:
        signature = inspect.signature(function)
        selected = []
        for parameter in signature.parameters.values():
            if parameter.kind not in (
                parameter.POSITIONAL_ONLY,
                parameter.POSITIONAL_OR_KEYWORD,
                parameter.KEYWORD_ONLY,
            ):
                raise TypeError("Python node lifecycle callbacks do not support variadic parameters")
            if parameter.name not in base_arguments:
                raise TypeError(
                    f"Python node lifecycle parameter {parameter.name!r} is not a parameter of {base_function.__name__!r}"
                )
            selected.append(base_arguments[parameter.name])
        callback_function = function
        if any(parameter.kind is parameter.KEYWORD_ONLY for parameter in signature.parameters.values()):
            callback_function = _positional_callback(function)
        selected_arguments = tuple(selected)

    return callback_function, selected_arguments


def _define_node(
    function: Any, *, schedule_on_start: bool = False, scalar_or_time_series_inputs: bool = False,
    source: bool = False, generator: bool = False, queue_mode: QueueMode | None = None,
    deduplicate: bool = True,
    active: tuple[str, ...] | None = None, valid: tuple[str, ...] | None = None,
    all_valid: tuple[str, ...] | None = None,
    requires: Any = None,
    conversion_context: Any = None,
) -> NodeDefinition:
    if not isinstance(deduplicate, bool):
        raise TypeError("deduplicate must be a bool")
    if requires is not None and not callable(requires):
        raise TypeError("Python wiring requires must be callable")
    signature = inspect.signature(function)
    annotations = get_type_hints(function, include_extras=True)
    (
        parameters,
        fixed_parameters,
        callback,
        injected_parameters,
        state_factory,
        context_parameters,
        native_annotations,
        schema_bindings,
    ) = _definition_signature(
        function, scalar_or_time_series_inputs=scalar_or_time_series_inputs, allow_injectables=True,
        allow_queue=queue_mode is not None,
    )
    if (source or generator or queue_mode is not None) and any(
        name in context_parameters and input_type.accepts_time_series_value
        for name, input_type, _ in parameters
    ):
        raise TypeError("scalar contexts are not supported on Python source, generator, or queue nodes")
    scalar_context_indices = tuple(
        index for index, (name, input_type, _) in enumerate(parameters)
        if name in context_parameters and not input_type.is_time_series
    )
    active_indices = _node_property_indices(function, "active", active, parameters)
    valid_indices = _node_property_indices(function, "valid", valid, parameters)
    all_valid_indices = _node_property_indices(function, "all_valid", all_valid, parameters) or ()
    if valid is not None and set(valid) & set(all_valid or ()):
        overlap = sorted(set(valid) & set(all_valid or ()))
        raise TypeError(f"Python node inputs cannot be both valid and all_valid: {', '.join(overlap)}")

    output = native_annotations.get("return")
    output_constraints = [
        annotation.type
        for annotation in annotations.values()
        if isinstance(annotation, _TSBOutputAnnotation)
    ]
    if len(output_constraints) > 1:
        raise TypeError("a Python node can declare only one TSB_OUT parameter")
    output_constraint = output_constraints[0] if output_constraints else None
    if output is inspect.Signature.empty or output is None or output is type(None):
        output = None
    else:
        output_type = output
        if output_type.context:
            raise TypeError("hgraph.CONTEXT can only annotate an input")
        if isinstance(output_type, _ScalarAnnotation):
            raise TypeError("Scalar[...] can only annotate a Python node or graph input")
        if scalar_or_time_series_inputs:
            if output_type.is_time_series:
                raise TypeError("@node return annotations must be scalar annotations, not TS[...] annotations")
            output = _time_series_type(output_type)
        else:
            output = output_type

    if output_constraint is not None and queue_mode is not None:
        raise TypeError("hgraph.queue callbacks cannot use Output or Scheduler")

    if output_constraint is not None:
        if output is None:
            output = output_constraint
        elif not output.is_tsb:
            raise TypeError("TSB_OUT requires a Python node with a TSB output")

    queue_enabled = queue_mode is not None
    if queue_enabled:
        if sum(annotations.get(name) is Queue for name in injected_parameters) != 1:
            raise TypeError("a hgraph.queue start callback must declare exactly one Queue parameter")
        if any(
            annotations.get(name) is Output
            or isinstance(annotations.get(name), _TSBOutputAnnotation)
            or annotations.get(name) is Scheduler
            for name in injected_parameters
        ):
            raise TypeError("hgraph.queue callbacks cannot use Output or Scheduler")
        if any(native_type.is_time_series for _, native_type, _ in parameters):
            raise TypeError("hgraph.queue start callbacks accept scalar wiring parameters only")
        if output is None or not output.is_time_series:
            raise TypeError("hgraph.queue requires a TS[...] return annotation")

    if output is None and any(
        annotations.get(name) is Output or isinstance(annotations.get(name), _TSBOutputAnnotation)
        for name in injected_parameters
    ):
        raise TypeError("hgraph.Output requires a Python node with a time-series output")

    callbacks: dict[str, Any] = {}
    callback_references: dict[str, Any] = {}
    callbacks["start" if queue_enabled else "evaluation"] = callback

    def make_native_definition(callbacks_to_bind: dict[str, Any]) -> tuple[Any, dict[str, Any]]:
        callback_definitions = {}
        retained_callbacks = {}
        for name in ("evaluation", "start", "stop", "invalidation"):
            callback_function = callbacks_to_bind.get(name)
            if callback_function is None:
                callback_definitions[name] = (None, ())
            else:
                adapted, arguments = _callback_arguments(callback_function, function)
                if name == "evaluation":
                    context_callback_indices = tuple(
                        index for index, (kind, input_index) in enumerate(arguments)
                        if kind == "input" and input_index in scalar_context_indices
                    )
                    adapted = _context_callback(adapted, context_callback_indices)
                callback_definitions[name] = (adapted, arguments)
                retained_callbacks[name] = adapted

        native_definition = _make_node(
            function.__name__, parameters, output,
            *(callback_definitions[name][0] for name in ("evaluation", "start", "stop", "invalidation")),
            schedule_on_start, scalar_or_time_series_inputs,
            *(list(callback_definitions[name][1]) for name in ("evaluation", "start", "stop", "invalidation")),
            state_factory, deduplicate, generator,
            queue_mode if queue_mode is not None else QueueMode.standard,
            active_indices, valid_indices, all_valid_indices, _definition_defaults(signature, parameters), requires,
            output_constraint, conversion_context,
        )
        return native_definition, retained_callbacks

    def register_lifecycle(definition: NodeDefinition, name: str, hook: Any) -> None:
        if not callable(hook):
            raise TypeError(f"Python node {name} callback must be callable")
        if name == "start" and generator:
            raise TypeError("Python generators cannot register a separate start callback")
        if name == "invalidation" and (source or generator):
            raise TypeError("Python sources cannot register invalidation callbacks without time-series inputs")
        if name in callbacks:
            raise TypeError(f"Python node {name} callback is already defined")
        candidate_callbacks = callbacks.copy()
        candidate_callbacks[name] = hook
        native_definition, retained_callbacks = make_native_definition(candidate_callbacks)
        callbacks[name] = hook
        callback_references.update(retained_callbacks)
        definition._native_definition = native_definition

    native_definition, retained_callbacks = make_native_definition(callbacks)
    callback_references.update(retained_callbacks)
    definition = NodeDefinition(
        function, native_definition, fixed_parameters, callback, injected_parameters, register_lifecycle,
        callback_references, context_parameters, tuple(getattr(function, "__type_params__", ())),
        requires=requires,
        native_type_parameters=tuple(
            _native_type_parameter(parameter, schema_bindings)
            for parameter in getattr(function, "__type_params__", ())
        ),
    )
    return definition


def _node_property_indices(
    function: Any, property_name: str, selected_names: tuple[str, ...] | None,
    parameters: list[tuple[str, Any, str]],
) -> tuple[int, ...] | None:
    if selected_names is None:
        return None
    if not isinstance(selected_names, tuple):
        raise TypeError(f"Python node {property_name} must be a tuple of input names or None")
    if any(not isinstance(name, str) for name in selected_names):
        raise TypeError(f"Python node {property_name} entries must be input names")
    if len(set(selected_names)) != len(selected_names):
        raise TypeError(f"Python node {property_name} cannot contain duplicate input names")

    signature = inspect.signature(function)
    annotations = get_type_hints(function, include_extras=True)
    parameter_indices = {name: index for index, (name, _, _) in enumerate(parameters)}
    indices = []
    for name in selected_names:
        if name not in signature.parameters:
            raise TypeError(f"Python node {property_name} names unknown input {name!r}")
        annotation = annotations.get(name, signature.parameters[name].annotation)
        if _is_injectable_annotation(annotation):
            raise TypeError(f"Python node {property_name} cannot select injectable parameter {name!r}")
        if name not in parameter_indices:
            raise TypeError(f"Python node {property_name} names unknown input {name!r}")
        _, input_type, _ = parameters[parameter_indices[name]]
        if not input_type.is_time_series and not input_type.accepts_time_series_value:
            raise TypeError(f"Python node {property_name} requires a time-series-capable input: {name!r}")
        indices.append(parameter_indices[name])
    return tuple(indices)


def _define_service(function: Any, kind: str) -> _ServiceDefinition:
    signature = inspect.signature(function)
    annotations = get_type_hints(function, include_extras=True)
    native_annotations = {}
    for parameter in signature.parameters.values():
        if parameter.kind in (parameter.VAR_POSITIONAL, parameter.VAR_KEYWORD):
            raise TypeError("Python services do not support variadic parameters")
        annotation = annotations.get(parameter.name, parameter.annotation)
        if annotation is inspect.Parameter.empty:
            raise TypeError(f"Python service parameter {parameter.name!r} requires a type annotation")
        native_annotations[parameter.name] = _native_type(annotation)

    output_annotation = annotations.get("return", signature.return_annotation)
    if (
        output_annotation is not inspect.Signature.empty
        and output_annotation is not None
        and output_annotation is not type(None)
    ):
        native_annotations["return"] = _native_type(output_annotation)
    native_annotations, schema_bindings = _normalize_signature_type_variables(native_annotations)

    parameters = []
    scalar_parameters = []
    for parameter in signature.parameters.values():
        native_type = native_annotations[parameter.name]
        if native_type.context:
            raise TypeError("Python services do not support context inputs")
        if isinstance(native_type, _ScalarAnnotation):
            native_type = native_type.type
        if not native_type.is_time_series:
            scalar_parameters.append(parameter.name)
        parameters.append((parameter.name, native_type, ""))

    output = native_annotations.get("return")
    if output is not None:
        if output.context:
            raise TypeError("hgraph.CONTEXT can only annotate an input")
        if isinstance(output, _ScalarAnnotation) or not output.is_time_series:
            raise TypeError("Python service outputs must use an explicit TS[...] annotation")

    type_parameters = tuple(getattr(function, "__type_params__", ()))
    native_type_parameters = tuple(
        _native_type_parameter(parameter, schema_bindings) for parameter in type_parameters
    )
    native_definition = _make_service(function.__name__, kind, parameters, output)
    return _ServiceDefinition(
        function, native_definition, tuple(scalar_parameters), type_parameters, native_type_parameters
    )


def _is_time_series_type_variable(annotation: TypeVar) -> bool:
    bound = annotation.__bound__
    return isinstance(bound, type) and issubclass(bound, TimeSeries)


def _type_variable_candidates(annotation: TypeVar) -> tuple[Any, ...]:
    if annotation.__constraints__:
        return annotation.__constraints__
    if annotation.__bound__ is not None:
        return (annotation.__bound__,)
    return ()


def _is_schema_declaration(annotation: Any) -> bool:
    annotation = reflection._resolve_type_alias(annotation)
    return isinstance(annotation, type) and (
        "_hg_schema_declaration" in annotation.__dict__ or "_native_time_series_schema" in annotation.__dict__
    )


def _is_dataclass_schema_annotation(annotation: Any) -> bool:
    annotation = reflection._resolve_type_alias(annotation)
    origin = get_origin(annotation) or annotation
    return (
        isinstance(origin, type)
        and _is_dataclass(origin)
        and not _is_schema_declaration(origin)
    )


def _dataclass_schema_typevar_alternatives(annotation: TypeVar) -> tuple[Any, ...] | None:
    candidates = _type_variable_candidates(annotation)
    if candidates and all(_is_dataclass_schema_annotation(candidate) for candidate in candidates):
        return candidates
    return None


def _schema_projection(annotation: Any, projection: str) -> _Type:
    global _schema_marker

    annotation = reflection._resolve_type_alias(annotation)

    if projection not in ("scalar", "time_series"):
        raise ValueError("schema projection must be 'scalar' or 'time_series'")

    if annotation is TS_SCHEMA:
        if _schema_marker is None:
            _schema_marker = _schema_variable_type("SCHEMA", [])
            _type_variable_annotations[_schema_marker] = TS_SCHEMA
        return _schema_marker

    if isinstance(annotation, _Type):
        if annotation.is_schema:
            return annotation
        raise TypeError("a schema type argument requires a schema descriptor")

    origin = get_origin(annotation)
    if isinstance(origin, type) and "_hg_schema_declaration" in origin.__dict__:
        parameters = origin.__dict__.get("_schema_template_parameters", ())
        arguments = get_args(annotation)
        if len(arguments) != len(parameters):
            raise TypeError(f"generic schema {origin.__qualname__} requires concrete type arguments")

        descriptors = _schema_descriptors(origin)
        if descriptors is None:
            descriptors = _ensure_schema_resolved(origin)
        schema = descriptors[0 if projection == "scalar" else 1]
        if schema is None:
            projection_name = "scalar" if projection == "scalar" else "time-series"
            raise TypeError(f"this schema declaration has no {projection_name} projection")

        substitutions = [
            (_native_type(parameter), _native_type(argument))
            for parameter, argument in zip(parameters, arguments)
        ]
        return _resolve_types([schema], substitutions)[0]

    if isinstance(annotation, TypeVar):
        alternatives = _schema_typevar_alternatives(annotation)
        dataclass_alternatives = None
        if alternatives is None:
            dataclass_alternatives = _dataclass_schema_typevar_alternatives(annotation)
            alternatives = dataclass_alternatives
        if alternatives is None and (annotation.__bound__ is not None or annotation.__constraints__):
            raise TypeError(
                f"TypeVar {annotation.__name__!r} must be bounded by schema declarations or dataclasses"
            )
        if alternatives is None:
            alternatives = ()
        projections = _schema_type_variables.setdefault(annotation, {})
        descriptor = projections.get(projection)
        if descriptor is None:
            role_identity = next(iter(projections.values()), None)
            has_no_bounds = not annotation.__constraints__ and annotation.__bound__ is None
            if role_identity is None and (has_no_bounds or dataclass_alternatives is not None):
                role_identity = _native_type(annotation)
            descriptor = _schema_variable_type(
                annotation.__name__,
                [_schema_projection(candidate, projection) for candidate in alternatives],
                role_identity,
            )
            projections[projection] = descriptor
            _type_variable_annotations[descriptor] = annotation
        return descriptor

    if _is_schema_declaration(annotation):
        scalar_schema, time_series_schema = _ensure_schema_resolved(annotation)
        if projection == "scalar":
            if scalar_schema is None:
                raise TypeError("this schema declaration has no scalar projection")
            return scalar_schema
        if time_series_schema is None:
            raise TypeError(
                "recursive schema fields must reference the schema class directly; "
                "explicit Bundle[...] and TSB[...] recursion is not supported"
            )
        return time_series_schema

    if _is_dataclass_schema_annotation(annotation):
        schema = reflection._dataclass_schema(annotation)
        return schema.scalar_schema if projection == "scalar" else schema.time_series_schema

    raise TypeError("a schema type argument requires a schema declaration or dataclass")


def _schema_type(annotation: Any) -> _Type:
    return _schema_projection(annotation, "time_series")


def _schema_type_variable_bindings(types: Iterable[_Type]) -> dict[Any, _Type]:
    candidates: dict[Any, dict[str, set[_Type]]] = {}
    descriptors: dict[Any, set[_Type]] = {}
    for native_type in types:
        if isinstance(native_type, _ScalarAnnotation):
            native_type = native_type.type
        if not isinstance(native_type, _Type):
            continue
        schema_variables, _, schema_variable_targets = _signature_type_variables(native_type)
        for schema_variable in schema_variable_targets:
            variable = _type_variable_annotations.get(schema_variable)
            if variable is not None:
                descriptors.setdefault(variable, set()).add(schema_variable)
        for schema_variable, is_scalar in schema_variables:
            variable = _type_variable_annotations.get(schema_variable)
            if variable is not None:
                role = "scalar" if is_scalar else "time_series"
                candidates.setdefault(variable, {}).setdefault(role, set()).add(schema_variable)

    bindings = {}
    for variable, schema_variables in descriptors.items():
        roles = candidates.get(variable, {})
        if len(roles) > 1:
            continue
        if not roles:
            if len(schema_variables) > 1:
                variable_name = getattr(variable, "__name__", getattr(variable, "name", "TS_SCHEMA"))
                raise TypeError(
                    f"schema variable {variable_name!r} has multiple descriptors without a schema owner role"
                )
            bindings[variable] = next(iter(schema_variables))
            continue

        role = next(iter(roles))
        if isinstance(variable, TypeVar):
            bindings[variable] = _schema_projection(variable, role)
        elif variable is TS_SCHEMA:
            bindings[variable] = _schema_projection(TS_SCHEMA, role)
        elif len(schema_variables) == 1:
            bindings[variable] = next(iter(schema_variables))
    return bindings


def _normalize_schema_type_variables(
    native_type: Any, bindings: dict[Any, _Type]
) -> Any:
    if isinstance(native_type, _ScalarAnnotation):
        return _ScalarAnnotation(_normalize_schema_type_variables(native_type.type, bindings))

    if not isinstance(native_type, _Type):
        return native_type

    _, type_scalar_targets, schema_variable_targets = _signature_type_variables(native_type)
    substitutions = {}
    for target in set(type_scalar_targets) | set(schema_variable_targets):
        variable = _type_variable_annotations.get(target)
        schema_type = bindings.get(variable)
        if schema_type is not None and target != schema_type:
            substitutions[target] = schema_type

    if not substitutions:
        return native_type
    return _resolve_types([native_type], list(substitutions.items()))[0]


def _normalize_signature_type_variables(
    native_annotations: dict[str, Any]
) -> tuple[dict[str, Any], dict[Any, _Type]]:
    bindings = _schema_type_variable_bindings(native_annotations.values())
    normalized = {
        name: _normalize_schema_type_variables(native_type, bindings)
        for name, native_type in native_annotations.items()
    }
    return normalized, bindings


def _schema_typevar_alternatives(annotation: TypeVar) -> tuple[Any, ...] | None:
    candidates = _type_variable_candidates(annotation)
    if candidates and all(_is_schema_declaration(candidate) for candidate in candidates):
        return candidates
    return None


def _time_series_typevar_alternatives(annotation: TypeVar) -> tuple[Any, ...] | None:
    candidates = _type_variable_candidates(annotation)
    if candidates and all(isinstance(candidate, _Type) and candidate.is_time_series for candidate in candidates):
        return candidates
    if _is_time_series_type_variable(annotation):
        return ()
    return None


def _native_type(annotation: Any) -> Any:
    annotation = reflection._resolve_type_alias(annotation)
    if isinstance(annotation, _Type):
        return annotation
    if annotation is TS_SCHEMA:
        return _schema_projection(TS_SCHEMA, "time_series")
    if annotation is _PythonEnum:
        return _enum_scalar_type()
    if annotation is TimeSeries:
        raise TypeError("hgraph.TimeSeries is only valid as a TypeVar bound")
    if isinstance(annotation, TypeVar):
        if _schema_typevar_alternatives(annotation) is not None:
            return _schema_projection(annotation, "time_series")

        existing = _type_variables.get(annotation)
        if existing is not None:
            return existing

        if annotation.__bound__ is _PythonEnum:
            descriptor = _enum_scalar_variable_type(annotation.__name__)
            _type_variables[annotation] = descriptor
            _type_variable_annotations[descriptor] = annotation
            return descriptor

        time_series_alternatives = _time_series_typevar_alternatives(annotation)
        if time_series_alternatives is not None:
            descriptor = _time_series_variable_type(
                annotation.__name__, [_native_type(candidate) for candidate in time_series_alternatives]
            )
            _type_variables[annotation] = descriptor
            _type_variable_annotations[descriptor] = annotation
            return descriptor

        alternatives = _type_variable_candidates(annotation)
        if any(
            candidate is TimeSeries or (isinstance(candidate, type) and issubclass(candidate, TimeSeries))
            for candidate in alternatives
        ):
            raise TypeError(f"TypeVar {annotation.__name__!r} must use bound=hgraph.TimeSeries")
        try:
            scalar_alternatives = [_native_type(candidate) for candidate in alternatives]
        except TypeError as error:
            raise TypeError(f"TypeVar {annotation.__name__!r} must be bounded by scalar types") from error
        if any(candidate.is_time_series for candidate in scalar_alternatives):
            raise TypeError(f"TypeVar {annotation.__name__!r} must be bounded by scalar types")
        descriptor = _scalar_variable_type(annotation.__name__, scalar_alternatives)
        _type_variables[annotation] = descriptor
        _type_variable_annotations[descriptor] = annotation
        return descriptor
    if get_origin(annotation) is Annotated:
        value_type, *metadata = get_args(annotation)
        native_type = _native_type(value_type)
        if _ScalarOnly in metadata:
            return _ScalarAnnotation(native_type)
        for item in metadata:
            if isinstance(item, _TimeSeriesGuarantee):
                native_type = _with_time_series_guarantee(native_type, item)
            elif item is valid_items:
                native_type = _with_valid_items(native_type)
            elif item is _ContextInput:
                native_type = _with_context_input(native_type)
        return native_type
    origin = get_origin(annotation)
    if origin is Union or origin is types.UnionType:
        union_arguments = get_args(annotation)
        if len(union_arguments) == 2 and type(None) in union_arguments:
            value_type = next(value for value in union_arguments if value is not type(None))
            native_type = _native_type(value_type)
            if isinstance(native_type, _ScalarAnnotation):
                return _ScalarAnnotation(_optional_type(native_type.type))
            return _optional_type(native_type)
        raise TypeError(f"unsupported union annotation: {annotation!r}")
    if origin is type:
        arguments = get_args(annotation)
        if len(arguments) != 1:
            raise TypeError("type annotations must specify one type argument")
        native_type = _native_type(arguments[0])
        if isinstance(native_type, _ScalarAnnotation):
            native_type = native_type.type
        return _type_scalar_type(native_type)
    if annotation is list or origin is list:
        raise TypeError("list annotations are mutable; use tuple[T, ...] for an engine list scalar")
    if annotation is set or origin is set:
        raise TypeError("set annotations are mutable; use frozenset[T] for an engine set scalar")
    if annotation is frozenset or origin is frozenset:
        arguments = get_args(annotation)
        if len(arguments) != 1:
            raise TypeError("frozenset annotations must specify an item type")
        try:
            return _set_scalar_type(_native_type(arguments[0]))
        except ValueError as error:
            raise TypeError(str(error)) from error
    if annotation is tuple or annotation is Tuple or origin is tuple:
        arguments = get_args(annotation)
        if len(arguments) == 2 and arguments[1] is Ellipsis:
            item_type = _native_type(arguments[0])
            try:
                return _list_scalar_type(item_type)
            except ValueError as error:
                raise TypeError(str(error)) from error

        if annotation is tuple or annotation is Tuple:
            raise TypeError("tuple annotations must specify item types")

        item_types = tuple(_native_type(item) for item in arguments)
        try:
            return _tuple_scalar_type(item_types)
        except ValueError as error:
            raise TypeError(str(error)) from error
    if annotation in (MappingABC, MutableMappingABC):
        raise TypeError("mapping annotations must specify key and value types")
    is_mapping = origin in (dict, MappingABC, MutableMappingABC) or (
        isinstance(origin, type)
        and origin.__name__ == "frozendict"
        and origin.__module__.split(".", maxsplit=1)[0] == "frozendict"
    )
    if is_mapping:
        arguments = get_args(annotation)
        if len(arguments) != 2:
            raise TypeError("mapping annotations must specify key and value types")
        key_type, value_type = arguments
        return _dict_scalar_type(_native_type(key_type), _native_type(value_type))
    if isinstance(annotation, type) and "_hg_schema_declaration" in annotation.__dict__:
        if "_schema_template_parameters" in annotation.__dict__ and "_schema_origin" not in annotation.__dict__:
            raise TypeError(f"generic schema {annotation.__qualname__} requires concrete type arguments")
        scalar_schema, _ = _ensure_schema_resolved(annotation)
        if _schema_resolution_context.get() is not None:
            return _bundle_scalar_type(scalar_schema)
        if not annotation._bundle_compatible:
            raise TypeError("a scalar Bundle schema must contain only scalar fields")
        return annotation._native_bundle_type
    origin = get_origin(annotation)
    if isinstance(origin, type) and "_hg_schema_declaration" in origin.__dict__:
        return _bundle_scalar_type(_schema_projection(annotation, "scalar"))
    if isinstance(annotation, type):
        if "_native_schema" in annotation.__dict__:
            if "_schema_template_parameters" in annotation.__dict__ and "_schema_origin" not in annotation.__dict__:
                raise TypeError(f"generic schema {annotation.__qualname__} requires concrete type arguments")
            if not annotation._bundle_compatible:
                raise TypeError("a scalar Bundle schema must contain only scalar fields")
            return annotation._native_bundle_type
        if "_native_time_series_schema" in annotation.__dict__:
            raise TypeError("a TSB-only schema cannot be used as a scalar type")
        return _scalar_type(annotation)
    if origin is not None and isinstance(origin, type):
        annotations = get_args(annotation)
        parameters = tuple(getattr(origin, "__parameters__", ()))
        if _is_dataclass(origin) and len(parameters) != len(annotations):
            raise TypeError(f"generic dataclass {origin.__qualname__} requires concrete type arguments")
        if parameters and len(parameters) != len(annotations):
            raise TypeError(f"generic Python type {origin.__qualname__} requires concrete type arguments")
        arguments = [_native_type(argument) for argument in annotations]
        constraints = [
            [_native_type(candidate) for candidate in _type_variable_candidates(parameter)]
            for parameter in parameters
        ]
        constraints.extend([] for _ in range(len(arguments) - len(constraints)))
        return _generic_python_scalar_type(origin, arguments, constraints, annotation)
    if get_origin(annotation) is list:
        (item_type,) = get_args(annotation)
        return _list_scalar_type(_native_type(item_type))
    raise TypeError(f"unsupported Python node annotation: {annotation!r}")


def _native_type_argument(value: Any, expected: _Type | None) -> _Type:
    if _has_type_argument_annotation_modifiers(value):
        raise TypeError("type arguments cannot include annotation modifiers")
    if expected is not None and expected.is_schema:
        projection = _schema_projection_role(expected)
        native_type = value if isinstance(value, _Type) and value.is_schema else _schema_projection(value, projection)
    else:
        native_type = _native_type(value)
    if _has_type_argument_modifiers(native_type):
        raise TypeError("type arguments cannot include annotation modifiers")
    return native_type


def _schema_projection_role(expected: _Type) -> str:
    for projections in _schema_type_variables.values():
        for role, projection in projections.items():
            if projection == expected:
                return role
    return "time_series"


def _native_type_parameter(parameter: TypeVar, schema_bindings: dict[Any, _Type]) -> _Type:
    schema_binding = schema_bindings.get(parameter)
    return schema_binding if schema_binding is not None else _native_type(parameter)


def _native_type_variables(parameter: Any) -> tuple[_Type, ...]:
    if parameter is TS_SCHEMA:
        return () if _schema_marker is None else (_schema_marker,)
    if not isinstance(parameter, TypeVar):
        raise TypeError("a wiring requirement key must be a TypeVar")

    descriptors = []
    scalar = _type_variables.get(parameter)
    if scalar is not None:
        descriptors.append(scalar)
    descriptors.extend(_schema_type_variables.get(parameter, {}).values())
    return tuple(descriptors)


def _python_type_variable(value: _Type) -> TypeVar | None:
    return _type_variable_annotations.get(value)


def compute_node(
    function: Any = None, *, active: tuple[str, ...] | None = None,
    valid: tuple[str, ...] | None = None, all_valid: tuple[str, ...] | None = None,
    deduplicate: bool = True,
    overloads: OperatorDefinition | _Operator | None = None,
    requires: Any = None,
    **options: Any,
) -> Any:
    """Declare an input-driven node with optional input activity and validity selection."""
    _validate_overload_operator(overloads)

    def decorate(callback: Any) -> NodeDefinition:
        definition = _define_node(
            callback, active=active, valid=valid, all_valid=all_valid,
            deduplicate=deduplicate, requires=requires,
            conversion_context=_node_conversion_context(callback, options),
        )
        if overloads is not None:
            _register_operator_overload(overloads, definition)
        return definition

    return decorate if function is None else decorate(function)


def sink_node(
    function: Any = None, *, active: tuple[str, ...] | None = None,
    valid: tuple[str, ...] | None = None, all_valid: tuple[str, ...] | None = None,
    deduplicate: bool = True,
    overloads: OperatorDefinition | _Operator | None = None,
    requires: Any = None,
    **options: Any,
) -> Any:
    """Declare an outputless input-driven node with optional input activity and validity selection."""
    node_decorator = compute_node(
        active=active, valid=valid, all_valid=all_valid, deduplicate=deduplicate,
        overloads=overloads, requires=requires, **options,
    )

    def decorate(callback: Any) -> NodeDefinition:
        signature = inspect.signature(callback)
        annotations = get_type_hints(callback, include_extras=True)
        output = annotations.get("return", signature.return_annotation)
        if output is not inspect.Signature.empty and output is not None and output is not type(None):
            raise TypeError("hgraph.sink_node callbacks cannot declare an output")

        for parameter in signature.parameters.values():
            annotation = annotations.get(parameter.name, parameter.annotation)
            if annotation is Output or isinstance(annotation, _TSBOutputAnnotation):
                raise TypeError("hgraph.sink_node callbacks cannot declare an output parameter")

        return node_decorator(callback)

    return decorate if function is None else decorate(function)


def reference_service(function: Any) -> _ServiceDefinition:
    """Declare a source-like service with scalar lookup parameters."""
    return _define_service(function, "reference")


def service(function: Any) -> _ServiceDefinition:
    """Declare a request/reply service with time-series inputs."""
    return _define_service(function, "request_reply")


def subscription_service(function: Any) -> _ServiceDefinition:
    """Declare a service that requests values for final time-series keys."""
    return _define_service(function, "subscription")


def service_impl(function: Any = None, *, interfaces: Any) -> Any:
    """Associate one graph with the service declarations it implements."""
    if isinstance(interfaces, _ServiceDefinition):
        interfaces = (interfaces,)
    elif isinstance(interfaces, (tuple, list)):
        interfaces = tuple(interfaces)
    else:
        raise TypeError("service_impl interfaces must be a service declaration or a tuple or list of them")

    if not interfaces:
        raise ValueError("service_impl requires at least one service interface")
    if any(not isinstance(interface, _ServiceDefinition) for interface in interfaces):
        raise TypeError("service_impl interfaces must be Python service declarations")
    if any(
        _same_service_definition(interface._native_definition, other._native_definition)
        for index, interface in enumerate(interfaces)
        for other in interfaces[:index]
    ):
        raise ValueError("service_impl interfaces cannot contain duplicates")

    def decorate(implementation: Any) -> GraphDefinition:
        if isinstance(implementation, GraphDefinition):
            definition = implementation
        elif isinstance(implementation, NodeDefinition):
            definition = _callable_graph(implementation)
        elif callable(implementation):
            definition = graph(implementation)
        else:
            raise TypeError("service_impl expects a Python graph, node, or callable")

        return definition._with_service_interfaces(tuple(interfaces))

    return decorate if function is None else decorate(function)


def service_client_id() -> _WiringPoint:
    """Create a const time series that identifies one split service client."""
    return _service_client_id()


def feedback_service_implementation(
    service: _ServiceDefinition, implementation: GraphDefinition
) -> _FeedbackServiceImplementation:
    """Delay each service request by one cycle before running its implementation."""
    if not isinstance(service, _ServiceDefinition):
        raise TypeError("feedback_service_implementation expects a Python service declaration")
    if not isinstance(implementation, GraphDefinition):
        raise TypeError("feedback_service_implementation expects a decorated @graph implementation")

    native = _feedback_service_implementation(service._native_definition, implementation._native_definition)
    return _FeedbackServiceImplementation(service, implementation, native)


def node(
    function: Any = None, *, active: tuple[str, ...] | None = None,
    valid: tuple[str, ...] | None = None, all_valid: tuple[str, ...] | None = None,
    deduplicate: bool = True,
    overloads: OperatorDefinition | _Operator | None = None,
    requires: Any = None,
    **options: Any,
) -> Any:
    """Declare a scalar-or-time-series node with optional input activity and validity selection."""
    _validate_overload_operator(overloads)

    def decorate(callback: Any) -> NodeDefinition:
        definition = _define_node(
            callback, schedule_on_start=True, scalar_or_time_series_inputs=True,
            active=active, valid=valid, all_valid=all_valid, deduplicate=deduplicate,
            requires=requires, conversion_context=_node_conversion_context(callback, options),
        )
        if overloads is not None:
            _register_operator_overload(overloads, definition)
        return definition

    return decorate if function is None else decorate(function)


def source_node(function: Any = None, *, deduplicate: bool = True, **options: Any) -> Any:
    """Declare a source that evaluates at graph start and can schedule later evaluations."""
    def decorate(callback: Any) -> NodeDefinition:
        signature = inspect.signature(callback)
        annotations = get_type_hints(callback, include_extras=True)
        for parameter in signature.parameters.values():
            annotation = annotations.get(parameter.name, parameter.annotation)
            if _is_injectable_annotation(annotation):
                continue
            input_type = _native_type(annotation)
            if isinstance(input_type, _ScalarAnnotation):
                input_type = input_type.type
            if input_type.is_time_series:
                raise TypeError("Python source node parameters must be scalar wiring values")
        output = annotations.get("return", signature.return_annotation)
        output_type = _native_type(output) if output is not inspect.Signature.empty else None
        if output_type is None or not output_type.is_time_series:
            raise TypeError("Python source nodes must return a time-series value")

        return _define_node(
            callback, schedule_on_start=True, source=True, deduplicate=deduplicate,
            conversion_context=_node_conversion_context(callback, options),
        )

    return decorate if function is None else decorate(function)


def queue(
    function: Any = None, *, mode: QueueMode = QueueMode.standard, deduplicate: bool = True,
    **options: Any,
) -> Any:
    """Declare a push queue node whose start callback writes its output ticks."""
    if not isinstance(mode, QueueMode):
        raise TypeError("mode must be a hgraph.QueueMode")

    def decorate(callback: Any) -> NodeDefinition:
        if not callable(callback):
            raise TypeError("@queue requires a callable start callback")
        return _define_node(callback, source=True, queue_mode=mode, deduplicate=deduplicate,
                            conversion_context=_node_conversion_context(callback, options))

    return decorate if function is None else decorate(function)


def generator(function: Any = None, *, deduplicate: bool = True, **options: Any) -> Any:
    """Declare a pull source that yields ``(datetime | timedelta, delta)`` pairs."""
    def decorate(callback: Any) -> NodeDefinition:
        if not inspect.isgeneratorfunction(callback):
            raise TypeError("@generator requires a Python generator function")

        signature = inspect.signature(callback)
        annotations = get_type_hints(callback, include_extras=True)
        for parameter in signature.parameters.values():
            annotation = annotations.get(parameter.name, parameter.annotation)
            if _is_injectable_annotation(annotation):
                if annotation is Scheduler:
                    raise TypeError("Python generators cannot use Scheduler; yield timed output instead")
                if annotation is Output or isinstance(annotation, _TSBOutputAnnotation):
                    raise TypeError("Python generators cannot use output views; output views are callback-scoped")
                continue
            input_type = _native_type(annotation)
            if isinstance(input_type, _ScalarAnnotation):
                input_type = input_type.type
            if input_type.is_time_series:
                raise TypeError("Python generator parameters must be scalar wiring values")

        output = annotations.get("return", signature.return_annotation)
        if output is inspect.Signature.empty:
            raise TypeError("Python generators must declare a TS[...] return annotation")
        output_type = _native_type(output)
        if not output_type.is_time_series:
            raise TypeError("Python generators must return a TS[...] value")
        return _define_node(callback, generator=True, deduplicate=deduplicate,
                            conversion_context=_node_conversion_context(callback, options))

    return decorate if function is None else decorate(function)


def graph(
    function: Any = None, *, overloads: OperatorDefinition | _Operator | None = None, requires: Any = None
) -> Any:
    """Declare a graph template composed from Python nodes and graph functions."""
    _validate_overload_operator(overloads)
    if requires is not None and not callable(requires):
        raise TypeError("Python wiring requires must be callable")

    def decorate(callback: Any) -> GraphDefinition:
        signature = inspect.signature(callback)
        (
            parameters,
            fixed_parameters,
            graph_callback,
            _,
            _,
            context_parameters,
            native_annotations,
            schema_bindings,
        ) = _definition_signature(callback, promote_plain_graph_inputs=True)

        output = native_annotations.get("return")
        lift_scalar_output = False
        if output is inspect.Signature.empty or output is None or output is type(None):
            output = None
        else:
            if isinstance(output, _ScalarAnnotation):
                raise TypeError("Scalar[...] can only annotate a Python node or graph input")
            if not output.is_time_series:
                output = _time_series_type(output)
                lift_scalar_output = True

        defaults = _definition_defaults(signature, parameters)
        native = _make_graph(
            callback.__name__, parameters, output, graph_callback, lift_scalar_output, defaults, requires
        )
        definition = GraphDefinition(
            callback,
            native,
            fixed_parameters,
            graph_callback,
            context_parameters,
            tuple(getattr(callback, "__type_params__", ())),
            requires,
            native_type_parameters=tuple(
                _native_type_parameter(parameter, schema_bindings)
                for parameter in getattr(callback, "__type_params__", ())
            ),
        )
        if overloads is not None:
            _register_operator_overload(overloads, definition)
        return definition

    return decorate if function is None else decorate(function)


def dispatch(signature: Any,
             implementations: Iterable[GraphDefinition | NodeDefinition] = ()) -> DispatchDefinition:
    """Declare runtime dispatch with an input/output contract and optional implementations."""
    if isinstance(signature, (GraphDefinition, NodeDefinition)) or not callable(signature):
        raise TypeError("dispatch expects an annotated Python function as its signature")
    return DispatchDefinition(signature, implementations)


def _make_operator_definition(function: Any, type_params: tuple[TypeVar, ...]) -> OperatorDefinition:
    prototype = graph(function)
    declared_type_params = type_params or tuple(getattr(function, "__type_params__", ()))
    signature_inputs, signature_output = _parsed_signature(prototype._native_definition)
    signature_types = list(signature_inputs.values())
    if signature_output is not None:
        signature_types.append(signature_output)
    schema_bindings = _schema_type_variable_bindings(signature_types)
    native_type_parameters = tuple(
        _native_type_parameter(parameter, schema_bindings) for parameter in declared_type_params
    )
    native = _make_operator(prototype._native_definition, native_type_parameters)
    return OperatorDefinition(function, native)


def operator(function: Any = None, *, type_params: tuple[TypeVar, ...] = ()) -> Any:
    """Declare a wiring-time operator with optional explicit type parameters."""
    if not isinstance(type_params, tuple) or any(not isinstance(parameter, TypeVar) for parameter in type_params):
        raise TypeError("operator type_params must be a tuple of TypeVar values")
    if len(set(type_params)) != len(type_params):
        raise TypeError("operator type_params cannot contain duplicates")

    if function is None:
        return lambda definition: _make_operator_definition(definition, type_params)
    if not callable(function):
        raise TypeError("@operator requires an annotated function")
    if type_params:
        raise TypeError("use @operator(type_params=(...)) to declare explicit operator type parameters")
    return _make_operator_definition(function, type_params)


def run_graph(
    definition: GraphDefinition,
    *args: Any,
    capture_output: bool = True,
    catalogue: ServiceCatalogue | None = None,
    recorder: _EvaluationProfilerRecorder | None = None,
    engine: EvaluationEngine = EvaluationEngine.simulation,
    start_time: datetime | None = None,
    stop_token: StopToken | None = None,
    stop_time: datetime | None = None,
    run_time: timedelta | None = None,
    **kwargs: Any,
) -> GraphRunResult | None:
    """Wire and run a graph, capturing sparse output events by default."""
    if not isinstance(definition, GraphDefinition):
        raise TypeError("run_graph expects a decorated @graph definition")
    if not isinstance(capture_output, bool):
        raise TypeError("capture_output must be a bool")
    if recorder is not None and not isinstance(recorder, _EvaluationProfilerRecorder):
        raise TypeError("recorder must be created by EvaluationProfiler.recorder()")
    if catalogue is not None and not isinstance(catalogue, ServiceCatalogue):
        raise TypeError("catalogue must be a hgraph.ServiceCatalogue")
    _validate_runner_options(engine, start_time, stop_time, run_time)
    if stop_token is not None and not isinstance(stop_token, StopToken):
        raise TypeError("stop_token must be a hgraph.StopToken or None")

    fixed_parameters = tuple(
        parameter.name
        for parameter in inspect.signature(definition.function).parameters.values()
        if parameter.kind not in (parameter.VAR_POSITIONAL, parameter.VAR_KEYWORD)
    )
    fixed, positional, named = _bind_definition_arguments(definition.signature, fixed_parameters, args, kwargs)
    native_catalogue = None if catalogue is None else catalogue._native_catalogue
    result = _run_graph(
        definition._native_definition,
        fixed,
        positional,
        named,
        native_catalogue,
        recorder,
        engine,
        start_time,
        stop_token,
        stop_time,
        run_time,
        capture_output,
    )
    if result is None:
        return None
    result_start_time, events, size = result
    return GraphRunResult(result_start_time, events, size)


operators.map = map
operators.try_except = try_except
operators.filter_by = filter_by
operators.reduce = reduce
operators.feedback = feedback
operators.mesh = mesh
operators.switch_ = switch_
operators.dispatch = dispatch
operators.operator = operator


__all__ = [
    "EvaluationEngine",
    "EvaluationClock",
    "EvaluationProfiler",
    "EvaluationProfilerReport",
    "EvaluationProfilerInterval",
    "EvaluationProfilerGraphView",
    "EvaluationProfilerGraphRange",
    "EvaluationProfilerNodeView",
    "EvaluationProfilerNodeRange",
    "MIN_DT",
    "MIN_PERIOD",
    "Feedback",
    "Queue",
    "QueueMode",
    "DivideByZero",
    "RangeClosed",
    "StopSource",
    "StopToken",
    "Bundle",
    "IfResult",
    "KeyValue",
    "LOGGER",
    "logging",
    "Scheduler",
    "ScheduleHandle",
    "SIGNAL",
    "const_",
    "CONTEXT",
    "deduplicated",
    "dispatch",
    "DispatchDefinition",
    "final",
    "feedback_service_implementation",
    "feedback",
    "filter_by",
    "GraphDefinition",
    "GraphRunResult",
    "DEFAULT",
    "CLEAR",
    "INVALID",
    "NodeDefinition",
    "NodeError",
    "PERIOD",
    "MultiserviceRegistration",
    "ordinary",
    "operator",
    "OperatorDefinition",
    "Output",
    "STATE",
    "REF",
    "REMOVE",
    "Removed",
    "Scalar",
    "State",
    "ServiceCatalogue",
    "SetDelta",
    "SIZE",
    "Symbol",
    "TS",
    "TSB",
    "TSB_OUT",
    "TS_SCHEMA",
    "TSD",
    "TSL",
    "TSS",
    "TSW",
    "TimeSeries",
    "WindowSize",
    "compute_node",
    "generator",
    "graph",
    "map",
    "mesh",
    "node",
    "opt",
    "operators",
    "passive",
    "pass_through",
    "queue",
    "run_graph",
    "resolve_schemas",
    "schema",
    "reference_service",
    "reduce",
    "service",
    "service_impl",
    "subscription_service",
    "service_client_id",
    "sink_node",
    "source_node",
    "symbol",
    "switch_",
    "ticks",
    "try_except",
    "version",
]
