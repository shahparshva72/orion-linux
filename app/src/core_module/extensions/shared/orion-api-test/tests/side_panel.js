"use strict";

TestRunner.suite("Side panel", (test) => {
    if (!OrionApi.isChrome) {
        test("is absent without the sidePanel permission", () => {
            assertEqual(chrome.sidePanel, undefined);
        });
        return;
    }

    test("inherits global options unless a tab has its own options", async () => {
        const panel = chrome.sidePanel;
        const tabId = 2000000000;
        const defaults = await panel.getOptions({});
        const inherited = await panel.getOptions({ tabId });
        assertEqual(inherited.path, defaults.path);
        assertEqual(inherited.enabled, defaults.enabled);
        assertEqual(inherited.tabId, defaults.tabId);
        await panel.setOptions({ tabId, path: "runner.html", enabled: true });
        await panel.setOptions({ tabId, enabled: false });
        const options = await panel.getOptions({ tabId });
        assertEqual(options.tabId, tabId);
        assertEqual(options.path, "runner.html");
        assertEqual(options.enabled, false);
        assertEqual((await panel.getOptions({})).path, defaults.path);
    });

    test("updates only supplied behavior fields", async () => {
        const panel = chrome.sidePanel;
        const original = await panel.getPanelBehavior();
        try {
            await panel.setPanelBehavior({ openPanelOnActionClick: true });
            await panel.setPanelBehavior({});
            assertEqual((await panel.getPanelBehavior()).openPanelOnActionClick, true);
        } finally {
            await panel.setPanelBehavior(original);
        }
    });

    test("rejects closing without a target", async () => {
        const error = await chrome.sidePanel.close({}).then(() => null, (error) => error);
        assertEqual(error?.message, "At least one of `tabId` and `windowId` must be provided");
    });

    test("requires a gesture to open and validates the target during it", async () => {
        const options = { tabId: 2000000000 };
        await chrome.test.assertPromiseRejects(chrome.sidePanel.open(options),
            "Error: `sidePanel.open()` may only be called in response to a user gesture.");
        await chrome.test.runWithUserGesture(() => chrome.test.assertPromiseRejects(
            chrome.sidePanel.open(options), "Error: No tab with id: 2000000000."));
        chrome.test.assertTrue(true);
        chrome.test.assertFalse(false);
    });

    test("disabling a presented panel closes it", async () => {
        const panel = chrome.sidePanel;
        const [tab] = await chrome.tabs.query({ active: true, currentWindow: true });
        const target = { tabId: tab.id };
        try {
            await panel.setOptions({ ...target, path: "runner.html", enabled: true });
            await chrome.test.runWithUserGesture(() => panel.open(target));
            await panel.close(target);
            await chrome.test.runWithUserGesture(() => panel.open(target));
            await panel.setOptions({ ...target, enabled: false });
            await chrome.test.assertPromiseRejects(panel.close(target),
                "Error: No active tab-specific side panel for tabId: " + tab.id);
        } finally {
            await panel.setOptions({ ...target, enabled: false });
        }
    });
});
