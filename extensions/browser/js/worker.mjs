import {createLocalGraph} from "./api.mjs";
import {encodeQueueValue, encodeSinkValue, formatBrowserError} from "./codec.mjs";

const now = () => BigInt(Math.floor((performance.timeOrigin + performance.now()) * 1000));

let graph;
let module;
let ports = new Map();
let initialized = false;
let disposed = false;
const pendingWrites = new Map();
const pendingCycleOutputs = new Map();

self.addEventListener("message", event => {
    void receive(event.data);
});

async function receive(message) {
    try {
        switch (message.type) {
        case "initialize":
            await initialize(message);
            return;
        case "start":
            await start(message);
            return;
        case "queue_status":
            self.postMessage({type: "queue_status", requestId: message.requestId,
                              open: graph._queueIsOpen(message.portId)});
            return;
        case "write_check":
            checkWrite(message);
            return;
        case "write_data":
            await writeValue(message);
            return;
        case "write_batch":
            await writeBatch(message);
            return;
        case "write_change":
            await writeChange(message);
            return;
        case "write_cancel":
            pendingWrites.delete(message.requestId);
            return;
        case "release_cycle_outputs":
            releaseCycleOutputs(message.cycleId);
            return;
        case "stop":
            await stop(message);
            return;
        case "dispose":
            await dispose();
            return;
        default:
            throw new Error(`unknown browser worker message ${message.type}`);
        }
    } catch (error) {
        self.postMessage({type: "error", message: formatBrowserError(error)});
    }
}

async function initialize(message) {
    if (initialized) throw new Error("browser graph worker has already initialized");
    const imported = await import(message.moduleUrl);
    module = await imported.default();
    graph = createLocalGraph(module, message.graphName, {
        codecModules: message.codecModules,
        transportModules: message.transportModules,
        cycleBudget: message.cycleBudget,
    });
    await graph.init();
    graph.onCycleOutputs(publishCycleOutputs);
    graph.onError(error => self.postMessage({type: "error", message: formatBrowserError(error)}));
    for (const port of [...graph.queues.values(), ...graph.sinks.values()]) ports.set(port.id, port);
    const adaptors = [...graph.adaptors.values()].map(({key, contract, config, role, arguments: values}) =>
        ({key, contract, config, role,
          arguments: [...values].map(([name, argument]) => ({name, ...argument}))}));
    const descriptions = [...ports.values()].map(port => ({
        id: port.id,
        adaptor: port.adaptor,
        name: port.name,
        direction: graph.queues.get(`${port.adaptor}\u0000${port.name}`) === port ? "queue" : "sink",
        mode: port.mode ?? "standard",
        type: port.type,
    }));
    initialized = true;
    self.postMessage({type: "initialized", adaptors, ports: descriptions});
}

async function start(message) {
    if (!initialized || disposed) throw new Error("browser graph worker cannot start in its current state");
    try {
        await graph.start(message.time);
        self.postMessage({type: "started", requestId: message.requestId, error: null});
    } catch (error) {
        self.postMessage({type: "started", requestId: message.requestId, error: formatBrowserError(error)});
    }
}

function checkWrite(message) {
    const open = graph._queueIsOpen(message.portId);
    if (open) pendingWrites.set(message.requestId, {portId: message.portId});
    self.postMessage({type: "write_ready", requestId: message.requestId, open});
}

async function writeValue(message) {
    const prepared = pendingWrites.get(message.requestId);
    pendingWrites.delete(message.requestId);
    if (prepared === undefined || prepared.portId !== message.portId) {
        self.postMessage({type: "write_result", requestId: message.requestId, written: false, error: null});
        return;
    }
    try {
        const written = graph._writePrepared(message.portId, message.value);
        self.postMessage({type: "write_result", requestId: message.requestId, written, error: null});
    } catch (error) {
        self.postMessage({type: "write_result", requestId: message.requestId, written: false,
                          error: formatBrowserError(error)});
    }
}

async function writeBatch(message) {
    const prepared = pendingWrites.get(message.requestId);
    pendingWrites.delete(message.requestId);
    if (prepared === undefined || prepared.portId !== message.portId) {
        self.postMessage({type: "write_result", requestId: message.requestId,
                          written: message.values.map(() => false), error: null});
        return;
    }
    try {
        const written = message.values.map(value => graph._writePrepared(message.portId, value));
        self.postMessage({type: "write_result", requestId: message.requestId, written, error: null});
    } catch (error) {
        self.postMessage({type: "write_result", requestId: message.requestId,
                          written: false, error: formatBrowserError(error)});
    }
}

async function writeChange(message) {
    try {
        const written = await graph._writeChange(message.portId, message.operation);
        self.postMessage({type: "write_result", requestId: message.requestId, written, error: null});
    } catch (error) {
        self.postMessage({type: "write_result", requestId: message.requestId, written: false,
                          error: formatBrowserError(error)});
    }
}

async function stop(message) {
    try {
        if (graph !== undefined) await graph.stop();
        self.postMessage({type: "stopped", requestId: message.requestId, error: null});
    } catch (error) {
        self.postMessage({type: "stopped", requestId: message.requestId,
                          error: formatBrowserError(error)});
    }
}

async function dispose() {
    if (disposed) return;
    disposed = true;
    let error = null;
    try {
        pendingWrites.clear();
        for (const reader of pendingCycleOutputs.values()) {
            try {
                reader.release();
            } catch (releaseError) {
                error ??= formatBrowserError(releaseError);
            }
        }
        pendingCycleOutputs.clear();
        if (graph !== undefined) await graph.dispose();
    } catch (disposeError) {
        error ??= formatBrowserError(disposeError);
    } finally {
        graph = undefined;
        module = undefined;
        ports.clear();
        self.postMessage({type: "disposed", error});
        close();
    }
}

function publishCycleOutputs(cycleOutputs) {
    const cycleId = nextCycleId++;
    const reader = cycleOutputs.retain();
    pendingCycleOutputs.set(cycleId, reader);
    try {
        const frames = [];
        const transfer = [];
        for (const frame of reader.frames) {
            const type = frame.type;
            const value = frame.valid
                ? encodeSinkValue(type, frame.value, transfer, graph.codecs)
                : undefined;
            frames.push({adaptor: frame.adaptor, name: frame.name, id: frame.id,
                         type, valid: frame.valid, value});
        }
        self.postMessage({type: "cycle_outputs", cycleId, time: reader.time, frames}, transfer);
    } catch (error) {
        pendingCycleOutputs.delete(cycleId);
        reader.release();
        throw error;
    }
}

function releaseCycleOutputs(cycleId) {
    const reader = pendingCycleOutputs.get(cycleId);
    if (reader !== undefined) {
        pendingCycleOutputs.delete(cycleId);
        reader.release();
    }
    self.postMessage({type: "cycle_outputs_released", cycleId});
}

let nextCycleId = 1;
