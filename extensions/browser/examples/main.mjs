import {Graph} from "./api.mjs";

const status = document.querySelector("#status");
const output = document.querySelector("#output");
const integerInput = document.querySelector("#number");
const bytesInput = document.querySelector("#bytes");
const retainInput = document.querySelector("#retain");
const releaseButton = document.querySelector("#release");
const sendInteger = document.querySelector("#send-number");
const sendBytes = document.querySelector("#send-bytes");
const retainedCycleOutputs = new Set();

const graph = new Graph({graphName: "echo"});
graph.onError(error => {
    status.textContent = `Graph error: ${error.message}`;
});

function connectEcho(contract, portName) {
    const client = graph.services.find(item => item.role === "client" && item.contract === contract);
    const implementation = graph.services.find(item => item.role === "implementation" &&
                                                        item.contract === contract);
    if (client === undefined || implementation === undefined) {
        throw new Error(`Missing service adaptors for ${contract}`);
    }

    let pendingWrite = Promise.resolve();
    implementation.requests.get(portName).subscribeCycleOutputs((cycleOutputs, frame) => {
        const reader = cycleOutputs.retain();
        pendingWrite = pendingWrite.then(async () => {
            try {
                if (!await implementation.results.get("result").write(frame.valid ? frame.value : null)) {
                    throw new Error(`${contract} implementation result queue is closed`);
                }
            } finally {
                reader.release();
            }
        }).catch(error => {
            status.textContent = error.message;
        });
    });

    return client.requests.get(portName);
}

await graph.init();
for (const adaptor of graph.adaptors.values()) {
    output.textContent += `${adaptor.key} (${adaptor.contract}, ${adaptor.role})\n`;
}

graph.onCycleOutputs(cycleOutputs => {
    for (const frame of cycleOutputs.frames) {
        const value = frame.valid
            ? frame.value instanceof Uint8Array
                ? new TextDecoder().decode(frame.value)
                : String(frame.value)
            : "<invalid>";
        output.textContent += `${cycleOutputs.time} ${frame.adaptor}.${frame.name}: ${value}\n`;
    }
    if (retainInput.checked) {
        retainedCycleOutputs.add(cycleOutputs.retain());
        releaseButton.disabled = false;
    }
    output.scrollTop = output.scrollHeight;
});

const numberQueue = connectEcho("demo_number", "number");
const bytesQueue = connectEcho("demo_bytes", "bytes");

await graph.start();
status.textContent = "Graph running";
sendInteger.disabled = false;
sendBytes.disabled = false;

sendInteger.addEventListener("click", async () => {
    try {
        const written = await numberQueue.write(BigInt(integerInput.value));
        status.textContent = written ? "Integer request queued" : "Integer queue is closed";
    } catch (error) {
        status.textContent = error.message;
    }
});

sendBytes.addEventListener("click", async () => {
    try {
        const value = new TextEncoder().encode(bytesInput.value);
        const written = await bytesQueue.write(value);
        status.textContent = written ? "Bytes request queued" : "Bytes queue is closed";
    } catch (error) {
        status.textContent = error.message;
    }
});

releaseButton.addEventListener("click", () => {
    for (const cycleOutputs of retainedCycleOutputs) {
        cycleOutputs.release();
    }
    retainedCycleOutputs.clear();
    releaseButton.disabled = true;
});

addEventListener("pagehide", () => {
    void graph.dispose();
});
