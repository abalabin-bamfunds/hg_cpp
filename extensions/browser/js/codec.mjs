const signed64Minimum = -(1n << 63n);
const signed64Maximum = (1n << 63n) - 1n;
export const browserTypedValueField = "__hgBrowserTypedValue";
const browserValueHandleField = "__hgBrowserValueHandle";

const browserValueHandles = new WeakMap();

export function createBrowserValue(nativeValues, slot, onRelease) {
    const value = Object.freeze({
        release() {
            const handle = browserValueHandles.get(this);
            if (!handle.active) return false;
            handle.active = false;
            if (handle.uses !== 0) return true;
            return releaseBrowserValue(handle);
        },
    });
    browserValueHandles.set(value, {
        nativeValues, slot, onRelease, active: true, uses: 0,
    });
    return value;
}

export function releaseBrowserValueUses(uses) {
    for (const handle of uses) {
        handle.uses -= 1;
        if (!handle.active && handle.uses === 0) releaseBrowserValue(handle);
    }
    uses.length = 0;
}

export function typedValue(type, value) {
    if (type === null || typeof type !== "object" || !Number.isSafeInteger(type.id)) {
        throw new TypeError("typed values require a browser type descriptor");
    }
    return {[browserTypedValueField]: true, type, value};
}

export function formatBrowserError(error, module) {
    if (typeof WebAssembly.Exception === "function" && error instanceof WebAssembly.Exception &&
        typeof module?.getCppExceptionTag === "function" &&
        error.is(module.getCppExceptionTag())) {
        try {
            const message = module.getExceptionMessage(error);
            return Array.isArray(message) ? message.join(": ") : String(message);
        } finally {
            module.decrementExceptionRefcount(error);
        }
    }
    if (error instanceof Error) return error.message;
    if (error?.message !== undefined) {
        return Array.isArray(error.message) ? error.message.join(": ") : String(error.message);
    }
    return String(error);
}

export function requireWellFormedString(value) {
    if (typeof value !== "string") {
        throw new TypeError("string value must be a JavaScript string");
    }
    for (let index = 0; index < value.length; index += 1) {
        const unit = value.charCodeAt(index);
        if (unit >= 0xd800 && unit <= 0xdbff) {
            index += 1;
            if (index === value.length) {
                throw new TypeError("string contains an unpaired high surrogate");
            }
            const next = value.charCodeAt(index);
            if (next < 0xdc00 || next > 0xdfff) {
                throw new TypeError("string contains an unpaired high surrogate");
            }
            continue;
        }
        if (unit >= 0xdc00 && unit <= 0xdfff) {
            throw new TypeError("string contains an unpaired low surrogate");
        }
    }
    return value;
}

export function requireSigned64(value, name = "value") {
    if (typeof value !== "bigint" || value < signed64Minimum || value > signed64Maximum) {
        throw new RangeError(name + " must be a BigInt in the signed 64-bit range");
    }
    return value;
}

export function encodeQueueValue(type, value, transfer = [], codecs = new Map(), nativeValues = null,
                                 valueUses = []) {
    return encodeValue(type, value, transfer, codecs, nativeValues, valueUses);
}

export function encodeSinkValue(type, value, transfer = [], codecs = new Map()) {
    return encodeOutputValue(type, value, transfer, codecs);
}

export function decodeQueueValue(type, value, codecs = new Map()) {
    return decodeValue(type, value, codecs);
}

