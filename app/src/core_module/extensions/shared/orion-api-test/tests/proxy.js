"use strict";

TestRunner.suite("proxy.settings", (test) => {
    test("get, set and clear supported settings", async () => {
        const settings = api.proxy.settings;
        assertEqual(typeof api.proxy.onRequest, "undefined");
        const system = OrionApi.isChrome ? { mode: "system" } : { proxyType: "system" };
        const direct = OrionApi.isChrome ? { mode: "direct" } : { proxyType: "none" };
        const fixed = OrionApi.isChrome
            ? { mode: "fixed_servers", rules: { proxyForHttp: { host: "127.0.0.1" } } }
            : { proxyType: "manual", http: "127.0.0.1:80" };
        try {
            await call(settings, "set", { value: system });
            await call(settings, "set", { value: direct });
            const overridden = await call(settings, "get", {});
            assertEqual(overridden.levelOfControl, "controlled_by_this_extension");
            assertEqual(overridden.value[OrionApi.isChrome ? "mode" : "proxyType"],
                OrionApi.isChrome ? "direct" : "none");
            await call(settings, "set", { value: fixed });
            const active = (await call(settings, "get", {})).value;
            if (OrionApi.isChrome) {
                assertEqual(active.rules.proxyForHttp.scheme, "http");
                assertEqual(active.rules.proxyForHttp.host, "127.0.0.1");
                assertEqual(active.rules.proxyForHttp.port, 80);
            } else {
                assertEqual(active.http, fixed.http);
                assertEqual(await call(settings, "set", { value: fixed }), false);
            }
        } finally {
            await call(settings, "clear", {});
        }
        const cleared = await call(settings, "get", {});
        assertEqual(cleared.levelOfControl, "controllable_by_this_extension");
        assertEqual(cleared.value[OrionApi.isChrome ? "mode" : "proxyType"], "system");
    });

    test("PAC and auto-detect reject without changing the active setting", async () => {
        const settings = api.proxy.settings;
        const direct = OrionApi.isChrome ? { mode: "direct" } : { proxyType: "none" };
        const unsupported = OrionApi.isChrome
            ? [{ mode: "pac_script", pacScript: { url: "https://example.com/proxy.pac" } }, { mode: "auto_detect" }]
            : [{ proxyType: "autoConfig", autoConfigUrl: "https://example.com/proxy.pac" }, { proxyType: "autoDetect" }];
        try {
            await call(settings, "set", { value: direct });
            for (const value of unsupported) {
                await assertRejects(() => call(settings, "set", { value }),
                    /Unsupported proxy mode/, "proxy.settings.set");
            }
            const active = (await call(settings, "get", {})).value;
            assertEqual(active[OrionApi.isChrome ? "mode" : "proxyType"], OrionApi.isChrome ? "direct" : "none");
        } finally {
            await call(settings, "clear", {});
        }
    });
});
