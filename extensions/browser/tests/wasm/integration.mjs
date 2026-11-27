import {Graph, createLocalGraph} from "./api.mjs";
import createModule from "./hg_browser_wasm_integration.mjs";

const codecModules = [new URL("./provider-codecs.mjs", import.meta.url).href];
const outcomes = [];

function assert(condition, message) {
    if (!condition) throw new Error(message);
}

function equal(actual, expected, message) {
    if (!Object.is(actual, expected)) throw new Error(`${message}: ${String(actual)} !== ${String(expected)}`);
}

function receiveSink(sink, name, matches = () => true) {
    return new Promise((resolve, reject) => {
        let unsubscribe;
        let settled = false;
        const timeout = setTimeout(() => {
            if (settled) return;
            settled = true;
            unsubscribe?.();
            reject(new Error(`timed out waiting for ${name} cycle outputs`));
        }, 10000);
        unsubscribe = sink.subscribeCycleOutputs((cycleOutputs, frame) => {
            if (settled || !matches(frame)) return;
            settled = true;
            clearTimeout(timeout);
            const reader = cycleOutputs.retain();
            unsubscribe?.();
            resolve({reader, frame: reader.frames.find(item => item.id === frame.id)});
        });
        if (settled) unsubscribe();
    });
}

function receive(graph, name) {
    return receiveSink(graph.sink("out", name), name);
}

async function roundTrip(graph, name, value) {
    const output = receive(graph, name);
    equal(await graph.queue("in", name).write(value), true, `${name} admission`);
    return output;
}

async function expectOutput(graph, name, value, checkFrame) {
    const read = await roundTrip(graph, name, value);
    try {
        checkFrame(read.frame);
    } finally {
        read.reader.release();
    }
}

async function expectInvalidation(graph, name) {
    const output = receive(graph, name);
    equal(await graph.queue("in", name).invalidate(), true, `${name} invalidation`);
    const read = await output;
    try {
        assert(!read.frame.valid, `${name} invalidation publishes an invalid frame`);
    } finally {
        read.reader.release();
    }
}

async function check(name, action) {
    try {
        await action();
        outcomes.push({name, pass: true});
    } catch (error) {
        outcomes.push({name, pass: false, error: error?.stack ?? String(error)});
    }
}

async function createGraph(route, graphName = "integration") {
    if (route === "worker") {
        const graph = new Graph({
            graphName,
            moduleUrl: new URL("./hg_browser_wasm_integration.mjs", import.meta.url),
            codecModules,
        });
        await graph.init();
        return graph;
    }
    const graph = createLocalGraph(createModule, graphName, {codecModules});
    await graph.init();
    return graph;
}

async function checkServiceAdaptors(route) {
    const graph = await createGraph(route, "service-integration");
    try {
        const services = graph.services;
        equal(services.length, 2, `${route} service adaptor count`);
        const client = services.find(service => service.role === "client");
        const implementation = services.find(service => service.role === "implementation");
        assert(client !== undefined, `${route} service client metadata`);
        assert(implementation !== undefined, `${route} service implementation metadata`);
        equal(client.contract, "integration_echo", `${route} client service contract`);
        equal(implementation.contract, client.contract, `${route} implementation service contract`);
        const clientRoute = client.arguments.get("route");
        const implementationRoute = implementation.arguments.get("route");
        equal(clientRoute.value, "integration-route", `${route} client scalar argument value`);
        equal(clientRoute.type.category, "string", `${route} client scalar argument type`);
        equal(implementationRoute.value, "integration-route", `${route} implementation scalar argument value`);
        equal(implementationRoute.type.category, "string", `${route} implementation scalar argument type`);
        assert(client.requests.get("value") !== undefined, `${route} client request queue facade`);
        assert(client.results.get("result") !== undefined, `${route} client result sink facade`);
        assert(implementation.requests.get("value") !== undefined, `${route} implementation request sink facade`);
        assert(implementation.results.get("result") !== undefined, `${route} implementation result queue facade`);

        await graph.start();
        const implementationRequest = receiveSink(
            implementation.requests.get("value"), `${route} implementation request`,
            frame => frame.valid && frame.value.add.size + frame.value.update.size > 0);
        equal(await client.requests.get("value").write(19n), true, `${route} request queue admission`);
        const requestRead = await implementationRequest;
        let clientId;
        try {
            assert(requestRead.frame.valid, `${route} implementation request is valid`);
            assert(requestRead.frame.value.add instanceof Map, `${route} implementation request has added client`);
            const changed = new Map([...requestRead.frame.value.add, ...requestRead.frame.value.update]);
            equal(changed.size, 1, `${route} implementation receives one client request`);
            const [[id, value]] = changed;
            equal(value, 19n, `${route} implementation receives client request`);
            clientId = id;
        } finally {
            requestRead.reader.release();
        }

        const clientResult = receiveSink(client.results.get("result"), `${route} client result`);
        equal(await implementation.results.get("result").write({add: new Map([[clientId, 42n]])}), true,
              `${route} implementation result queue admission`);
        const resultRead = await clientResult;
        try {
            assert(resultRead.frame.valid, `${route} client result is valid`);
            equal(resultRead.frame.value, 42n, `${route} implementation reply reaches client`);
        } finally {
            resultRead.reader.release();
        }
    } finally {
        await graph.dispose();
    }
}