export function createBrowserCodecRegistry() {
    const registrations = new Map();
    const instances = new Map();
    return {
        register(codecId, encodingVersion, factory) {
            if (typeof codecId !== "string" || codecId.length === 0 ||
                !Number.isSafeInteger(encodingVersion) || encodingVersion <= 0 || typeof factory !== "function") {
                throw new TypeError("browser codec registration requires an ID, positive version, and factory");
            }
            const key = `${codecId}@${encodingVersion}`;
            if (registrations.has(key)) throw new TypeError(`duplicate browser codec ${key}`);
            registrations.set(key, factory);
        },
        get(type) {
            if (!type.codecId) return undefined;
            const key = `${type.codecId}@${type.encodingVersion}`;
            const factory = registrations.get(key);
            if (factory === undefined) throw new TypeError(`missing browser codec ${key}`);
            const instanceKey = type.id ?? type;
            if (!instances.has(instanceKey)) {
                const codec = factory(type);
                if (codec === null || typeof codec !== "object" || typeof codec.encode !== "function" ||
                    typeof codec.decode !== "function" ||
                    (codec.encodeOutput !== undefined && typeof codec.encodeOutput !== "function")) {
                    throw new TypeError(`browser codec factory ${key} must return encode and decode functions`);
                }
                instances.set(instanceKey, codec);
            }
            return instances.get(instanceKey);
        },
        has(type) {
            return !type.codecId || registrations.has(`${type.codecId}@${type.encodingVersion}`);
        },
    };
}

export async function loadBrowserCodecModules(modules, registry) {
    for (const specifier of modules) {
        const loaded = await import(specifier);
        if (typeof loaded.registerBrowserCodecs !== "function") {
            throw new TypeError(`browser codec module ${specifier} must export registerBrowserCodecs(registry)`);
        }
        await loaded.registerBrowserCodecs(registry);
    }
}

export function validateBrowserCodecs(type, registry, visited = new Set()) {
    const visitId = type.id ?? type;
    if (visited.has(visitId)) return;
    visited.add(visitId);
    if (type.codecId) registry.get(type);
    for (const child of type.children ?? []) validateBrowserCodecs(child, registry, visited);
    for (const field of type.fields ?? []) validateBrowserCodecs(field.type, registry, visited);
}

function codecFor(type, codecs) {
    if (!type.codecId) return undefined;
    const key = `${type.codecId}@${type.encodingVersion}`;
    const codec = codecs instanceof Map ? codecs.get(key) : codecs.get(type);
    if (codec === undefined) {
        throw new TypeError(`missing browser codec ${type.codecId}@${type.encodingVersion}`);
    }
    return codec;
}

function iterableValues(value, description) {
    if (value === null || value === undefined || typeof value === "string" ||
        typeof value[Symbol.iterator] !== "function") {
        throw new TypeError(`${description} must be iterable`);
    }
    return [...value];
}

function mapArray(value, mapItem) {
    if (!Array.isArray(value)) return [...value].map(mapItem);
    let result;
    for (let index = 0; index < value.length; ++index) {
        if (!(index in value)) continue;
        const item = value[index];
        const mapped = mapItem(item, index);
        if (Object.is(mapped, item)) continue;
        result ??= value.slice();
        result[index] = mapped;
    }
    return result ?? value;
}

function mapSet(value, mapItem) {
    if (!(value instanceof Set)) return new Set([...value].map(mapItem));
    let result;
    let index = 0;
    for (const item of value) {
        const mapped = mapItem(item);
        if (result === undefined && !Object.is(mapped, item)) {
            result = new Set();
            let prefixIndex = 0;
            for (const prefixItem of value) {
                if (prefixIndex++ === index) break;
                result.add(prefixItem);
            }
        }
        result?.add(mapped);
        ++index;
    }
    return result ?? value;
}

function mapMap(value, mapKey, mapValue) {
    if (!(value instanceof Map)) {
        return new Map([...value].map(([key, item]) => [mapKey(key), mapValue(item)]));
    }
    let result;
    let index = 0;
    for (const [key, item] of value) {
        const mappedKey = mapKey(key);
        const mappedValue = mapValue(item);
        if (result === undefined && (!Object.is(mappedKey, key) || !Object.is(mappedValue, item))) {
            result = new Map();
            let prefixIndex = 0;
            for (const [prefixKey, prefixValue] of value) {
                if (prefixIndex++ === index) break;
                result.set(prefixKey, prefixValue);
            }
        }
        result?.set(mappedKey, mappedValue);
        ++index;
    }
    return result ?? value;
}

