#include <core/webextensions/private/action_v2.h>
#include <core/webextensions/repository.h>
#include <core/webextensions/runtime_impl.h>

#include <algorithm>
#include <common/src/uri.h>
#include <rfl/from_generic.hpp>

namespace WebExtensions {

namespace {

std::optional<int64_t>
action_tab_id(const int* tab_id)
{
    return tab_id ? std::optional<int64_t>(*tab_id) : std::nullopt;
}

bool
can_read_clicked_tab(const WebExtension& extension, const std::vector<std::string>& permissions,
    const std::string& url)
{
    const auto uri = orion::Uri::parse_strict(url.c_str());
    const auto scheme = uri.known_scheme();
    if(scheme != orion::Uri::Scheme::http && scheme != orion::Uri::Scheme::https) return false;
    auto host = uri.authority();
    if(const auto user_info = host.rfind('@'); user_info != std::string::npos) host.erase(0, user_info + 1);
    if(!host.starts_with('[')) host.erase(std::min(host.find(':'), host.size()));
    for(auto& c : host) {
        if(c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    if(host.ends_with('.')) host.pop_back();
    if(host.empty() || host == "chromewebstore.google.com" || host == "addons.mozilla.org" ||
        (host == "chrome.google.com" && uri.path().starts_with("/webstore"))) return false;
    return std::ranges::find(permissions, "tabs") != permissions.end() ||
        std::ranges::find(permissions, "activeTab") != permissions.end() ||
        PermissionsImpl::has_declared_host_access(extension, uri.scheme(), host);
}

} // namespace

std::string
ActionV2Impl::script_source_for_extension(WebExtension*)
{
    return R"js(
(function() {
    const implementations = window.__webextensions_v2_implementations__ =
        window.__webextensions_v2_implementations__ || {};
    implementations["Action.setIcon"] = async (context) => {
        const details = {...context.args.details};
        if (details.imageData !== undefined) {
            const images = details.imageData instanceof ImageData
                ? [details.imageData] : Object.values(details.imageData || {});
            if (!images.length || !images.every(image => image instanceof ImageData))
                throw new TypeError("imageData must be an ImageData object or a dictionary of ImageData objects");
            images.sort((a, b) => Math.abs(a.width - 48) - Math.abs(b.width - 48) || b.width - a.width);
            const {width, height, data} = images[0];
            details.imageData = {width, height, data: Array.from(data)};
        }
        return context.invokeNative("__setIcon", {details});
    };
    implementations["Action.setBadgeBackgroundColor"] = async (context) => {
        const details = {...context.args.details};
        if (typeof details.color === "string") {
            if (!CSS.supports("color", details.color))
                throw new TypeError("Invalid badge background color");
            const canvas = document.createElement("canvas");
            canvas.width = canvas.height = 1;
            const ctx = canvas.getContext("2d");
            ctx.fillStyle = details.color;
            const normalized = ctx.fillStyle;
            const hex = /^#([\da-f]{2})([\da-f]{2})([\da-f]{2})$/i.exec(normalized);
            const rgba = /^rgba?\((\d+), (\d+), (\d+)(?:, ([\d.]+))?\)$/.exec(normalized);
            if (hex) details.color = [...hex.slice(1).map(value => parseInt(value, 16)), 255];
            else if (rgba) details.color = [...rgba.slice(1, 4).map(Number), Math.round(Number(rgba[4] ?? 1) * 255)];
            else {
                ctx.fillRect(0, 0, 1, 1);
                details.color = Array.from(ctx.getImageData(0, 0, 1, 1).data);
            }
        }
        return context.invokeNative("__setBadgeBackgroundColor", {details});
    };
})();
)js";
}

template<typename T, typename Operation>
void
ActionV2Impl::with_action(v2::Promise<T> promise, std::optional<int64_t> tab_id,
    std::optional<int64_t> window_id, Operation operation)
{
    auto extension = extension_for(promise.extension_id());
    auto world = m_profile_world.lock();
    if(!extension || !world) {
        promise.reject("Extension is unavailable");
        return;
    }
    if(tab_id && window_id) {
        promise.reject("tabId and windowId cannot both be specified");
        return;
    }
    if(!tab_id && !window_id) {
        operation(*extension, std::nullopt);
        return;
    }
    auto check_window = [weak_world = m_profile_world, promise, tab_id, operation = std::move(operation)](orion::WindowId id) {
        auto world = weak_world.lock();
        if(!world) {
            promise.reject("Extension is unavailable");
            return;
        }
        world->core_api().get_windows({id}, [weak_world, promise, tab_id, id, operation](orion::GetWindowsReply reply) {
            auto world = weak_world.lock();
            auto* runtime = world ? world->runtime() : nullptr;
            auto extension = runtime ? runtime->extension_for_id(orion::ExtensionId(promise.extension_id())) : nullptr;
            if(!extension) {
                promise.reject("Extension is unavailable");
                return;
            }
            if(reply.windows.empty() || reply.windows.front().profile_id != runtime->profile_id() ||
                reply.windows.front().is_private != (runtime->private_mode() == orion::PrivateMode::yes)) {
                promise.reject(tab_id ? "No tab with id: " + std::to_string(*tab_id) + "."
                    : "No window with id: " + std::to_string(id.value) + ".");
                return;
            }
            operation(*extension, id.value);
        });
    };
    if(window_id) {
        check_window(orion::WindowId(*window_id));
        return;
    }
    world->core_api().get_tabs({orion::TabId(*tab_id)},
        [promise, tab_id = *tab_id, check_window = std::move(check_window)](orion::GetTabsReply reply) {
            if(reply.tabs.empty()) {
                promise.reject("No tab with id: " + std::to_string(tab_id) + ".");
                return;
            }
            check_window(reply.tabs.front().window_id);
        });
}

template<typename T>
void
ActionV2Impl::update_action(v2::Promise<void> promise, const int* tab_id, const int* window_id,
    std::optional<T> ExtensionActionState::*member, T value)
{
    const auto id = action_tab_id(tab_id);
    with_action(promise, id, action_tab_id(window_id), [promise, id, member, value = std::move(value)](
        WebExtension& extension, std::optional<int64_t> window) {
        extension.action_override(id, window).*member = value;
        extension.on_action_update();
        promise.resolve();
    });
}

void
ActionV2Impl::set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = std::move(profile_world);
}

std::shared_ptr<WebExtension>
ActionV2Impl::extension_for(const std::string& extension_id) const
{
    auto world = m_profile_world.lock();
    auto* runtime = world ? world->runtime() : nullptr;
    return runtime ? runtime->extension_for_id(orion::ExtensionId(extension_id)) : nullptr;
}

void
ActionV2Impl::click_action(const orion::ExtensionId& extension_id, orion::TabId tab_id)
{
    auto world = m_profile_world.lock();
    if(!world) return;
    world->core_api().get_tabs(
        {tab_id}, [weak_world = m_profile_world, extension_id](orion::GetTabsReply reply) {
            auto world = weak_world.lock();
            auto* runtime = world ? static_cast<WebExtensionsRuntimeImpl*>(world->runtime()) : nullptr;
            auto extension = runtime ? runtime->extension_for_id(extension_id) : nullptr;
            if(!extension || reply.tabs.empty()) return;
            const auto& tab = reply.tabs.front();
            rfl::Generic::Object result;
            result["id"] = tab.id.value;
            result["windowId"] = tab.window_id.value;
            result["index"] = tab.index;
            result["active"] = true;
            result["highlighted"] = true;
            result["pinned"] = tab.is_pinned;
            result["discarded"] = tab.is_suspended;
            result["incognito"] = runtime->private_mode() == orion::PrivateMode::yes;
            const auto permissions = extension->permissions();
            if(can_read_clicked_tab(*extension, permissions, tab.uri)) {
                result["url"] = tab.uri;
                result["title"] = tab.name;
            }
            const auto grant_activation = [&](orion::bridge::WebViewBridge& view, const auto& registration) {
                if(std::ranges::find(permissions, "sidePanel") != permissions.end()) {
                    runtime->grant_activation(view, extension_id.value, registration.script_world);
                }
                return true;
            };
            if(extension->resources().manifest().manifest_version.value_or(2) == 3) {
                static_cast<v2::Action&>(*runtime).onClicked.notify_extension_if(extension_id.value, grant_activation, result);
            } else {
                static_cast<v2::BrowserAction&>(*runtime).onClicked.notify_extension_if(extension_id.value, grant_activation, result);
            }
        });
}

void
ActionV2Impl::__setBadgeBackgroundColor(
    v2::Promise<void> promise,
    const v2::ActionBadgeBackgroundColorDetails& details)
{
    const auto color = rfl::from_generic<std::vector<int>>(details.color);
    if(!color || color->size() != 4 || std::ranges::any_of(*color, [](int component) {
        return component < 0 || component > 255;
    })) {
        promise.reject("A badge color must be an RGBA array of four values from 0 to 255");
        return;
    }
    update_action(promise, details.tabId, details.windowId,
        &ExtensionActionState::badge_color, details.color);
}

void
ActionV2Impl::getBadgeBackgroundColor(v2::Promise<rfl::Generic> promise, const v2::ActionBadgeDetails& details)
{
    const auto id = action_tab_id(details.tabId);
    with_action(promise, id, action_tab_id(details.windowId), [promise, id](WebExtension& extension, std::optional<int64_t> window) {
        const auto color = extension.action_state(id, window).badge_color;
        promise.resolve(color.value_or(rfl::Generic(std::vector<rfl::Generic>{0, 0, 0, 0})));
    });
}

void
ActionV2Impl::setBadgeText(
    v2::Promise<void> promise,
    const v2::ActionBadgeTextDetails& details)
{
    update_action(promise, details.tabId, details.windowId,
        &ExtensionActionState::badge_text, details.text);
}

void
ActionV2Impl::__setIcon(
    v2::Promise<void> promise,
    const v2::ActionSetIconDetails& details)
{
    if(!details.path && !details.imageData) {
        promise.reject("Either path or imageData must be specified");
        return;
    }
    const auto id = action_tab_id(details.tabId);
    const auto path = details.path && !details.imageData ? std::optional(*details.path) : std::nullopt;
    std::optional<ExtensionActionIcon> data;
    if(details.imageData) {
        auto image = rfl::from_generic<ExtensionActionIcon>(*details.imageData);
        if(!image || image->width <= 0 || image->height <= 0 ||
            static_cast<uint64_t>(image->width) * image->height * 4 != image->data.size()) {
            promise.reject("Invalid icon pixel data");
            return;
        }
        data = std::move(*image);
    }
    with_action(promise, id, action_tab_id(details.windowId), [promise, id, path, data = std::move(data)](
        WebExtension& extension, std::optional<int64_t> window) {
        auto& action = extension.action_override(id, window);
        action.icon_path = path;
        action.icon_data = data;
        extension.on_action_update();
        promise.resolve();
    });
}

void
ActionV2Impl::setTitle(v2::Promise<void> promise, const v2::ActionTitleDetails& details)
{
    update_action(promise, details.tabId, nullptr,
        &ExtensionActionState::title, details.title);
}

void
ActionV2Impl::setPopup(v2::Promise<void> promise, const v2::ActionPopupDetails& details)
{
    update_action(promise, details.tabId, nullptr,
        &ExtensionActionState::popup, details.popup);
}

void
ActionV2Impl::getTitle(v2::Promise<std::string> promise, const v2::ActionTabDetails& details)
{
    const auto id = action_tab_id(details.tabId);
    with_action(promise, id, std::nullopt, [promise, id](WebExtension& extension, std::optional<int64_t> window) {
        promise.resolve(extension.action_state(id, window).title.value_or(""));
    });
}

void
ActionV2Impl::getPopup(v2::Promise<std::string> promise, const v2::ActionTabDetails& details)
{
    const auto id = action_tab_id(details.tabId);
    with_action(promise, id, std::nullopt, [promise, id](WebExtension& extension, std::optional<int64_t> window) {
        promise.resolve(extension.action_popup_uri(id, window).value_or(""));
    });
}

void
ActionV2Impl::getBadgeText(v2::Promise<std::string> promise, const v2::ActionBadgeDetails& details)
{
    const auto id = action_tab_id(details.tabId);
    with_action(promise, id, action_tab_id(details.windowId), [promise, id](WebExtension& extension, std::optional<int64_t> window) {
        promise.resolve(extension.action_state(id, window).badge_text.value_or(""));
    });
}

void
ActionV2Impl::enable(v2::Promise<void> promise, const int* tab_id)
{
    update_action(promise, tab_id, nullptr, &ExtensionActionState::enabled, true);
}

void
ActionV2Impl::disable(v2::Promise<void> promise, const int* tab_id)
{
    update_action(promise, tab_id, nullptr, &ExtensionActionState::enabled, false);
}

void
ActionV2Impl::isEnabled(v2::Promise<bool> promise, const int* tab_id)
{
    const auto id = action_tab_id(tab_id);
    with_action(promise, id, std::nullopt, [promise, id](WebExtension& extension, std::optional<int64_t> window) {
        promise.resolve(extension.action_state(id, window).enabled.value_or(true));
    });
}

} // namespace WebExtensions
