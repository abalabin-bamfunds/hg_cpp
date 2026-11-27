const columnMagic = 0x31434648;
const frameMagic = 0x31464648;
const headerBytes = 8;
const frameHeaderBytes = 12;
const textEncoder = new TextEncoder();
const textDecoder = new TextDecoder("utf-8", {fatal: true});
const outputBuffers = new WeakMap();

function encodeOutput(value) {
    if (value instanceof Uint8Array) return value;
    const bytes = outputBuffers.get(value);
    if (bytes === undefined) throw new TypeError("frame output has no retained packed buffer");
    return bytes;
}

function align8(offset) {
    return checkedAdd(offset, (8 - offset % 8) % 8, "aligned frame offset");
}

function checkedAdd(left, right, description) {
    const result = left + right;
    if (!Number.isSafeInteger(result) || result < left) throw new RangeError(`${description} exceeds safe integer range`);
    return result;
}

function requireWellFormedString(value) {
    if (typeof value !== "string") throw new TypeError("frame string cells must be strings");
    for (let index = 0; index < value.length; ++index) {
        const unit = value.charCodeAt(index);
        if (unit >= 0xd800 && unit <= 0xdbff) {
            ++index;
            if (index === value.length) throw new TypeError("frame string contains an unpaired high surrogate");
            const next = value.charCodeAt(index);
            if (next < 0xdc00 || next > 0xdfff) {
                throw new TypeError("frame string contains an unpaired high surrogate");
            }
        } else if (unit >= 0xdc00 && unit <= 0xdfff) {
            throw new TypeError("frame string contains an unpaired low surrogate");
        }
    }
    return value;
}

function rejectUnknownKeys(value, known, description) {
    for (const key of Object.keys(value)) {
        if (!known.has(key)) throw new TypeError(`${description} contains unknown field ${key}`);
    }
}

function requireColumn(value, length, name, type) {
    if (value === null || typeof value !== "object") throw new TypeError(`${name} must be a column`);
    if (Array.isArray(value)) throw new TypeError(`${name} must be a column object`);
    rejectUnknownKeys(value, new Set(["values", "valid"]), `${name} column`);
    const {values, valid} = value;
    if (!(valid instanceof Uint8Array) || valid.length !== length) {
        throw new TypeError(`${name} must contain a matching Uint8Array validity`);
    }
    switch (type.category) {
    case "boolean":
        if (!(values instanceof Uint8Array) || values.length !== length) {
            throw new TypeError(`${name} values must be a matching Uint8Array`);
        }
        break;
    case "integer64":
        if (!(values instanceof BigInt64Array) || values.length !== length) {
            throw new TypeError(`${name} values must be a matching BigInt64Array`);
        }
        break;
    case "float64":
        if (!(values instanceof Float64Array) || values.length !== length) {
            throw new TypeError(`${name} values must be a matching Float64Array`);
        }
        break;
    case "string":
    case "symbol":
        if (!Array.isArray(values) || values.length !== length) {
            throw new TypeError(`${name} values must be a matching Array`);
        }
        break;
    default:
        throw new TypeError(`${name} has an unsupported frame cell type`);
    }
    const text = type.category === "string" || type.category === "symbol" ? new Array(length) : null;
    let payloadSize = 0;
    for (let index = 0; index < length; ++index) {
        if (valid[index] > 1) throw new RangeError(`${name} validity entries must be zero or one`);
        if (type.category === "boolean" && valid[index] && values[index] > 1) {
            throw new RangeError(`${name} boolean values must be zero or one`);
        }
        if (!valid[index]) {
            if (type.category === "boolean") payloadSize = checkedAdd(payloadSize, 1, "column payload");
            if (type.category === "integer64" || type.category === "float64") {
                payloadSize = checkedAdd(payloadSize, 8, "column payload");
            }
            continue;
        }
        if (type.category === "boolean") payloadSize = checkedAdd(payloadSize, 1, "column payload");
        if (type.category === "integer64" || type.category === "float64") {
            payloadSize = checkedAdd(payloadSize, 8, "column payload");
        }
        if (type.category === "string") {
            const encoded = textEncoder.encode(requireWellFormedString(values[index]));
            if (encoded.length > 0xffffffff) throw new RangeError(`${name} string exceeds the wire format`);
            text[index] = encoded;
            payloadSize = checkedAdd(payloadSize, 4 + encoded.length, "column payload");
        }
        if (type.category === "symbol") {
            const symbol = values[index];
            if (symbol !== undefined && typeof symbol !== "string") {
                throw new TypeError(`${name} symbols must be strings or undefined`);
            }
            if (symbol === undefined) {
                payloadSize = checkedAdd(payloadSize, 1, "column payload");
            } else {
                const encoded = textEncoder.encode(requireWellFormedString(symbol));
                if (encoded.length > 0xffffffff) throw new RangeError(`${name} symbol exceeds the wire format`);
                text[index] = encoded;
                payloadSize = checkedAdd(payloadSize, 5 + encoded.length, "column payload");
            }
        }
    }
    return {values, valid, text, type, payloadSize};
}

