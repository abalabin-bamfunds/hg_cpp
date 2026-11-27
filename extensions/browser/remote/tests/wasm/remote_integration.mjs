import {Graph, createLocalGraph} from "./api.mjs";
import createModule from "./hg_browser_remote_wasm_integration.mjs";

function trackWebSockets(target) {
    const metrics = {sockets: [], closes: []};
    const WebSocketConstructor = target.WebSocket;
    target.WebSocket = class extends WebSocketConstructor {
        constructor(...args) {
            if (metrics.blockNewSocketCreation) {
                metrics.blockedSocketConstructions = (metrics.blockedSocketConstructions ?? 0) + 1;
                throw new Error("test blocked WebSocket construction");
            }
            super(...args);
            metrics.sockets.push(this);
            this.__hgRemoteDropNextMessage = false;
            this.__hgRemoteCloseAfterNextMessage = false;
            this.__hgRemoteBufferedAmount = undefined;
        }

        get bufferedAmount() {
            return this.__hgRemoteBufferedAmount ?? super.bufferedAmount;
        }

        get onmessage() {
            return this.__hgRemoteMessageHandler ?? null;
        }

        set onmessage(handler) {
            this.__hgRemoteMessageHandler = handler;
            super.onmessage = handler === null ? null : event => this.__hgRemoteHandleMessage(handler, event);
        }

        get onclose() {
            return this.__hgRemoteCloseHandler ?? null;
        }

        set onclose(handler) {
            this.__hgRemoteCloseHandler = handler;
            super.onclose = handler;
        }

        __hgRemoteHandleMessage(handler, event) {
            if (this.__hgRemoteDropNextMessage) {
                this.__hgRemoteDropNextMessage = false;
                this.__hgRemoteClose("test dropped a remote reply");
                return;
            }
            handler(event);
            if (this.__hgRemoteCloseAfterNextMessage) {
                this.__hgRemoteCloseAfterNextMessage = false;
                this.__hgRemoteClose("test closed after final message");
            }
        }

        __hgRemoteClose(reason) {
            const code = 4001;
            const handler = this.__hgRemoteCloseHandler;
            this.close(code, reason);
            handler?.({code, reason});
        }

        inject(data) {
            this.__hgRemoteHandleMessage(this.__hgRemoteMessageHandler, {data});
        }

        close(code, reason) {
            metrics.closes.push({socket: this, code, reason});
            super.close(code, reason);
        }
    };
    return metrics;
}

const webSocketMetrics = trackWebSockets(globalThis);
const graphErrorListeners = new WeakMap();

async function initializeGraph(graph) {
    await graph.init();
    const listeners = new Set();
    graphErrorListeners.set(graph, listeners);
    graph.onError(error => {
        for (const listener of listeners) listener(error);
    });
    return graph;
}

function onGraphError(graph, listener) {
    const listeners = graphErrorListeners.get(graph);
    if (listeners === undefined) throw new Error("graph error handling was not initialized");
    listeners.add(listener);
    return () => listeners.delete(listener);
}

function assert(condition, message) {
    if (!condition) throw new Error(message);
}

async function waitFor(predicate, message, timeout = 10000) {
    const deadline = performance.now() + timeout;
    while (performance.now() < deadline) {
        if (predicate()) return;
        await new Promise(resolve => setTimeout(resolve, 5));
    }
    throw new Error(`timed out waiting for ${message}`);
}

function receive(graph, sinkName = "reply", expectedValue) {
    return new Promise((resolve, reject) => {
        let unsubscribe;
        let unsubscribeError;
        const sink = graph.sink("out", sinkName);
        const cleanup = () => {
            unsubscribe?.();
            unsubscribeError?.();
            clearTimeout(timeout);
        };
        const timeout = setTimeout(() => {
            cleanup();
            reject(new Error(`timed out waiting for ${sinkName} reply`));
        }, 10000);
        unsubscribeError = onGraphError(graph, error => {
            cleanup();
            reject(new Error(`graph error while waiting for ${sinkName}: ${error?.stack ?? error}`));
        });
        unsubscribe = sink.subscribeCycleOutputs((outputs, frame) => {
            if (!frame.valid) return;
            const reader = outputs.retain();
            const result = reader.frames.find(item => item.id === frame.id);
            if (expectedValue !== undefined && result.value !== expectedValue) {
                reader.release();
                return;
            }
            cleanup();
            resolve({reader, frame: result});
        });
    });
}