function mapRecord(value, fields, mapField) {
    let result;
    for (const field of fields) {
        if (!Object.prototype.hasOwnProperty.call(value, field.name)) continue;
        const item = value[field.name];
        const mapped = mapField(field, item);
        if (Object.is(mapped, item)) continue;
        if (result === undefined) {
            result = Object.create(null);
            for (const copyField of fields) {
                if (Object.prototype.hasOwnProperty.call(value, copyField.name)) {
                    result[copyField.name] = value[copyField.name];
                }
            }
        }
        result[field.name] = mapped;
    }
    return result ?? value;
}

function encodeOutputValue(type, value, transfer, codecs) {
    if (value === null) {
        if (type.timeSeries || ["time_series", "time_series_list", "time_series_bundle", "time_series_set",
                                "time_series_dictionary"].includes(type.category)) return null;
        throw new TypeError("null is only valid as a time-series invalidation");
    }
    if (value?.[browserTypedValueField] === true) {
        const actualType = value.type;
        return {[browserTypedValueField]: true, type: actualType,
                value: encodeOutputValue(actualType, value.value, transfer, codecs)};
    }
    const codec = codecFor(type, codecs);
    if (codec !== undefined) {
        if (codec.encodeOutput !== undefined) {
            value = codec.encodeOutput(value, type);
        } else {
            value = codec.encode(value, type);
        }
    }
    switch (type.category) {
    case "boolean":
    case "byte":
    case "integer":
    case "integer64":
    case "float32":
    case "float64":
    case "time":
    case "duration":
    case "string":
    case "symbol":
        return value;
    case "bytes": {
        const copy = value.slice();
        transfer.push(copy.buffer);
        return copy;
    }
    case "list":
        return mapArray(value, item => encodeOutputValue(type.children[0], item, transfer, codecs));
    case "set":
        return mapSet(value, item => encodeOutputValue(type.children[0], item, transfer, codecs));
    case "dictionary":
        return mapMap(value, key => encodeOutputValue(type.children[0], key, transfer, codecs),
                      item => encodeOutputValue(type.children[1], item, transfer, codecs));
    case "tuple":
        return mapArray(value, (item, index) => encodeOutputValue(type.children[index], item, transfer, codecs));
    case "structure":
    case "record": {
        return mapRecord(value, type.fields,
                         (field, item) => encodeOutputValue(field.type, item, transfer, codecs));
    }
    case "time_series":
        return encodeOutputValue(type.children[0], value, transfer, codecs);
    case "time_series_list":
        return mapMap(value, index => index, item => encodeOutputValue(type.children[0], item, transfer, codecs));
    case "time_series_bundle": {
        return mapRecord(value, type.fields,
                         (field, item) => encodeOutputValue(field.type, item, transfer, codecs));
    }
    case "time_series_set": {
        const add = mapArray(value.add, key => encodeOutputValue(type.children[0], key, transfer, codecs));
        const remove = mapArray(value.remove, key => encodeOutputValue(type.children[0], key, transfer, codecs));
        return add === value.add && remove === value.remove ? value : {add, remove};
    }
    case "time_series_dictionary": {
        const mapEntries = map => mapMap(
            map, key => encodeOutputValue(type.children[0], key, transfer, codecs),
            item => encodeOutputValue(type.children[1], item, transfer, codecs));
        const add = mapEntries(value.add);
        const update = mapEntries(value.update);
        const remove = mapArray(value.remove, key => encodeOutputValue(type.children[0], key, transfer, codecs));
        return add === value.add && update === value.update && remove === value.remove
            ? value
            : {add, update, remove};
    }
    case "reference":
    case "opaque":
        throw new TypeError(`queue type ${type.category} requires a registered codec`);
    default:
        throw new TypeError(`queue type ${type.category} has no JavaScript output codec`);
    }
}