async function checkGraphRoute(route) {
    const graph = await createGraph(route);
    try {
        await graph.start();

        let read = await roundTrip(graph, "tsl", new Map([[1, 19n]]));
        assert(read.frame.value instanceof Map, "TSL output must be a Map");
        equal(read.frame.value.get(1), 19n, "TSL item value");
        read.reader.release();

        read = await roundTrip(graph, "tsd", {add: new Map([["outer", new Map([[1, 88n]])]])});
        equal(read.frame.value.add.get("outer").get(1), 88n, "nested TSD and TSL value");
        read.reader.release();

        read = await roundTrip(graph, "word", {amount: 77n});
        equal(read.frame.value.amount, 77n, "provider scalar codec");
        read.reader.release();

        if (route === "local") {
            const reservation = graph.values.reserveBytes(16);
            reservation.bytes.fill(97);
            const pointer = reservation.bytes.byteOffset;
            const value = reservation.seal();
            read = await roundTrip(graph, "blob", {body: value});
            equal(read.frame.value.body.buffer, graph.module.HEAPU8.buffer, "borrowed wasm buffer");
            equal(read.frame.value.body.byteOffset, pointer, "borrowed byte pointer");
            equal(read.frame.value.body.length, 16, "borrowed byte length");
            assert(Object.hasOwn(read.frame.value, "__proto__"), "record own __proto__ field");
            equal(Object.getPrototypeOf(read.frame.value), null, "record has null prototype");
            equal(read.frame.value.__proto__.size, 16n, "provider nested canonical record field");
            equal(reservation.release(), false, "seal transfers reservation ownership");
            equal(value.release(), true, "sealed value releases after queue admission");
            read.reader.release();
        } else {
            read = await roundTrip(graph, "blob", {body: new Uint8Array([3, 9, 27, 255])});
            equal(read.frame.value.body.at(-1), 255, "worker bytes output");
            assert(Object.hasOwn(read.frame.value, "__proto__"), "record own __proto__ field");
            equal(Object.getPrototypeOf(read.frame.value), Object.prototype, "worker record has a safe prototype");
            equal(read.frame.value.__proto__.size, 4n, "worker nested canonical record field");
            read.reader.release();
        }
    } finally {
        await graph.dispose();
    }
}