function writeText(view, bytes, offset, encoded) {
    view.setUint32(offset, encoded.length, true);
    bytes.set(encoded, offset + 4);
    return offset + 4 + encoded.length;
}

function writeColumnPayload(view, bytes, offset, column) {
    const {values, valid, text, type} = column;
    for (let index = 0; index < valid.length; ++index) {
        if (type.category === "boolean") {
            view.setUint8(offset++, valid[index] ? values[index] : 0);
            continue;
        }
        if (type.category === "integer64") {
            view.setBigInt64(offset, valid[index] ? values[index] : 0n, true);
            offset += 8;
            continue;
        }
        if (type.category === "float64") {
            view.setFloat64(offset, valid[index] ? values[index] : 0, true);
            offset += 8;
            continue;
        }
        if (!valid[index]) continue;
        if (type.category === "string") {
            offset = writeText(view, bytes, offset, text[index]);
            continue;
        }
        const symbol = values[index];
        view.setUint8(offset++, symbol === undefined ? 0 : 1);
        if (symbol !== undefined) offset = writeText(view, bytes, offset, text[index]);
    }
    return offset;
}

function encodeColumn(column, type) {
    const cellType = type.children?.[0];
    if (cellType === undefined) throw new TypeError("Column descriptor has no cell type");
    if (column === null || typeof column !== "object") throw new TypeError("Column requires {values, valid}");
    if (!Number.isSafeInteger(column?.values?.length) || column.values.length > 0xffffffff) {
        throw new RangeError("column row count exceeds the wire format");
    }
    const prepared = requireColumn(column, column.values.length, "column", cellType);
    const valuesOffset = align8(headerBytes + prepared.valid.length);
    const byteLength = checkedAdd(valuesOffset, prepared.payloadSize, "column buffer");
    const bytes = new Uint8Array(byteLength);
    const view = new DataView(bytes.buffer);
    view.setUint32(0, columnMagic, true);
    view.setUint32(4, prepared.valid.length, true);
    bytes.set(prepared.valid, headerBytes);
    const payloadOffset = align8(valuesOffset);
    writeColumnPayload(view, bytes, payloadOffset, prepared);
    return bytes;
}

function decodeText(view, bytes, offset) {
    if (offset + 4 > bytes.byteLength) throw new RangeError("frame text length is truncated");
    const length = view.getUint32(offset, true);
    offset += 4;
    if (length > bytes.byteLength - offset) throw new RangeError("frame text value is truncated");
    return [textDecoder.decode(bytes.subarray(offset, offset + length)), offset + length];
}

function decodeColumnPayload(view, bytes, offset, valid, type) {
    if (type.category === "boolean") {
        if (bytes.byteLength - offset < valid.length) throw new RangeError("boolean column is truncated");
        const values = bytes.subarray(offset, offset + valid.length);
        for (const value of values) if (value > 1) throw new RangeError("boolean column contains an invalid value");
        return [{values, valid}, offset + valid.length];
    }
    if (type.category === "integer64" || type.category === "float64") {
        const width = 8;
        const byteLength = valid.length * width;
        if (!Number.isSafeInteger(byteLength) || byteLength > bytes.byteLength - offset ||
            (bytes.byteOffset + offset) % width !== 0) {
            throw new RangeError("numeric column has an invalid size or alignment");
        }
        const values = type.category === "integer64"
            ? new BigInt64Array(bytes.buffer, bytes.byteOffset + offset, valid.length)
            : new Float64Array(bytes.buffer, bytes.byteOffset + offset, valid.length);
        return [{values, valid}, offset + byteLength];
    }
    if (type.category !== "string" && type.category !== "symbol") throw new TypeError("unsupported frame cell type");
    const values = new Array(valid.length);
    for (let index = 0; index < valid.length; ++index) {
        if (!valid[index]) continue;
        if (type.category === "symbol") {
            if (offset >= bytes.byteLength) throw new RangeError("symbol marker is truncated");
            const hasValue = view.getUint8(offset++);
            if (hasValue > 1) throw new RangeError("symbol marker is invalid");
            if (!hasValue) {
                values[index] = undefined;
                continue;
            }
        }
        [values[index], offset] = decodeText(view, bytes, offset);
    }
    return [{values, valid}, offset];
}