function encodeValue(type, value, transfer, codecs, nativeValues, valueUses) {
    if ((type.timeSeries || type.category === "time_series") && value === null) return null;
    if (type.category === "time_series") {
        return encodeValue(type.children[0], value, transfer, codecs, nativeValues, valueUses);
    }
    if (value?.[browserTypedValueField] === true) {
        const actualType = value.type;
        return {[browserTypedValueField]: true, typeId: actualType.id,
                value: encodeValue(actualType, value.value, transfer, codecs, nativeValues, valueUses)};
    }
    if (value === null) {
        if (type.timeSeries || ["time_series", "time_series_list", "time_series_bundle", "time_series_set",
                                "time_series_dictionary"].includes(type.category)) return null;
        throw new TypeError("null is only valid as a time-series invalidation");
    }
    const codec = codecFor(type, codecs);
    if (codec !== undefined) {
        value = codec.encode(value, type);
        type = {...type, codecId: ""};
    }
    switch (type.category) {
    case "boolean":
        if (typeof value !== "boolean") throw new TypeError("boolean queue values must be booleans");
        return value;
    case "byte":
        if (!Number.isInteger(value) || value < 0 || value > 255) {
            throw new RangeError("byte queue values must be integers from 0 through 255");
        }
        return value;
    case "integer":
        if (!Number.isInteger(value) || value < -2147483648 || value > 2147483647) {
            throw new RangeError("integer queue values must be signed 32-bit integers");
        }
        return value;
    case "integer64":
        return requireSigned64(value, "queue value");
    case "float32":
    case "float64":
        if (typeof value !== "number") throw new TypeError("floating-point queue values must be Numbers");
        return type.category === "float32" ? Math.fround(value) : value;
    case "time":
    case "duration":
        return requireSigned64(value, "queue value");
    case "string":
    case "symbol":
        if (type.category === "string") {
            const handle = encodeBrowserValue(value, nativeValues, valueUses);
            if (handle !== null) return handle;
        }
        return requireWellFormedString(value);
    case "bytes": {
        const handle = encodeBrowserValue(value, nativeValues, valueUses);
        if (handle !== null) return handle;
        if (!(value instanceof Uint8Array)) throw new TypeError("bytes queue values must be Uint8Array instances");
        if (transfer === null) return value;
        const copy = value.slice();
        transfer.push(copy.buffer);
        return copy;
    }
    case "list":
        if (!Array.isArray(value)) throw new TypeError("list queue values must be arrays");
        return mapArray(value, item => encodeValue(type.children[0], item, transfer, codecs, nativeValues, valueUses));
    case "set": {
        const items = value instanceof Set ? [...value] : value;
        if (!Array.isArray(items)) throw new TypeError("set queue values must be Sets or arrays");
        return mapArray(items, item => encodeValue(type.children[0], item, transfer, codecs, nativeValues, valueUses));
    }
    case "dictionary": {
        const entries = value instanceof Map ? [...value] : value;
        if (!Array.isArray(entries)) throw new TypeError("dictionary queue values must be Maps or entry arrays");
        return mapArray(entries, entry => {
            if (!Array.isArray(entry) || entry.length !== 2) {
                throw new TypeError("dictionary entries must be [key, value] pairs");
            }
            const key = encodeValue(type.children[0], entry[0], transfer, codecs, nativeValues, valueUses);
            const item = encodeValue(type.children[1], entry[1], transfer, codecs, nativeValues, valueUses);
            return Object.is(key, entry[0]) && Object.is(item, entry[1]) ? entry : [key, item];
        });
    }
    case "tuple":
        if (!Array.isArray(value) || value.length !== type.children.length) {
            throw new TypeError("tuple queue values must match the declared item count");
        }
        return mapArray(value, (item, index) =>
            encodeValue(type.children[index], item, transfer, codecs, nativeValues, valueUses));
    case "structure":
    case "record": {
        if (typeof value !== "object" || value === null || Array.isArray(value)) {
            throw new TypeError("structure queue values must be objects");
        }
        const allowed = new Set(type.fields.map(field => field.name));
        for (const key of Object.keys(value)) {
            if (!allowed.has(key)) throw new TypeError(`unknown structure field ${key}`);
        }
        for (const field of type.fields) {
            if (!Object.prototype.hasOwnProperty.call(value, field.name)) {
                if (!field.optional) throw new TypeError(`missing required structure field ${field.name}`);
            }
        }
        return mapRecord(value, type.fields, (field, item) =>
            encodeValue(field.type, item, transfer, codecs, nativeValues, valueUses));
    }
    case "time_series":
        throw new TypeError("time-series values must be encoded through their child type");
    case "time_series_list": {
        const updates = value instanceof Map ? [...value] : Array.isArray(value)
            ? value.flatMap((item, index) => Object.prototype.hasOwnProperty.call(value, index)
                ? [[index, item]] : [])
            : null;
        if (updates === null) throw new TypeError("TSL queue changes must be an index Map or dense Array");
        const seen = new Set();
        return updates.map(([index, item]) => {
            if (!Number.isInteger(index) || index < 0 || index >= type.extent || seen.has(index)) {
                throw new RangeError("TSL update index is invalid or duplicated");
            }
            seen.add(index);
            return {index, value: encodeValue(type.children[0], item, transfer, codecs, nativeValues, valueUses)};
        });
    }
    case "time_series_bundle": {
        if (typeof value !== "object" || value === null || Array.isArray(value)) {
            throw new TypeError("TSB queue changes must be objects keyed by field name");
        }
        const allowed = new Set(type.fields.map(field => field.name));
        for (const key of Object.keys(value)) {
            if (!allowed.has(key)) throw new TypeError(`unknown TSB field ${key}`);
        }
        return mapRecord(value, type.fields, (field, item) =>
            encodeValue(field.type, item, transfer, codecs, nativeValues, valueUses));
    }
    case "time_series_set":
    case "time_series_dictionary": {
        let operations;
        if (Array.isArray(value)) {
            operations = value;
        } else if (type.category === "time_series_set" && value !== null && typeof value === "object") {
            const added = value.add ?? [];
            const removed = value.remove ?? [];
            operations = iterableValues(added, "TSS add changes").map(key => ({op: "add", key}));
            operations.push(...iterableValues(removed, "TSS remove changes").map(key => ({op: "remove", key})));
        } else if (type.category === "time_series_dictionary" && value !== null && typeof value === "object") {
            const entries = (operation, collection) => {
                if (collection === undefined) return [];
                if (!(collection instanceof Map) && !Array.isArray(collection)) {
                    throw new TypeError(`TSD ${operation} changes must be Maps or entry arrays`);
                }
                return [...collection].map(([key, item]) => ({op: operation, key, value: item}));
            };
            const removed = value.remove ?? [];
            operations = entries("add", value.add);
            operations.push(...entries("tick", value.update));
            operations.push(...iterableValues(removed, "TSD remove changes").map(key => ({op: "remove", key})));
        } else {
            throw new TypeError("TSS and TSD changes must use their declared operation shape");
        }
        const seen = new Set();
        return operations.map(entry => {
            const operations = type.category === "time_series_set" ? ["add", "remove"] : ["add", "tick", "remove"];
            if (!entry || !operations.includes(entry.op)) throw new TypeError("collection update has an invalid operation");
            if (seen.has(entry.key)) throw new TypeError("collection update repeats a key");
            seen.add(entry.key);
            const result = {op: entry.op,
                            key: encodeValue(type.children[0], entry.key, transfer, codecs, nativeValues, valueUses)};
            if (type.category === "time_series_dictionary" && entry.op !== "remove") {
                result.value = encodeValue(type.children[1], entry.value, transfer, codecs, nativeValues, valueUses);
            }
            return result;
        });
    }
    case "reference":
    case "opaque":
        throw new TypeError(`queue type ${type.category} requires a registered codec`);
    default:
        throw new TypeError(`queue type ${type.category} has no JavaScript write codec`);
    }
}

