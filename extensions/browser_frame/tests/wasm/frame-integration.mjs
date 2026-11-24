import {Graph, createLocalGraph} from "./api.mjs";
import createModule from "./hg_browser_frame_wasm_integration.mjs";

const codecModules = [new URL("./frame-codecs.mjs", import.meta.url).href];
const outcomes = [];

function assert(condition, message) {
    if (!condition) throw new Error(message);
}

function equal(actual, expected, message) {
    if (!Object.is(actual, expected)) throw new Error(`${message}: ${String(actual)} !== ${String(expected)}`);
}

function same(actual, expected, message) {
    if (actual.length !== expected.length || actual.some((value, index) => !Object.is(value, expected[index]))) {
        throw new Error(`${message}: [${[...actual]}] !== [${expected}]`);
    }
}

function receive(graph, name) {
    return new Promise((resolve, reject) => {
        let unsubscribe;
        let settled = false;
        const timeout = setTimeout(() => {
            if (settled) return;
            settled = true;
            unsubscribe?.();
            reject(new Error(`timed out waiting for ${name} frame output`));
        }, 10000);
        unsubscribe = graph.sink("out", name).subscribeCycleOutputs((outputs, frame) => {
            if (settled) return;
            settled = true;
            clearTimeout(timeout);
            const reader = outputs.retain();
            unsubscribe?.();
            resolve({reader, frame: reader.frames.find(item => item.id === frame.id)});
        });
        if (settled) unsubscribe();
    });
}

async function roundTrip(graph, name, value) {
    const output = receive(graph, name);
    equal(await graph.queue("in", name).write(value), true, `${name} queue admission`);
    return output;
}

async function createGraph(route) {
    if (route === "worker") {
        const graph = new Graph({
            graphName: "browser-frame",
            moduleUrl: new URL("./hg_browser_frame_wasm_integration.mjs", import.meta.url),
            codecModules,
        });
        await graph.init();
        return graph;
    }

    const graph = createLocalGraph(createModule, "browser-frame", {codecModules});
    await graph.init();
    return graph;
}

