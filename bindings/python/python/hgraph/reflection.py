"""Reflection helpers for Python graph schemas."""

from dataclasses import InitVar, _FIELD_CLASSVAR, _FIELD_INITVAR, fields as dataclass_fields, is_dataclass
from inspect import Signature, getattr_static, signature
from types import MappingProxyType, UnionType
from typing import (
    Annotated,
    Any,
    Iterable,
    Mapping,
    NamedTuple,
    Optional,
    TypeAliasType,
    TypeVar,
    Union,
    get_args,
    get_origin,
    get_type_hints,
)
from weakref import WeakKeyDictionary

from ._hg import _Type, WiringPoint as _WiringPoint, _wiring_point_type


class _DataclassSchema:
    __slots__ = (
        "fields",
        "time_series_fields",
        "scalar_schema",
        "time_series_schema",
        "constructor_signature",
        "constructor_annotations",
    )

    def __init__(
        self,
        fields: dict[str, Any],
        time_series_fields: dict[str, _Type],
        scalar_schema: _Type,
        time_series_schema: _Type,
        constructor_signature: Signature,
        constructor_annotations: dict[str, Any],
    ) -> None:
        self.fields = fields
        self.time_series_fields = time_series_fields
        self.scalar_schema = scalar_schema
        self.time_series_schema = time_series_schema
        self.constructor_signature = constructor_signature
        self.constructor_annotations = constructor_annotations


class _DataclassFieldSource(NamedTuple):
    owner: type
    field: Any
    substitutions: dict[Any, Any]


class _DataclassConstructorSource(NamedTuple):
    owner: type
    function: Any
    substitutions: dict[Any, Any]


_dataclass_schemas: WeakKeyDictionary[type, _DataclassSchema] = WeakKeyDictionary()
_generic_dataclass_schemas: dict[Any, _DataclassSchema] = {}
_generic_dataclass_schema_templates: WeakKeyDictionary[type, _Type] = WeakKeyDictionary()
_time_series_bundle_schemas: dict[_Type, _DataclassSchema] = {}


def _clear_python_schema_caches() -> None:
    _dataclass_schemas.clear()
    _generic_dataclass_schemas.clear()
    _generic_dataclass_schema_templates.clear()
    _time_series_bundle_schemas.clear()


def _resolve_type_alias(annotation: Any) -> Any:
    """Resolve PEP 695 aliases, preserving substitutions in native descriptors."""
    seen_aliases = set()
    while True:
        origin = get_origin(annotation)
        if isinstance(annotation, TypeAliasType):
            alias = annotation
            arguments = ()
        elif isinstance(origin, TypeAliasType):
            alias = origin
            arguments = get_args(annotation)
        else:
            return annotation

        if alias in seen_aliases:
            raise TypeError(f"recursive type alias {alias.__name__!r} is not supported")
        seen_aliases.add(alias)

        parameters = alias.__type_params__
        if len(parameters) != len(arguments):
            if parameters:
                raise TypeError(f"generic type alias {alias.__name__!r} requires concrete type arguments")
            if arguments:
                raise TypeError(f"type alias {alias.__name__!r} does not accept type arguments")

        annotation = _substitute_typevars(alias.__value__, dict(zip(parameters, arguments)))


class ParsedSignature(NamedTuple):
    """Native-normalized inputs and output for a Python node or graph definition."""

    input_types: Mapping[str, _Type]
    output_type: _Type | None


def parsed_signature(definition: Any) -> ParsedSignature:
    """Return a definition's native signature, including generic specialization."""
    native_definition = getattr(definition, "_native_definition", None)
    if native_definition is None:
        raise TypeError("parsed_signature requires a Python node or graph definition")

    from . import _native_type, _parsed_signature

    type_parameters = tuple(_native_type(parameter) for parameter in getattr(definition, "_type_parameters", ()))
    type_arguments = tuple(getattr(definition, "_type_arguments", ()))
    inputs, output = _parsed_signature(native_definition, type_parameters, type_arguments)
    return ParsedSignature(MappingProxyType(dict(inputs)), output)