async function createGraph(route) {
    if (route === "worker") {
        const graph = new Graph({
            graphName: "remote_integration",
            moduleUrl: new URL("./hg_browser_remote_wasm_integration.mjs", import.meta.url),
        });
        return initializeGraph(graph);
    }

    return initializeGraph(createLocalGraph(createModule, "remote_integration"));
}

export async function run(route = "local") {
    const socketStart = webSocketMetrics.sockets.length;
    const graph = await createGraph(route);
    try {
        await graph.start();
        const serverPort = new URL(location.href).searchParams.get("port");
        assert(serverPort !== null, "native server port was provided");
        assert(await graph.queue("in", "address").write(`ws://127.0.0.1:${serverPort}/remote`),
            "server address was admitted");
        const replies = [];
        for (const value of [40n, -3n, 0n, 1000n]) {
            const firstReply = receive(graph, "first_reply").then(result => {
                try {
                    assert(result.frame.valid, "first remote reply is valid");
                    const expected = value + 1n;
                    assert(result.frame.value === expected,
                        `expected first reply ${String(expected)}, received ${String(result.frame.value)}`);
                } finally {
                    result.reader.release();
                }
            });
            const reply = receive(graph);
            assert(await graph.queue("in", "request").write(value), "request was admitted");
            await firstReply;
            const result = await reply;
            try {
                assert(result.frame.valid, "remote reply is valid");
                const expected = value + 2n;
                assert(result.frame.value === expected,
                    `expected ${String(expected)}, received ${String(result.frame.value)}`);
                replies.push(result.frame.value.toString());
            } finally {
                result.reader.release();
            }
        }
        const payloadSizes = [];
        for (const size of [1024 * 1024, 4 * 1024 * 1024]) {
            const payload = new Uint8Array(size);
            for (let index = 0; index < size; ++index) payload[index] = index;
            const reply = receive(graph, "payload");
            assert(await graph.queue("in", "payload").write(payload), "arbitrary binary payload was admitted");
            const result = await reply;
            try {
                assert(result.frame.valid, "binary reply is valid");
                const received = result.frame.value;
                assert(received instanceof Uint8Array, "large reply is a bytes scalar");
                assert(received.byteLength === size, `expected ${size} bytes, received ${received.byteLength}`);
                assert(received.every((value, index) => value === (index & 0xff)),
                    "the full binary payload, including zero and high bytes, round-trips unchanged");
                payloadSizes.push(size);
            } finally {
                result.reader.release();
            }
        }
        if (route === "local") {
            assert(webSocketMetrics.sockets.length === socketStart + 1,
                "both service clients for one address share one WebSocket");
        }
        const sharedHosts = route === "local"
            ? await runSharedModuleHosts(serverPort).catch(error => {
                throw new Error(`shared host fixture failed: ${error?.stack ?? error}`);
            })
            : undefined;
        const lifecycle = route === "local"
            ? await runLocalLifecycle(serverPort).catch(error => {
                throw new Error(`lifecycle fixture failed: ${error?.stack ?? error}`);
            })
            : undefined;
        return {route, replies, payloadSizes, sharedHosts, lifecycle};
    } finally {
        await graph.dispose();
        if (route === "local") {
            const sockets = webSocketMetrics.sockets.slice(socketStart);
            assert(sockets.every(socket => socket.onopen === null && socket.onmessage === null &&
                socket.onclose === null && socket.onerror === null), "local dispose detached WebSocket callbacks");
        }
    }
}