function encodeBrowserValue(value, nativeValues, valueUses) {
    const handle = browserValueHandles.get(value);
    if (handle === undefined) return null;
    if (!handle.active) throw new Error("browser value has been released");
    if (nativeValues === null || handle.nativeValues !== nativeValues) {
        throw new TypeError("browser value belongs to a different graph");
    }
    handle.uses += 1;
    valueUses.push(handle);
    return {[browserValueHandleField]: true, slot: handle.slot};
}

function releaseBrowserValue(handle) {
    const released = handle.nativeValues.release(handle.slot);
    handle.onRelease();
    return released;
}

function decodeValue(type, value, codecs) {
    if (type.category === "time_series" && value !== null) {
        return decodeValue(type.children[0], value, codecs);
    }
    if (value?.[browserTypedValueField] === true) {
        const actualType = value.type;
        const decoded = decodeValue(actualType, value.value, codecs);
        return actualType.id === type.id ? decoded : typedValue(actualType, decoded);
    }
    if (value === null) {
        if (type.timeSeries || ["time_series", "time_series_list", "time_series_bundle", "time_series_set",
                                "time_series_dictionary"].includes(type.category)) return null;
        throw new TypeError("null is only valid as a time-series invalidation");
    }
    const codec = codecFor(type, codecs);
    if (codec !== undefined) return codec.decode(value, type);
    switch (type.category) {
    case "boolean":
    case "byte":
    case "integer":
    case "integer64":
    case "float32":
    case "float64":
    case "time":
    case "duration":
    case "string":
    case "bytes":
    case "symbol":
        return value;
    case "list":
        return mapArray(value, item => decodeValue(type.children[0], item, codecs));
    case "set":
        return mapSet(value, item => decodeValue(type.children[0], item, codecs));
    case "dictionary":
        return mapMap(value, key => decodeValue(type.children[0], key, codecs),
                      item => decodeValue(type.children[1], item, codecs));
    case "tuple":
        return mapArray(value, (item, index) => decodeValue(type.children[index], item, codecs));
    case "structure":
    case "record": {
        return mapRecord(value, type.fields, (field, item) => decodeValue(field.type, item, codecs));
    }
    case "time_series":
        return null;
    case "time_series_list":
        return mapMap(value, index => index, item => decodeValue(type.children[0], item, codecs));
    case "time_series_bundle": {
        return mapRecord(value, type.fields, (field, item) => decodeValue(field.type, item, codecs));
    }
    case "time_series_set": {
        const add = mapArray(value.add, key => decodeValue(type.children[0], key, codecs));
        const remove = mapArray(value.remove, key => decodeValue(type.children[0], key, codecs));
        return add === value.add && remove === value.remove ? value : {add, remove};
    }
    case "time_series_dictionary": {
        const mapEntries = map => mapMap(map, key => decodeValue(type.children[0], key, codecs),
                                         item => decodeValue(type.children[1], item, codecs));
        const add = mapEntries(value.add);
        const update = mapEntries(value.update);
        const remove = mapArray(value.remove, key => decodeValue(type.children[0], key, codecs));
        return add === value.add && update === value.update && remove === value.remove
            ? value
            : {add, update, remove};
    }
    case "reference":
    case "opaque":
        throw new TypeError(`queue type ${type.category} requires a registered codec`);
    default:
        throw new TypeError(`queue type ${type.category} has no JavaScript read codec`);
    }
}