function decodeColumn(bytes, type) {
    if (!(bytes instanceof Uint8Array) || bytes.byteLength < headerBytes) {
        throw new TypeError("Column payload must be a packed Uint8Array");
    }
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const length = view.getUint32(4, true);
    const valuesOffset = align8(headerBytes + length);
    if (view.getUint32(0, true) !== columnMagic || valuesOffset > bytes.byteLength ||
        (bytes.byteOffset + valuesOffset) % 8 !== 0) {
        throw new RangeError("Column payload has an invalid header or alignment");
    }
    const valid = bytes.subarray(headerBytes, headerBytes + length);
    for (const bit of valid) if (bit > 1) throw new RangeError("Column validity is invalid");
    const [column, offset] = decodeColumnPayload(view, bytes, valuesOffset, valid, type.children?.[0]);
    if (offset !== bytes.byteLength) throw new RangeError("Column payload has trailing bytes");
    outputBuffers.set(column, bytes);
    return column;
}

function encodeFrame(frame, type) {
    if (frame === null || typeof frame !== "object" || !Number.isSafeInteger(frame.rowCount) ||
        frame.rowCount < 0 || frame.rowCount > 0xffffffff) {
        throw new TypeError("Frame requires {rowCount, columns}");
    }
    if (type.fields.some(field => field.optional)) throw new TypeError("browser frame codec does not support optional fields");
    rejectUnknownKeys(frame, new Set(["rowCount", "columns"]), "Frame");
    if (frame.columns === null || typeof frame.columns !== "object" || Array.isArray(frame.columns)) {
        throw new TypeError("Frame columns must be an object");
    }
    rejectUnknownKeys(frame.columns, new Set(type.fields.map(field => field.name)), "Frame columns");
    const columns = type.fields.map(field =>
        requireColumn(frame.columns?.[field.name], frame.rowCount, field.name, field.type));
    const cellCount = frame.rowCount * columns.length;
    if (!Number.isSafeInteger(cellCount)) throw new RangeError("Frame cell count exceeds safe integer range");
    let payloadSize = 0;
    for (const column of columns) payloadSize = checkedAdd(payloadSize, column.payloadSize + 7, "frame payload");
    const valuesOffset = align8(frameHeaderBytes + cellCount);
    const byteLength = checkedAdd(valuesOffset, payloadSize, "frame buffer");
    const bytes = new Uint8Array(byteLength);
    const view = new DataView(bytes.buffer);
    view.setUint32(0, frameMagic, true);
    view.setUint32(4, frame.rowCount, true);
    view.setUint32(8, columns.length, true);
    let validityOffset = frameHeaderBytes;
    for (const column of columns) {
        bytes.set(column.valid, validityOffset);
        validityOffset += frame.rowCount;
    }
    let offset = align8(valuesOffset);
    for (const column of columns) {
        offset = align8(offset);
        offset = writeColumnPayload(view, bytes, offset, column);
    }
    return bytes.subarray(0, offset);
}

function decodeFrame(bytes, type) {
    if (!(bytes instanceof Uint8Array) || bytes.byteLength < frameHeaderBytes) {
        throw new TypeError("Frame payload must be a packed Uint8Array");
    }
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const rowCount = view.getUint32(4, true);
    const columnCount = view.getUint32(8, true);
    const cellCount = rowCount * columnCount;
    if (!Number.isSafeInteger(cellCount)) throw new RangeError("Frame cell count exceeds safe integer range");
    const valuesOffset = align8(frameHeaderBytes + cellCount);
    if (view.getUint32(0, true) !== frameMagic || columnCount !== type.fields.length ||
        valuesOffset > bytes.byteLength || (bytes.byteOffset + valuesOffset) % 8 !== 0 ||
        type.fields.some(field => field.optional)) {
        throw new RangeError("Frame payload has an invalid header, schema, or alignment");
    }
    let validityOffset = frameHeaderBytes;
    const columns = Object.create(null);
    let offset = valuesOffset;
    for (const field of type.fields) {
        const valid = bytes.subarray(validityOffset, validityOffset + rowCount);
        for (const bit of valid) if (bit > 1) throw new RangeError("Frame validity is invalid");
        offset = align8(offset);
        [columns[field.name], offset] = decodeColumnPayload(view, bytes, offset, valid, field.type);
        validityOffset += rowCount;
    }
    if (offset !== bytes.byteLength) throw new RangeError("Frame payload has trailing bytes");
    const result = {rowCount, columns};
    outputBuffers.set(result, bytes);
    return result;
}