async function checkTimeSeriesFamilies(route) {
    const graph = await createGraph(route);
    try {
        await graph.start();

        await expectOutput(graph, "scalar", 17n, frame => {
            assert(frame.valid, "TS<i64> value is valid");
            equal(frame.value, 17n, "TS<i64> value");
        });
        await expectOutput(graph, "scalar", null, frame => {
            assert(!frame.valid, "TS<i64> invalidation publishes an invalid frame");
        });
        await expectOutput(graph, "scalar", 19n, frame => {
            assert(frame.valid, "TS<i64> revalidation is valid");
            equal(frame.value, 19n, "TS<i64> revalidation value");
        });

        await expectOutput(graph, "batch", 23n, frame => {
            assert(frame.valid, "batch queue output is valid");
            equal(frame.value.length, 1, "batch queue produces one scalar-list item");
            equal(frame.value[0], 23n, "batch queue scalar item value");
        });

        await expectOutput(graph, "text", "first", frame => {
            assert(frame.valid, "TS<string> value is valid");
            equal(frame.value, "first", "TS<string> value");
        });
        await expectOutput(graph, "text", null, frame => {
            assert(!frame.valid, "TS<string> invalidation publishes an invalid frame");
        });
        await expectOutput(graph, "text", "revalidated", frame => {
            assert(frame.valid, "TS<string> revalidation is valid");
            equal(frame.value, "revalidated", "TS<string> revalidation value");
        });

        await expectOutput(graph, "tsb", {
            count: 5n,
            labels: new Map([[0, "north"], [1, "south"]]),
        }, frame => {
            assert(frame.valid, "TSB initial update is valid");
            equal(frame.value.count, 5n, "TSB scalar field");
            equal(frame.value.labels.get(0), "north", "TSB nested TSL first label");
            equal(frame.value.labels.get(1), "south", "TSB nested TSL second label");
        });
        await expectOutput(graph, "tsb", {count: 6n}, frame => {
            assert(frame.valid, "TSB partial update is valid");
            equal(frame.value.count, 6n, "TSB partial scalar field");
            assert(!Object.hasOwn(frame.value, "labels"), "TSB omits its unchanged field");
        });
        await expectOutput(graph, "tsb", {labels: new Map([[1, null]])}, frame => {
            assert(frame.valid, "TSB nested child invalidation keeps the bundle valid");
            assert(!Object.hasOwn(frame.value, "count"), "TSB omits its unchanged scalar field");
            equal(frame.value.labels.size, 1, "TSB nested invalidation reports one child");
            equal(frame.value.labels.get(1), null, "TSB nested child invalidation");
        });
        await expectOutput(graph, "tsb", {labels: new Map([[1, "back"]])}, frame => {
            assert(frame.valid, "TSB nested child revalidation is valid");
            equal(frame.value.labels.get(1), "back", "TSB nested child revalidation");
        });
        await expectOutput(graph, "tsb", {count: null}, frame => {
            assert(frame.valid, "TSB remains valid while its nested list has a valid child");
            equal(frame.value.count, null, "TSB scalar child invalidation");
        });
        await expectOutput(graph, "tsb", {labels: new Map([[0, null], [1, null]])}, frame => {
            assert(!frame.valid, "TSB becomes invalid after its last valid field is invalidated");
        });
        await expectOutput(graph, "tsb", {count: 7n}, frame => {
            assert(frame.valid, "TSB partial update revalidates its root");
            equal(frame.value.count, 7n, "TSB root revalidation value");
        });
        await expectOutput(graph, "tsb", null, frame => {
            assert(!frame.valid, "TSB root invalidation publishes an invalid frame");
        });
        await expectOutput(graph, "tsb", {labels: new Map([[0, "again"]])}, frame => {
            assert(frame.valid, "TSB root revalidation publishes a valid frame");
            equal(frame.value.labels.get(0), "again", "TSB root revalidation value");
        });

        await expectOutput(graph, "tss", {}, frame => {
            assert(frame.valid, "initial empty TSS update is valid");
            equal(frame.value.add.length, 0, "initial empty TSS has no additions");
            equal(frame.value.remove.length, 0, "initial empty TSS has no removals");
        });
        await expectOutput(graph, "tss", {add: ["alpha", "beta"]}, frame => {
            assert(frame.valid, "TSS additions are valid");
            equal(frame.value.add.join(","), "alpha,beta", "TSS additions");
            equal(frame.value.remove.length, 0, "TSS additions have no removals");
        });
        await expectOutput(graph, "tss", {remove: ["alpha"]}, frame => {
            assert(frame.valid, "TSS removal is valid");
            equal(frame.value.add.length, 0, "TSS removal has no additions");
            equal(frame.value.remove.join(","), "alpha", "TSS removal delta");
        });
        await expectOutput(graph, "tss", {remove: ["beta"]}, frame => {
            assert(frame.valid, "empty TSS remains valid after removing its last member");
            equal(frame.value.remove.join(","), "beta", "TSS last-member removal delta");
        });
        await expectOutput(graph, "tss", null, frame => {
            assert(!frame.valid, "invalid TSS differs from a valid empty TSS");
        });
        await expectOutput(graph, "tss", {}, frame => {
            assert(frame.valid, "an empty TSS update revalidates the root");
            equal(frame.value.add.length, 0, "empty TSS revalidation has no additions");
            equal(frame.value.remove.length, 0, "empty TSS revalidation has no removals");
        });
        await expectOutput(graph, "tss", {add: ["gamma"]}, frame => {
            assert(frame.valid, "TSS accepts additions after empty revalidation");
            equal(frame.value.add.join(","), "gamma", "TSS addition after empty revalidation");
        });
        await expectOutput(graph, "tss", null, frame => {
            assert(!frame.valid, "TSS invalidation clears its prior non-empty state");
        });
        await expectOutput(graph, "tss", {}, frame => {
            assert(frame.valid, "empty TSS revalidates after invalidating a non-empty set");
            equal(frame.value.add.length, 0, "TSS clears prior members on empty revalidation");
            equal(frame.value.remove.length, 0, "TSS empty revalidation has no removal delta");
        });

        await expectOutput(graph, "tsd", {
            add: new Map([["outer", new Map([[0, 10n], [1, 11n]])], ["sibling", new Map([[0, 90n]])]]),
        }, frame => {
            assert(frame.valid, "TSD addition is valid");
            equal(frame.value.add.get("outer").get(0), 10n, "TSD nested TSL first value");
            equal(frame.value.add.get("outer").get(1), 11n, "TSD nested TSL second value");
            equal(frame.value.add.get("sibling").get(0), 90n, "TSD sibling nested TSL value");
            equal(frame.value.update.size, 0, "TSD addition is not an update");
        });
        await expectOutput(graph, "tsd", {update: new Map([["outer", new Map([[1, 12n]])]])}, frame => {
            assert(frame.valid, "TSD nested list update is valid");
            equal(frame.value.update.get("outer").size, 1, "TSD reports a partial nested update");
            equal(frame.value.update.get("outer").get(1), 12n, "TSD nested list update value");
            assert(!frame.value.update.has("sibling"), "TSD omits an unchanged sibling key");
            equal(frame.value.add.size, 0, "TSD update is not an addition");
        });
        await expectOutput(graph, "tsd", {update: new Map([["outer", null]])}, frame => {
            assert(frame.valid, "TSD remains valid while a sibling key is valid");
            equal(frame.value.update.get("outer"), null, "TSD whole item invalidation");
            assert(!frame.value.update.has("sibling"), "TSD whole item invalidation omits its sibling");
        });
        await expectOutput(graph, "tsd", {update: new Map([["outer", new Map([[0, 14n], [1, 15n]])]])}, frame => {
            assert(frame.valid, "TSD whole item revalidation is valid");
            equal(frame.value.update.get("outer").get(0), 14n, "TSD whole item revalidation value");
            equal(frame.value.update.get("outer").get(1), 15n, "TSD revalidates every nested child");
        });
        await expectOutput(graph, "tsd", {update: new Map([["outer", new Map([[1, null]])]])}, frame => {
            assert(frame.valid, "TSD nested child invalidation keeps the dictionary valid");
            equal(frame.value.update.get("outer").get(1), null, "TSD nested child invalidation");
        });
        await expectOutput(graph, "tsd", {update: new Map([["outer", new Map([[1, 13n]])]])}, frame => {
            assert(frame.valid, "TSD nested child revalidation is valid");
            equal(frame.value.update.get("outer").get(1), 13n, "TSD nested child revalidation");
        });
        await expectOutput(graph, "tsd", {remove: ["sibling"]}, frame => {
            assert(frame.valid, "TSD sibling removal is valid");
            equal(frame.value.remove.join(","), "sibling", "TSD sibling removal delta");
        });
        await expectOutput(graph, "tsd", {remove: ["outer"]}, frame => {
            assert(frame.valid, "empty TSD remains valid after removing its last key");
            equal(frame.value.remove.join(","), "outer", "TSD key removal delta");
        });
        await expectOutput(graph, "tsd", {add: new Map([["outer", new Map([[0, 20n]])]])}, frame => {
            assert(frame.valid, "TSD can add a key in a later cycle after removing it");
            equal(frame.value.add.get("outer").get(0), 20n, "TSD same-key re-add delta");
        });
        await expectOutput(graph, "tsd", null, frame => {
            assert(!frame.valid, "TSD root invalidation publishes an invalid frame");
        });
        await expectOutput(graph, "tsd", {}, frame => {
            assert(frame.valid, "empty TSD update revalidates the root");
            equal(frame.value.add.size, 0, "empty TSD revalidation has no additions");
            equal(frame.value.update.size, 0, "empty TSD revalidation has no updates");
            equal(frame.value.remove.length, 0, "empty TSD revalidation has no removals");
        });
        await expectOutput(graph, "tsd", {add: new Map([["restored", new Map([[1, 21n]])]])}, frame => {
            assert(frame.valid, "TSD root revalidation publishes a valid frame");
            equal(frame.value.add.get("restored").get(1), 21n, "TSD root revalidation addition");
        });
        await expectOutput(graph, "tsd", {remove: ["restored"]}, frame => {
            assert(frame.valid, "empty TSD remains valid after removing its last key");
            equal(frame.value.remove.join(","), "restored", "TSD last-key removal delta");
        });

        await expectOutput(graph, "tsl", new Map([[0, 30n], [2, 32n]]), frame => {
            assert(frame.valid, "fixed TSL partial update is valid");
            equal(frame.value.size, 2, "fixed TSL reports only changed indices");
            equal(frame.value.get(0), 30n, "fixed TSL index zero");
            equal(frame.value.get(2), 32n, "fixed TSL index two");
        });
        await expectOutput(graph, "tsl", new Map([[0, 31n]]), frame => {
            assert(frame.valid, "fixed TSL second partial update is valid");
            equal(frame.value.size, 1, "fixed TSL omits unchanged indices");
            equal(frame.value.get(0), 31n, "fixed TSL second partial value");
        });
        await expectOutput(graph, "tsl", new Map([[0, null]]), frame => {
            assert(frame.valid, "fixed TSL remains valid while another child is valid");
            equal(frame.value.size, 1, "fixed TSL child invalidation count");
            equal(frame.value.get(0), null, "fixed TSL child invalidation");
        });
        await expectOutput(graph, "tsl", new Map([[2, null]]), frame => {
            assert(!frame.valid, "fixed TSL becomes invalid when its last valid child is invalidated");
        });
        await expectOutput(graph, "tsl", new Map([[2, 33n]]), frame => {
            assert(frame.valid, "fixed TSL child update revalidates its root");
            equal(frame.value.get(2), 33n, "fixed TSL child revalidation");
        });
        await expectOutput(graph, "tsl", null, frame => {
            assert(!frame.valid, "fixed TSL root invalidation publishes an invalid frame");
        });
        await expectOutput(graph, "tsl", new Map([[1, 34n]]), frame => {
            assert(frame.valid, "fixed TSL root revalidation publishes a valid frame");
            equal(frame.value.get(1), 34n, "fixed TSL root revalidation value");
        });

        let firstProviderRead;
        let secondProviderRead;
        try {
            firstProviderRead = await roundTrip(graph, "providerSeries", {amount: 83n});
            assert(firstProviderRead.frame.valid, "provider time series input is valid");
            equal(firstProviderRead.frame.value.amount, 83n, "provider time series JS codec");

            secondProviderRead = await roundTrip(graph, "providerSeries", {amount: 89n});
            equal(secondProviderRead.frame.value.amount, 89n, "provider time series second value");
            equal(firstProviderRead.frame.value.amount, 83n, "retained provider tick after a later update");

            await expectInvalidation(graph, "providerSeries");
            equal(firstProviderRead.frame.value.amount, 83n, "retained provider tick after invalidation");
            await expectOutput(graph, "providerSeries", {amount: 97n}, frame => {
                assert(frame.valid, "provider time series revalidation is valid");
                equal(frame.value.amount, 97n, "provider time series revalidation value");
            });
        } finally {
            firstProviderRead?.reader.release();
            secondProviderRead?.reader.release();
        }
    } finally {
        await graph.dispose();
    }

    await checkCollectionLiteralStorageGrowth(route);
}

