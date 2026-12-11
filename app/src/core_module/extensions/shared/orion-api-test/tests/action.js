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