def _substitute_typevars(annotation: Any, substitutions: dict[Any, Any]) -> Any:
    if isinstance(annotation, _Type):
        from . import _resolve_types

        native_substitutions = _native_type_substitutions(substitutions, (annotation,))
        return _resolve_types([annotation], native_substitutions)[0] if native_substitutions else annotation

    if isinstance(annotation, type) and "_schema_origin" in annotation.__dict__:
        from . import _make_schema_specialization, _resolve_types

        scalar_schema = annotation.__dict__.get("_native_schema")
        time_series_schema = annotation.__dict__["_native_time_series_schema"]
        schema_types = [time_series_schema] if scalar_schema is None else [scalar_schema, time_series_schema]
        native_substitutions = _native_type_substitutions(substitutions, schema_types)
        if native_substitutions:
            schema_origin = annotation.__dict__["_schema_origin"]
            if scalar_schema is None:
                resolved = _resolve_types([time_series_schema], native_substitutions)
                time_series_schema = resolved[0]
            else:
                resolved = _resolve_types([scalar_schema, time_series_schema], native_substitutions)
                scalar_schema, time_series_schema = resolved
            return _make_schema_specialization(schema_origin, scalar_schema, time_series_schema)

    try:
        if annotation in substitutions:
            return substitutions[annotation]
    except TypeError:
        pass
    if isinstance(annotation, InitVar):
        return InitVar[_substitute_typevars(annotation.type, substitutions)]

    origin = get_origin(annotation)
    arguments = get_args(annotation)
    if not arguments:
        return annotation

    resolved = tuple(_substitute_typevars(argument, substitutions) for argument in arguments)
    if resolved == arguments:
        return annotation
    if origin is Annotated:
        return Annotated[resolved[0], *resolved[1:]]
    if origin is Union or origin is UnionType:
        return Union[resolved]
    try:
        return origin[resolved[0] if len(resolved) == 1 else resolved]
    except TypeError as error:
        raise TypeError(f"cannot substitute type variables in annotation {annotation!r}") from error


def _native_type_substitutions(
    substitutions: dict[Any, Any], native_types: Iterable[_Type]
) -> list[tuple[_Type, _Type]]:
    from . import (
        _native_type,
        _native_type_variables,
        _schema_projection,
        _schema_projection_role,
        _type_variables_in_type,
    )

    sources = set()
    for native_type in native_types:
        sources.update(_type_variables_in_type(native_type))

    native_substitutions = []
    for variable, value in substitutions.items():
        if not isinstance(variable, TypeVar):
            raise TypeError("generic annotations must use TypeVar parameters")
        for source in _native_type_variables(variable):
            if source not in sources:
                continue
            if source.is_schema:
                native_value = _schema_projection(value, _schema_projection_role(source))
            else:
                native_value = _native_type(value)
            if not isinstance(native_value, _Type):
                raise TypeError("generic type alias arguments must resolve to native types")
            native_substitutions.append((source, native_value))
    return native_substitutions


def _time_series_field_type(annotation: Any, native_type: _Type) -> _Type:
    annotation = _resolve_type_alias(annotation)
    if native_type.is_time_series:
        return native_type

    from . import _native_type, _time_series_type

    if native_type.accepts_absent_scalar:
        while get_origin(annotation) is Annotated:
            annotation = get_args(annotation)[0]
        arguments = get_args(annotation)
        annotation = next(argument for argument in arguments if argument is not type(None))
        native_type = _native_type(annotation)
    return _time_series_type(native_type)


def _dataclass_inheritance_substitutions(origin: type, substitutions: dict[Any, Any]) -> dict[type, dict[Any, Any]]:
    """Resolve each dataclass ancestor's type variables along every inheritance path."""
    contexts: dict[type, dict[Any, Any]] = {}
    generic_arguments: dict[type, tuple[Any, ...]] = {}

    def visit(current: type, current_substitutions: dict[Any, Any]) -> None:
        parameters = tuple(getattr(current, "__parameters__", ()))
        if parameters:
            arguments = tuple(current_substitutions.get(parameter, parameter) for parameter in parameters)
            previous_arguments = generic_arguments.get(current)
            if previous_arguments is not None and arguments != previous_arguments:
                raise TypeError(
                    f"dataclass {origin.__qualname__} inherits conflicting type arguments "
                    f"for {current.__qualname__}: {previous_arguments!r} and {arguments!r}"
                )
            generic_arguments[current] = arguments

        if current in contexts:
            return
        contexts[current] = current_substitutions

        for base in current.__bases__:
            if base is object or not is_dataclass(base):
                continue

            base_annotation = next(
                (
                    candidate
                    for candidate in current.__dict__.get("__orig_bases__", ())
                    if get_origin(candidate) is base
                ),
                base,
            )
            base_annotation = _substitute_typevars(base_annotation, current_substitutions)
            base_parameters = tuple(getattr(base, "__parameters__", ()))
            base_arguments = get_args(base_annotation)
            base_substitutions = dict(zip(base_parameters, base_arguments)) if base_arguments else {}
            visit(base, base_substitutions)

    visit(origin, substitutions)
    return contexts


