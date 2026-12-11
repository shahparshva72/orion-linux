"use strict";

TestRunner.suite("declarativeNetRequest", (test) => {
    const url = "https://example.com/orion-dnr-test";
    const rule = (id, action = "block", priority = 1, condition = {}) => ({
        id, priority, action: {type: action},
        condition: {urlFilter: "|" + url + "|", ...condition},
    });
    const update = (method, options) => call(api.declarativeNetRequest, method, options);
    const get = (method, ids) => call(api.declarativeNetRequest, method, {ruleIds: ids});
    const outcome = (request) => call(api.declarativeNetRequest, "testMatchOutcome", {url, ...request});
    const assertDeepEqual = (actual, expected) => assertEqual(JSON.stringify(actual), JSON.stringify(expected));
    const matchedIds = async request => (await outcome(request)).matchedRules.map(match => match.ruleId);

    async function withSessionRules(rules, run) {
        const removeRuleIds = rules.map(({id}) => id);
        try {
            await update("updateSessionRules", {addRules: rules, removeRuleIds});
            await run();
        } finally {
            await update("updateSessionRules", {removeRuleIds});
        }
    }

    async function expectRejection(operation, message) {
        let error;
        try {
            await operation;
        } catch (caught) {
            error = caught.message;
        }
        assert(error?.includes(message), "expected " + message + ", got " + error);
    }

    test("dynamic updates replace atomically and honor rule ID filters", async () => {
        const ids = [80001, 80002];
        try {
            await update("updateDynamicRules", {removeRuleIds: ids, addRules: ids.map(id => rule(id))});
            assertDeepEqual((await get("getDynamicRules", [ids[1]])).map(r => r.id), [ids[1]]);
            let rejected = false;
            try {
                await update("updateDynamicRules", {removeRuleIds: [ids[1]], addRules: [rule(ids[0])]});
            } catch (error) {
                rejected = error.message.includes("unique ID");
            }
            assert(rejected, "duplicate rule ID should reject");
            assertDeepEqual((await get("getDynamicRules", ids)).map(r => r.id), ids);
            await update("updateDynamicRules", {removeRuleIds: [ids[0]], addRules: [rule(ids[0], "allow")]});
            assertEqual((await get("getDynamicRules", [ids[0]]))[0].action.type, "allow");
        } finally {
            await update("updateDynamicRules", {removeRuleIds: ids});
        }
    });

    test("simulation distinguishes a session rule from the dynamic rule with the same ID", async () => {
        const id = 80003;
        try {
            await update("updateDynamicRules", {removeRuleIds: [id], addRules: [rule(id)]});
            await update("updateSessionRules", {removeRuleIds: [id],
                addRules: [rule(id, "allow", 2, {tabIds: [7], resourceTypes: ["image"]})]});
            assertDeepEqual((await get("getSessionRules", [id])).map(r => r.id), [id]);
            const matches = (ruleId, rulesetId) => ({matchedRules: [{ruleId, rulesetId}]});
            assertDeepEqual(await outcome({type: "image", tabId: 7}), matches(id, "_session"));
            assertDeepEqual(await outcome({type: "image", tabId: 8}), matches(id, "_dynamic"));
            assertDeepEqual(await outcome({url: url + "/different", type: "image"}), {matchedRules: []});
        } finally {
            await update("updateSessionRules", {removeRuleIds: [id]});
            await update("updateDynamicRules", {removeRuleIds: [id]});
        }
    });

    test("simulation rejects malformed response headers", async () => {
        const cases = [
            [{"@invalid": ["ok"]}, 'Invalid header name "@invalid".'],
            [{header: "ok"}, 'Values for header "header" must be specified as a list.'],
            [{header: ["not\nvalid"]}, 'Invalid header value for header "header".'],
        ];
        for (const [responseHeaders, expected] of cases) {
            let error;
            try {
                await outcome({type: "image", responseHeaders});
            } catch (caught) {
                error = caught.message;
            }
            assertEqual(error, expected);
        }
    });

    test("invalid action replacements leave dynamic and session rules intact", async () => {
        const id = 80004;
        for (const area of ["Dynamic", "Session"]) {
            const method = "update" + area + "Rules";
            const replace = action => update(method, {removeRuleIds: [id], addRules: [{...rule(id), action}]});
            try {
                await replace({type: "block"});
                await expectRejection(replace({type: "redirect", redirect: {}}), "redirect rule must specify a target");
                await expectRejection(replace({type: "modifyHeaders", requestHeaders: []}), "at least one header operation");
                assertEqual((await get("get" + area + "Rules", [id]))[0].action.type, "block");
            } finally {
                await update(method, {removeRuleIds: [id]});
            }
        }
    });

    test("simulation treats omitted response headers as empty", async () => {
        const id = 80005;
        await withSessionRules([
            rule(id, "block", 1, {excludedResponseHeaders: [{header: "x-skip"}]}),
            rule(id + 1, "block", 2, {responseHeaders: [{header: "x-present", excludedValues: ["bad"]}]}),
        ], async () => {
            assertDeepEqual(await matchedIds({type: "image"}), [id]);
            assertDeepEqual(await matchedIds({type: "image", responseHeaders: {}}), [id]);
            assertDeepEqual(await matchedIds({type: "image", responseHeaders: {"x-skip": ["yes"]}}), []);
            assertDeepEqual(await matchedIds({type: "image", responseHeaders: {"x-present": ["good"]}}), [id + 1]);
        });
    });

    test("before-request blocks take precedence over response-stage matches", async () => {
        const id = 80007;
        await withSessionRules([
            rule(id, "block", 1, {tabIds: [7]}),
            rule(id + 1, "block", 2, {responseHeaders: [{header: "x-category"}]}),
        ], async () => {
            const request = {type: "image", responseHeaders: {"x-category": ["yes"]}};
            assertDeepEqual(await matchedIds({...request, tabId: 7}), [id]);
            assertDeepEqual(await matchedIds({...request, tabId: 8}), [id + 1]);
        });
    });

    test("simulation compares registrable domains for first-party requests", async () => {
        const id = 80009;
        const target = "https://a.example.co.uk/path";
        await withSessionRules([
            rule(id, "block", 1, {urlFilter: "|" + target + "|", domainType: "firstParty"}),
            rule(id + 1, "block", 1, {urlFilter: "|" + target + "|", domainType: "thirdParty"}),
        ], async () => {
            const request = {url: target, type: "image"};
            assertDeepEqual(await matchedIds({...request, initiator: "https://b.example.co.uk"}), [id]);
            assertDeepEqual(await matchedIds({...request, initiator: "https://other.co.uk"}), [id + 1]);
        });
    });

    if (OrionApi.isChrome) {
        test("Chrome applies separate total and unsafe dynamic quotas", async () => {
            const dnr = api.declarativeNetRequest;
            assertEqual(dnr.MAX_NUMBER_OF_DYNAMIC_RULES, 30000);
            assertEqual(dnr.MAX_NUMBER_OF_UNSAFE_DYNAMIC_RULES, 5000);
            const rules = Array.from({length: 5001}, (_, index) => rule(81000 + index));
            const removeRuleIds = rules.map(({id}) => id);
            try {
                await update("updateDynamicRules", {addRules: rules, removeRuleIds});
                const unsafe = rules.map(rule => ({...rule,
                    action: {type: "redirect", redirect: {url: "https://example.com/redirected"}}}));
                await expectRejection(update("updateDynamicRules", {addRules: unsafe, removeRuleIds}),
                    "unsafe dynamic rules exceeds");
                assertEqual((await get("getDynamicRules", [rules[0].id]))[0].action.type, "block");
            } finally {
                await update("updateDynamicRules", {removeRuleIds});
            }
        });

        test("Chrome ignores methods for non-HTTP requests", async () => {
            const id = 80011;
            await withSessionRules([
                rule(id, "block", 2, {urlFilter: "orion-dnr-method", requestMethods: ["get"]}),
                rule(id + 1, "block", 1, {urlFilter: "orion-dnr-method", excludedRequestMethods: ["get"]}),
            ], async () => {
                const request = {type: "image", method: "get"};
                assertDeepEqual(await matchedIds({...request, url: "https://example.com/orion-dnr-method"}), [id]);
                assertDeepEqual(await matchedIds({...request, url: "file:///orion-dnr-method"}), [id + 1]);
            });
        });

        test("Chrome stores and matches only RE2 regex filters", async () => {
            const id = 80013;
            const add = regexFilter => update("updateSessionRules", {removeRuleIds: [id],
                addRules: [{...rule(id), condition: {regexFilter}}]});
            try {
                await expectRejection(add("orion-(?=dnr)"), "invalid regexFilter");
                await expectRejection(add("(orion)-\\1"), "invalid regexFilter");
                await add("orion-\\Qdnr-test\\E$");
                assertDeepEqual(await matchedIds({type: "image"}), [id]);
                assertDeepEqual(await matchedIds({url: url + "/different", type: "image"}), []);
            } finally {
                await update("updateSessionRules", {removeRuleIds: [id]});
            }
        });
    }

    if (!OrionApi.isChrome) {
        test("Firefox simulation accepts an options dictionary", async () => {
            const request = {url, type: "image"};
            const match = api.declarativeNetRequest.testMatchOutcome;
            const expected = await match(request);
            assertDeepEqual(await match(request, {}), expected);
            assertDeepEqual(await match(request, {includeOtherExtensions: false}), expected);
            assertDeepEqual(await match(request, undefined), expected);
            let error;
            try {
                await match(request, {includeOtherExtensions: true});
            } catch (caught) {
                error = caught.message;
            }
            assertEqual(error, "Cross-extension testMatchOutcome is not supported.");
        });
    }
});