async function checkCollectionLiteralStorageGrowth(route) {
    const graph = await createGraph(route);
    try {
        await graph.start();

        const keys = Array.from({length: 128}, (_, index) => `growth-${index}`);
        await expectOutput(graph, "tss", {add: keys}, frame => {
            assert(frame.valid, `${route} TSS growth additions are valid`);
            equal(frame.value.add.length, keys.length, `${route} TSS growth addition count`);
            for (const key of keys) assert(frame.value.add.includes(key), `${route} TSS addition ${key}`);
        });
        await expectOutput(graph, "tss", {remove: keys}, frame => {
            assert(frame.valid, `${route} TSS growth removals are valid`);
            equal(frame.value.remove.length, keys.length, `${route} TSS growth removal count`);
            for (const key of keys) assert(frame.value.remove.includes(key), `${route} TSS removal ${key}`);
        });

        const additions = new Map(keys.map((key, index) => [
            key, new Map([[0, BigInt(index)], [1, BigInt(index + 1000)]]),
        ]));
        await expectOutput(graph, "tsd", {add: additions}, frame => {
            assert(frame.valid, `${route} TSD growth additions are valid`);
            equal(frame.value.add.size, keys.length, `${route} TSD growth addition count`);
            for (let index = 0; index < keys.length; index++) {
                const value = frame.value.add.get(keys[index]);
                equal(value.get(0), BigInt(index), `${route} TSD growth first TSL value ${index}`);
                equal(value.get(1), BigInt(index + 1000), `${route} TSD growth second TSL value ${index}`);
            }
        });

        const updates = new Map(keys.map((key, index) => [key, new Map([[1, BigInt(index + 2000)]])]));
        await expectOutput(graph, "tsd", {update: updates}, frame => {
            assert(frame.valid, `${route} TSD nested growth updates are valid`);
            equal(frame.value.update.size, keys.length, `${route} TSD nested growth update count`);
            for (let index = 0; index < keys.length; index++) {
                const value = frame.value.update.get(keys[index]);
                equal(value.size, 1, `${route} TSD nested growth partial update ${index}`);
                equal(value.get(1), BigInt(index + 2000), `${route} TSD nested growth value ${index}`);
            }
        });
    } finally {
        await graph.dispose();
    }
}