function prepareCell(type, value, name) {
    if (value === null) return {valid: false};
    switch (type.category) {
    case "boolean":
        if (typeof value !== "boolean") throw new TypeError(`${name} must be a boolean or null`);
        return {valid: true, value: value ? 1 : 0};
    case "integer64":
        if (typeof value !== "bigint" || value < -(1n << 63n) || value >= (1n << 63n)) {
            throw new RangeError(`${name} must be a signed 64-bit BigInt or null`);
        }
        return {valid: true, value};
    case "float64":
        if (typeof value !== "number") throw new TypeError(`${name} must be a Number or null`);
        return {valid: true, value};
    case "string":
        return {valid: true, text: textEncoder.encode(requireWellFormedString(value))};
    case "symbol":
        if (value === undefined) return {valid: true, value: undefined};
        return {valid: true, value, text: textEncoder.encode(requireWellFormedString(value))};
    default:
        throw new TypeError(`${name} has an unsupported frame cell type`);
    }
}

function preparedCellSize(type, cell) {
    if (!cell.valid) return 0;
    switch (type.category) {
    case "boolean": return 1;
    case "integer64":
    case "float64": return 8;
    case "string": return 4 + cell.text.length;
    case "symbol": return cell.value === undefined ? 1 : 5 + cell.text.length;
    default: throw new TypeError("unsupported frame cell type");
    }
}

function writeCell(view, bytes, offset, type, cell) {
    view.setUint8(offset++, cell.valid ? 1 : 0);
    if (!cell.valid) return offset;
    switch (type.category) {
    case "boolean":
        view.setUint8(offset++, cell.value);
        break;
    case "integer64":
        view.setBigInt64(offset, cell.value, true);
        offset += 8;
        break;
    case "float64":
        view.setFloat64(offset, cell.value, true);
        offset += 8;
        break;
    case "string":
        offset = writeText(view, bytes, offset, cell.text);
        break;
    case "symbol":
        view.setUint8(offset++, cell.value === undefined ? 0 : 1);
        if (cell.value !== undefined) offset = writeText(view, bytes, offset, cell.text);
        break;
    default:
        throw new TypeError("unsupported frame cell type");
    }
    return offset;
}

function encodeColumnSeries(value, type) {
    if (!Array.isArray(value) || value.length > 0xffffffff) {
        throw new TypeError("TSC queue values must be an array of cells");
    }
    const cellType = type.children?.[0];
    if (cellType === undefined) throw new TypeError("TSC descriptor has no cell type");
    const cells = value.map((cell, index) => prepareCell(cellType, cell, `TSC cell ${index}`));
    let size = 8;
    for (const cell of cells) size = checkedAdd(size, 1 + preparedCellSize(cellType, cell), "TSC queue buffer");
    const bytes = new Uint8Array(size);
    const view = new DataView(bytes.buffer);
    view.setUint32(0, 0x31514348, true);
    view.setUint32(4, cells.length, true);
    let offset = 8;
    for (const cell of cells) offset = writeCell(view, bytes, offset, cellType, cell);
    return bytes;
}