async function runSharedModuleHosts(serverPort) {
    const module = await createModule();
    const hosts = [createLocalGraph(module, "remote_integration"),
                   createLocalGraph(module, "remote_integration")];
    const socketStart = webSocketMetrics.sockets.length;
    try {
        await Promise.all(hosts.map(initializeGraph));
        await Promise.all(hosts.map(host => host.start()));
        const address = `ws://127.0.0.1:${serverPort}/remote`;
        assert(await hosts[0].queue("in", "address").write(address), "first host address was admitted");
        await waitFor(() => webSocketMetrics.sockets.length === socketStart + 1 &&
            webSocketMetrics.sockets[socketStart].readyState === WebSocket.OPEN, "first host socket");
        assert(await hosts[1].queue("in", "address").write(address), "second host address was admitted");
        await waitFor(() => webSocketMetrics.sockets.length === socketStart + 2 &&
            webSocketMetrics.sockets[socketStart + 1].readyState === WebSocket.OPEN, "second host socket");
        assert(webSocketMetrics.sockets[socketStart] !== webSocketMetrics.sockets[socketStart + 1],
            "hosts using one module own separate sockets");

        const pending = hosts.map((host, index) => receive(host).then(async result => {
            try {
                assert(result.frame.value === BigInt(51 + index), "host receives its independent service reply");
                return result.frame.value.toString();
            } finally {
                result.reader.release();
            }
        }));
        assert(await hosts[0].queue("in", "request").write(49n), "first host request was admitted");
        assert(await hosts[1].queue("in", "request").write(50n), "second host request was admitted");
        const replies = await Promise.all(pending);
        await hosts[0].stop();
        assert(webSocketMetrics.sockets[socketStart].onmessage === null,
            "graph stop detaches its WebSocket message callback");
        return {socketCount: 2, replies};
    } finally {
        await Promise.all(hosts.map(host => host.dispose()));
        const sockets = webSocketMetrics.sockets.slice(socketStart);
        assert(sockets.every(socket => socket.onopen === null && socket.onmessage === null &&
            socket.onclose === null && socket.onerror === null), "shared-module host disposal detached callbacks");
    }
}