def _dataclass_field_source(
    origin: type, field: Any, substitutions: dict[type, dict[Any, Any]]
) -> _DataclassFieldSource:
    for owner in origin.__mro__:
        if (
            field.name in owner.__dict__.get("__annotations__", {})
            and owner.__dict__.get("__dataclass_fields__", {}).get(field.name) is field
        ):
            return _DataclassFieldSource(owner, field, substitutions.get(owner, {}))
    raise TypeError(f"dataclass field {field.name!r} has no declaring dataclass")


def _dataclass_field_annotation(source: _DataclassFieldSource) -> Any:
    owner = source.owner
    annotation = owner.__dict__.get("__annotations__", {}).get(source.field.name, source.field.type)
    namespace = type(
        f"{owner.__name__}FieldAnnotation",
        (),
        {"__module__": owner.__module__, "__annotations__": {source.field.name: annotation}},
    )
    localns = dict(vars(owner))
    localns[owner.__name__] = owner
    for parameter in getattr(owner, "__type_params__", ()):
        localns[parameter.__name__] = parameter
    try:
        resolved = get_type_hints(namespace, include_extras=True, localns=localns)[source.field.name]
    except (NameError, TypeError) as error:
        raise TypeError(f"dataclass field annotations for {owner.__qualname__} must resolve") from error
    return _substitute_typevars(resolved, source.substitutions)


def _dataclass_constructor_source(
    origin: type, substitutions: dict[type, dict[Any, Any]]
) -> _DataclassConstructorSource:
    constructor = origin.__init__
    owner = next((base for base in origin.__mro__ if base.__dict__.get("__init__") is constructor), origin)
    return _DataclassConstructorSource(owner, constructor, substitutions.get(owner, {}))


def _dataclass_constructor_annotations(source: _DataclassConstructorSource) -> dict[str, Any]:
    owner = source.owner
    localns = dict(vars(owner))
    localns[owner.__name__] = owner
    for parameter in getattr(owner, "__type_params__", ()):
        localns[parameter.__name__] = parameter
    try:
        annotations = get_type_hints(source.function, include_extras=True, localns=localns)
    except (NameError, TypeError):
        return {}
    return {name: _substitute_typevars(annotation, source.substitutions) for name, annotation in annotations.items()}