function encodeFrameSeries(value, type) {
    if (!Array.isArray(value) || value.length > 0xffffffff) {
        throw new TypeError("TSF queue values must be an array of row operations");
    }
    if (type.fields.some(field => field.optional)) throw new TypeError("browser frame codec does not support optional fields");
    const keyFields = new Set(type.keyFields ?? []);
    const fieldIndices = new Map(type.fields.map((field, index) => [field.name, index]));
    const changes = value.map((change, changeIndex) => {
        if (change === null || typeof change !== "object" || Array.isArray(change)) {
            throw new TypeError(`TSF operation ${changeIndex} must be an object`);
        }
        rejectUnknownKeys(change, new Set(["operation", "row"]), `TSF operation ${changeIndex}`);
        const removal = change.operation === "remove";
        if (!removal && change.operation !== "upsert") {
            throw new TypeError(`TSF operation ${changeIndex} must be upsert or remove`);
        }
        if (removal && keyFields.size === 0) throw new TypeError("TSF cannot remove rows without key fields");
        const row = change.row;
        if (row === null || typeof row !== "object" || Array.isArray(row)) {
            throw new TypeError(`TSF operation ${changeIndex} row must be an object`);
        }
        const suppliedNames = Object.keys(row);
        const cells = [];
        for (const name of suppliedNames) {
            const fieldIndex = fieldIndices.get(name);
            if (fieldIndex === undefined) throw new TypeError(`TSF row contains unknown field ${name}`);
            if (removal && !keyFields.has(fieldIndex)) {
                throw new TypeError("TSF removal may contain only key fields");
            }
            const field = type.fields[fieldIndex];
            const cell = prepareCell(field.type, row[name], `TSF field ${name}`);
            cells.push({fieldIndex, cell});
        }
        for (const fieldIndex of keyFields) {
            if (!suppliedNames.includes(type.fields[fieldIndex].name)) {
                throw new TypeError(`TSF row omits required key field ${type.fields[fieldIndex].name}`);
            }
        }
        return {removal, cells};
    });
    let size = 8;
    for (const change of changes) {
        size = checkedAdd(size, 5, "TSF queue buffer");
        for (const {fieldIndex, cell} of change.cells) {
            const cellBytes = 5 + preparedCellSize(type.fields[fieldIndex].type, cell);
            size = checkedAdd(size, cellBytes, "TSF queue buffer");
        }
    }
    const bytes = new Uint8Array(size);
    const view = new DataView(bytes.buffer);
    view.setUint32(0, 0x31514648, true);
    view.setUint32(4, changes.length, true);
    let offset = 8;
    for (const change of changes) {
        view.setUint8(offset++, change.removal ? 1 : 0);
        view.setUint32(offset, change.cells.length, true);
        offset += 4;
        for (const {fieldIndex, cell} of change.cells) {
            view.setUint32(offset, fieldIndex, true);
            offset += 4;
            offset = writeCell(view, bytes, offset, type.fields[fieldIndex].type, cell);
        }
    }
    return bytes;
}

function requirePacked(bytes, minimum, description) {
    if (!(bytes instanceof Uint8Array) || bytes.byteLength < minimum) {
        throw new TypeError(`${description} must be a packed Uint8Array`);
    }
}

function readRowMappings(view, offset, count, bytes) {
    const byteLength = count * 8;
    if (!Number.isSafeInteger(byteLength) || byteLength > bytes.byteLength - offset) {
        throw new RangeError("frame tick row remappings are truncated");
    }
    const from = new Uint32Array(count);
    const to = new Uint32Array(count);
    for (let index = 0; index < count; ++index, offset += 8) {
        from[index] = view.getUint32(offset, true);
        to[index] = view.getUint32(offset + 4, true);
    }
    return {from, to, offset};
}

function decodeColumnSeries(bytes, type) {
    requirePacked(bytes, 12, "TSC tick");
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    if (view.getUint32(0, true) !== 0x31534348) throw new RangeError("TSC tick has an invalid header");
    const rowCount = view.getUint32(4, true);
    const remappingCount = view.getUint32(8, true);
    let offset = 12;
    const remappings = readRowMappings(view, offset, remappingCount, bytes);
    offset = remappings.offset;
    const rowHeaderBytes = rowCount * 5;
    if (!Number.isSafeInteger(rowHeaderBytes) || rowHeaderBytes > bytes.byteLength - offset) {
        throw new RangeError("TSC tick rows are truncated");
    }
    const rowIds = new Uint32Array(rowCount);
    const operations = new Uint8Array(rowCount);
    for (let index = 0; index < rowCount; ++index) {
        const operation = view.getUint8(offset++);
        if (operation > 2) throw new RangeError("TSC tick operation is invalid");
        operations[index] = operation;
        rowIds[index] = view.getUint32(offset, true);
        offset += 4;
    }
    if (rowCount > bytes.byteLength - offset) throw new RangeError("TSC tick validity is truncated");
    const valid = bytes.subarray(offset, offset + rowCount);
    for (const bit of valid) if (bit > 1) throw new RangeError("TSC tick validity is invalid");
    offset = align8(offset + rowCount);
    const [column, end] = decodeColumnPayload(view, bytes, offset, valid, type.children?.[0]);
    if (end !== bytes.byteLength) throw new RangeError("TSC tick has trailing bytes");
    const result = {rowIds, operations, remapFrom: remappings.from, remapTo: remappings.to,
        values: column.values, valid: column.valid};
    outputBuffers.set(result, bytes);
    return result;
}

