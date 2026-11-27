import {createBrowserCodecRegistry, decodeQueueValue, encodeQueueValue, loadBrowserCodecModules,
        validateBrowserCodecs, createBrowserValue, releaseBrowserValueUses, typedValue, formatBrowserError,
        requireSigned64} from "./codec.mjs";

export {typedValue};

const defaultTime = () => BigInt(Math.floor((performance.timeOrigin + performance.now()) * 1000));

function serviceStreams(adaptors) {
    return [...adaptors.values()].filter(adaptor => adaptor.role === "client" || adaptor.role === "implementation")
        .map(adaptor => Object.freeze({
            key: adaptor.key,
            contract: adaptor.contract,
            role: adaptor.role,
            arguments: adaptor.arguments,
            requests: adaptor.role === "client" ? adaptor.queues : adaptor.sinks,
            results: adaptor.role === "client" ? adaptor.sinks : adaptor.queues,
        }));
}

function buildAdaptorMaps(graph, descriptions, ports) {
    const adaptors = new Map(descriptions.map(description => [description.key, {
        key: description.key,
        contract: description.contract,
        role: description.role ?? "",
        config: description.config,
        arguments: new Map((description.arguments ?? []).map(({name, type, value}) => [name, {type, value}])),
        queues: new Map(),
        sinks: new Map(),
    }]));
    const queues = new Map();
    const sinks = new Map();
    for (const description of ports) {
        const key = `${description.adaptor}\u0000${description.name}`;
        const adaptor = adaptors.get(description.adaptor);
        if (description.direction === "queue") {
            const port = new QueuePort(graph, description);
            queues.set(key, port);
            adaptor.queues.set(description.name, port);
        } else {
            const port = new SinkPort(graph, description);
            sinks.set(key, port);
            adaptor.sinks.set(description.name, port);
        }
    }
    return {adaptors, queues, sinks};
}

export class CycleOutputs {
    constructor(graph, id, time, frames) {
        this.time = time;
        this.frames = Object.freeze(frames);
        this._graph = graph;
        this._id = id;
        this._retained = 0;
        this._dispatching = true;
        this._released = false;
    }

    retain() {
        if (this._released) {
            throw new Error("cycle outputs have already been released");
        }
        this._retained += 1;
        return new CycleOutputsReader(this);
    }

    release() {
        if (this._retained === 0) {
            throw new Error("cycle outputs have no retained ownership");
        }
        this._retained -= 1;
        this._releaseIfUnused();
    }

    _finishDispatch() {
        this._dispatching = false;
        this._releaseIfUnused();
    }

    _releaseIfUnused() {
        if (!this._dispatching && this._retained === 0 && !this._released) {
            this._released = true;
            this._graph._releaseCycleOutputs(this._id);
        }
    }
}

export class CycleOutputsReader {
    constructor(cycleOutputs) {
        this._cycleOutputs = cycleOutputs;
        this._released = false;
    }

    get time() {
        this._requireOpen();
        return this._cycleOutputs.time;
    }

    get frames() {
        this._requireOpen();
        return this._cycleOutputs.frames;
    }

    retain() {
        this._requireOpen();
        return this._cycleOutputs.retain();
    }

    release() {
        this._requireOpen();
        this._released = true;
        const cycleOutputs = this._cycleOutputs;
        this._cycleOutputs = null;
        cycleOutputs.release();
    }

    _requireOpen() {
        if (this._released) throw new Error("cycle outputs reader has already been released");
    }
}

export class QueuePort {
    constructor(graph, description) {
        this.graph = graph;
        this.id = description.id;
        this.adaptor = description.adaptor;
        this.name = description.name;
        this.type = description.type;
        this.mode = description.mode;
    }

    isOpen() {
        return this.graph._queueIsOpen(this.id);
    }

    write(value) {
        return this.graph._write(this, value);
    }

    writeBatch(values) {
        return this.graph._writeBatch(this, values);
    }

    skip() {
        return this.graph._writeChange(this.id, "skip");
    }

    invalidate() {
        return this.graph._writeChange(this.id, "invalidate");
    }
}

export class SinkPort {
    constructor(graph, description) {
        this.graph = graph;
        this.id = description.id;
        this.adaptor = description.adaptor;
        this.name = description.name;
        this.type = description.type;
        this.listeners = new Set();
    }

    subscribeCycleOutputs(listener) {
        if (typeof listener !== "function") {
            throw new TypeError("sink cycle outputs listener must be a function");
        }
        this.listeners.add(listener);
        return () => this.listeners.delete(listener);
    }

    _publishCycleOutputs(cycleOutputs, frame) {
        for (const listener of this.listeners) {
            try {
                listener(cycleOutputs, frame);
            } catch (error) {
                this.graph._notifyError(error);
            }
        }
    }
}

