import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";
import { runInNewContext } from "node:vm";

// Run the embedded listener with a recording native bridge.
const source = readFileSync(new URL(
    "../app/src/core_module/core/webextensions/private/runtime.cpp", import.meta.url
), "utf8");
const script = source.split('R"v2runtime(').slice(1)
    .map(part => part.split(')v2runtime"')[0]).join("0");

function receive(callback) {
    const window = new EventTarget();
    window.top = window;
    runInNewContext(script, { window });
    const replies = [];
    const listeners = new Set();
    const event = window.__webextensions_v2_implementations__["Runtime.events"]({
        id: "onMessage",
        internal: { __onMessage: {
            addListener: listener => listeners.add(listener),
            removeListener: listener => listeners.delete(listener)
        } },
        invokeNative(method, args) {
            assert.equal(method, "__sendMessageResponse");
            replies.push(args);
        }
    });
    event.addListener(callback);
    for (const listener of listeners) {
        listener("ping", { requestId: "abc", tabMessage: true });
    }
    return { replies, hide() {
        window.dispatchEvent(new Event("pagehide"));
        assert.equal(listeners.size, 0);
    } };
}

test("pagehide cancels an outstanding callback exactly once", () => {
    let reply;
    const { replies, hide } = receive((message, sender, respond) => {
        reply = respond;
        return true;
    });
    assert.equal(replies.length, 0);
    hide();
    reply("late");
    assert.equal(replies.length, 1);
    assert.equal(replies[0].requestId, "abc");
    assert.match(replies[0].error, /port closed/);
});

test("a promise resolving after pagehide cannot send a second reply", async () => {
    const { replies, hide } = receive(() => Promise.resolve("late"));
    hide();
    await Promise.resolve();
    assert.equal(replies.length, 1);
    assert.match(replies[0].error, /port closed/);
});

test("pagehide leaves a completed reply alone", async () => {
    const { replies, hide } = receive(() => Promise.resolve("pong"));
    await Promise.resolve();
    hide();
    assert.equal(replies.length, 1);
    assert.equal(replies[0].response, "pong");
});
