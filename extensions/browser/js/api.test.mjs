import assert from "node:assert/strict";
import test from "node:test";

import {Graph} from "./api.mjs";

test("worker releases cycle outputs after a decode error and accepts later cycles", () => {
    const graph = new Graph({graphName: "test", moduleUrl: "file:///test.mjs"});
    const messages = [];
    const events = [];
    graph.worker = {postMessage(message) {
        messages.push(message);
        events.push(message.type);
    }};
    let failDecode = true;
    graph.codecs.register("flaky", 1, () => ({
        encode: value => value,
        decode: value => {
            if (failDecode) throw new Error("decode failed");
            return value + 1;
        },
    }));
    const type = {id: 1, category: "integer", codecId: "flaky", encodingVersion: 1};
    const errors = [];
    const received = [];
    graph.errorListeners.add(error => {
        errors.push(error);
        events.push("error");
    });
    graph.cycleOutputsListeners.add(cycleOutputs => received.push(cycleOutputs.frames[0].value));

    graph._receive({type: "cycle_outputs", cycleId: 7, time: 1n,
                    frames: [{adaptor: "a", name: "s", id: 1, type, valid: true, value: 4}]});

    assert.deepEqual(errors.map(error => error.message), ["decode failed"]);
    assert.deepEqual(events, ["release_cycle_outputs", "error"]);
    assert.deepEqual([...graph.pendingCycleOutputs], [7]);
    assert.deepEqual(messages, [{type: "release_cycle_outputs", cycleId: 7}]);

    graph._receive({type: "cycle_outputs_released", cycleId: 7});
    assert.deepEqual([...graph.pendingCycleOutputs], []);
    failDecode = false;
    graph._receive({type: "cycle_outputs", cycleId: 8, time: 2n,
                    frames: [{adaptor: "a", name: "s", id: 1, type, valid: true, value: 9}]});

    assert.deepEqual(received, [10]);
    assert.deepEqual(errors.map(error => error.message), ["decode failed"]);
    assert.deepEqual(messages.at(-1), {type: "release_cycle_outputs", cycleId: 8});
    assert.deepEqual([...graph.pendingCycleOutputs], [8]);
    graph._receive({type: "cycle_outputs_released", cycleId: 8});
    assert.deepEqual([...graph.pendingCycleOutputs], []);
});