export class Graph {
    constructor({graphName, moduleUrl, workerUrl = new URL("./worker.mjs", import.meta.url), codecModules = [],
                 transportModules = [], cycleBudget = 128}) {
        if (typeof graphName !== "string" || graphName.length === 0) {
            throw new TypeError("graphName must be a non-empty string");
        }
        this.graphName = graphName;
        this.moduleUrl = String(moduleUrl ?? new URL("./hg_browser_wasm.mjs", import.meta.url));
        this.workerUrl = workerUrl;
        this.codecModules = [...codecModules];
        this.transportModules = [...transportModules];
        if (!Number.isSafeInteger(cycleBudget) || cycleBudget < 1 || cycleBudget > 0xffffffff) {
            throw new RangeError("cycleBudget must be a positive wasm32 integer");
        }
        this.cycleBudget = cycleBudget;
        this.codecs = createBrowserCodecRegistry();
        this.initPromise = null;
        this.initAttempted = false;
        this.worker = null;
        this.adaptors = new Map();
        this.queues = new Map();
        this.sinks = new Map();
        this.cycleOutputsListeners = new Set();
        this.errorListeners = new Set();
        this.pendingWrites = new Map();
        this.pendingStatuses = new Map();
        this.pendingCycleOutputs = new Set();
        this.pendingStops = new Map();
        this.nextRequestId = 1;
        this.initialized = null;
        this.started = false;
        this.starting = false;
        this.startPromise = null;
        this.stopPromise = null;
        this.stopped = false;
        this.disposed = false;
        this.disposePromise = null;
    }

    get services() {
        return serviceStreams(this.adaptors);
    }

    init() {
        if (this.initAttempted || this.worker !== null) {
            throw new Error("graph has already been initialized");
        }
        if (this.disposed) throw new Error("graph has been disposed");
        this.initAttempted = true;
        this.initPromise = (async () => {
            try {
                await loadBrowserCodecModules(this.codecModules, this.codecs);
                if (this.disposed) throw new Error("graph initialization was cancelled");
                this.worker = new Worker(this.workerUrl, {type: "module"});
                this.initialized = new Promise((resolve, reject) => {
                    this._initializedResolve = resolve;
                    this._initializedReject = reject;
                });
                this.worker.addEventListener("message", event => this._receive(event.data));
                this.worker.addEventListener("error", event => this._fail(event.error ?? new Error(event.message)));
                this.worker.postMessage({type: "initialize", graphName: this.graphName, moduleUrl: this.moduleUrl,
                                         codecModules: this.codecModules, transportModules: this.transportModules,
                                         cycleBudget: this.cycleBudget});
                await this.initialized;
                return this;
            } catch (error) {
                this.worker?.terminate();
                this.worker = null;
                this.initAttempted = this.disposed;
                throw error;
            } finally {
                this.initPromise = null;
            }
        })();
        return this.initPromise;
    }

    async start(time = defaultTime()) {
        time = requireSigned64(time, "graph start time");
        if (this.initPromise !== null) await this.initPromise;
        if (this.stopPromise !== null) await this.stopPromise;
        if (this.worker === null || this.initialized === null) {
            throw new Error("initialize the graph before starting it");
        }
        if (this.disposed || this.stopped) {
            throw new Error("graph has been stopped");
        }
        if (this.started || this.starting) {
            throw new Error("graph has already started");
        }
        const requestId = this.nextRequestId++;
        this.starting = true;
        this.startPromise = new Promise((resolve, reject) => {
            this._startResolve = resolve;
            this._startReject = reject;
        });
        try {
            this.worker.postMessage({type: "start", requestId, time});
            await this.startPromise;
            if (this.disposed || this.stopped) throw new Error("graph was stopped while starting");
            this.started = true;
            return this;
        } finally {
            this.starting = false;
            this.startPromise = null;
        }
    }

    queue(adaptor, name) {
        const port = this.queues.get(`${adaptor}\u0000${name}`);
        if (port === undefined) {
            throw new RangeError(`queue port ${adaptor}.${name} was not declared`);
        }
        return port;
    }

    sink(adaptor, name) {
        const port = this.sinks.get(`${adaptor}\u0000${name}`);
        if (port === undefined) {
            throw new RangeError(`sink port ${adaptor}.${name} was not declared`);
        }
        return port;
    }

    onCycleOutputs(listener) {
        this.cycleOutputsListeners.add(listener);
        return () => this.cycleOutputsListeners.delete(listener);
    }

    onError(listener) {
        this.errorListeners.add(listener);
        return () => this.errorListeners.delete(listener);
    }

