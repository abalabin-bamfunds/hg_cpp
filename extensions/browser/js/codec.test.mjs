import assert from "node:assert/strict";
import test from "node:test";

import {createBrowserCodecRegistry, decodeQueueValue, encodeQueueValue, encodeSinkValue, requireSigned64,
        requireWellFormedString, typedValue, createBrowserValue, releaseBrowserValueUses}
    from "./codec.mjs";

test("well-formed string validation rejects unpaired UTF-16 surrogates", () => {
    assert.equal(requireWellFormedString("hello \u{1f642}"), "hello \u{1f642}");
    assert.throws(() => requireWellFormedString("\ud800"), /unpaired high surrogate/);
    assert.throws(() => requireWellFormedString("\udc00"), /unpaired low surrogate/);
});

test("signed 64-bit values require exact BigInt bounds", () => {
    assert.equal(requireSigned64(-(1n << 63n)), -(1n << 63n));
    assert.equal(requireSigned64((1n << 63n) - 1n), (1n << 63n) - 1n);
    assert.throws(() => requireSigned64(1), /BigInt/);
    assert.throws(() => requireSigned64(1n << 63n), /signed 64-bit range/);
});

test("sealed values remain owned while queue encoding invokes reentrant getters", () => {
    let releases = 0;
    const nativeValues = {release(slot) { assert.equal(slot, 4); releases += 1; return true; }};
    const value = createBrowserValue(nativeValues, 4, () => {});
    const uses = [];
    const record = {
        category: "record",
        fields: [
            {name: "body", type: {category: "bytes"}},
            {name: "note", type: {category: "string"}},
        ],
    };
    const input = {body: value};
    let getterCalls = 0;
    Object.defineProperty(input, "note", {
        enumerable: true,
        get() {
            assert.equal(value.release(), getterCalls++ === 0);
            assert.equal(releases, 0, "release waits until native queue construction completes");
            return "released during encoding";
        },
    });

    const encoded = encodeQueueValue(record, input, null, new Map(), nativeValues, uses);
    assert.equal(encoded.body.slot, 4);
    assert.equal(releases, 0);
    assert.throws(() => encodeQueueValue({category: "bytes"}, encoded.body, null, new Map(), nativeValues),
                  /Uint8Array/, "copying the internal marker cannot create a sealed value");
    releaseBrowserValueUses(uses);
    assert.equal(releases, 1);
    assert.equal(value.release(), false);
});

test("recursive queue codec validates scalar values and preserves floating-point values", () => {
    const integer64 = {category: "integer64", children: []};
    const timeSeries = {category: "time_series", children: [integer64]};
    const float32 = {category: "float32", children: []};
    const float64 = {category: "float64", children: []};

    assert.equal(encodeQueueValue(timeSeries, 19n), 19n);
    assert.equal(encodeQueueValue(timeSeries, null), null);
    assert.throws(() => encodeQueueValue(integer64, null), /null is only valid/);
    assert.throws(() => encodeQueueValue({category: "list", children: [integer64]}, [1n, null]), /null is only valid/);
    assert.equal(Object.is(encodeQueueValue(float64, -0), -0), true);
    assert.equal(Number.isNaN(encodeQueueValue(float64, Number.NaN)), true);
    assert.equal(encodeQueueValue(float32, 1 / 3), Math.fround(1 / 3));
    assert.equal(encodeQueueValue(float64, Infinity), Infinity);
});

