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

await graph.init();
for (const adaptor of graph.adaptors.values()) {
    output.textContent += `${adaptor.key} (${adaptor.contract})\n`;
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

await graph.start();
status.textContent = "Graph running";
sendInteger.disabled = false;
sendBytes.disabled = false;

sendInteger.addEventListener("click", async () => {
    try {
        const written = await graph.queue("inputs", "number").write(BigInt(integerInput.value));
        status.textContent = written ? "Integer queued" : "Integer queue is closed";
    } catch (error) {
        status.textContent = error.message;
    }
});

sendBytes.addEventListener("click", async () => {
    try {
        const bytes = new TextEncoder().encode(bytesInput.value);
        const written = await graph.queue("inputs", "bytes").write(bytes);
        status.textContent = written ? "Bytes queued" : "Bytes queue is closed";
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