    async stop() {
        this.stopped = true;
        if (this.stopPromise !== null) return this.stopPromise;
        if (this.worker === null || (!this.started && !this.starting) || this.disposed) return;
        const requestId = this.nextRequestId++;
        const startPromise = this.startPromise;
        this.stopPromise = new Promise((resolve, reject) => {
            this.pendingStops.set(requestId, {resolve, reject});
        });
        try {
            this.worker.postMessage({type: "stop", requestId});
            await this.stopPromise;
            await startPromise?.catch(() => {});
            this.started = false;
        } finally {
            this.pendingStops.delete(requestId);
            this.stopPromise = null;
        }
    }

    dispose() {
        if (this.disposePromise !== null) {
            return this.disposePromise;
        }
        this.disposed = true;
        this.stopped = true;
        this._startReject?.(new Error("graph was disposed"));
        this._startResolve = undefined;
        this._startReject = undefined;
        if (this.worker !== null && this._initializedResolve !== undefined) {
            this._initializedReject?.(new Error("graph was disposed during initialization"));
            this._initializedResolve = undefined;
            this._initializedReject = undefined;
            this.worker.terminate();
            this.worker = null;
            this.disposePromise = this.initPromise?.catch(() => {}).then(() => {}) ?? Promise.resolve();
            return this.disposePromise;
        }
        if (this.worker === null) {
            this._initializedReject?.(new Error("graph was disposed during initialization"));
            this._initializedResolve = undefined;
            this._initializedReject = undefined;
            this.disposePromise = this.initPromise?.catch(() => {}).then(() => {}) ?? Promise.resolve();
            return this.disposePromise;
        }
        this.disposePromise = new Promise((resolve, reject) => {
            this._disposeResolve = resolve;
            this._disposeReject = reject;
        });
        this.worker.postMessage({type: "dispose"});
        for (const pending of this.pendingWrites.values()) {
            pending.rejectReady(new Error("graph was disposed"));
            pending.rejectResult?.(new Error("graph was disposed"));
        }
        this.pendingWrites.clear();
        for (const resolve of this.pendingStatuses.values()) {
            resolve(false);
        }
        this.pendingStatuses.clear();
        for (const pending of this.pendingStops.values()) pending.reject(new Error("graph was disposed"));
        this.pendingStops.clear();
        return this.disposePromise;
    }

    _queueIsOpen(portId) {
        if (this.worker === null || this.disposed || this.stopped) {
            return Promise.resolve(false);
        }
        const requestId = this.nextRequestId++;
        return new Promise(resolve => {
            this.pendingStatuses.set(requestId, resolve);
            this.worker.postMessage({type: "queue_status", requestId, portId});
        });
    }

    async _write(port, value) {
        if (this.worker === null || this.disposed || this.stopped) {
            return false;
        }
        const requestId = this.nextRequestId++;
        let resolveReady;
        let rejectReady;
        const ready = new Promise((resolve, reject) => {
            resolveReady = resolve;
            rejectReady = reject;
        });
        const pending = {resolveReady, rejectReady, resolveResult: null, rejectResult: null};
        this.pendingWrites.set(requestId, pending);
        this.worker.postMessage({type: "write_check", requestId, portId: port.id});

        if (!(await ready)) {
            this.pendingWrites.delete(requestId);
            return false;
        }

        try {
            const transfer = [];
            const messageValue = encodeQueueValue(port.type, value, transfer, this.codecs);

            const result = new Promise((resolve, reject) => {
                pending.resolveResult = resolve;
                pending.rejectResult = reject;
            });
            this.worker.postMessage({type: "write_data", requestId, portId: port.id, value: messageValue},
                                    transfer);
            return result;
        } catch (error) {
            this.worker.postMessage({type: "write_cancel", requestId});
            this.pendingWrites.delete(requestId);
            throw error;
        }
    }

    async _writeBatch(port, values) {
        if (!Array.isArray(values)) {
            throw new TypeError("queue writeBatch values must be an array");
        }
        if (this.worker === null || this.disposed || this.stopped) {
            return values.map(() => false);
        }
        const requestId = this.nextRequestId++;
        let resolveReady;
        let rejectReady;
        const ready = new Promise((resolve, reject) => {
            resolveReady = resolve;
            rejectReady = reject;
        });
        const pending = {resolveReady, rejectReady, resolveResult: null, rejectResult: null};
        this.pendingWrites.set(requestId, pending);
        this.worker.postMessage({type: "write_check", requestId, portId: port.id});
        if (!(await ready)) {
            this.pendingWrites.delete(requestId);
            return values.map(() => false);
        }

        try {
            const transfer = [];
            const messageValues = values.map(value => encodeQueueValue(port.type, value, transfer, this.codecs));
            const result = new Promise((resolve, reject) => {
                pending.resolveResult = resolve;
                pending.rejectResult = reject;
            });
            this.worker.postMessage({type: "write_batch", requestId, portId: port.id, values: messageValues},
                                    transfer);
            return result;
        } catch (error) {
            this.worker.postMessage({type: "write_cancel", requestId});
            this.pendingWrites.delete(requestId);
            throw error;
        }
    }