test("recursive queue codec normalizes fixed TSL, TSS, and TSD changes", () => {
    const integer64 = {category: "integer64", children: []};
    const leaf = {category: "time_series", children: [integer64]};
    const list = {category: "time_series_list", extent: 3, children: [leaf]};
    const set = {category: "time_series_set", children: [integer64]};
    const dictionary = {category: "time_series_dictionary", children: [integer64, leaf]};

    assert.deepEqual(encodeQueueValue(list, new Map([[2, 7n], [0, null]])), [
        {index: 2, value: 7n}, {index: 0, value: null},
    ]);
    assert.deepEqual(encodeQueueValue(list, [3n, 4n]), [
        {index: 0, value: 3n}, {index: 1, value: 4n},
    ]);
    assert.deepEqual(encodeQueueValue(set, {add: [2n], remove: [3n]}), [
        {op: "add", key: 2n}, {op: "remove", key: 3n},
    ]);
    assert.deepEqual(encodeQueueValue(dictionary, {
        add: new Map([[1n, 10n]]), update: new Map([[2n, null]]), remove: [3n],
    }), [
        {op: "add", key: 1n, value: 10n}, {op: "tick", key: 2n, value: null}, {op: "remove", key: 3n},
    ]);
});

test("recursive queue codec copies transferable byte values and validates records", () => {
    const bytes = {category: "bytes", children: []};
    const tuple = {category: "tuple", children: [bytes, {category: "integer", children: []}]};
    const transfers = [];
    const source = new Uint8Array([1, 2, 3]);
    const encoded = encodeQueueValue(tuple, [source.subarray(1), 4], transfers);
    assert.deepEqual([...encoded[0]], [2, 3]);
    assert.notEqual(encoded[0].buffer, source.buffer);
    assert.deepEqual(transfers, [encoded[0].buffer]);
    assert.deepEqual([...source], [1, 2, 3]);

    const record = {category: "record", fields: [
        {name: "required", optional: false, type: {category: "integer64", children: []}},
        {name: "maybe", optional: true, type: {category: "string", children: []}},
    ]};
    const recordInput = {required: 8n};
    const prepared = encodeQueueValue(record, recordInput);
    assert.equal(prepared, recordInput);
    assert.deepEqual(Object.keys(prepared), ["required"]);
    assert.throws(() => encodeQueueValue(record, {required: 8n, extra: true}), /unknown structure field/);
});

test("recursive queue codec decodes time-series collection output and custom values", () => {
    const integer64 = {category: "integer64", children: []};
    const leaf = {category: "time_series", children: [integer64]};
    const dictionary = {category: "time_series_dictionary", children: [integer64, leaf]};
    assert.deepEqual(decodeQueueValue(dictionary, {
        add: new Map([[1n, 2n]]), update: new Map([[3n, null]]), remove: [4n],
    }), {
        add: new Map([[1n, 2n]]), update: new Map([[3n, null]]), remove: [4n],
    });

    const registry = createBrowserCodecRegistry();
    const created = [];
    registry.register("sample", 2, type => {
        created.push(type.id);
        return {encode: value => ({raw: value.value}), decode: value => ({value: value.raw})};
    });
    const first = {id: 7, category: "structure", codecId: "sample", encodingVersion: 2,
        fields: [{name: "raw", optional: false, type: integer64}]};
    const second = {...first, id: 8};
    assert.deepEqual(encodeQueueValue(first, {value: 12n}, [], registry), {raw: 12n});
    assert.deepEqual(decodeQueueValue(second, {raw: 13n}, registry), {value: 13n});
    assert.deepEqual(created, [7, 8]);
    assert.throws(() => registry.register("sample", 2, () => ({})), /duplicate/);
    assert.throws(() => decodeQueueValue({...first, encodingVersion: 3}, 1, registry), /missing browser codec/);
});

test("scalar list output stays an array while scalar set output stays a Set", () => {
    const integer = {category: "integer", children: []};
    const list = {category: "list", children: [integer]};
    const set = {category: "set", children: [integer]};
    const decodedList = decodeQueueValue(list, [1, 2]);
    const decodedSet = decodeQueueValue(set, [1, 2]);
    assert.ok(Array.isArray(decodedList));
    assert.deepEqual(decodedList, [1, 2]);
    assert.ok(decodedSet instanceof Set);
    assert.deepEqual(decodedSet, new Set([1, 2]));
});