async function runLocalLifecycle(serverPort) {
    const graph = await createLocalGraph(await createModule(), "remote_integration");
    const socketStart = webSocketMetrics.sockets.length;
    const address = `ws://127.0.0.1:${serverPort}/remote`;
    try {
        await initializeGraph(graph);
        await graph.start();
        assert(await graph.queue("in", "address").write(address), "lifecycle address was admitted");
        await waitFor(() => webSocketMetrics.sockets.length > socketStart &&
            webSocketMetrics.sockets.at(-1).readyState === WebSocket.OPEN, "lifecycle socket");

        const first = receive(graph);
        assert(await graph.queue("in", "request").write(10n), "warm-up request was admitted");
        const firstResult = await first;
        firstResult.reader.release();

        const finalMessageSocket = webSocketMetrics.sockets.at(-1);
        const socketCountBeforeFinalMessage = webSocketMetrics.sockets.length;
        webSocketMetrics.blockNewSocketCreation = true;
        finalMessageSocket.__hgRemoteCloseAfterNextMessage = true;
        const firstLeg = receive(graph, "first_reply");
        const finalMessage = receive(graph);
        try {
            assert(await graph.queue("in", "request").write(20n), "final-message request was admitted");
            const firstLegResult = await firstLeg;
            try {
                assert(firstLegResult.frame.value === 21n, "the final incoming message is evaluated before reconnect");
            } finally {
                firstLegResult.reader.release();
            }
            await waitFor(() => (webSocketMetrics.blockedSocketConstructions ?? 0) > 0,
                "reconnection while the first reply is retained");
            assert(webSocketMetrics.sockets.length === socketCountBeforeFinalMessage,
                "reconnect cannot replay the request before the first reply is observed");
        } finally {
            webSocketMetrics.blockNewSocketCreation = false;
        }
        const finalResult = await finalMessage;
        try {
            assert(finalResult.frame.value === 22n, "reply-driven request resumes after reconnect");
        } finally {
            finalResult.reader.release();
        }
        await waitFor(() => webSocketMetrics.closes.some(close => close.socket === finalMessageSocket &&
            close.reason === "test closed after final message"),
            "final-message socket close");
        await waitFor(() => webSocketMetrics.sockets.length > socketCountBeforeFinalMessage &&
            webSocketMetrics.sockets.at(-1).readyState === WebSocket.OPEN, "socket reconnect after final message");

        const retrySocket = webSocketMetrics.sockets.at(-1);
        retrySocket.__hgRemoteBufferedAmount = 32 * 1024 * 1024;
        const replayed = receive(graph);
        assert(await graph.queue("in", "request").write(40n), "replay request was admitted once");
        const replayedResult = await replayed;
        try {
            assert(replayedResult.frame.value === 42n, "pending request is replayed after send-buffer rejection");
        } finally {
            replayedResult.reader.release();
        }
        await waitFor(() => webSocketMetrics.closes.some(close => close.socket === retrySocket &&
            close.reason === "send buffer limit exceeded"),
            "send-buffer limit close");
        await waitFor(() => webSocketMetrics.sockets.at(-1).readyState === WebSocket.OPEN,
            "socket reconnect after send-buffer limit");

        const malformedSocket = webSocketMetrics.sockets.at(-1);
        malformedSocket.inject("text frame");
        await waitFor(() => webSocketMetrics.closes.some(close => close.socket === malformedSocket &&
            close.reason === "binary messages required"),
            "malformed message close");
        await waitFor(() => webSocketMetrics.sockets.at(-1) !== malformedSocket &&
            webSocketMetrics.sockets.at(-1).readyState === WebSocket.OPEN, "reconnect after malformed message");

        const malformedBinarySocket = webSocketMetrics.sockets.at(-1);
        malformedBinarySocket.inject(new Uint8Array([0xff]).buffer);
        await waitFor(() => webSocketMetrics.closes.some(close => close.socket === malformedBinarySocket &&
            close.reason === "protocol error"), "malformed binary protocol close");
        await waitFor(() => webSocketMetrics.sockets.at(-1) !== malformedBinarySocket &&
            webSocketMetrics.sockets.at(-1).readyState === WebSocket.OPEN, "reconnect after malformed protocol message");

        const oversizeSocket = webSocketMetrics.sockets.at(-1);
        oversizeSocket.inject(new ArrayBuffer(16 * 1024 * 1024 + 1));
        await waitFor(() => webSocketMetrics.closes.some(close => close.socket === oversizeSocket &&
            close.reason === "message too large"),
            "oversize message close");
        await waitFor(() => webSocketMetrics.sockets.at(-1) !== oversizeSocket &&
            webSocketMetrics.sockets.at(-1).readyState === WebSocket.OPEN, "reconnect after oversize message");

        const beforeRemoval = webSocketMetrics.sockets.length;
        const removedSocket = webSocketMetrics.sockets.at(-1);
        assert(await graph.queue("in", "address").write(null), "address removal was admitted");
        await waitFor(() => webSocketMetrics.closes.some(close => close.socket === removedSocket &&
            close.code === 1000), "address removal close");
        assert(await graph.queue("in", "address").write(address), "address re-add was admitted");
        await waitFor(() => webSocketMetrics.sockets.length > beforeRemoval &&
            webSocketMetrics.sockets.at(-1).readyState === WebSocket.OPEN, "address re-add connection");

        const afterRemoval = receive(graph, "reply", 72n);
        assert(await graph.queue("in", "request").write(70n), "request after address re-add was admitted");
        const afterRemovalResult = await afterRemoval;
        try {
            assert(afterRemovalResult.frame.value === 72n, "address re-add restores service requests");
        } finally {
            afterRemovalResult.reader.release();
        }
        assert(await graph.queue("in", "request").write(90n), "pending request before dispose was admitted");
        return {socketsCreated: webSocketMetrics.sockets.length - socketStart,
                closes: webSocketMetrics.closes.slice(-5).map(close => close.reason ?? "normal")};
    } finally {
        await graph.dispose();
        const sockets = webSocketMetrics.sockets.slice(socketStart);
        assert(sockets.every(socket => socket.onopen === null && socket.onmessage === null &&
            socket.onclose === null && socket.onerror === null), "lifecycle dispose detached WebSocket callbacks");
    }
}
