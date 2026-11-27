import assert from "node:assert/strict";
import test from "node:test";

import {createBrowserCodecRegistry, decodeQueueValue, encodeQueueValue, encodeSinkValue} from "../../js/codec.mjs";
import {registerBrowserCodecs} from "../js/frame-codecs.mjs";

const registry = createBrowserCodecRegistry();
registerBrowserCodecs(registry);

const columnType = cellType => ({
    id: 1, category: "bytes", codecId: "hg.frame.column", encodingVersion: 1,
    children: [cellType],
});
const frameType = {
    id: 2,
    category: "bytes",
    codecId: "hg.frame.frame",
    encodingVersion: 1,
    fields: [
        {name: "boolean", type: {category: "boolean"}, optional: false},
        {name: "integer", type: {category: "integer64"}, optional: false},
        {name: "real", type: {category: "float64"}, optional: false},
        {name: "text", type: {category: "string"}, optional: false},
        {name: "symbol", type: {category: "symbol"}, optional: false},
    ],
};
const columnSeriesType = cellType => ({
    id: 10 + ["boolean", "integer64", "float64", "string", "symbol"].indexOf(cellType.category),
    category: "bytes", timeSeries: true, codecId: "hg.frame.tsc", encodingVersion: 1,
    children: [cellType],
});
const frameSeriesType = {
    id: 4, category: "bytes", timeSeries: true, codecId: "hg.frame.tsf", encodingVersion: 1,
    keyFields: [0],
    fields: frameType.fields.map((field, index) => ({...field, optional: false, key: index === 0})),
};

function packed(size, write) {
    const bytes = new Uint8Array(size);
    write(new DataView(bytes.buffer), bytes);
    return bytes;
}

function reencodeSinkOutput(type, bytes, value, borrowed) {
    const transfer = [];
    const transferred = encodeSinkValue(type, value, transfer, registry);
    assert.equal(borrowed.buffer, bytes.buffer);
    assert.notEqual(transferred.buffer, bytes.buffer);
    assert.deepEqual(transfer, [transferred.buffer]);
    assert.deepEqual(transferred, bytes);
    return decodeQueueValue(type, transferred, registry);
}

test("Column snapshots preserve every frame cell type and null cells", () => {
    const cases = [
        [{category: "boolean"}, {values: Uint8Array.of(1, 0, 0), valid: Uint8Array.of(1, 0, 1)}],
        [{category: "integer64"}, {values: BigInt64Array.of(-(1n << 63n), 0n, (1n << 63n) - 1n),
            valid: Uint8Array.of(1, 0, 1)}],
        [{category: "float64"}, {values: Float64Array.of(-1.5, 0, Number.NaN), valid: Uint8Array.of(1, 0, 1)}],
        [{category: "string"}, {values: ["α", "ignored", ""], valid: Uint8Array.of(1, 0, 1)}],
        [{category: "symbol"}, {values: ["", "ignored", undefined], valid: Uint8Array.of(1, 0, 1)}],
    ];
    for (const [type, source] of cases) {
        const descriptor = columnType(type);
        const encoded = encodeQueueValue(descriptor, source, null, registry);
        const decoded = decodeQueueValue(descriptor, encoded, registry);
        const nullValue = type.category === "string" || type.category === "symbol" ? undefined
            : type.category === "integer64" ? 0n : 0;
        const expected = [...source.values].map((value, index) => source.valid[index] ? value : nullValue);
        assert.deepEqual([...decoded.values], expected, type.category);
        assert.deepEqual([...decoded.valid], [...source.valid], type.category);
    }
});

test("flat Frame preserves mixed cell types, field order and null cells", () => {
    const source = {rowCount: 2, columns: {
        boolean: {values: Uint8Array.of(1, 0), valid: Uint8Array.of(1, 0)},
        integer: {values: BigInt64Array.of(8n, 0n), valid: Uint8Array.of(1, 0)},
        real: {values: Float64Array.of(2.5, 0), valid: Uint8Array.of(1, 0)},
        text: {values: ["first", "ignored"], valid: Uint8Array.of(1, 0)},
        symbol: {values: ["", undefined], valid: Uint8Array.of(1, 1)},
    }};
    const encoded = encodeQueueValue(frameType, source, null, registry);
    const decoded = decodeQueueValue(frameType, encoded, registry);
    assert.equal(decoded.rowCount, source.rowCount);
    for (const field of frameType.fields) {
        const column = source.columns[field.name];
        const nullValue = field.type.category === "string" || field.type.category === "symbol" ? undefined
            : field.type.category === "integer64" ? 0n : 0;
        const expected = [...column.values].map((value, index) => column.valid[index] ? value : nullValue);
        assert.deepEqual([...decoded.columns[field.name].values], expected, field.name);
        assert.deepEqual([...decoded.columns[field.name].valid], [...source.columns[field.name].valid], field.name);
    }
});