    async _writeChange(portId, operation) {
        if (this.worker === null || this.disposed || this.stopped) {
            return false;
        }
        const requestId = this.nextRequestId++;
        const result = new Promise((resolve, reject) => {
            this.pendingWrites.set(requestId, {resolveReady: () => {}, rejectReady: reject,
                                               resolveResult: resolve, rejectResult: reject});
        });
        this.worker.postMessage({type: "write_change", requestId, portId, operation});
        return result;
    }

    _releaseCycleOutputs(cycleId) {
        if (!this.pendingCycleOutputs.has(cycleId)) return;
        if (this.worker === null) {
            this.pendingCycleOutputs.delete(cycleId);
            return;
        }
        this.worker.postMessage({type: "release_cycle_outputs", cycleId});
    }

    _receive(message) {
        if (message.type === "initialized") {
            this._buildAdaptors(message.adaptors, message.ports);
            this._initializedResolve(this);
            this._initializedResolve = undefined;
            return;
        }
        if (message.type === "started") {
            if (this._startResolve !== undefined) {
                if (message.error !== null) {
                    this._startReject(new Error(message.error));
                } else {
                    this._startResolve(this);
                }
                this._startResolve = undefined;
                this._startReject = undefined;
            }
            return;
        }
        if (message.type === "stopped") {
            const pending = this.pendingStops.get(message.requestId);
            if (pending !== undefined) {
                this.pendingStops.delete(message.requestId);
                if (message.error !== null) pending.reject(new Error(message.error));
                else pending.resolve();
            }
            return;
        }
        if (message.type === "queue_status") {
            const resolve = this.pendingStatuses.get(message.requestId);
            if (resolve !== undefined) {
                this.pendingStatuses.delete(message.requestId);
                resolve(message.open);
            }
            return;
        }
        if (message.type === "write_ready") {
            const pending = this.pendingWrites.get(message.requestId);
            if (pending !== undefined) {
                pending.resolveReady(message.open);
                if (!message.open) {
                    this.pendingWrites.delete(message.requestId);
                }
            }
            return;
        }
        if (message.type === "write_result") {
            const pending = this.pendingWrites.get(message.requestId);
            if (pending !== undefined) {
                this.pendingWrites.delete(message.requestId);
                if (message.error !== null) {
                    pending.rejectResult(new Error(message.error));
                } else {
                    pending.resolveResult(message.written);
                }
            }
            return;
        }
        if (message.type === "cycle_outputs") {
            this.pendingCycleOutputs.add(message.cycleId);
            let frames;
            try {
                frames = message.frames.map(frame => ({...frame,
                    value: frame.valid ? decodeQueueValue(frame.type, frame.value, this.codecs) : undefined,
                }));
            } catch (error) {
                this._releaseCycleOutputs(message.cycleId);
                this._notifyError(error);
                return;
            }
            const cycleOutputs = new CycleOutputs(this, message.cycleId, message.time, frames);
            try {
                for (const frame of cycleOutputs.frames) {
                    try {
                        this.sinks.get(`${frame.adaptor}\u0000${frame.name}`)?._publishCycleOutputs(cycleOutputs, frame);
                    } catch (error) {
                        this._notifyError(error);
                    }
                }
                for (const listener of this.cycleOutputsListeners) {
                    try {
                        listener(cycleOutputs);
                    } catch (error) {
                        this._notifyError(error);
                    }
                }
            } finally {
                cycleOutputs._finishDispatch();
            }
            return;
        }
        if (message.type === "cycle_outputs_released") {
            this.pendingCycleOutputs.delete(message.cycleId);
            return;
        }
        if (message.type === "disposed") {
            this.worker.terminate();
            this.worker = null;
            this.pendingCycleOutputs.clear();
            if (message.error !== null) this._disposeReject?.(new Error(message.error));
            else this._disposeResolve?.();
            this._disposeResolve = undefined;
            this._disposeReject = undefined;
            return;
        }
        if (message.type === "error") {
            this._fail(new Error(message.message));
        }
    }

    _buildAdaptors(descriptions, ports) {
        for (const port of ports) validateBrowserCodecs(port.type, this.codecs);
        Object.assign(this, buildAdaptorMaps(this, descriptions, ports));
    }

