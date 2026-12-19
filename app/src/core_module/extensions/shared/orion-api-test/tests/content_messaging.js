"use strict";

// Open http://localhost/orion-api-test/ before installing the test extension.
// Reload, then open a second tab. Each should show one pass per installed
// flavor. The excluded path /orion-api-test/excluded should show none.
(async () => {
    const token = crypto.randomUUID();
    const flavor = chrome.runtime.getManifest().manifest_version === 3 ? "Chrome" : "Firefox";
    const api = flavor === "Chrome" ? chrome : browser;
    const status = document.createElement("p");
    document.body.prepend(status);
    status.textContent = flavor + " tab messaging pending";
    api.runtime.onMessage.addListener((message, sender, respond) => {
        if (message?.type !== "echo-tab") return;
        respond(message.token === token && message.tab.url === location.href &&
            message.tab.incognito === api.extension.inIncognitoContext &&
            Number.isInteger(message.tab.windowId) && message.frameId === 0);
    });
    try {
        const passed = await api.runtime.sendMessage({ type: "ping-tab", token });
        status.textContent = flavor + " tab messaging " + (passed ? "passed" : "failed");
    } catch (error) {
        status.textContent = flavor + " tab messaging failed — " + error.message;
    }
})();
