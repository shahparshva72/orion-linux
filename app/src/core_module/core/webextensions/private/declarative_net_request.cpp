#include <core/webextensions/private/declarative_net_request.h>

#include <algorithm>
#include <set>

#include <core/webkit_bridge.h>

namespace WebExtensions {

namespace {

constexpr char storage_area[] = "declarativeNetRequest";
constexpr char storage_key[] = "dynamicRules";
constexpr int max_dynamic_rules = 5000;
constexpr int max_session_rules = 5000;
constexpr int max_regex_rules = 1000;

std::optional<std::vector<int>>
filter_ids(const v2::DnrRuleFilter* filter)
{
    if(!filter || !filter->ruleIds) return std::nullopt;
    return *filter->ruleIds;
}

} // namespace

std::string
DeclarativeNetRequestImpl::script_source_for_extension(WebExtension*)
{
    return R"dnr(
(function(maxDynamicRules, maxSessionRules, maxRegexRules) {
    const api = window.__webextensions_v2_implementations__ =
        window.__webextensions_v2_implementations__ || {};
    const dynamicId = "_dynamic";
    const sessionId = "_session";
    const resourceTypes = [
        "main_frame", "sub_frame", "stylesheet", "script", "image", "font",
        "object", "xmlhttprequest", "ping", "csp_report", "media", "websocket",
        "webtransport", "webbundle", "other",
    ];
    const resourceType = Object.freeze(Object.fromEntries(
        resourceTypes.map(type => [type.toUpperCase(), type])));
    api["DeclarativeNetRequest.resourceTypes"] = () => resourceType;
    api["DeclarativeNetRequest.dynamicRulesetId"] = () => dynamicId;
    api["DeclarativeNetRequest.sessionRulesetId"] = () => sessionId;
    api["DeclarativeNetRequest.maxDynamicRules"] = () => maxDynamicRules;
    api["DeclarativeNetRequest.maxSessionRules"] = () => maxSessionRules;
    api["DeclarativeNetRequest.maxRegexRules"] = () => maxRegexRules;

    const regexProgramSize = pattern => {
        const limit = 2048;
        const groups = [];
        let size = 4;
        let atom = 0;
        for(let i = 0; i < pattern.length; ++i) {
            const ch = pattern[i];
            if(ch === "\\") {
                ++i;
                atom = 4;
            } else if(ch === "[") {
                const start = i++;
                for(; i < pattern.length && pattern[i] !== "]"; ++i) {
                    if(pattern[i] === "\\") ++i;
                }
                atom = Math.max(4, (i - start - 1) * 4);
            } else if(ch === "(") {
                groups.push(size);
                if(pattern.slice(i + 1, i + 3) === "?:") i += 2;
                atom = 0;
            } else if(ch === ")") {
                atom = size - groups.pop();
                size -= atom;
            } else if(ch === "{") {
                const repeat = /^\{(\d+)(,(\d*))?\}/.exec(pattern.slice(i));
                if(repeat) {
                    const min = Number(repeat[1]);
                    const max = repeat[2] === undefined ? min
                        : repeat[3] === "" ? min + 1 : Number(repeat[3]);
                    size -= atom;
                    atom = Math.max(4, max * atom + (max - min) * 4);
                    i += repeat[0].length - 1;
                } else {
                    atom = 4;
                }
            } else {
                atom = 4;
            }
            size += atom;
            if(size > limit) return size;
        }
        return size;
    };

    const update = session => async ({args: {options}, invokeNative}) => {
        for(const {id, condition} of options.addRules || []) {
            if(condition.regexFilter !== undefined) {
                try {
                    new RegExp(condition.regexFilter, condition.isUrlFilterCaseSensitive ? "" : "i");
                } catch {
                    throw new Error("Rule with id " + id + " has an invalid regexFilter.");
                }
                if(regexProgramSize(condition.regexFilter) > 2048) {
                    throw new Error('Rule with id ' + id
                        + ' was skipped as the "regexFilter" value exceeded the 2KB memory limit when compiled. Learn more: '
                        + 'https://developer.chrome.com/docs/extensions/reference/api/declarativeNetRequest#regex-rules');
                }
            }
        }
        return invokeNative("updateRules", {session, options});
    };
    api["DeclarativeNetRequest.updateDynamicRules"] = update(false);
    api["DeclarativeNetRequest.updateSessionRules"] = update(true);

    const domainMatches = (host, domain) => {
        domain = domain.toLowerCase();
        return host !== "" && (host === domain || host.endsWith("." + domain));
    };
    const matchesLists = (value, included, excluded, compare = (a, b) => a === b) =>
        (!included || included.some(item => compare(value, item)))
        && (!excluded || !excluded.some(item => compare(value, item)));
    const escapeRegex = value => value.replace(/[.*+?^\x24{}()|[\]\\]/g, "\\$&");
    const urlFilterMatches = (url, filter, caseSensitive) => {
        const domainAnchor = filter.startsWith("||");
        const startAnchor = !domainAnchor && filter.startsWith("|");
        if(domainAnchor) filter = filter.slice(2);
        else if(startAnchor) filter = filter.slice(1);
        const endAnchor = filter.endsWith("|");
        if(endAnchor) filter = filter.slice(0, -1);
        const pattern = Array.from(filter, char => {
            if(char === "*") return ".*";
            if(char === "^") return "(?:[^a-zA-Z0-9_.%\\-]|$)";
            return escapeRegex(char);
        }).join("");
        const regex = new RegExp((startAnchor || domainAnchor ? "^" : "")
            + pattern + (endAnchor ? "$" : ""), caseSensitive ? "" : "i");
        if(!domainAnchor) return regex.test(url.href);
        const labels = url.hostname.split(".");
        const rest = (url.port ? ":" + url.port : "") + url.pathname + url.search;
        return url.hostname !== "" && labels.some((_, index) =>
            regex.test(labels.slice(index).join(".") + rest));
    };
    const matchesHeaderValue = (value, pattern) => {
        const glob = Array.from(pattern, char =>
            char === "*" ? ".*" : char === "?" ? "." : escapeRegex(char)).join("");
        return new RegExp("^" + glob + "$", "i").test(value);
    };
    const matchesHeaders = (headers, condition) => {
        const values = headers.get(condition.header.toLowerCase());
        return values !== undefined
            && (!condition.excludedValues
                || !values.some(value => condition.excludedValues.some(pattern => matchesHeaderValue(value, pattern))))
            && (!condition.values
                || values.some(value => condition.values.some(pattern => matchesHeaderValue(value, pattern))));
    };
    const hasHostPermission = (url, patterns) => patterns.some(pattern => {
        if(pattern === "<all_urls>") return ["http:", "https:", "file:", "ftp:"].includes(url.protocol);
        const parts = /^(\*|[a-z]+):\/\/([^/]*)\//i.exec(pattern);
        if(!parts) return false;
        const [, scheme, host] = parts;
        if(scheme === "*") {
            if(url.protocol !== "http:" && url.protocol !== "https:") return false;
        } else if(url.protocol !== scheme + ":") {
            return false;
        }
        return host === "*" || (host.startsWith("*.")
            ? domainMatches(url.hostname, host.slice(2)) : url.hostname === host);
    });
    const actionRanks = {redirect: 1, upgradeScheme: 2, block: 3, allowAllRequests: 4, allow: 5};
    const navigations = ["main_frame", "sub_frame"];
    const supportedSchemes = ["http:", "https:", "ws:", "wss:", "ftp:", "file:"];

    const matchesCondition = (condition, request) => {
        const {url, initiator, top, type, method, tabId, responseHeaders} = request;
        const host = url.hostname;
        const from = initiator?.hostname || "";
        if(condition.urlFilter && !urlFilterMatches(url, condition.urlFilter, condition.isUrlFilterCaseSensitive))
            return false;
        if(condition.regexFilter) {
            const regex = new RegExp(condition.regexFilter, condition.isUrlFilterCaseSensitive ? "" : "i");
            if(!regex.test(url.href)) return false;
        }
        if(type === "main_frame" && !condition.resourceTypes && !condition.excludedResourceTypes)
            return false;
        if(!matchesLists(type, condition.resourceTypes, condition.excludedResourceTypes)
            || !matchesLists(method, condition.requestMethods, condition.excludedRequestMethods)
            || !matchesLists(tabId, condition.tabIds, condition.excludedTabIds)
            || !matchesLists(host, condition.requestDomains, condition.excludedRequestDomains, domainMatches)
            || !matchesLists(from, condition.initiatorDomains ?? condition.domains,
                condition.excludedInitiatorDomains ?? condition.excludedDomains, domainMatches)
            || !matchesLists(top?.hostname || "", condition.topDomains, condition.excludedTopDomains, domainMatches)) {
            return false;
        }
        if(condition.domainType === "firstParty" || condition.domainType === "thirdParty") {
            const sameDomain = domainMatches(host, from) || domainMatches(from, host);
            if(sameDomain !== (condition.domainType === "firstParty")) return false;
        }
        return (!condition.responseHeaders
                || (responseHeaders && condition.responseHeaders.some(header => matchesHeaders(responseHeaders, header))))
            && (!condition.excludedResponseHeaders
                || (responseHeaders && !condition.excludedResponseHeaders.some(header => matchesHeaders(responseHeaders, header))));
    };

    function requestUrl(value, label) {
        let url;
        try {
            url = new URL(value);
        } catch {
            throw new Error("Invalid test request " + label + ".");
        }
        url.hash = "";
        return url;
    }

    async function match({args: {request, options}, invokeNative}) {
        if(options?.includeOtherExtensions)
            throw new Error("Cross-extension testMatchOutcome is not supported.");
        const url = requestUrl(request.url, "URL");
        const initiator = request.initiator === undefined ? undefined : requestUrl(request.initiator, "initiator");
        const top = request.topUrl === undefined ? initiator : requestUrl(request.topUrl, "top URL");
        const tabId = request.tabId === undefined ? -1 : request.tabId;
        if(!Number.isInteger(tabId) || tabId < -1 || tabId > 2147483647)
            throw new Error("Invalid test request tab ID.");

        let responseHeaders;
        if(request.responseHeaders !== undefined) {
            responseHeaders = new Map();
            for(const [header, values] of Object.entries(request.responseHeaders)) {
                if(!/^[!#$%&'*+\-.^_\x60|~\w]+$/.test(header))
                    throw new Error('Invalid header name "' + header + '".');
                if(!Array.isArray(values))
                    throw new Error('Values for header "' + header + '" must be specified as a list.');
                if(values.some(value => typeof value !== "string" || /[\r\n\0]/.test(value)))
                    throw new Error('Invalid header value for header "' + header + '".');
                const key = header.toLowerCase();
                responseHeaders.set(key, (responseHeaders.get(key) || []).concat(values));
            }
        }
        const ownInitiator = initiator && initiator.protocol === location.protocol
            && initiator.hostname === location.hostname;
        if(!supportedSchemes.includes(url.protocol)
            || (initiator && !supportedSchemes.includes(initiator.protocol) && !ownInitiator)) {
            return {matchedRules: []};
        }
        const details = {url, initiator, top, tabId, responseHeaders, type: request.type,
            method: request.method === undefined ? "get" : request.method.toLowerCase()};
        const rulesets = await invokeNative("rulesForMatch", {});
        const matchingRules = [];
        let origins;
        for(const [rulesetId, rules] of Object.entries(rulesets)) {
            for(const rule of rules) {
                if(!matchesCondition(rule.condition, details)) continue;
                const type = rule.action.type;
                if(type === "redirect" || type === "modifyHeaders") {
                    origins ??= (await chrome.permissions.getAll()).origins;
                    if(!hasHostPermission(url, origins)
                        || (initiator && !navigations.includes(request.type) && !hasHostPermission(initiator, origins)))
                        continue;
                }
                matchingRules.push({ruleId: rule.id, rulesetId, priority: rule.priority ?? 1, type});
            }
        }
        matchingRules.sort((a, b) => b.priority - a.priority
            || (actionRanks[b.type] ?? 0) - (actionRanks[a.type] ?? 0)
            || (a.rulesetId === b.rulesetId ? a.ruleId - b.ruleId : a.rulesetId === sessionId ? -1 : 1));
        const terminal = matchingRules.find(rule => rule.type !== "modifyHeaders");
        const headers = matchingRules.filter(rule => rule.type === "modifyHeaders");
        let effective;
        if(!terminal) effective = headers;
        else if(terminal.type === "allow" || terminal.type === "allowAllRequests") {
            effective = headers.filter(rule => rule.priority > terminal.priority);
            if(location.protocol === "moz-extension:") effective.unshift(terminal);
            else if(effective.length === 0) effective.push(terminal);
        } else {
            effective = [terminal];
        }
        return {matchedRules: effective.map(({ruleId, rulesetId}) => ({ruleId, rulesetId}))};
    }

    api["DeclarativeNetRequest.testMatchOutcome"] = context => {
        const {request, options} = context.args;
        for(const property of ["url", "type"]) {
            if(request[property] === undefined)
                throw new TypeError('Type error for parameter request (Property "' + property + '" is required)');
        }
        for(const property of ["url", "type", "initiator", "topUrl", "method"]) {
            if(request[property] !== undefined && typeof request[property] !== "string")
                throw new TypeError('Type error for parameter request (Property "' + property + '" must be a string)');
        }
        if(!resourceTypes.includes(request.type))
            throw new TypeError('Error processing type: Invalid enumeration value "' + request.type + '"');
        if(request.responseHeaders !== undefined && (request.responseHeaders === null
            || typeof request.responseHeaders !== "object" || Array.isArray(request.responseHeaders)))
            throw new TypeError('Type error for parameter request (Property "responseHeaders" must be an object)');
        if(options?.includeOtherExtensions !== undefined && typeof options.includeOtherExtensions !== "boolean")
            throw new TypeError('Type error for parameter options (Property "includeOtherExtensions" must be a boolean)');
        return match(context);
    };
})()dnr" + std::to_string(max_dynamic_rules) + ", "
        + std::to_string(max_session_rules) + ", " + std::to_string(max_regex_rules) + ");";
}

void
DeclarativeNetRequestImpl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = std::move(profile_world);
}

void
DeclarativeNetRequestImpl::with_dynamic_rules(
    const std::string& extension_id, RuleOperation operation)
{
    auto& state = m_rules[extension_id];
    state.pending.push_back(std::move(operation));
    if(state.pending.size() != 1) return;
    load_dynamic_rules(extension_id, m_profile_world);
}

void
DeclarativeNetRequestImpl::finish_dynamic_operation(const std::string& extension_id)
{
    auto& state = m_rules.at(extension_id);
    state.pending.pop_front();
    if(state.pending.empty()) {
        state.dynamic.reset();
        return;
    }
    auto run = std::move(state.pending.front());
    run(state.dynamic ? &*state.dynamic : nullptr,
        [this, extension_id] { finish_dynamic_operation(extension_id); });
}

detached_task
DeclarativeNetRequestImpl::load_dynamic_rules(
    std::string extension_id, std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    auto world = profile_world.lock();
    if(!world) co_return;
    const std::weak_ptr lifetime(m_lifetime);
    auto* api = &world->core_api();
    world.reset();
    orion::ExtensionStorageAreas::GetQuery query{
        .extension_id = orion::ExtensionId(extension_id),
        .storage_id = storage_area,
        .key_values = {{.key = storage_key}},
    };
    auto reply = co_await async(invoke(api, &orion::CoreApi::extension_storage_areas_get), query);
    world = profile_world.lock();
    if(!world || lifetime.expired()) co_return;

    auto& state = m_rules.at(extension_id);
    if(!reply.err) {
        if(reply.key_values.empty() || !reply.key_values.front().value) {
            state.dynamic.emplace();
        } else {
            auto decoded = rfl::json::read<std::vector<v2::DnrRuleStorage>>(
                *reply.key_values.front().value);
            if(decoded) {
                state.dynamic.emplace();
                for(auto& rule : decoded.value()) {
                    state.dynamic->emplace(rule.id, std::move(rule));
                }
            }
        }
    }
    auto run = std::move(state.pending.front());
    run(state.dynamic ? &*state.dynamic : nullptr,
        [this, extension_id] { finish_dynamic_operation(extension_id); });
}

detached_task
DeclarativeNetRequestImpl::save_dynamic_rules(
    v2::Promise<void> promise, RuleSet* target, RuleSet rules,
    std::function<void()> done, std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    auto world = profile_world.lock();
    if(!world) co_return;
    const std::weak_ptr lifetime(m_lifetime);
    std::vector<v2::DnrRuleStorage> data;
    data.reserve(rules.size());
    for(const auto& [id, rule] : rules) data.push_back(rule);
    auto* api = &world->core_api();
    world.reset();
    orion::ExtensionStorageAreas::SetQuery query{
        .extension_id = orion::ExtensionId(promise.extension_id()),
        .storage_id = storage_area,
        .key_values = {{.key = storage_key, .value = rfl::json::write(data)}},
    };
    auto reply = co_await async(invoke(api, &orion::CoreApi::extension_storage_areas_set), query);
    world = profile_world.lock();
    if(!world || lifetime.expired()) co_return;
    if(reply.err) {
        promise.reject("Unable to save dynamic rules.");
    } else {
        *target = std::move(rules);
        promise.resolve();
    }
    done();
}

std::optional<std::string>
DeclarativeNetRequestImpl::apply_update(
    RuleSet& rules, bool session, const v2::DnrUpdateOptionsStorage& options)
{
    if(options.removeRuleIds) {
        for(int id : *options.removeRuleIds) rules.erase(id);
    }
    if(options.addRules) {
        for(const auto& rule : *options.addRules) {
            if(!session && (rule.condition.tabIds || rule.condition.excludedTabIds)) {
                return "Tab IDs are only supported in session rules.";
            }
            if(rule.condition.regexFilter && rule.condition.urlFilter) {
                return "A rule cannot specify both urlFilter and regexFilter.";
            }
            if(!rules.emplace(rule.id, rule).second) {
                return "Rule with id " + std::to_string(rule.id) + " does not have a unique ID.";
            }
        }
    }
    if(std::cmp_greater(rules.size(), session ? max_session_rules : max_dynamic_rules)) {
        return session
            ? "Number of rules in ruleset \"_session\" exceeds MAX_NUMBER_OF_SESSION_RULES."
            : "Number of rules in ruleset \"_dynamic\" exceeds MAX_NUMBER_OF_DYNAMIC_RULES.";
    }
    auto regex_count = std::ranges::count_if(rules, [](const auto& entry) {
        return entry.second.condition.regexFilter.has_value();
    });
    if(regex_count > max_regex_rules) {
        return session ? "Session rule count for regex rules exceeded."
                       : "Dynamic rule count for regex rules exceeded.";
    }
    return std::nullopt;
}

void
DeclarativeNetRequestImpl::updateRules(
    v2::Promise<void> promise, const bool& session, const v2::DnrUpdateOptions& options)
{
    auto update = v2::to_storage(options);
    const auto extension_id = promise.extension_id();
    if(session) {
        auto& current = m_rules[extension_id].session;
        auto next = current;
        if(auto error = apply_update(next, true, update)) {
            promise.reject(*error);
            return;
        }
        current = std::move(next);
        promise.resolve();
        return;
    }
    with_dynamic_rules(extension_id,
        [this, promise = std::move(promise), update = std::move(update)](
            RuleSet* current, std::function<void()> done) mutable {
            if(!current) {
                promise.reject("Unable to load dynamic rules.");
            } else {
                auto next = *current;
                if(auto error = apply_update(next, false, update)) {
                    promise.reject(*error);
                } else {
                    save_dynamic_rules(std::move(promise), current, std::move(next),
                        std::move(done), m_profile_world);
                    return;
                }
            }
            done();
        });
}

void
DeclarativeNetRequestImpl::resolve_rules(
    v2::Promise<std::vector<v2::DnrRule>> promise,
    const RuleSet& rules, const std::optional<std::vector<int>>& ids)
{
    std::vector<v2::DnrRule> result;
    if(!ids) {
        result.reserve(rules.size());
        for(const auto& [id, rule] : rules) result.push_back(v2::from_storage(rule));
    } else {
        const std::set<int> selected(ids->begin(), ids->end());
        for(int id : selected) {
            if(auto it = rules.find(id); it != rules.end()) {
                result.push_back(v2::from_storage(it->second));
            }
        }
    }
    promise.resolve(result);
}

void
DeclarativeNetRequestImpl::getDynamicRules(
    v2::Promise<std::vector<v2::DnrRule>> promise, const v2::DnrRuleFilter* filter)
{
    const auto extension_id = promise.extension_id();
    with_dynamic_rules(extension_id, [promise = std::move(promise), ids = filter_ids(filter)](
        RuleSet* rules, std::function<void()> done) {
        if(rules) resolve_rules(promise, *rules, ids);
        else promise.reject("Unable to load dynamic rules.");
        done();
    });
}

void
DeclarativeNetRequestImpl::getSessionRules(
    v2::Promise<std::vector<v2::DnrRule>> promise, const v2::DnrRuleFilter* filter)
{
    resolve_rules(promise, m_rules[promise.extension_id()].session, filter_ids(filter));
}

void
DeclarativeNetRequestImpl::rulesForMatch(v2::Promise<rfl::Generic> promise)
{
    const auto extension_id = promise.extension_id();
    with_dynamic_rules(extension_id, [this, promise = std::move(promise)](
        RuleSet* rules, std::function<void()> done) {
        if(!rules) {
            promise.reject("Unable to load dynamic rules.");
        } else {
            rfl::Generic::Object result;
            const auto append = [&result](const char* ruleset_id, const RuleSet& ruleset) {
                std::vector<v2::DnrRuleStorage> data;
                data.reserve(ruleset.size());
                for(const auto& [id, rule] : ruleset) data.push_back(rule);
                result[ruleset_id] = rfl::json::read<rfl::Generic>(rfl::json::write(data)).value();
            };
            append("_dynamic", *rules);
            append("_session", m_rules.at(promise.extension_id()).session);
            promise.resolve(rfl::Generic(std::move(result)));
        }
        done();
    });
}

} // namespace WebExtensions