test("local bytes encoding validates without creating a JavaScript copy", () => {
    const value = new Uint8Array([2, 4, 8]);
    value.slice = () => { throw new Error("unexpected byte copy"); };
    assert.equal(encodeQueueValue({category: "bytes"}, value, null), value);
});

test("TSS and TSD removals accept general iterables", () => {
    const integer = {category: "integer", children: []};
    const set = {category: "time_series_set", children: [integer]};
    const dictionary = {category: "time_series_dictionary", children: [integer, {category: "time_series",
        children: [integer]}]};
    assert.deepEqual(encodeQueueValue(set, {remove: new Uint32Array([1, 2])}), [
        {op: "remove", key: 1}, {op: "remove", key: 2},
    ]);
    assert.deepEqual(encodeQueueValue(dictionary, {remove: new Uint32Array([3, 4])}), [
        {op: "remove", key: 3}, {op: "remove", key: 4},
    ]);
});

test("typed values preserve derived record descriptors across queue encoding", () => {
    const integer64 = {id: 1, category: "integer64", children: []};
    const base = {id: 2, category: "record", children: [], fields: [
        {name: "base", optional: false, type: integer64},
    ]};
    const derived = {id: 3, category: "record", children: [], fields: [
        {name: "base", optional: false, type: integer64},
        {name: "extra", optional: false, type: integer64},
    ]};
    const portType = {category: "time_series", children: [base]};
    const change = typedValue(derived, {base: 4n, extra: 5n});
    const encoded = encodeQueueValue(portType, change);
    assert.equal(encoded.__hgBrowserTypedValue, true);
    assert.equal(encoded.typeId, derived.id);
    assert.equal(encoded.value, change.value);
    assert.deepEqual(decodeQueueValue(portType, {
        __hgBrowserTypedValue: true,
        type: derived,
        value: Object.assign(Object.create(null), {base: 4n, extra: 5n}),
    }), typedValue(derived, Object.assign(Object.create(null), {base: 4n, extra: 5n})));
});

test("sink wire encoding preserves collection shapes and provider normalization", () => {
    const integer = {category: "integer", children: []};
    const leaf = {category: "time_series", children: [integer]};
    const list = {category: "time_series_list", extent: 2, children: [leaf]};
    const sink = new Map([[1, 2]]);
    const set = {category: "set", children: [integer]};
    const transfer = [];
    const normalized = encodeSinkValue(list, sink, transfer);
    assert.deepEqual(normalized, sink);
    assert.deepEqual(encodeSinkValue(set, new Set([2, 3])), new Set([2, 3]));

    const registry = createBrowserCodecRegistry();
    registry.register("provider", 1, () => ({encode: value => value.amount, decode: value => ({amount: value})}));
    const provider = {id: 9, category: "integer", codecId: "provider", encodingVersion: 1};
    const encoded = encodeSinkValue({category: "time_series", children: [provider]}, {amount: 42n}, [], registry);
    assert.equal(encoded, 42n);
    assert.deepEqual(decodeQueueValue({category: "time_series", children: [provider]}, encoded, registry),
                     {amount: 42n});
});

