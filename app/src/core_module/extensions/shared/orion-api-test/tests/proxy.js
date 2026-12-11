"use strict";

TestRunner.suite("proxy.settings", (test) => {
    test("get, set and clear supported settings", async () => {
        const settings = api.proxy.settings;
        assertEqual(typeof api.proxy.onRequest, "undefined");
        const system = OrionApi.isChrome ? { mode: "system" } : { proxyType: "system" };
        const direct = OrionApi.isChrome ? { mode: "direct" } : { proxyType: "none" };
        const fixed = OrionApi.isChrome
            ? { mode: "fixed_servers", rules: {
                proxyForHttp: { host: "127.0.0.1" },
                proxyForHttps: { host: "127.0.0.1" },
            } }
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

    test("Firefox manual endpoints accept URLs, default ports and bracketed IPv6", async () => {
        if (OrionApi.isChrome) return;
        const settings = api.proxy.settings;
        try {
            await call(settings, "set", { value: {
                proxyType: "manual", http: "http://proxy.test:8080", ssl: "[::1]",
            } });
            let { value } = await call(settings, "get", {});
            assertEqual(value.http, "proxy.test:8080");
            assertEqual(value.ssl, "[::1]:443");
            await call(settings, "set", { value: {
                proxyType: "manual", http: "proxy.test", ssl: "proxy.test:8443",
            } });
            ({ value } = await call(settings, "get", {}));
            assertEqual(value.http, "proxy.test:80");
            assertEqual(value.ssl, "proxy.test:8443");
            await assertRejects(() => call(settings, "set", { value: {
                proxyType: "manual", ssl: "proxy.test:",
            } }), /Invalid proxy server/, "invalid explicit port");
        } finally {
            await call(settings, "clear", {});
        }
    });

    test("Chrome rejects fixed rules GTK cannot apply faithfully", async () => {
        if (!OrionApi.isChrome) return;
        const settings = api.proxy.settings;
        const singleProxy = { host: "proxy.test" };
        const invalidIP = { host: "10.0.0.256" };
        try {
            await call(settings, "set", { value: { mode: "direct" } });
            for (const [rules, error] of [
                [{ proxyForHttp: invalidIP, proxyForHttps: invalidIP }, /cannot apply proxy settings/],
                [{ singleProxy, bypassList: ["example.test"] }, /cannot apply proxy settings/],
                [{ singleProxy, bypassList: ["shop.example.test"] }, /cannot apply proxy settings/],
                [{ proxyForHttps: { host: "secure-proxy.test" }, fallbackProxy: singleProxy }, /WebSocket/],
            ]) {
                await assertRejects(() => call(settings, "set", { value: { mode: "fixed_servers", rules } }),
                    error, "unsupported fixed rules");
                assertEqual((await call(settings, "get", {})).value.mode, "direct");
            }
            await call(settings, "set", { value: {
                mode: "fixed_servers", rules: { singleProxy, bypassList: ["192.0.2.1"] },
            } });
            assertEqual((await call(settings, "get", {})).value.rules.bypassList[0], "192.0.2.1");
        } finally {
            await call(settings, "clear", {});
        }
    });

    test("native proxy calls without a top-frame token cannot change settings", async () => {
        const settings = api.proxy.settings;
        const [clazz, system, direct] = OrionApi.isChrome
            ? ["ChromeProxySettings", { mode: "system" }, { mode: "direct" }]
            : ["FirefoxProxySettings", { proxyType: "system" }, { proxyType: "none" }];
        try {
            await call(settings, "set", { value: direct });
            assertEqual(typeof window.__webextensions_proxy_settings_token__, "undefined");
            window.webkit.messageHandlers[window.__bridge_v2__.nativeCallHandler].postMessage(JSON.stringify({
                version: 2, class: clazz, function: OrionApi.isChrome ? "set" : "setFirefox",
                arguments: JSON.stringify({ details: { value: system } }),
                promise: -1,
            }));
            const { value } = await call(settings, "get", {});
            assertEqual(value[OrionApi.isChrome ? "mode" : "proxyType"], OrionApi.isChrome ? "direct" : "none");
        } finally {
            await call(settings, "clear", {});
        }
    });
});