test("TSC queue cells encode all scalar types, nulls, symbols, and large integers", () => {
    const cases = [
        [{category: "boolean"}, [true, null], [1, 0]],
        [{category: "integer64"}, [-(1n << 63n), null], [1, 0]],
        [{category: "float64"}, [2.5, null], [1, 0]],
        [{category: "string"}, ["λ", null], [1, 0]],
        [{category: "symbol"}, [undefined, "Σ", null], [1, 1, 0]],
    ];
    for (const [cellType, values, validity] of cases) {
        const type = columnSeriesType(cellType);
        const encoded = encodeQueueValue(type, values, null, registry);
        const view = new DataView(encoded.buffer, encoded.byteOffset, encoded.byteLength);
        assert.equal(view.getUint32(0, true), 0x31514348);
        assert.equal(view.getUint32(4, true), values.length);
        let offset = 8;
        for (let index = 0; index < values.length; ++index) {
            assert.equal(view.getUint8(offset++), validity[index]);
            if (!validity[index]) continue;
            if (cellType.category === "boolean") offset += 1;
            else if (cellType.category === "integer64" || cellType.category === "float64") offset += 8;
            else if (cellType.category === "string") offset += 4 + new TextEncoder().encode(values[index]).length;
            else if (values[index] === undefined) offset += 1;
            else offset += 5 + new TextEncoder().encode(values[index]).length;
        }
        assert.equal(offset, encoded.byteLength, cellType.category);
    }
    assert.throws(() => encodeQueueValue(columnSeriesType({category: "boolean"}), [2], null, registry),
                  /must be a boolean or null/);
});

test("TSF queue preserves null key cells and encodes ordered row operations", () => {
    const encoded = encodeQueueValue(frameSeriesType, [
        {operation: "upsert", row: {boolean: true, integer: null, real: 2.5, text: "row", symbol: undefined}},
        {operation: "remove", row: {boolean: null}},
    ], null, registry);
    const view = new DataView(encoded.buffer, encoded.byteOffset, encoded.byteLength);
    assert.equal(view.getUint32(0, true), 0x31514648);
    assert.equal(view.getUint32(4, true), 2);
    assert.equal(view.getUint8(8), 0);
    assert.equal(view.getUint32(9, true), 5);
    let offset = 13;
    const fieldOrder = [0, 1, 2, 3, 4];
    for (const fieldIndex of fieldOrder) {
        assert.equal(view.getUint32(offset, true), fieldIndex);
        offset += 5;
        const cell = frameSeriesType.fields[fieldIndex].type.category;
        if (cell === "boolean") offset += 1;
        if (cell === "float64") offset += 8;
        if (cell === "string") offset += 4 + new TextEncoder().encode("row").length;
        if (cell === "symbol") offset += 1;
    }
    assert.equal(view.getUint8(offset), 1);
    assert.equal(view.getUint32(offset + 1, true), 1);
    assert.equal(view.getUint32(offset + 5, true), 0);
    assert.equal(view.getUint8(offset + 9), 0);
    assert.equal(offset + 10, encoded.byteLength);
});

test("TSC sink decodes row operations, remappings, nulls, and aligned values", () => {
    const type = columnSeriesType({category: "integer64"});
    const bytes = packed(48, (view, bytes) => {
        view.setUint32(0, 0x31534348, true);
        view.setUint32(4, 2, true);
        view.setUint32(8, 1, true);
        view.setUint32(12, 3, true);
        view.setUint32(16, 4, true);
        view.setUint8(20, 0);
        view.setUint32(21, 10, true);
        view.setUint8(25, 1);
        view.setUint32(26, 11, true);
        bytes.set([1, 0], 30);
        view.setBigInt64(32, -4n, true);
        view.setBigInt64(40, 0n, true);
    });
    const decoded = decodeQueueValue(type, bytes, registry);
    assert.deepEqual([...decoded.rowIds], [10, 11]);
    assert.deepEqual([...decoded.operations], [0, 1]);
    assert.deepEqual([...decoded.remapFrom], [3]);
    assert.deepEqual([...decoded.remapTo], [4]);
    assert.deepEqual([...decoded.values], [-4n, 0n]);
    assert.deepEqual([...decoded.valid], [1, 0]);
    const transferred = reencodeSinkOutput(type, bytes, decoded, decoded.values);
    assert.deepEqual([...transferred.rowIds], [...decoded.rowIds]);
    assert.deepEqual([...transferred.operations], [...decoded.operations]);
    assert.deepEqual([...transferred.values], [...decoded.values]);
    assert.deepEqual([...transferred.valid], [...decoded.valid]);
});

