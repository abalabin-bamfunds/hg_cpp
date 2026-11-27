import {Graph, createLocalGraph} from "./api.mjs";
import createModule from "./hg_browser_remote_pivot.mjs";

const codecModules = [new URL("./frame-codecs.mjs", import.meta.url).href];
const fields = ["depth", "warehouse", "category", "units", "reserved", "bins", "max_revision"];
const rows = new Map();
const status = document.querySelector("#status");
const errorElement = document.querySelector("#error");
const tableBody = document.querySelector("#rows");
const connectionForm = document.querySelector("#connection");
const endpointInput = document.querySelector("#endpoint");
const connectButton = document.querySelector("#connect");
const parameters = new URL(location.href).searchParams;
const route = parameters.get("route") === "direct" ? "direct" : "worker";
let graph;
let endpointService;
let pivotService;

function fail(error) {
    const message = error?.stack ?? String(error);
    errorElement.hidden = false;
    errorElement.textContent = message;
    status.textContent = "Graph error";
    console.error(error);
}

function display(value) {
    if (value === undefined || value === null) return "—";
    return String(value);
}

function compareRows(left, right) {
    const depth = Number(left.depth) - Number(right.depth);
    if (Number(left.depth) === 0 || Number(right.depth) === 0) return depth;
    const warehouse = String(left.warehouse ?? "").localeCompare(String(right.warehouse ?? ""));
    if (warehouse !== 0) return warehouse;
    if (depth !== 0) return depth;
    return String(left.category ?? "").localeCompare(String(right.category ?? ""));
}

function render() {
    const fragment = document.createDocumentFragment();
    const ordered = [...rows.entries()].sort((left, right) => compareRows(left[1], right[1]));
    for (const [id, row] of ordered) {
        const tr = document.createElement("tr");
        tr.dataset.key = String(id);
        tr.dataset.depth = display(row.depth);
        for (const field of fields) {
            const cell = document.createElement("td");
            cell.dataset.field = field;
            cell.textContent = display(row[field]);
            tr.append(cell);
        }
        fragment.append(tr);
    }
    tableBody.replaceChildren(fragment);
    if (rows.size !== 0) {
        status.textContent = `${route} graph connected · ${rows.size} pivot rows`;
    }
}

function applyRemappings(delta) {
    const moves = [];
    for (let index = 0; index < delta.remapFrom.length; ++index) {
        const from = delta.remapFrom[index];
        moves.push([from, delta.remapTo[index], rows.get(from)]);
    }
    for (const [from] of moves) rows.delete(from);
    for (const [, to, row] of moves) {
        if (row !== undefined) rows.set(to, row);
    }
}

function applyFrame(delta) {
    for (let index = 0; index < delta.rowIds.length; ++index) {
        if (delta.operations[index] === 2) rows.delete(delta.rowIds[index]);
    }

    applyRemappings(delta);

    for (let index = 0; index < delta.rowIds.length; ++index) {
        const operation = delta.operations[index];
        if (operation === 0) rows.set(delta.rowIds[index], {});
        if (operation === 1 && !rows.has(delta.rowIds[index])) rows.set(delta.rowIds[index], {});
    }

    for (const field of fields) {
        const column = delta.columns[field];
        for (let cell = 0; cell < column.indices.length; ++cell) {
            const rowIndex = column.indices[cell];
            const rowId = delta.rowIds[rowIndex];
            if (delta.operations[rowIndex] === 2) continue;
            rows.get(rowId)[field] = column.valid[cell] ? column.values[cell] : null;
        }
    }

    render();
}

function defaultEndpoint() {
    const supplied = parameters.get("remote");
    if (supplied !== null) return supplied;
    const protocol = location.protocol === "https:" ? "wss:" : "ws:";
    return `${protocol}//${location.host}/remote`;
}

async function connect() {
    errorElement.hidden = true;
    const endpoint = new URL(endpointInput.value);
    if (endpoint.protocol !== "ws:" && endpoint.protocol !== "wss:") {
        throw new TypeError("The service endpoint must use ws:// or wss://");
    }
    if (!await endpointService.results.get("result").write(endpoint.href)) {
        throw new Error("The remote service address was not admitted");
    }
    status.textContent = `Connecting with the ${route} graph…`;
}

async function run() {
    if (route === "worker") {
        graph = new Graph({
            graphName: "remote_pivot",
            moduleUrl: new URL("./hg_browser_remote_pivot.mjs", import.meta.url),
            codecModules,
        });
    } else {
        graph = createLocalGraph(createModule, "remote_pivot", {codecModules});
    }

    graph.onError(fail);
    await graph.init();
    endpointService = graph.services.find(service => service.role === "implementation" &&
                                                     service.contract === "remote_pivot_endpoint");
    pivotService = graph.services.find(service => service.role === "client" &&
                                                  service.contract === "remote_pivot_result");
    if (endpointService === undefined) throw new Error("The remote endpoint service was not registered");
    if (pivotService === undefined) throw new Error("The pivot result service was not registered");
    pivotService.results.get("result").subscribeCycleOutputs((_outputs, frame) => {
        if (!frame.valid) {
            rows.clear();
            render();
            status.textContent = "Waiting for a remote snapshot";
            return;
        }
        applyFrame(frame.value);
    });
    await graph.start();

    endpointInput.value = defaultEndpoint();
    connectButton.disabled = endpointInput.value.length === 0;
    connectionForm.addEventListener("submit", event => {
        event.preventDefault();
        connectButton.disabled = true;
        void connect().catch(fail).finally(() => {
            connectButton.disabled = false;
        });
    });
    endpointInput.addEventListener("input", () => {
        connectButton.disabled = endpointInput.value.length === 0;
    });
    status.textContent = "Graph ready · enter a WebSocket endpoint";
    if (endpointInput.value.length !== 0) {
        connectButton.disabled = true;
        await connect().finally(() => {
            connectButton.disabled = false;
        });
    }
}

window.addEventListener("pagehide", () => {
    void graph?.dispose();
});

run().catch(fail);