async function checkRoute(route) {
    const graph = await createGraph(route);
    let retainedFrame;
    let retainedColumn;
    try {
        await graph.start();

        let rejected = false;
        try {
            await graph.queue("in", "frame").write([{operation: "upsert", row: {id: 2n, unknown: 3}}]);
        } catch (error) {
            rejected = /unknown field/.test(error.message);
        }
        assert(rejected, `${route} malformed TSF row is rejected before admission`);

        let read = await roundTrip(graph, "frame", [{operation: "upsert", row: {
            id: 1n, enabled: true, count: 7n, price: 2.5, text: "α", code: "SYM",
        }}]);
        assert(read.frame.valid, `${route} TSF addition is valid`);
        same(read.frame.value.rowIds, [0], `${route} TSF row ID`);
        same(read.frame.value.operations, [0], `${route} TSF addition operation`);
        same(read.frame.value.changedColumns, [0, 1, 2, 3, 4, 5], `${route} TSF changed columns`);
        same(read.frame.value.columns.enabled.values, [1], `${route} Boolean cell`);
        same(read.frame.value.columns.count.values, [7n], `${route} integer cell`);
        same(read.frame.value.columns.price.values, [2.5], `${route} double cell`);
        same(read.frame.value.columns.text.values, ["α"], `${route} string cell`);
        same(read.frame.value.columns.code.values, ["SYM"], `${route} symbol cell`);
        retainedFrame = read;

        read = await roundTrip(graph, "frame", [{operation: "upsert", row: {id: 1n, count: null}}]);
        try {
            assert(read.frame.valid, `${route} TSF patch is valid`);
            same(read.frame.value.operations, [1], `${route} TSF update operation`);
            same(read.frame.value.changedColumns, [2], `${route} TSF updated column`);
            same(read.frame.value.columns.count.indices, [0], `${route} TSF updated cell index`);
            same(read.frame.value.columns.count.valid, [0], `${route} TSF null cell validity`);
        } finally {
            read.reader.release();
        }

        read = await roundTrip(graph, "frame", [{operation: "remove", row: {id: 1n}}]);
        try {
            assert(read.frame.valid, `${route} TSF removal keeps the root valid`);
            same(read.frame.value.operations, [2], `${route} TSF removal operation`);
        } finally {
            read.reader.release();
        }

        read = await roundTrip(graph, "frame", null);
        try {
            assert(!read.frame.valid, `${route} TSF invalidation`);
        } finally {
            read.reader.release();
        }

        read = await roundTrip(graph, "frame", []);
        try {
            assert(read.frame.valid, `${route} empty TSF update revalidates its root`);
            same(read.frame.value.rowIds, [], `${route} empty TSF snapshot`);
        } finally {
            read.reader.release();
        }

        read = await roundTrip(graph, "column", [11n, null, 13n]);
        assert(read.frame.valid, `${route} TSC values are valid`);
        same(read.frame.value.operations, [0, 0, 0], `${route} TSC addition operations`);
        same(read.frame.value.values, [11n, 0n, 13n], `${route} TSC values`);
        same(read.frame.value.valid, [1, 0, 1], `${route} TSC null cell validity`);
        retainedColumn = read;

        read = await roundTrip(graph, "column", [17n]);
        try {
            assert(read.frame.valid, `${route} second TSC update is valid`);
            same(read.frame.value.values, [17n], `${route} second TSC value`);
        } finally {
            read.reader.release();
        }

        const columnSeries = [
            ["columnBoolean", [true, null], [1, 0], [1, 0]],
            ["columnReal", [2.25, null], [2.25, 0], [1, 0]],
            ["columnText", ["λ", null], ["λ", undefined], [1, 0]],
            ["columnSymbol", ["SYM", undefined, null], ["SYM", undefined, undefined], [1, 1, 0]],
        ];
        for (const [name, input, expected, validity] of columnSeries) {
            read = await roundTrip(graph, name, input);
            try {
                assert(read.frame.valid, `${route} ${name} values are valid`);
                same(read.frame.value.values, expected, `${route} ${name} values`);
                same(read.frame.value.valid, validity, `${route} ${name} validity`);
            } finally {
                read.reader.release();
            }
        }

        read = await roundTrip(graph, "columnValue", {
            values: ["first", ""], valid: Uint8Array.of(1, 1),
        });
        try {
            assert(read.frame.valid, `${route} Column scalar is valid`);
            same(read.frame.value.values, ["first", ""], `${route} Column scalar values`);
            same(read.frame.value.valid, [1, 1], `${route} Column scalar validity`);
        } finally {
            read.reader.release();
        }

        read = await roundTrip(graph, "frameValue", {
            rowCount: 2,
            columns: {
                id: {values: BigInt64Array.of(1n, 2n), valid: Uint8Array.of(1, 1)},
                enabled: {values: Uint8Array.of(1, 0), valid: Uint8Array.of(1, 1)},
                count: {values: BigInt64Array.of(7n, 0n), valid: Uint8Array.of(1, 0)},
                price: {values: Float64Array.of(2.5, 0), valid: Uint8Array.of(1, 0)},
                text: {values: ["α", "ignored"], valid: Uint8Array.of(1, 0)},
                code: {values: ["SYM", undefined], valid: Uint8Array.of(1, 1)},
            },
        });
        try {
            assert(read.frame.valid, `${route} Frame scalar is valid`);
            equal(read.frame.value.rowCount, 2, `${route} Frame scalar row count`);
            same(read.frame.value.columns.enabled.values, [1, 0], `${route} Frame Boolean cells`);
            same(read.frame.value.columns.count.values, [7n, 0n], `${route} Frame integer cells`);
            same(read.frame.value.columns.count.valid, [1, 0], `${route} Frame integer validity`);
            same(read.frame.value.columns.price.values, [2.5, 0], `${route} Frame double cells`);
            same(read.frame.value.columns.text.values, ["α", undefined], `${route} Frame string cells`);
            same(read.frame.value.columns.code.values, ["SYM", undefined], `${route} Frame symbol cells`);
        } finally {
            read.reader.release();
        }

        read = await roundTrip(graph, "column", null);
        try {
            assert(!read.frame.valid, `${route} TSC invalidation`);
        } finally {
            read.reader.release();
        }
    } finally {
        await graph.dispose();
        assert(retainedFrame?.frame.value.columns.count.values[0] === 7n,
            `${route} retained TSF typed cells survive later updates and graph disposal`);
        assert(retainedColumn?.frame.value.values[0] === 11n && retainedColumn.frame.value.values[2] === 13n,
            `${route} retained TSC typed cells survive later updates and graph disposal`);
        retainedFrame?.reader.release();
        retainedColumn?.reader.release();
    }
}

export async function run() {
    for (const route of ["local", "worker"]) {
        try {
            await checkRoute(route);
            outcomes.push({name: `${route} TSC and TSF round trips`, pass: true});
        } catch (error) {
            outcomes.push({name: `${route} TSC and TSF round trips`, pass: false,
                error: error?.stack ?? String(error)});
        }
    }
    return outcomes;
}