def _dataclass_schema(cls: Any) -> _DataclassSchema:
    origin = get_origin(cls)
    if origin is None:
        origin = cls
        cached = _dataclass_schemas.get(origin)
        substitutions = {}
        template_arguments = ()
    else:
        cached = _generic_dataclass_schemas.get(cls)
        parameters = tuple(getattr(origin, "__parameters__", ()))
        arguments = get_args(cls)
        if not is_dataclass(origin) or len(parameters) != len(arguments):
            raise TypeError("dataclass schema discovery requires a fully parameterized dataclass type")
        substitutions = dict(zip(parameters, arguments))
        template_arguments = tuple(arguments)
    if cached is not None:
        return cached
    if not isinstance(origin, type) or not is_dataclass(origin):
        raise TypeError("dataclass schema discovery requires a dataclass type")
    parameters = tuple(getattr(origin, "__parameters__", ()))
    if parameters and not substitutions:
        raise TypeError(f"generic dataclass {origin.__qualname__} requires concrete type arguments")

    from . import (
        _make_schema,
        _native_type,
        _python_dataclass_schema,
        _register_python_dataclass_schema,
        _type_accepts,
    )

    if template_arguments:
        _native_type(cls)

    inheritance_substitutions = _dataclass_inheritance_substitutions(origin, substitutions)
    declared_annotations = origin.__dict__.get("__annotations__", {})
    declared_dataclass_fields = origin.__dict__.get("__dataclass_fields__", {})
    declared_field_names = tuple(
        name
        for name in declared_annotations
        if (field := origin.__dataclass_fields__.get(name)) is not None
        and declared_dataclass_fields.get(name) is field
        and field._field_type is not _FIELD_CLASSVAR
    )
    dataclass_bases = [base for base in origin.__bases__ if base is not object and is_dataclass(base)]

    if len(dataclass_bases) == 1:
        dataclass_base = dataclass_bases[0]
        base_annotation = next(
            (base for base in origin.__dict__.get("__orig_bases__", ()) if get_origin(base) is dataclass_base),
            dataclass_base,
        )
        base_annotation = _substitute_typevars(base_annotation, substitutions)
        base_schema = _dataclass_schema(base_annotation)
        base_scalar = _python_dataclass_schema(_native_type(base_annotation))
        if base_scalar is None:
            raise TypeError("a dataclass base must have a native schema")
        base_time_series = base_schema.time_series_schema
        field_types = dict(base_schema.fields)
        time_series_fields = dict(base_schema.time_series_fields)
    else:
        base_schema = None
        base_scalar = None
        base_time_series = None
        field_types = {}
        time_series_fields = {}

    native_fields = []
    fields_to_project = (
        declared_field_names if base_schema is not None else origin.__dataclass_fields__
    )
    for name in fields_to_project:
        field = origin.__dataclass_fields__[name]
        if field._field_type is _FIELD_CLASSVAR:
            continue
        source = _dataclass_field_source(origin, field, inheritance_substitutions)
        annotation = _dataclass_field_annotation(source)
        if field._field_type is _FIELD_INITVAR:
            if not hasattr(type(getattr_static(origin, name, None)), "__get__"):
                continue
            if not isinstance(annotation, InitVar):
                raise TypeError(f"dataclass InitVar field {name!r} has an unsupported annotation")
            annotation = annotation.type

        native_type = _native_type(annotation)
        if not isinstance(native_type, _Type):
            raise TypeError(f"dataclass field {name!r} must have a scalar or time-series annotation")
        field_types[name] = annotation
        time_series_fields[name] = _time_series_field_type(annotation, native_type)
        native_fields.append((name, native_type))

    if base_schema is not None:
        for name in declared_field_names:
            if name not in base_schema.fields or name not in field_types:
                continue

            base_type = _native_type(base_schema.fields[name])
            field_type = _native_type(field_types[name])
            widens_optional_field = not base_type.accepts_absent_scalar and field_type.accepts_absent_scalar
            if _type_accepts(base_type, field_type) and not widens_optional_field:
                continue

            base_scalar = None
            base_time_series = None
            native_fields = [(name, _native_type(annotation)) for name, annotation in field_types.items()]
            break

    qualified_name = f"{origin.__module__}.{origin.__qualname__}"
    if template_arguments:
        qualified_name += f"[{', '.join(map(repr, template_arguments))}]"
    schema_template = _generic_dataclass_schema_templates.get(origin) if template_arguments else None
    scalar_schema, time_series_schema = _make_schema(
        qualified_name,
        qualified_name,
        base_scalar,
        base_time_series,
        native_fields,
        [_native_type(argument) for argument in template_arguments],
        schema_template,
    )
    _register_python_dataclass_schema(_native_type(cls), scalar_schema)
    if template_arguments and schema_template is None:
        _generic_dataclass_schema_templates[origin] = time_series_schema
    constructor_source = _dataclass_constructor_source(origin, inheritance_substitutions)
    constructor_annotations = _dataclass_constructor_annotations(constructor_source)
    raw_constructor_signature = signature(constructor_source.function)
    for name, annotation in constructor_annotations.items():
        parameter = raw_constructor_signature.parameters.get(name)
        field = getattr(constructor_source.owner, "__dataclass_fields__", {}).get(name)
        if (
            parameter is not None
            and field is not None
            and field._field_type is not _FIELD_CLASSVAR
            and parameter.annotation == field.type
        ):
            source = _dataclass_field_source(constructor_source.owner, field, inheritance_substitutions)
            constructor_annotations[name] = _dataclass_field_annotation(source)
    result = _DataclassSchema(
        field_types,
        time_series_fields,
        scalar_schema,
        time_series_schema,
        signature(origin),
        constructor_annotations,
    )
    if template_arguments:
        _generic_dataclass_schemas[cls] = result
    else:
        _dataclass_schemas[origin] = result
    return result