test("TSF sink decodes mixed changed columns and row ID remapping", () => {
    const rows = 2;
    const mappings = [[12, 14]];
    const outputRows = [[0, 10], [1, 11]];
    const fieldCells = [
        {index: 0, valid: 1, value: 1},
        {index: 1, valid: 0, value: 0n},
        {index: 0, valid: 1, value: 3.5},
        {index: 1, valid: 1, value: "λ"},
        {index: 0, valid: 1, value: undefined},
    ];
    const parts = [];
    const pushU8 = value => parts.push(value);
    const pushU32 = value => { for (let n = 0; n < 4; ++n) pushU8((value >>> (n * 8)) & 255); };
    const pushU64 = value => { for (let n = 0n; n < 8n; ++n) pushU8(Number((BigInt.asUintN(64, value) >> (n * 8n)) & 255n)); };
    const align = () => { while (parts.length % 8 !== 0) pushU8(0); };
    const pushText = value => {
        const encoded = new TextEncoder().encode(value);
        pushU32(encoded.length);
        for (const byte of encoded) pushU8(byte);
    };
    pushU32(0x31534648);
    pushU32(rows);
    pushU32(mappings.length);
    pushU32(5);
    pushU32(5);
    for (const [from, to] of mappings) { pushU32(from); pushU32(to); }
    for (let index = 0; index < 5; ++index) pushU32(index);
    for (const [operation, rowId] of outputRows) { pushU8(operation); pushU32(rowId); }
    for (let fieldIndex = 0; fieldIndex < fieldCells.length; ++fieldIndex) {
        const cell = fieldCells[fieldIndex];
        pushU32(1);
        pushU32(cell.index);
        pushU8(cell.valid);
        align();
        if (fieldIndex === 0) pushU8(cell.value);
        if (fieldIndex === 1) pushU64(cell.value);
        if (fieldIndex === 2) {
            const value = new ArrayBuffer(8);
            new DataView(value).setFloat64(0, cell.value, true);
            for (const byte of new Uint8Array(value)) pushU8(byte);
        }
        if (fieldIndex === 3) pushText(cell.value);
        if (fieldIndex === 4) pushU8(0);
    }
    const bytes = Uint8Array.from(parts);
    const decoded = decodeQueueValue(frameSeriesType, bytes, registry);
    assert.deepEqual([...decoded.rowIds], [10, 11]);
    assert.deepEqual([...decoded.operations], [0, 1]);
    assert.deepEqual([...decoded.remapFrom], [12]);
    assert.deepEqual([...decoded.remapTo], [14]);
    assert.deepEqual([...decoded.changedColumns], [0, 1, 2, 3, 4]);
    assert.deepEqual([...decoded.columns.boolean.indices], [0]);
    assert.deepEqual([...decoded.columns.boolean.values], [1]);
    assert.deepEqual([...decoded.columns.integer.values], [0n]);
    assert.deepEqual([...decoded.columns.integer.valid], [0]);
    assert.deepEqual([...decoded.columns.real.values], [3.5]);
    assert.deepEqual([...decoded.columns.text.values], ["λ"]);
    assert.deepEqual([...decoded.columns.symbol.values], [undefined]);
    const transferred = reencodeSinkOutput(frameSeriesType, bytes, decoded, decoded.columns.real.values);
    assert.deepEqual([...transferred.rowIds], [...decoded.rowIds]);
    assert.deepEqual([...transferred.operations], [...decoded.operations]);
    assert.deepEqual([...transferred.changedColumns], [...decoded.changedColumns]);
    for (const field of frameSeriesType.fields) {
        assert.deepEqual([...transferred.columns[field.name].indices], [...decoded.columns[field.name].indices]);
        assert.deepEqual([...transferred.columns[field.name].values], [...decoded.columns[field.name].values]);
        assert.deepEqual([...transferred.columns[field.name].valid], [...decoded.columns[field.name].valid]);
    }
});