    _fail(error) {
        this._initializedReject?.(error);
        this._initializedReject = undefined;
        this._startReject?.(error);
        this._startReject = undefined;
        for (const pending of this.pendingWrites.values()) {
            pending.rejectReady(error);
            pending.rejectResult?.(error);
        }
        this.pendingWrites.clear();
        for (const resolve of this.pendingStatuses.values()) {
            resolve(false);
        }
        this.pendingStatuses.clear();
        for (const pending of this.pendingStops.values()) pending.reject(error);
        this.pendingStops.clear();
        this.started = false;
        for (const listener of this.errorListeners) {
            try {
                listener(error);
            } catch {
                // Error listeners cannot interrupt resource release.
            }
        }
    }

    _notifyError(error) {
        for (const listener of this.errorListeners) {
            try {
                listener(error instanceof Error ? error : new Error(String(error)));
            } catch {
                // Error listeners cannot interrupt cycle outputs dispatch.
            }
        }
    }
}

class LocalValueTable {
    constructor(module, native, isDisposed, onValueChange) {
        this.module = module;
        this.native = native;
        this.isDisposed = isDisposed;
        this.onValueChange = onValueChange;
    }

    reserveBytes(capacity) {
        return this._reserve(capacity, "bytes");
    }

    reserveString(capacity) {
        return this._reserve(capacity, "string");
    }

    _reserve(capacity, category) {
        if (this.isDisposed()) throw new Error("graph has been disposed");
        const label = category === "bytes" ? "byte" : "string";
        if (!Number.isSafeInteger(capacity) || capacity < 0 || capacity > 0xffffffff) {
            throw new RangeError(`${label} reservation capacity must be a non-negative wasm32 integer`);
        }
        const reserve = category === "bytes" ? this.native.reserveBytes : this.native.reserveString;
        let handle;
        try {
            handle = reserve.call(this.native, capacity);
        } catch (error) {
            throw new Error(formatBrowserError(error, this.module));
        }
        this.onValueChange(1);

        let bytes;
        try {
            const heap = this.module.HEAPU8;
            if (!Number.isSafeInteger(handle.pointer) || !Number.isSafeInteger(handle.capacity) ||
                handle.pointer < 0 || handle.capacity < 0 || handle.pointer > heap.length ||
                handle.capacity > heap.length - handle.pointer) {
                throw new RangeError(`${label} reservation is outside the wasm heap`);
            }
            bytes = heap.subarray(handle.pointer, handle.pointer + handle.capacity);
        } catch (error) {
            this.native.release(handle.slot);
            this.onValueChange(-1);
            throw error;
        }

        let released = false;
        return {
            bytes,
            seal: (length = capacity) => {
                if (released) throw new Error(`${label} reservation is no longer writable`);
                if (!Number.isSafeInteger(length) || length < 0 || length > handle.capacity) {
                    throw new RangeError(`sealed ${label} length exceeds its reservation`);
                }
                const seal = category === "bytes" ? this.native.sealBytes : this.native.sealString;
                try {
                    seal.call(this.native, handle.slot, length);
                } catch (error) {
                    throw new Error(formatBrowserError(error, this.module));
                }
                const value = createBrowserValue(this.native, handle.slot, () => {
                    this.onValueChange(-1);
                });
                released = true;
                return value;
            },
            release: () => {
                if (released) return false;
                released = true;
                const result = this.native.release(handle.slot);
                this.onValueChange(-1);
                return result;
            },
        };
    }
}

export class LocalGraph {
    constructor(module, graphName, {codecModules = [], transportModules = [], cycleBudget = 128} = {}) {
        if (typeof graphName !== "string" || graphName.length === 0) {
            throw new TypeError("graphName must be a non-empty string");
        }
        this.module = module;
        this.graphName = graphName;
        this.codecModules = [...codecModules];
        this.transportModules = [...transportModules];
        if (!Number.isSafeInteger(cycleBudget) || cycleBudget < 1 || cycleBudget > 0xffffffff) {
            throw new RangeError("cycleBudget must be a positive wasm32 integer");
        }
        this.cycleBudget = cycleBudget;
        this.codecs = createBrowserCodecRegistry();
        this.host = null;
        this.values = null;
        this.initPromise = null;
        this.initAttempted = false;
        this.adaptors = new Map();
        this.queues = new Map();
        this.sinks = new Map();
        this.sinksById = new Map();
        this.cycleOutputsListeners = new Set();
        this.errorListeners = new Set();
        this.transportCleanups = [];
        this.pendingCycleOutputHandles = new Map();
        this.activeInputValues = 0;
        this.nextCycleId = 1;
        this.started = false;
        this.starting = false;
        this.startPromise = null;
        this.startController = null;
        this.stopPromise = null;
        this.disposed = false;
        this.stopped = false;
        this.disposePromise = null;
        this._hostDisposed = false;
        this.evaluationTimer = null;
        this.evaluationDeadline = null;
        this.evaluationImmediatePending = false;
        this.evaluationChannel = typeof MessageChannel === "function" ? new MessageChannel() : null;
        if (this.evaluationChannel !== null) {
            this.evaluationChannel.port1.onmessage = () => {
                if (!this.evaluationImmediatePending || this.stopped || this.disposed) return;
                this.evaluationImmediatePending = false;
                this.evaluationDeadline = null;
                this._evaluate();
            };
        }
    }

