#include <core/webextensions/private/proxy.h>

#include <array>
#include <charconv>

namespace WebExtensions {
namespace {

using Settings = orion::bridge::NetworkProxySettings;
using Object = rfl::Generic::Object;

constexpr std::array chrome_rules{
    std::pair{"http", "proxyForHttp"},
    std::pair{"https", "proxyForHttps"},
    std::pair{"ftp", "proxyForFtp"},
};

std::string string_value(const Object& object, const char* key, std::string fallback = {})
{
    const auto value = object.get(key);
    return value ? value.value().to_string().value_or("") : std::move(fallback);
}

std::string proxy_uri(const std::string& scheme, std::string host, int port)
{
    if((scheme != "http" && scheme != "https" && scheme != "socks4" && scheme != "socks5")
        || port < 1 || port > 65535 || host.empty())
        return {};
    if(host.front() == '[' && host.back() == ']')
        host = host.substr(1, host.size() - 2);
    if(host.empty() || host.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:") != std::string::npos)
        return {};
    if(host.find(':') != std::string::npos)
        host = "[" + host + "]";
    return scheme + "://" + host + ":" + std::to_string(port);
}

std::string chrome_proxy_uri(const rfl::Generic& value)
{
    const auto server = value.to_object();
    if(!server) return {};
    const auto& object = server.value();
    const auto scheme = string_value(object, "scheme", "http");
    int port = scheme == "https" ? 443 : scheme == "http" ? 80 : 1080;
    if(const auto field = object.get("port")) {
        const auto number = field.value().to_double();
        if(!number || !(number.value() >= 1 && number.value() <= 65535)
            || number.value() != static_cast<int>(number.value()))
            return {};
        port = static_cast<int>(number.value());
    }
    return proxy_uri(scheme, string_value(object, "host"), port);
}

std::string firefox_proxy_uri(std::string_view address, int port)
{
    std::string scheme = "http";
    if(const auto prefix = address.find("://"); prefix != std::string_view::npos) {
        scheme = address.substr(0, prefix);
        if(scheme != "http" && scheme != "https") return {};
        port = scheme == "https" ? 443 : 80;
        address.remove_prefix(prefix + 3);
    }
    const auto host_end = address.starts_with('[') ? address.find(']') : 0;
    if(host_end == std::string_view::npos) return {};
    const auto separator = address.find(':', host_end);
    if(separator != std::string_view::npos) {
        const auto* end = address.data() + address.size();
        const auto [parsed, error] = std::from_chars(address.data() + separator + 1, end, port);
        if(error != std::errc{} || parsed != end) return {};
    }
    return proxy_uri(scheme, std::string(address.substr(0, separator)), port);
}

bool add_bypass(Settings& settings, std::string host)
{
    if(host.empty() || host.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.:-*[]/") != std::string::npos)
        return false;
    settings.bypass_hosts.push_back(std::move(host));
    return true;
}

std::variant<Settings, std::string> parse_settings(const rfl::Generic& value, bool firefox)
{
    const auto object = value.to_object();
    if(!object) return "proxy.settings value must be an object";
    Settings settings;
    const auto mode = string_value(object.value(), firefox ? "proxyType" : "mode");
    if(mode == "system") return settings;
    if(mode == (firefox ? "none" : "direct")) {
        settings.mode = Settings::Mode::Direct;
        return settings;
    }
    if(mode != (firefox ? "manual" : "fixed_servers"))
        return "Unsupported proxy mode: " + mode;

    settings.mode = Settings::Mode::Fixed;
    if(firefox) {
        for(const auto& [scheme, key] : {std::pair{"http", "http"}, std::pair{"https", "ssl"}}) {
            const auto field = object.value().get(key);
            if(!field) continue;
            const auto address = field.value().to_string();
            if(!address) return "Invalid proxy server";
            if(address.value().empty()) continue;
            auto uri = firefox_proxy_uri(address.value(), key == std::string_view("ssl") ? 443 : 80);
            if(uri.empty()) return "Invalid proxy server";
            settings.scheme_proxies.emplace(scheme, std::move(uri));
        }
        for(const auto& [key, field] : object.value()) {
            if(key != "proxyType" && key != "http" && key != "ssl")
                return "Unsupported Firefox proxy option: " + key;
        }
    } else {
        const auto field = object.value().get("rules");
        if(!field) return "Missing fixed proxy rules";
        const auto rules = field.value().to_object();
        if(!rules) return "Invalid fixed proxy rules";
        for(const auto& [scheme, key] : chrome_rules) {
            if(const auto server = rules.value().get(key)) {
                auto uri = chrome_proxy_uri(server.value());
                if(uri.empty()) return "Invalid proxy server";
                settings.scheme_proxies.emplace(scheme, std::move(uri));
            }
        }
        for(const auto* key : {"singleProxy", "fallbackProxy"}) {
            if(const auto server = rules.value().get(key)) {
                if(!settings.default_proxy.empty()
                    || (std::string_view(key) == "singleProxy" && !settings.scheme_proxies.empty()))
                    return "singleProxy cannot be combined with other proxy rules";
                settings.default_proxy = chrome_proxy_uri(server.value());
                if(settings.default_proxy.empty()) return "Invalid proxy server";
                settings.single_proxy = std::string_view(key) == "singleProxy";
            }
        }
        if(const auto bypass = rules.value().get("bypassList")) {
            const auto hosts = bypass.value().to_array();
            if(!hosts) return "Invalid proxy bypass list";
            for(const auto& host : hosts.value()) {
                if(!add_bypass(settings, host.to_string().value_or("")))
                    return "Unsupported proxy bypass pattern";
            }
        }
        const auto proxy_for = [&](const char* scheme) -> const std::string& {
            const auto proxy = settings.scheme_proxies.find(scheme);
            return proxy == settings.scheme_proxies.end() ? settings.default_proxy : proxy->second;
        };
        const auto& http = proxy_for("http");
        const auto& https = proxy_for("https");
        const auto& websocket = !settings.default_proxy.empty() ? settings.default_proxy
            : !https.empty() ? https : http;
        if(http != websocket || https != websocket)
            return "Unsupported proxy rules: WebSocket handshakes share HTTP and HTTPS proxy settings";
    }
    if(settings.default_proxy.empty() && settings.scheme_proxies.empty())
        return "Missing fixed proxy server";
    return settings;
}

rfl::Generic chrome_server(const std::string& uri)
{
    const auto sep = uri.find("://");
    const auto port_sep = uri.rfind(':');
    auto host = uri.substr(sep + 3, port_sep - (sep + 3));
    if(host.front() == '[') host = host.substr(1, host.size() - 2);
    Object server;
    server["scheme"] = uri.substr(0, sep);
    server["host"] = std::move(host);
    server["port"] = std::stod(uri.substr(port_sep + 1));
    return server;
}

Object settings_value(const Settings& settings, bool firefox)
{
    using Mode = Settings::Mode;
    Object value;
    if(settings.mode == Mode::System) {
        value[firefox ? "proxyType" : "mode"] = std::string("system");
        return value;
    }
    if(settings.mode == Mode::Direct) {
        value[firefox ? "proxyType" : "mode"] = std::string(firefox ? "none" : "direct");
        return value;
    }
    if(firefox) {
        value["proxyType"] = std::string("manual");
        for(const auto& [scheme, key] : {std::pair{"http", "http"}, std::pair{"https", "ssl"}}) {
            const auto found = settings.scheme_proxies.find(scheme);
            const auto& uri = found != settings.scheme_proxies.end() ? found->second : settings.default_proxy;
            if(uri.starts_with("http://")) value[key] = uri.substr(7);
            else if(uri.starts_with("https://")) value[key] = uri;
        }
        return value;
    }
    Object rules;
    for(const auto& [scheme, key] : chrome_rules) {
        if(const auto found = settings.scheme_proxies.find(scheme); found != settings.scheme_proxies.end())
            rules[key] = chrome_server(found->second);
    }
    if(!settings.default_proxy.empty())
        rules[settings.single_proxy ? "singleProxy" : "fallbackProxy"] =
            chrome_server(settings.default_proxy);
    if(!settings.bypass_hosts.empty()) {
        rfl::Generic::Array hosts;
        for(const auto& host : settings.bypass_hosts) hosts.emplace_back(host);
        rules["bypassList"] = std::move(hosts);
    }
    value["mode"] = std::string("fixed_servers");
    value["rules"] = std::move(rules);
    return value;
}

bool supported_scope(const std::string* scope, const std::weak_ptr<orion::bridge::ProfileWorld>& owner)
{
    if(!scope) return true;
    const auto world = owner.lock();
    return world && world->private_mode() == orion::PrivateMode::no
        && (*scope == "regular" || *scope == "regular_only");
}

template<typename T>
void settle(v2::Promise<T> promise, const std::variant<bool, std::string>& result)
{
    if(const auto* error = std::get_if<std::string>(&result))
        promise.reject(*error);
    else if constexpr(std::is_same_v<T, void>)
        promise.resolve();
    else
        promise.resolve(std::get<bool>(result));
}

} // namespace

void ProxySettingsImpl::set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> world)
{
    m_world = std::move(world);
}

bool ProxySettingsImpl::apply(const Settings& settings)
{
    const auto world = m_world.lock();
    const auto factory = world ? world->web_view_factory_bridge().lock() : nullptr;
    return factory && factory->apply_network_proxy_settings(settings);
}

void ProxySettingsImpl::get_settings(
    v2::Promise<v2::ProxySetting> promise, const v2::ProxyGetDetails& details, bool firefox)
{
    if(details.incognito && *details.incognito) {
        promise.reject("Incognito proxy settings are not supported");
        return;
    }
    const v2::ProxySettingStorage result{
        settings_value(m_settings, firefox),
        m_owner.empty() ? "controllable_by_this_extension" : m_owner == promise.extension_id()
            ? "controlled_by_this_extension" : "controlled_by_other_extensions",
    };
    promise.resolve(v2::from_storage(result));
}

std::variant<bool, std::string> ProxySettingsImpl::set_settings(
    const std::string& extension_id, const v2::ProxySetDetails& details, bool firefox)
{
    if(!supported_scope(details.scope, m_world))
        return "Unsupported proxy settings scope: " + *details.scope;
    if(!m_owner.empty() && m_owner != extension_id)
        return "Proxy settings are controlled by another extension";
    auto result = parse_settings(details.value, firefox);
    if(const auto* error = std::get_if<std::string>(&result)) return *error;
    auto& settings = std::get<Settings>(result);
    if(m_owner == extension_id && m_settings == settings) return false;
    if(!apply(settings)) return "The profile's network session cannot apply proxy settings";
    m_owner = extension_id;
    m_settings = std::move(settings);
    return true;
}

std::variant<bool, std::string> ProxySettingsImpl::clear_settings(
    const std::string& extension_id, const std::string* scope)
{
    if(!supported_scope(scope, m_world))
        return "Unsupported proxy settings scope: " + *scope;
    if(m_owner != extension_id) return false;
    if(!apply({})) return "The profile's network session cannot clear proxy settings";
    m_owner.clear();
    m_settings = {};
    return true;
}

void ProxySettingsImpl::clear_extension(const std::string& extension_id)
{
    clear_settings(extension_id, nullptr);
}

void ProxySettingsImpl::get(v2::Promise<v2::ProxySetting> promise, const v2::ProxyGetDetails& details)
{
    get_settings(std::move(promise), details, false);
}

void ProxySettingsImpl::getFirefox(
    v2::Promise<v2::ProxySetting> promise, const v2::ProxyGetDetails& details)
{
    get_settings(std::move(promise), details, true);
}

void ProxySettingsImpl::set(v2::Promise<void> promise, const v2::ProxySetDetails& details)
{
    settle(promise, set_settings(promise.extension_id(), details, false));
}

void ProxySettingsImpl::setFirefox(v2::Promise<bool> promise, const v2::ProxySetDetails& details)
{
    settle(promise, set_settings(promise.extension_id(), details, true));
}

void ProxySettingsImpl::clear(v2::Promise<void> promise, const v2::ProxyClearDetails& details)
{
    settle(promise, clear_settings(promise.extension_id(), details.scope));
}

void ProxySettingsImpl::clearFirefox(v2::Promise<bool> promise, const v2::ProxyClearDetails& details)
{
    settle(promise, clear_settings(promise.extension_id(), details.scope));
}

} // namespace WebExtensions
