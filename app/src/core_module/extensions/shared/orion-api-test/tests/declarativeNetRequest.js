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