    get services() {
        return serviceStreams(this.adaptors);
    }

    init() {
        if (this.initAttempted || this.host !== null) throw new Error("local graph has already been initialized");
        if (this.disposed) throw new Error("local graph has been disposed");
        this.initAttempted = true;
        this.initPromise = (async () => {
            try {
                this.module = await (typeof this.module === "function" ? this.module() : this.module);
                if (this.disposed) throw new Error("local graph initialization was cancelled");
                await loadBrowserCodecModules(this.codecModules, this.codecs);
                if (this.disposed) throw new Error("local graph initialization was cancelled");
                this.host = this.module.createGraph(this.graphName);
                this.nativeValues = this.host.values();
                this.values = new LocalValueTable(this.module, this.nativeValues, () => this.disposed, delta => {
                    this.activeInputValues += delta;
                    this._deleteValuesIfUnused();
                });
                const adaptors = this.host.adaptors();
                const ports = this.host.ports();
                for (const port of ports) validateBrowserCodecs(port.type, this.codecs);
                this._buildAdaptors(adaptors, ports);
                return this;
            } catch (error) {
                if (this.host !== null) {
                    this.host.dispose();
                    this.host.delete();
                    this.host = null;
                }
                this.nativeValues?.delete();
                this.nativeValues = null;
                this.values = null;
                this.initAttempted = this.disposed;
                throw new Error(formatBrowserError(error, this.module));
            } finally {
                this.initPromise = null;
            }
        })();
        return this.initPromise;
    }

    queue(adaptor, name) {
        const port = this.queues.get(`${adaptor}\u0000${name}`);
        if (port === undefined) throw new RangeError(`queue port ${adaptor}.${name} was not declared`);
        return port;
    }

    sink(adaptor, name) {
        const port = this.sinks.get(`${adaptor}\u0000${name}`);
        if (port === undefined) throw new RangeError(`sink port ${adaptor}.${name} was not declared`);
        return port;
    }

    onCycleOutputs(listener) {
        this.cycleOutputsListeners.add(listener);
        return () => this.cycleOutputsListeners.delete(listener);
    }

    onError(listener) {
        this.errorListeners.add(listener);
        return () => this.errorListeners.delete(listener);
    }

    async start(time = defaultTime()) {
        time = requireSigned64(time, "graph start time");
        if (this.initPromise !== null) await this.initPromise;
        if (this.disposed) throw new Error("local graph has been disposed");
        if (this.stopped) throw new Error("local graph has been stopped");
        if (this.host === null) {
            throw new Error("initialize the local graph before starting it");
        }
        if (this.started || this.starting) throw new Error("graph has already started");
        this.starting = true;
        const controller = new AbortController();
        this.startController = controller;
        const startupCleanups = [];
        this.startPromise = (async () => {
            try {
                await this._attachTransports(controller.signal, startupCleanups);
                if (controller.signal.aborted) {
                    throw new Error("local graph start was cancelled");
                }
                this.host.setWakeup(() => this._scheduleEvaluation(0));
                const error = this.host.start(time);
                if (error !== null) throw new Error(error);
                this.transportCleanups = startupCleanups.splice(0);
                this.started = true;
                this._scheduleEvaluation(0);
                return this;
            } catch (error) {
                controller.abort();
                this.host?.setWakeup(null);
                await this._runTransportCleanups(startupCleanups);
                throw error;
            } finally {
                if (!this.started) this.startController = null;
                this.starting = false;
                this.startPromise = null;
            }
        })();
        return this.startPromise;
    }

    stop() {
        if (this.stopPromise !== null) return this.stopPromise;
        this.stopped = true;
        this._cancelEvaluation();
        this._closeEvaluationChannel();
        const starting = this.startPromise;
        this.stopPromise = (async () => {
            await starting?.catch(() => {});
            if (this.started) {
                this.host.setWakeup(null);
                this.host.stop();
                this.started = false;
            }
            await this._runTransportCleanups(this.transportCleanups.splice(0));
            this.startController = null;
        })();
        this.startController?.abort();
        return this.stopPromise;
    }