test("unchanged collections retain identity and changed collections copy without mutating inputs", () => {
    const integer64 = {category: "integer64", children: []};
    const list = {category: "list", children: [integer64]};
    const nestedList = {category: "list", children: [list]};
    const values = [[1n, 2n], [3n, 4n]];
    Object.freeze(values[0]);
    Object.freeze(values[1]);
    Object.freeze(values);
    assert.equal(encodeQueueValue(nestedList, values), values);
    assert.equal(decodeQueueValue(nestedList, values), values);

    const set = {category: "set", children: [integer64]};
    const unchangedSet = new Set([1n, 2n]);
    assert.equal(decodeQueueValue(set, unchangedSet), unchangedSet);
    assert.deepEqual(decodeQueueValue(set, [1n, 2n]), new Set([1n, 2n]));

    const dictionary = {category: "dictionary", children: [integer64, integer64]};
    const unchangedMap = new Map([[1n, 2n], [3n, 4n]]);
    assert.equal(decodeQueueValue(dictionary, unchangedMap), unchangedMap);
    assert.equal(encodeSinkValue(dictionary, unchangedMap), unchangedMap);

    const float = {category: "float64", children: []};
    const negativeZero = [-0];
    const zeroCodec = createBrowserCodecRegistry();
    zeroCodec.register("zero", 1, () => ({encode: () => 0, decode: () => 0}));
    const providerFloat = {...float, id: 23, codecId: "zero", encodingVersion: 1};
    const providerList = {category: "list", children: [providerFloat]};
    const encodedZero = encodeQueueValue(providerList, negativeZero, [], zeroCodec);
    assert.notEqual(encodedZero, negativeZero);
    assert.equal(Object.is(encodedZero[0], 0), true);
    assert.equal(Object.is(negativeZero[0], -0), true);
});

test("record and TSB identity keeps own __proto__ fields safe", () => {
    const integer64 = {category: "integer64", children: []};
    const provider = {category: "integer64", id: 31, codecId: "offset", encodingVersion: 1};
    const registry = createBrowserCodecRegistry();
    registry.register("offset", 1, () => ({encode: value => value + 1n, decode: value => value + 1n}));

    const record = {category: "record", fields: [
        {name: "__proto__", optional: false, type: integer64},
        {name: "nested", optional: false, type: {category: "list", children: [provider]}},
    ]};
    const source = Object.create(null);
    Object.defineProperty(source, "__proto__", {value: 9n, enumerable: true, writable: true});
    source.nested = [1n, 2n];
    const encoded = encodeQueueValue(record, source, null, registry);
    assert.notEqual(encoded, source);
    assert.equal(Object.getPrototypeOf(encoded), null);
    assert.equal(Object.hasOwn(encoded, "__proto__"), true);
    assert.equal(encoded.__proto__, 9n);
    assert.deepEqual(encoded.nested, [2n, 3n]);
    assert.deepEqual(source.nested, [1n, 2n]);

    const wire = Object.create(null);
    Object.defineProperty(wire, "__proto__", {value: 10n, enumerable: true, writable: true});
    wire.nested = [3n, 4n];
    const decoded = decodeQueueValue(record, wire, registry);
    assert.notEqual(decoded, wire);
    assert.equal(Object.getPrototypeOf(decoded), null);
    assert.equal(Object.hasOwn(decoded, "__proto__"), true);
    assert.equal(decoded.__proto__, 10n);
    assert.deepEqual(decoded.nested, [4n, 5n]);
    assert.deepEqual(wire.nested, [3n, 4n]);

    const bundle = {category: "time_series_bundle", fields: record.fields};
    const output = encodeSinkValue(bundle, wire, [], registry);
    assert.equal(Object.getPrototypeOf(output), null);
    assert.equal(Object.hasOwn(output, "__proto__"), true);
    assert.equal(output.__proto__, 10n);
});

test("collection decoders preserve legacy iterable normalization", () => {
    const integer = {category: "integer", children: []};
    const set = {category: "time_series_set", children: [integer]};
    const dictionary = {category: "time_series_dictionary", children: [integer, integer]};
    const setDecoded = decodeQueueValue(set, {add: new Set([1, 2]), remove: new Uint32Array([3, 4])});
    assert.deepEqual(setDecoded, {add: [1, 2], remove: [3, 4]});
    const dictionaryDecoded = decodeQueueValue(dictionary, {
        add: [[1, 2]], update: [[3, 4]], remove: new Uint32Array([5]),
    });
    assert.deepEqual(dictionaryDecoded, {
        add: new Map([[1, 2]]), update: new Map([[3, 4]]), remove: [5],
    });
});