async function checkRepeatedProviderRead() {
    const module = await createModule();
    const host = module.createGraph("integration");
    const values = host.values();
    const port = host.ports().find(item => item.direction === "queue" && item.name === "blob");
    let cycleOutputs;
    let frame;
    const reads = [];
    let hostDisposed = false;
    let hostDeleted = false;
    try {
        equal(host.start(100n), null, "native graph start");
        equal(host.writeJs(port.id, {
            body: new Uint8Array([1, 2, 3, 255]),
        }), true, "native blob write");
        const result = host.evaluate(101n, 1);
        equal(result.error, null, "native graph evaluate");
        cycleOutputs = result.outputs[0];
        assert(cycleOutputs !== undefined, "native blob cycle outputs");
        frame = cycleOutputs.frame(0);
        reads.push(frame.read(values), frame.read(values));
        host.dispose();
        hostDisposed = true;
        host.delete();
        hostDeleted = true;
        reads.push(frame.read(values));
        const pointer = reads[0].value.body.byteOffset;
        for (const read of reads) {
            assert(read.valid, "provider read validity");
            equal(read.value.body.at(-1), 255, "provider byte value");
            equal(read.value.body.buffer, module.HEAPU8.buffer, "provider borrowed buffer");
            equal(read.value.body.byteOffset, pointer, "repeat provider pointer");
            assert(Object.hasOwn(read.value, "__proto__"), "record own __proto__ field");
            equal(Object.getPrototypeOf(read.value), null, "record has null prototype");
            equal(read.value.__proto__.size, 4n, "provider nested record materialization");
        }
    } finally {
        for (const read of reads) {
            for (const handle of read.handles ?? []) values.release(handle.slot);
        }
        frame?.delete();
        cycleOutputs?.delete();
        values.delete();
        if (!hostDeleted) {
            if (!hostDisposed && host.running()) host.stop();
            if (!hostDisposed) host.dispose();
            host.delete();
        }
    }
}

