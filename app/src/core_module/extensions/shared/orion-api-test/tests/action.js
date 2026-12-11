"use strict";

TestRunner.suite("Toolbar actions", (test) => {
    const toolbar = OrionApi.isChrome ? api.action : api.browserAction;

    test("registers and removes click listeners", () => {
        const listener = () => {};
        assert(!toolbar.onClicked.hasListener(listener));
        toolbar.onClicked.addListener(listener);
        assert(toolbar.onClicked.hasListener(listener));
        toolbar.onClicked.removeListener(listener);
        assert(!toolbar.onClicked.hasListener(listener));
    });

    test("updates toolbar title, badge and popup", async () => {
        const original = {
            title: await call(toolbar, "getTitle", {}),
            text: await call(toolbar, "getBadgeText", {}),
            popup: await call(toolbar, "getPopup", {}),
        };
        try {
            await call(toolbar, "setTitle", { title: "Updated action" });
            await call(toolbar, "setBadgeText", { text: "10" });
            await call(toolbar, "setPopup", { popup: "" });
            assertEqual(await call(toolbar, "getTitle", {}), "Updated action");
            assertEqual(await call(toolbar, "getBadgeText", {}), "10");
            assertEqual(await call(toolbar, "getPopup", {}), "");
        } finally {
            await call(toolbar, "setTitle", { title: original.title });
            await call(toolbar, "setBadgeText", { text: original.text });
            await call(toolbar, "setPopup", { popup: original.popup });
        }
    });

    test("rejects an icon update without a source", async () => {
        const error = await call(toolbar, "setIcon", {}).then(() => null, (error) => error);
        assertEqual(error?.message, "Either path or imageData must be specified");
    });

    test("accepts icon pixels and rejects invalid image objects", async () => {
        const [tab] = await call(api.tabs, "query", { active: true, currentWindow: true });
        const pixels = new ImageData(1, 1);
        pixels.data.set([255, 0, 0, 255]);
        await call(toolbar, "setIcon", { tabId: tab.id, imageData: { "1": pixels } });
        const error = await call(toolbar, "setIcon", { tabId: tab.id, imageData: {} })
            .then(() => null, (error) => error);
        assert(error instanceof Error);
    });

    test("round-trips a resolved popup URL", async () => {
        const original = await call(toolbar, "getPopup", {});
        try {
            await call(toolbar, "setPopup", { popup: "runner.html" });
            const url = await call(toolbar, "getPopup", {});
            assertEqual(url, api.runtime.getURL("runner.html"));
            await call(toolbar, "setPopup", { popup: url });
            assertEqual(await call(toolbar, "getPopup", {}), url);
        } finally {
            await call(toolbar, "setPopup", { popup: original });
        }
    });

    test("reads the badge background color and rejects malformed colors", async () => {
        const original = await call(toolbar, "getBadgeBackgroundColor", {});
        try {
            const color = [20, 40, 60, 128];
            await call(toolbar, "setBadgeBackgroundColor", { color });
            assertEqual(JSON.stringify(await call(toolbar, "getBadgeBackgroundColor", {})), JSON.stringify(color));
            const error = await call(toolbar, "setBadgeBackgroundColor", { color: [20, 40, 60] })
                .then(() => null, (error) => error);
            assert(error instanceof Error);
        } finally {
            await call(toolbar, "setBadgeBackgroundColor", { color: original });
        }
    });

    if (!OrionApi.isChrome) {
        test("scopes Firefox badge overrides to a window", async () => {
            const [tab] = await call(api.tabs, "query", { active: true, currentWindow: true });
            const {windowId} = tab;
            const original = await toolbar.getBadgeText({});
            try {
                await toolbar.setBadgeText({windowId, text: "Window badge"});
                assertEqual(await toolbar.getBadgeText({windowId}), "Window badge");
                assertEqual(await toolbar.getBadgeText({tabId: tab.id}), "Window badge");
                assertEqual(await toolbar.getBadgeText({}), original);
            } finally {
                await toolbar.setBadgeText({windowId, text: original});
            }
        });
    }

    test("validates the tab before applying an override", async () => {
        const [tab] = await call(api.tabs, "query", { active: true, currentWindow: true });
        const original = await call(toolbar, "getTitle", { tabId: tab.id });
        try {
            await call(toolbar, "setTitle", { tabId: tab.id, title: "Tab title" });
            assertEqual(await call(toolbar, "getTitle", { tabId: tab.id }), "Tab title");
            const error = await call(toolbar, "setTitle", { tabId: 2000000000, title: "Invalid" })
                .then(() => null, (error) => error);
            assertEqual(error?.message, "No tab with id: 2000000000.");
        } finally {
            await call(toolbar, "setTitle", { tabId: tab.id, title: original });
        }
    });
});