    dispose() {
        if (this.disposePromise !== null) return this.disposePromise;
        this.disposed = true;
        this.disposePromise = Promise.resolve().then(async () => {
            const stopping = this.stop();
            await this.initPromise?.catch(() => {});
            let failure;
            try {
                await stopping;
            } catch (error) {
                failure = error;
            }
            const host = this.host;
            this.host = null;
            if (host !== null) {
                try {
                    host.dispose();
                } catch (error) {
                    failure ??= error;
                }
                try {
                    host.delete();
                } catch (error) {
                    failure ??= error;
                }
            }
            this._hostDisposed = true;
            this._deleteValuesIfUnused();
            if (failure !== undefined) throw failure;
        });
        return this.disposePromise;
    }

    _queueIsOpen(portId) {
        return !this.disposed && !this.stopped && this.host !== null && this.host.queueIsOpen(portId);
    }

    async _write(port, value) {
        if (!this._queueIsOpen(port.id)) return false;
        const valueUses = [];
        try {
            const messageValue = encodeQueueValue(port.type, value, null, this.codecs, this.nativeValues, valueUses);
            return this._writePrepared(port.id, messageValue);
        } finally {
            releaseBrowserValueUses(valueUses);
        }
    }

    _writePrepared(portId, messageValue) {
        if (!this._queueIsOpen(portId)) return false;
        const result = this.host.writeJsResult(portId, messageValue);
        if (result.error !== null) throw new Error(result.error);
        const written = result.written;
        if (written) this._scheduleEvaluation(0);
        return written;
    }

    async _writeBatch(port, values) {
        if (!Array.isArray(values)) throw new TypeError("queue writeBatch values must be an array");
        if (!this._queueIsOpen(port.id)) return values.map(() => false);
        const results = [];
        for (const value of values) {
            const valueUses = [];
            try {
                const messageValue = encodeQueueValue(port.type, value, null, this.codecs,
                                                       this.nativeValues, valueUses);
                results.push(this._writePrepared(port.id, messageValue));
            } finally {
                releaseBrowserValueUses(valueUses);
            }
        }
        return results;
    }

    async _writeChange(portId, operation) {
        if (!this._queueIsOpen(portId)) return false;
        let written;
        try {
            written = operation === "skip" ? this.host.writeSkip(portId)
                                      : this.host.writeInvalidation(portId);
        } catch (error) {
            throw new Error(formatBrowserError(error, this.module));
        }
        if (written) this._scheduleEvaluation(0);
        return written;
    }

    _releaseCycleOutputs(cycleId) {
        const pending = this.pendingCycleOutputHandles.get(cycleId);
        this.pendingCycleOutputHandles.delete(cycleId);
        if (pending !== undefined) {
            pending.released = true;
            for (const handle of pending.handles) this.nativeValues.release(handle.slot);
            pending.nativeCycleOutputs.delete();
        }
        if (this.started) this._scheduleEvaluation(0);
        this._deleteValuesIfUnused();
    }

    _buildAdaptors(descriptions, ports) {
        const maps = buildAdaptorMaps(this, descriptions, ports);
        this.adaptors = maps.adaptors;
        this.queues = maps.queues;
        this.sinks = maps.sinks;
        for (const port of this.sinks.values()) this.sinksById.set(port.id, port);
    }

    async _attachTransports(signal, cleanups) {
        for (const specifier of this.transportModules) {
            const loaded = await import(specifier);
            if (signal.aborted) throw new Error("local graph start was cancelled");
            if (typeof loaded.attach !== "function") {
                throw new TypeError(`transport module ${specifier} must export attach(graph)`);
            }
            const cleanup = await loaded.attach(this, signal);
            if (cleanup !== undefined && typeof cleanup !== "function") {
                throw new TypeError(`transport module ${specifier} attach(graph) must return a cleanup function`);
            }
            if (signal.aborted) {
                if (cleanup) await cleanup();
                throw new Error("local graph start was cancelled");
            }
            if (cleanup) cleanups.push(cleanup);
        }
    }

    async _runTransportCleanups(cleanups) {
        let failure;
        for (const cleanup of cleanups.reverse()) {
            try {
                await cleanup();
            } catch (error) {
                failure ??= error;
            }
        }
        if (failure !== undefined) throw failure;
    }

    _scheduleEvaluation(delay) {
        if (!this.started || this.stopped || this.disposed) return;
        const boundedDelay = Math.max(0, Math.min(delay, 2147483647));
        const deadline = performance.now() + boundedDelay;
        if (this.evaluationImmediatePending && this.evaluationDeadline <= deadline) return;
        if (this.evaluationTimer !== null && this.evaluationDeadline <= deadline) return;
        clearTimeout(this.evaluationTimer);
        this.evaluationDeadline = deadline;
        this.evaluationTimer = null;
        if (boundedDelay === 0 && this.evaluationChannel !== null) {
            this.evaluationImmediatePending = true;
            this.evaluationChannel.port2.postMessage(undefined);
            return;
        }
        this.evaluationImmediatePending = false;
        this.evaluationTimer = setTimeout(() => {
            this.evaluationTimer = null;
            this.evaluationImmediatePending = false;
            this.evaluationDeadline = null;
            this._evaluate();
        }, boundedDelay);
    }