async function checkBatchWriteSchedulesAcceptedValuesBeforeReleasedValueError() {
    const graph = await createGraph("local");
    let accepted;
    let acceptedValue;
    let released;
    let replacement;
    let replacementValue;
    try {
        await graph.start();
        await new Promise(resolve => setTimeout(resolve, 100));
        accepted = graph.values.reserveBytes(4);
        accepted.bytes.set([7, 11, 13, 17]);
        acceptedValue = accepted.seal();

        const reservation = graph.values.reserveBytes(4);
        reservation.bytes.set([1, 2, 3, 4]);
        released = reservation.seal();
        equal(reservation.release(), false, "reservation ownership transfers on seal");
        equal(released.release(), true, "sealed value releases its native slot");
        replacement = graph.values.reserveBytes(4);
        replacement.bytes.set([2, 4, 6, 8]);
        replacementValue = replacement.seal();

        const output = receive(graph, "blob");
        let failure;
        try {
            await graph.queue("in", "blob").writeBatch([{body: acceptedValue}, {body: released}]);
        } catch (error) {
            failure = error;
        }
        assert(failure instanceof Error, "released sealed value must reject the later batch write");
        equal(acceptedValue.release(), true, "accepted queue write owns its input value");

        const read = await output;
        equal(read.frame.value.body.join(","), "7,11,13,17", "earlier accepted batch value is evaluated");
        read.reader.release();
    } finally {
        accepted?.release();
        acceptedValue?.release();
        released?.release();
        replacement?.release();
        replacementValue?.release();
        await graph.dispose();
    }
}

async function checkCycleOutputsReaderSurvivesDispose() {
    const graph = await createGraph("local");
    let value;
    let read;
    try {
        await graph.start();
        const reservation = graph.values.reserveBytes(4);
        reservation.bytes.set([31, 37, 41, 43]);
        value = reservation.seal();
        const output = receive(graph, "blob");
        equal(await graph.queue("in", "blob").write({body: value}), true, "borrowed value queue admission");
        equal(value.release(), true, "input value release after queue admission");
        read = await output;
        await graph.dispose();
        equal(read.frame.value.body.join(","), "31,37,41,43", "retained output bytes after graph disposal");
        equal(read.frame.value.body.buffer, graph.module.HEAPU8.buffer, "output still views wasm memory");
    } finally {
        value?.release();
        read?.reader.release();
        await graph.dispose();
    }
}

