"use strict";

// Background script for tests that need a persistent background context.
// The popup's runtime.sendMessage ping/pong test hits this listener.

browser.runtime.onMessage.addListener((message, sender) => {
    if (message?.type === "ping-tab") {
        return browser.tabs.sendMessage(sender.tab.id, {
            type: "echo-tab",
            token: message.token,
            tab: sender.tab,
            frameId: sender.frameId
        });
    }
    if (message === "ping" || message?.type === "ping") {
        return Promise.resolve({ type: "pong" });
    }
});