    _cancelEvaluation() {
        clearTimeout(this.evaluationTimer);
        this.evaluationTimer = null;
        this.evaluationDeadline = null;
        this.evaluationImmediatePending = false;
    }

    _closeEvaluationChannel() {
        if (this.evaluationChannel === null) return;
        this.evaluationChannel.port1.onmessage = null;
        this.evaluationChannel.port1.close();
        this.evaluationChannel.port2.close();
        this.evaluationChannel = null;
    }

    _evaluate() {
        this.evaluationTimer = null;
        this.evaluationDeadline = null;
        if (!this.started || this.stopped || this.disposed) return;
        try {
            const result = this.host.evaluate(defaultTime(), this.cycleBudget);
            for (const cycleOutputs of result.outputs) this._publishCycleOutputs(cycleOutputs);
            if (result.error !== null) {
                this.host.setWakeup(null);
                this._notifyError(new Error(result.error));
                void this.stop().catch(error => this._notifyError(error));
                return;
            }
            if (result.outputPressure) return;
            if (result.cycles === this.cycleBudget) {
                this._scheduleEvaluation(0);
                return;
            }
            if (result.nextDeadline !== null) {
                const delay = Number(result.nextDeadline - defaultTime()) / 1000;
                this._scheduleEvaluation(Math.max(0, delay));
            }
        } catch (error) {
            this._notifyError(new Error(formatBrowserError(error, this.module)));
            void this.stop().catch(stopError => this._notifyError(stopError));
        }
    }

    _publishCycleOutputs(nativeCycleOutputs) {
        const cycleId = this.nextCycleId++;
        const frames = [];
        const handles = [];
        let pending;
        try {
            for (let index = 0; index < nativeCycleOutputs.frameCount(); index += 1) {
                const frame = nativeCycleOutputs.frame(index);
                try {
                    const sink = this.sinksById.get(frame.target());
                    if (sink === undefined) throw new Error(`unknown output sink target ${frame.target()}`);
                    const read = frame.read(this.nativeValues);
                    handles.push(...(read.handles ?? []));
                    frames.push({adaptor: sink.adaptor, name: sink.name, id: sink.id,
                                 type: read.type, valid: read.valid,
                                 value: read.valid ? decodeQueueValue(read.type, read.value, this.codecs) : undefined});
                } finally {
                    frame.delete();
                }
            }
            pending = {handles, nativeCycleOutputs, released: false};
            this.pendingCycleOutputHandles.set(cycleId, pending);
            const cycleOutputs = new CycleOutputs(this, cycleId, nativeCycleOutputs.evaluationTime(), frames);
            try {
                for (const frame of cycleOutputs.frames) {
                    try {
                        this.sinks.get(`${frame.adaptor}\u0000${frame.name}`)?._publishCycleOutputs(cycleOutputs, frame);
                    } catch (error) {
                        this._notifyError(error);
                    }
                }
                for (const listener of this.cycleOutputsListeners) {
                    try {
                        listener(cycleOutputs);
                    } catch (error) {
                        this._notifyError(error);
                    }
                }
            } finally {
                cycleOutputs._finishDispatch();
            }
        } catch (error) {
            if (pending === undefined) {
                for (const handle of handles) this.nativeValues.release(handle.slot);
            } else if (!pending.released) {
                this.pendingCycleOutputHandles.delete(cycleId);
                pending.released = true;
                for (const handle of handles) this.nativeValues.release(handle.slot);
                nativeCycleOutputs.delete();
            }
            this._notifyError(new Error(formatBrowserError(error, this.module)));
        } finally {
            if (pending === undefined) nativeCycleOutputs.delete();
        }
    }

    _notifyError(error) {
        for (const listener of this.errorListeners) {
            try {
                listener(error instanceof Error ? error : new Error(String(error)));
            } catch {
                // Error listeners cannot interrupt resource release.
            }
        }
    }

    _deleteValuesIfUnused() {
        if (this.disposed && this._hostDisposed && this.pendingCycleOutputHandles.size === 0 &&
            this.activeInputValues === 0 && this.nativeValues !== null) {
            this.nativeValues?.delete();
            this.nativeValues = null;
        }
    }
}

export function createLocalGraph(module, graphName, options = {}) {
    return new LocalGraph(module, graphName, options);
}