def _register_time_series_bundle_type(time_series_type: _Type, schema: _DataclassSchema) -> None:
    _time_series_bundle_schemas[time_series_type] = schema


def _constructor_arguments(
    cls: type, positional_count: int, keyword_names: list[str]
) -> tuple[str | None, list[Any | None]]:
    """Bind once and return constructor parameter annotations in supplied argument order."""
    schema = _dataclass_schema(cls)
    signature = schema.constructor_signature
    supplied = [object() for _ in range(positional_count + len(keyword_names))]
    try:
        bound = signature.bind(*supplied[:positional_count], **dict(zip(keyword_names, supplied[positional_count:])))
    except TypeError as error:
        return str(error), []

    annotations: dict[int, Any | None] = {}
    for name, value in bound.arguments.items():
        parameter = signature.parameters[name]
        annotation = schema.constructor_annotations.get(name, parameter.annotation)
        if isinstance(annotation, InitVar):
            annotation = annotation.type
        if annotation is Signature.empty or annotation is Any:
            annotation = None
        if isinstance(annotation, str):
            return f"constructor annotation for {name!r} must resolve", []

        if parameter.kind is parameter.VAR_POSITIONAL:
            annotations.update((id(item), annotation) for item in value)
        elif parameter.kind is parameter.VAR_KEYWORD:
            annotations.update((id(item), annotation) for item in value.values())
        else:
            annotations[id(value)] = annotation

    return None, [annotations.get(id(value)) for value in supplied]


def _make_dataclass_constructor(cls: type, positional_count: int, keyword_names: list[str]):
    """Create the fixed callback used by a wired dataclass constructor node."""

    def construct(*values: Any) -> Any:
        return cls(*values[:positional_count], **dict(zip(keyword_names, values[positional_count:])))

    return construct


def _copy_with_binding_error(cls: type, field_names: list[str]) -> str | None:
    """Validate fields accepted by dataclasses.replace for a wired copy_with call."""
    schema = _dataclass_schema(cls)
    stored_fields = {field.name: field for field in dataclass_fields(get_origin(cls) or cls)}
    for name in field_names:
        field = stored_fields.get(name)
        if field is None:
            return f"copy_with requires a stored dataclass field {name!r}"
        if not field.init:
            return f"copy_with cannot replace dataclass field {name!r} with init=False"

    constructor_fields = {name: None for name, field in stored_fields.items() if field.init}
    try:
        schema.constructor_signature.bind(**constructor_fields)
    except TypeError as error:
        return f"copy_with cannot bind the dataclass constructor: {error}"

    return None


def _conversion_binding_error(cls: type, field_names: list[str]) -> str | None:
    """Validate conversion from a complete dataclass TSB using its constructor signature."""
    origin = get_origin(cls) or cls
    try:
        schema = _dataclass_schema(cls)
        schema.constructor_signature.bind(**dict.fromkeys(field_names))
    except TypeError as error:
        return str(error)

    if tuple(field_names) != tuple(schema.time_series_fields):
        return "the source TSB fields do not match the dataclass fields"

    for name, field in origin.__dataclass_fields__.items():
        if name not in schema.fields:
            continue
        if field._field_type is _FIELD_INITVAR:
            return f"convert does not support descriptor-backed InitVar field {name!r}"
        if not field.init:
            return f"convert does not support dataclass field {name!r} with init=False"

    return None