async function checkTransportStartupCancellation() {
    let attachEntered;
    const entered = new Promise(resolve => { attachEntered = resolve; });
    const transport = URL.createObjectURL(new Blob([`
        export async function attach(graph, signal) {
            globalThis.browserTransportSignal = signal;
            globalThis.browserTransportAttachEntered();
            await new Promise(resolve => signal.addEventListener("abort", resolve, {once: true}));
            return () => { globalThis.browserTransportCleanupCount += 1; };
        }
    `], {type: "text/javascript"}));
    const graph = createLocalGraph(createModule, "integration", {codecModules, transportModules: [transport]});
    try {
        await graph.init();
        globalThis.browserTransportCleanupCount = 0;
        globalThis.browserTransportAttachEntered = attachEntered;
        const starting = graph.start();
        await entered;
        const stopping = graph.stop();
        const [startResult] = await Promise.allSettled([starting, stopping]);
        assert(startResult.status === "rejected", "stop cancels asynchronous transport startup");
        assert(globalThis.browserTransportSignal.aborted, "stop aborts the transport signal");
        equal(globalThis.browserTransportCleanupCount, 1, "startup cleanup runs exactly once");
        equal(graph._queueIsOpen(graph.queues.values().next().value.id), false, "stop closes queue admission");
    } finally {
        URL.revokeObjectURL(transport);
        delete globalThis.browserTransportSignal;
        delete globalThis.browserTransportAttachEntered;
        delete globalThis.browserTransportCleanupCount;
        await graph.dispose();
    }
}

async function checkAbortListenerReentersStopAndDispose() {
    let attachEntered;
    const entered = new Promise(resolve => { attachEntered = resolve; });
    const transport = URL.createObjectURL(new Blob([`
        export async function attach(graph, signal) {
            signal.addEventListener("abort", () => {
                globalThis.browserAbortReentrant = {stop: graph.stop(), dispose: graph.dispose()};
            }, {once: true});
            globalThis.browserAbortAttachEntered();
            await new Promise(resolve => signal.addEventListener("abort", resolve, {once: true}));
            return () => { globalThis.browserAbortCleanupCount += 1; };
        }
    `], {type: "text/javascript"}));
    const graph = createLocalGraph(createModule, "integration", {codecModules, transportModules: [transport]});
    try {
        await graph.init();
        globalThis.browserAbortCleanupCount = 0;
        globalThis.browserAbortAttachEntered = attachEntered;
        const starting = graph.start();
        await entered;
        const stopping = graph.stop();
        const [startResult] = await Promise.allSettled([starting]);
        assert(startResult.status === "rejected", "stop cancels startup during abort listener reentry");
        equal(globalThis.browserAbortReentrant.stop, stopping, "abort listener joins the active stop");
        const disposing = graph.dispose();
        equal(globalThis.browserAbortReentrant.dispose, disposing, "abort listener joins the active disposal");
        await Promise.all([stopping, disposing]);
        equal(globalThis.browserAbortCleanupCount, 1, "reentrant stop and dispose clean up once");
    } finally {
        URL.revokeObjectURL(transport);
        delete globalThis.browserAbortReentrant;
        delete globalThis.browserAbortAttachEntered;
        delete globalThis.browserAbortCleanupCount;
        await graph.dispose();
    }
}

async function checkPartialTransportFailureCleanup() {
    const cleaned = [];
    const first = URL.createObjectURL(new Blob([`
        export function attach(graph, signal) { return () => { globalThis.browserCleaned.push("first"); }; }
    `], {type: "text/javascript"}));
    const second = URL.createObjectURL(new Blob([`export function attach() { throw new Error("attach failed"); }`],
                                                 {type: "text/javascript"}));
    const graph = createLocalGraph(createModule, "integration", {codecModules, transportModules: [first, second]});
    try {
        await graph.init();
        globalThis.browserCleaned = cleaned;
        let failure;
        try {
            await graph.start();
        } catch (error) {
            failure = error;
        }
        assert(failure instanceof Error && failure.message.includes("attach failed"), "attach failure propagates");
        await graph.stop();
        equal(cleaned.join(","), "first", "partial startup cleanup runs once");
    } finally {
        URL.revokeObjectURL(first);
        URL.revokeObjectURL(second);
        delete globalThis.browserCleaned;
        await graph.dispose();
    }
}