function decodeFrameSeries(bytes, type) {
    requirePacked(bytes, 20, "TSF tick");
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    if (view.getUint32(0, true) !== 0x31534648) throw new RangeError("TSF tick has an invalid header");
    const rowCount = view.getUint32(4, true);
    const remappingCount = view.getUint32(8, true);
    const changedColumnCount = view.getUint32(12, true);
    const columnCount = view.getUint32(16, true);
    if (columnCount !== type.fields.length) throw new RangeError("TSF tick schema differs from its descriptor");
    let offset = 20;
    const remappings = readRowMappings(view, offset, remappingCount, bytes);
    offset = remappings.offset;
    const changedBytes = changedColumnCount * 4;
    if (!Number.isSafeInteger(changedBytes) || changedBytes > bytes.byteLength - offset) {
        throw new RangeError("TSF changed columns are truncated");
    }
    const changedColumns = new Uint32Array(changedColumnCount);
    for (let index = 0; index < changedColumnCount; ++index, offset += 4) {
        changedColumns[index] = view.getUint32(offset, true);
        if (changedColumns[index] >= columnCount) throw new RangeError("TSF changed column index is invalid");
    }
    const rowHeaderBytes = rowCount * 5;
    if (!Number.isSafeInteger(rowHeaderBytes) || rowHeaderBytes > bytes.byteLength - offset) {
        throw new RangeError("TSF tick rows are truncated");
    }
    const rowIds = new Uint32Array(rowCount);
    const operations = new Uint8Array(rowCount);
    for (let index = 0; index < rowCount; ++index) {
        const operation = view.getUint8(offset++);
        if (operation > 2) throw new RangeError("TSF tick operation is invalid");
        operations[index] = operation;
        rowIds[index] = view.getUint32(offset, true);
        offset += 4;
    }
    const columns = Object.create(null);
    for (const field of type.fields) {
        if (offset + 4 > bytes.byteLength) throw new RangeError("TSF column count is truncated");
        const cellCount = view.getUint32(offset, true);
        offset += 4;
        const indexBytes = cellCount * 4;
        if (!Number.isSafeInteger(indexBytes) || indexBytes > bytes.byteLength - offset) {
            throw new RangeError("TSF cell indices are truncated");
        }
        const indices = new Uint32Array(cellCount);
        let previousRowIndex = -1;
        for (let index = 0; index < cellCount; ++index, offset += 4) {
            const rowIndex = view.getUint32(offset, true);
            if (rowIndex >= rowCount || rowIndex <= previousRowIndex) throw new RangeError("TSF cell index is invalid");
            previousRowIndex = rowIndex;
            indices[index] = rowIndex;
        }
        if (cellCount > bytes.byteLength - offset) throw new RangeError("TSF cell validity is truncated");
        const valid = bytes.subarray(offset, offset + cellCount);
        for (const bit of valid) if (bit > 1) throw new RangeError("TSF cell validity is invalid");
        offset = align8(offset + cellCount);
        const [column, end] = decodeColumnPayload(view, bytes, offset, valid, field.type);
        offset = end;
        columns[field.name] = {indices, values: column.values, valid: column.valid};
    }
    if (offset !== bytes.byteLength) throw new RangeError("TSF tick has trailing bytes");
    const result = {rowIds, operations, remapFrom: remappings.from, remapTo: remappings.to, changedColumns, columns};
    outputBuffers.set(result, bytes);
    return result;
}

export function registerBrowserCodecs(registry) {
    registry.register("hg.frame.column", 1, () => ({
        encode: (value, type) => encodeColumn(value, type),
        decode: (value, type) => decodeColumn(value, type),
        encodeOutput,
    }));
    registry.register("hg.frame.frame", 1, () => ({
        encode: (value, type) => encodeFrame(value, type),
        decode: (value, type) => decodeFrame(value, type),
        encodeOutput,
    }));
    registry.register("hg.frame.tsc", 1, type => ({
        encode: value => encodeColumnSeries(value, type),
        decode: value => decodeColumnSeries(value, type),
        encodeOutput,
    }));
    registry.register("hg.frame.tsf", 1, type => ({
        encode: value => encodeFrameSeries(value, type),
        decode: value => decodeFrameSeries(value, type),
        encodeOutput,
    }));
}