def fields(value: Any) -> dict[str, Any]:
    """Return scalar fields or time-series fields for a declared schema."""
    if isinstance(value, type):
        if "_hg_schema_declaration" in value.__dict__:
            import hgraph

            hgraph.resolve_schemas(value)
        native_schema = value.__dict__.get("_native_schema")
        if isinstance(native_schema, _Type):
            return {name: _schema_field_type(field) for name, field in native_schema.fields.items()}

    if is_dataclass(get_origin(value) or value):
        return dict(_dataclass_schema(value).fields)

    if isinstance(value, (_Type, _WiringPoint)):
        descriptor = _type_descriptor(value)
        if descriptor.is_tsb:
            schema = _time_series_bundle_schemas.get(descriptor)
            if schema is not None:
                return dict(schema.time_series_fields)
            return dict(descriptor.fields)

        if isinstance(value, _Type) and not descriptor.is_time_series:
            return {name: _schema_field_type(field) for name, field in descriptor.fields.items()}

        if descriptor.is_ts:
            scalar = descriptor.scalar_type
            native_schema = getattr(scalar, "_native_schema", None)
            if isinstance(native_schema, _Type):
                import hgraph

                return {
                    name: field if field.is_time_series else hgraph.TS[field.python_type]
                    for name, field in native_schema.fields.items()
                }

            if is_dataclass(get_origin(scalar) or scalar):
                return dict(_dataclass_schema(scalar).time_series_fields)

    raise TypeError("fields requires a dataclass, scalar schema, or TSB type")


def _schema_field_type(field: _Type) -> Any:
    if field.is_time_series:
        return field
    python_type = field.python_type
    return Optional[python_type] if field.accepts_absent_scalar else python_type


def _type_descriptor(value: Any) -> _Type:
    if isinstance(value, _WiringPoint):
        return _wiring_point_type(value)
    if isinstance(value, _Type):
        return value
    raise TypeError(f"{value!r} is not a native type or live wiring point")


def resolved_type(value: Any) -> _Type:
    """Return the comparable native type for a resolved type or live wiring point."""
    descriptor = _type_descriptor(value)
    if not descriptor.is_resolved:
        raise TypeError(f"{value!r} does not have a resolved type")
    return descriptor


def scalar_type(value: Any) -> Any:
    """Return the Python scalar payload type of a ``TS`` or ``TSS`` type."""
    scalar = _type_descriptor(value).scalar_type_descriptor
    if scalar.is_type_variable:
        from . import _python_type_variable

        annotation = _python_type_variable(scalar)
        if annotation is not None:
            return annotation
    return scalar.python_type


def key_type(value: Any) -> Any:
    """Return the Python key scalar type of a ``TSD`` type."""
    key = _type_descriptor(value).key_type_descriptor
    if key.is_type_variable:
        from . import _python_type_variable

        annotation = _python_type_variable(key)
        if annotation is not None:
            return annotation
    return key.python_type


def value_type(value: Any) -> _Type:
    """Return the value time-series type of a ``TSD`` type, preserving references."""
    return _type_descriptor(value).value_type


def schema_type(value: Any) -> _Type:
    """Return the schema type behind a ``TSB`` type."""
    return _type_descriptor(value).schema_type


def element_type(value: Any) -> _Type:
    """Return the element time-series type of a ``TSL`` type."""
    return _type_descriptor(value).element_type


def size(value: Any) -> int:
    """Return the fixed element count of a ``TSL`` type."""
    return _type_descriptor(value).size


def dereference(value: Any) -> _Type:
    """Remove one ``REF`` wrapper, leaving non-reference types unchanged."""
    descriptor = _type_descriptor(value)
    return descriptor.target_type if descriptor.is_ref else descriptor


def is_reference(value: Any) -> bool:
    return _type_descriptor(value).is_ref


def is_ts(value: Any) -> bool:
    return _type_descriptor(value).is_ts


def is_tsd(value: Any) -> bool:
    return _type_descriptor(value).is_tsd


def is_tsl(value: Any) -> bool:
    return _type_descriptor(value).is_tsl


def is_tss(value: Any) -> bool:
    return _type_descriptor(value).is_tss


def is_bundle(value: Any) -> bool:
    return _type_descriptor(value).is_tsb


def operator_overloads(operator: Any) -> tuple[Any, ...]:
    """Return the registered Python implementations of an operator."""
    implementations = getattr(operator, "_implementations", None)
    if implementations is None:
        raise TypeError(f"{operator!r} is not a Python operator definition")
    return tuple(implementations)