async function checkConcurrentStopDisposeCancelsEvaluation() {
    const transport = URL.createObjectURL(new Blob([`
        export function attach(graph) {
            return () => { globalThis.browserTransportCleanupCount += 1; };
        }
    `], {type: "text/javascript"}));
    const graph = createLocalGraph(createModule, "integration", {codecModules, transportModules: [transport]});
    try {
        await graph.init();
        globalThis.browserTransportCleanupCount = 0;
        let evaluations = 0;
        const evaluate = graph.host.evaluate.bind(graph.host);
        graph.host.evaluate = (...args) => {
            evaluations += 1;
            return evaluate(...args);
        };
        await graph.start();
        await Promise.all([graph.stop(), graph.dispose()]);
        await new Promise(resolve => setTimeout(resolve, 0));
        equal(evaluations, 0, "stop closes the pending evaluation message");
        equal(globalThis.browserTransportCleanupCount, 1, "concurrent stop and dispose clean up once");
        equal(graph._queueIsOpen(graph.queues.values().next().value.id), false, "stop closes queue admission");
    } finally {
        URL.revokeObjectURL(transport);
        delete globalThis.browserTransportCleanupCount;
        await graph.dispose();
    }

    const timerGraph = await createGraph("local");
    try {
        let evaluations = 0;
        let resolveFirstEvaluation;
        const firstEvaluation = new Promise(resolve => { resolveFirstEvaluation = resolve; });
        const evaluate = timerGraph.host.evaluate.bind(timerGraph.host);
        timerGraph.host.evaluate = (...args) => {
            evaluations += 1;
            const result = evaluate(...args);
            result.nextDeadline = BigInt(Math.floor((performance.timeOrigin + performance.now() + 20) * 1000));
            if (evaluations === 1) resolveFirstEvaluation();
            return result;
        };
        await timerGraph.start();
        await firstEvaluation;
        await timerGraph.stop();
        await new Promise(resolve => setTimeout(resolve, 50));
        equal(evaluations, 1, "stop cancels the pending evaluation timer");
    } finally {
        await timerGraph.dispose();
    }
}

async function checkForeignReservation() {
    const [graphA, graphB] = await Promise.all([createGraph("local"), createGraph("local")]);
    let reservationA;
    let reservationB;
    let valueA;
    let valueB;
    try {
        await Promise.all([graphA.start(), graphB.start()]);
        reservationA = graphA.values.reserveBytes(4);
        reservationB = graphB.values.reserveBytes(4);
        reservationA.bytes.set([1, 2, 3, 4]);
        reservationB.bytes.set([5, 6, 7, 8]);
        valueA = reservationA.seal();
        valueB = reservationB.seal();
        let rejected;
        try {
            await graphB.queue("in", "blob").write({body: valueA});
        } catch (error) {
            rejected = error;
        }
        assert(rejected instanceof Error && rejected.message.includes("different graph"),
               "foreign sealed value must be rejected by graph B");
        equal(await graphB.queue("in", "blob").write({body: valueB}), true, "graph B accepts its own value");
    } finally {
        reservationA?.release();
        reservationB?.release();
        valueA?.release();
        valueB?.release();
        await Promise.all([graphA.dispose(), graphB.dispose()]);
    }
}

async function checkStringReservation() {
    const graph = await createGraph("local");
    let reservation;
    let value;
    let disposed = false;
    try {
        await graph.start();
        reservation = graph.values.reserveString(5);
        reservation.bytes.set([0xc0, 0x80]);
        let failure;
        try {
            reservation.seal(2);
        } catch (error) {
            failure = error;
        }
        assert(failure instanceof Error && failure.message.includes("UTF-8"),
               "invalid string reservation must remain writable after seal failure");

        reservation.bytes.set(new TextEncoder().encode("hello"));
        value = reservation.seal();
        equal(reservation.release(), false, "reservation cannot release transferred value");
        await graph.dispose();
        disposed = true;
        equal(value.release(), true, "sealed string owner releases after graph disposal");
        equal(value.release(), false, "sealed string owner release is idempotent");
    } finally {
        reservation?.release();
        value?.release();
        if (!disposed) await graph.dispose();
    }
}

export async function run() {
    for (const route of ["local", "worker"]) {
        await check(`${route}: TSL, nested TSD, and provider codecs`, () => checkGraphRoute(route));
        await check(`${route}: time-series values, invalidations, deltas, and storage growth`,
                    () => checkTimeSeriesFamilies(route));
        await check(`${route}: service metadata and request/reply facades`, () => checkServiceAdaptors(route));
    }
    await check("native frame reads repeat after host disposal", checkRepeatedProviderRead);
    await check("cycle outputs reader survives graph disposal", checkCycleOutputsReaderSurvivesDispose);
    await check("local batch writes retain earlier admissions after released value error",
                 checkBatchWriteSchedulesAcceptedValuesBeforeReleasedValueError);
    await check("stop cancels asynchronous transport startup", checkTransportStartupCancellation);
    await check("abort listeners reenter stop and dispose", checkAbortListenerReentersStopAndDispose);
    await check("concurrent stop and dispose cancel pending evaluation", checkConcurrentStopDisposeCancelsEvaluation);
    await check("failed transport startup cleans attachments once", checkPartialTransportFailureCleanup);
    await check("local graphs reject foreign sealed values", checkForeignReservation);
    await check("string reservations retry, survive disposal, and release", checkStringReservation);
    return outcomes;
}
