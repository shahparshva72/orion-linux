#include <core/webextensions/private/declarative_net_request.h>

#include <algorithm>
#include <set>

#include <libpsl.h>
#include <re2/re2.h>

#include <core/webkit_bridge.h>
#include <core/webextensions/extension.h>
#include <core/webextensions/runtime.h>

namespace WebExtensions {

namespace {

constexpr char storage_area[] = "declarativeNetRequest";
constexpr char storage_key[] = "dynamicRules";
constexpr int max_chrome_dynamic_rules = 30000;
constexpr int max_unsafe_dynamic_rules = 5000;
constexpr int max_firefox_dynamic_rules = 5000;
constexpr int max_session_rules = 5000;
constexpr int max_regex_rules = 1000;

bool
is_chrome(const WebExtension* extension)
{
    return extension && extension->manifest_uri().value_or("").starts_with("chrome-extension:");
}

orion::ExtensionStorageAreas::GetQuery
dynamic_rule_query(const std::string& extension_id)
{
    return {
        .extension_id = orion::ExtensionId(extension_id),
        .storage_id = storage_area,
        .key_values = {{.key = storage_key}},
    };
}

std::string
registrable_domain(std::string host)
{
    if(host.ends_with('.')) host.pop_back();
    const bool ipv4 = std::ranges::all_of(host, [](char ch) {
        return ch == '.' || (ch >= '0' && ch <= '9');
    });
    if(!host.empty() && !ipv4 && host.front() != '[') {
        if(const auto* domain = psl_registrable_domain(psl_builtin(), host.c_str())) return domain;
    }
    return host;
}

RE2::Options
regex_options(const v2::DnrRuleStorage& rule)
{
    RE2::Options options;
    options.set_log_errors(false);
    options.set_case_sensitive(rule.condition.isUrlFilterCaseSensitive.value_or(false));
    const auto redirect = rule.action.redirect
        ? rule.action.redirect->to_object() : rfl::Generic().to_object();
    options.set_never_capture(!redirect || redirect.value().count("regexSubstitution") == 0);
    options.set_max_mem(2048);
    return options;
}

std::optional<std::vector<int>>
filter_ids(const v2::DnrRuleFilter* filter)
{
    if(!filter || !filter->ruleIds) return std::nullopt;
    return *filter->ruleIds;
}

} // namespace

std::string
DeclarativeNetRequestImpl::script_source_for_extension(WebExtension* extension)
{
    return R"dnr(
(function(isChrome, maxDynamicRules, maxUnsafeDynamicRules, maxSessionRules, maxRegexRules) {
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
    api["DeclarativeNetRequest.maxUnsafeDynamicRules"] = () => isChrome ? maxUnsafeDynamicRules : undefined;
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
            if(!isChrome && condition.regexFilter !== undefined) {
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
        if(values === undefined) return false;
        return (!condition.excludedValues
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
    const comparesRules = (a, b) => b.priority - a.priority
        || (actionRanks[b.type] ?? 0) - (actionRanks[a.type] ?? 0)
        || (a.rulesetId === b.rulesetId ? a.ruleId - b.ruleId : a.rulesetId === sessionId ? -1 : 1);
    const isAllow = rule => rule?.type === "allow" || rule?.type === "allowAllRequests";
    const terminalRule = rules => rules.find(rule => rule.type !== "modifyHeaders");

    const effectiveRules = (rules, terminal) => {
        if(terminal && !isAllow(terminal)) return [terminal];
        const headers = rules.filter(rule => rule.type === "modifyHeaders"
            && (!terminal || rule.priority > terminal.priority));
        return terminal && (!isChrome || headers.length === 0) ? [terminal, ...headers] : headers;
    };

    const matchesCondition = (condition, request) => {
        const {url, initiator, top, type, method, tabId, responseHeaders, firstParty} = request;
        const host = url.hostname;
        const from = initiator?.hostname || "";
        if(condition.urlFilter && !urlFilterMatches(url, condition.urlFilter, condition.isUrlFilterCaseSensitive))
            return false;
        if(!isChrome && condition.regexFilter) {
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
            if(firstParty !== (condition.domainType === "firstParty")) return false;
        }
        return (!condition.responseHeaders
                || condition.responseHeaders.some(header => matchesHeaders(responseHeaders, header)))
            && (!condition.excludedResponseHeaders
                || !condition.excludedResponseHeaders.some(header => matchesHeaders(responseHeaders, header)));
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

        const responseHeaders = new Map();
        if(request.responseHeaders !== undefined) {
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
        const nativeArgs = {url: url.href, host: url.hostname};
        if(initiator) nativeArgs.initiatorHost = initiator.hostname;
        const {firstParty, rulesets} = await invokeNative("rulesForMatch", nativeArgs);
        const method = !isChrome || ["http:", "https:"].includes(url.protocol)
            ? (request.method ?? "get").toLowerCase() : undefined;
        const details = {url, initiator, top, tabId, responseHeaders, firstParty, type: request.type, method};
        const beforeRequest = [];
        const afterResponse = [];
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
                const phase = rule.condition.responseHeaders || rule.condition.excludedResponseHeaders
                    ? afterResponse : beforeRequest;
                phase.push({ruleId: rule.id, rulesetId, priority: rule.priority ?? 1, type});
            }
        }
        beforeRequest.sort(comparesRules);
        afterResponse.sort(comparesRules);
        const terminal = terminalRule(beforeRequest);
        let effective;
        if(terminal && !isAllow(terminal)) {
            effective = [terminal];
        } else {
            const responseRules = terminal ? afterResponse.filter(rule => rule.priority > terminal.priority)
                : afterResponse;
            const responseTerminal = terminalRule(responseRules);
            effective = effectiveRules([...beforeRequest, ...responseRules].sort(comparesRules),
                responseTerminal ?? terminal);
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
})()dnr" + std::string(is_chrome(extension) ? "true" : "false") + ", "
        + std::to_string(is_chrome(extension) ? max_chrome_dynamic_rules : max_firefox_dynamic_rules) + ", "
        + std::to_string(max_unsafe_dynamic_rules) + ", "
        + std::to_string(max_session_rules) + ", " + std::to_string(max_regex_rules) + ");";
}

void
DeclarativeNetRequestImpl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = std::move(profile_world);
}

std::optional<DeclarativeNetRequestImpl::RuleSet>
DeclarativeNetRequestImpl::decode_dynamic_rules(const std::optional<std::string>& value)
{
    RuleSet rules;
    if(!value) return rules;
    auto decoded = rfl::json::read<std::vector<v2::DnrRuleStorage>>(*value);
    if(!decoded) return std::nullopt;
    for(auto& rule : decoded.value()) rules.emplace(rule.id, std::move(rule));
    return rules;
}

std::optional<std::string>
DeclarativeNetRequestImpl::apply_update(
    RuleSet& rules, bool session, bool chrome, const v2::DnrUpdateOptionsStorage& options)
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
            if(chrome && rule.condition.regexFilter) {
                const RE2 regex(*rule.condition.regexFilter, regex_options(rule));
                if(regex.error_code() == RE2::ErrorPatternTooLarge) {
                    return "Rule with id " + std::to_string(rule.id)
                        + " was skipped as the \"regexFilter\" value exceeded the 2KB memory limit when compiled. Learn more: "
                        + "https://developer.chrome.com/docs/extensions/reference/api/declarativeNetRequest#regex-rules";
                }
                if(!regex.ok()) {
                    return "Rule with id " + std::to_string(rule.id) + " has an invalid regexFilter.";
                }
            }
            if(rule.action.type == "redirect") {
                const auto redirect = rule.action.redirect
                    ? rule.action.redirect->to_object() : rfl::Generic().to_object();
                if(!redirect || !std::ranges::any_of(redirect.value(), [](const auto& entry) {
                    const auto& [key, value] = entry;
                    if(key == "transform") return value.to_object().has_value();
                    if(key == "url" || key == "extensionPath" || key == "regexSubstitution") {
                        const auto target = value.to_string();
                        return target && !target.value().empty();
                    }
                    return false;
                })) {
                    return "A redirect rule must specify a target.";
                }
            }
            if(rule.action.type == "modifyHeaders"
                && (!rule.action.requestHeaders || rule.action.requestHeaders->empty())
                && (!rule.action.responseHeaders || rule.action.responseHeaders->empty())) {
                return "A modifyHeaders rule must specify at least one header operation.";
            }
            if(!rules.emplace(rule.id, rule).second) {
                return "Rule with id " + std::to_string(rule.id) + " does not have a unique ID.";
            }
        }
    }
    const int limit = session ? max_session_rules
        : chrome ? max_chrome_dynamic_rules : max_firefox_dynamic_rules;
    if(std::cmp_greater(rules.size(), limit)) {
        return session
            ? "Number of rules in ruleset \"_session\" exceeds MAX_NUMBER_OF_SESSION_RULES."
            : "Number of rules in ruleset \"_dynamic\" exceeds MAX_NUMBER_OF_DYNAMIC_RULES.";
    }
    if(!session && chrome && std::ranges::count_if(rules, [](const auto& entry) {
        const auto& action = entry.second.action.type;
        return action == "redirect" || action == "modifyHeaders";
    }) > max_unsafe_dynamic_rules) {
        return "Number of unsafe dynamic rules exceeds the limit.";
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
    const auto world = m_profile_world.lock();
    const auto extension = world && world->runtime()
        ? world->runtime()->extension_for_id(orion::ExtensionId(extension_id)) : nullptr;
    if(!extension) {
        promise.reject("Unable to identify the extension.");
        return;
    }
    const bool chrome = is_chrome(extension.get());
    if(session) {
        auto& current = m_session_rules[extension_id];
        auto next = current;
        if(auto error = apply_update(next, true, chrome, update)) {
            promise.reject(*error);
            return;
        }
        current = std::move(next);
        promise.resolve();
        return;
    }
    world->core_api().extension_storage_area_transform(dynamic_rule_query(extension_id),
        [chrome, update = std::move(update)](std::optional<std::string>& value) -> orion::Error {
            auto rules = decode_dynamic_rules(value);
            if(!rules) RAISE(orion::ErrorCode::invalid_format, "Unable to load dynamic rules.");
            if(auto error = apply_update(*rules, false, chrome, update))
                RAISE(orion::ErrorCode::argument, "%s", error->c_str());
            std::vector<v2::DnrRuleStorage> data;
            data.reserve(rules->size());
            for(auto& [id, rule] : *rules) data.push_back(std::move(rule));
            value = rfl::json::write(data);
            SUCCEED();
        }, [promise = std::move(promise)](orion::Error error) {
            if(error) promise.reject(error.message());
            else promise.resolve();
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
    get_dynamic_rules(std::move(promise), filter_ids(filter));
}

detached_task
DeclarativeNetRequestImpl::get_dynamic_rules(
    v2::Promise<std::vector<v2::DnrRule>> promise, std::optional<std::vector<int>> ids)
{
    const auto world = m_profile_world.lock();
    if(!world) {
        promise.reject("Unable to load dynamic rules.");
        co_return;
    }
    auto query = dynamic_rule_query(promise.extension_id());
    auto reply = co_await async(invoke(&world->core_api(), &orion::CoreApi::extension_storage_areas_get), query);
    auto rules = reply.err ? std::nullopt
        : decode_dynamic_rules(reply.key_values.empty() ? std::nullopt : reply.key_values.front().value);
    if(rules) resolve_rules(promise, *rules, ids);
    else promise.reject("Unable to load dynamic rules.");
}

void
DeclarativeNetRequestImpl::getSessionRules(
    v2::Promise<std::vector<v2::DnrRule>> promise, const v2::DnrRuleFilter* filter)
{
    resolve_rules(promise, m_session_rules[promise.extension_id()], filter_ids(filter));
}

void
DeclarativeNetRequestImpl::rulesForMatch(
    v2::Promise<rfl::Generic> promise, const std::string& url,
    const std::string& host, const std::string* initiator_host)
{
    rules_for_match(std::move(promise), url, host,
        initiator_host ? std::optional<std::string>(*initiator_host) : std::nullopt);
}

detached_task
DeclarativeNetRequestImpl::rules_for_match(
    v2::Promise<rfl::Generic> promise, std::string url, std::string host,
    std::optional<std::string> initiator_host)
{
    auto world = m_profile_world.lock();
    const auto extension = world && world->runtime()
        ? world->runtime()->extension_for_id(orion::ExtensionId(promise.extension_id())) : nullptr;
    if(!extension) {
        promise.reject("Unable to identify the extension.");
        co_return;
    }
    const bool chrome = is_chrome(extension.get());
    auto* api = &world->core_api();
    world.reset();
    const std::weak_ptr lifetime(m_lifetime);
    auto query = dynamic_rule_query(promise.extension_id());
    auto reply = co_await async(invoke(api, &orion::CoreApi::extension_storage_areas_get), query);
    if(lifetime.expired()) co_return;
    auto rules = reply.err ? std::nullopt
        : decode_dynamic_rules(reply.key_values.empty() ? std::nullopt : reply.key_values.front().value);
    if(!rules) {
        promise.reject("Unable to load dynamic rules.");
        co_return;
    }
    rfl::Generic::Object rulesets;
    const auto append = [&](const char* ruleset_id, const RuleSet& ruleset) {
        std::vector<v2::DnrRuleStorage> data;
        data.reserve(ruleset.size());
        for(const auto& [id, rule] : ruleset) {
            if(chrome && rule.condition.regexFilter
                && !RE2::PartialMatch(url, RE2(*rule.condition.regexFilter, regex_options(rule)))) {
                continue;
            }
            data.push_back(rule);
        }
        rulesets[ruleset_id] = rfl::json::read<rfl::Generic>(rfl::json::write(data)).value();
    };
    append("_dynamic", *rules);
    append("_session", m_session_rules[promise.extension_id()]);
    rfl::Generic::Object result;
    result["firstParty"] = !host.empty() && initiator_host
        && registrable_domain(host) == registrable_domain(*initiator_host);
    result["rulesets"] = rfl::Generic(std::move(rulesets));
    promise.resolve(rfl::Generic(std::move(result)));
}

} // namespace WebExtensions
