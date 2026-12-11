#include <core/webextensions/private/side_panel.h>
#include <core/webextensions/repository.h>
#include <core/webextensions/runtime_impl.h>
#include <algorithm>

namespace WebExtensions {

std::string
SidePanelImpl::script_source_for_extension(WebExtension* extension)
{
    const auto permissions = extension->permissions();
    const bool debug = std::ranges::find(permissions, "debug") != permissions.end();
    return std::string(R"v2sidepanel(
(function(){
    const implementations = window.__webextensions_v2_implementations__ =
        window.__webextensions_v2_implementations__ || {};
    implementations["SidePanel.open"] = (context) => {
        const options = {...context.args.options};)v2sidepanel") +
        (debug ? R"(options.testGesture = implementations["Test.hasUserGesture"]?.() === true;)" : "") + R"v2sidepanel(
        return context.invokeNative("__open", {options});
    };
})();
)v2sidepanel";
}

void
SidePanelImpl::set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = std::move(profile_world);
}

std::shared_ptr<WebExtension>
SidePanelImpl::panel_extension(const std::string& extension_id) const
{
    auto world = m_profile_world.lock();
    auto* runtime = world ? world->runtime() : nullptr;
    return runtime ? runtime->extension_for_id(orion::ExtensionId(extension_id)) : nullptr;
}

void
SidePanelImpl::setOptions(v2::Promise<void> promise, const v2::SidePanelOptions& options)
{
    auto extension = panel_extension(promise.extension_id());
    if(!extension) {
        promise.reject("Extension is unavailable");
        return;
    }
    if(options.path && (options.path->empty() || options.path->starts_with("//") ||
                       options.path->find(':') != std::string::npos)) {
        promise.reject("Side panel path must be an extension-relative resource path");
        return;
    }
    if(options.path || options.enabled) {
        auto& panel = extension->side_panel_override(options.tabId ? std::optional(*options.tabId) : std::nullopt);
        if(options.path) panel.path = *options.path;
        if(options.enabled) panel.enabled = *options.enabled;
        if(!panel.enabled && panel.path) panel.enabled = true;
        if(auto world = m_profile_world.lock(); world && world->runtime()) {
            world->runtime()->refresh_side_panels(extension->extension_id());
        }
    }
    promise.resolve();
}

void
SidePanelImpl::getOptions(
    v2::Promise<v2::SidePanelOptions> promise, const v2::SidePanelGetOptions& options)
{
    auto extension = panel_extension(promise.extension_id());
    if(!extension) {
        promise.reject("Extension is unavailable");
        return;
    }
    const auto tab_id = options.tabId ? std::optional(*options.tabId) : std::nullopt;
    const auto panel = extension->side_panel_options(tab_id);
    const v2::SidePanelOptionsStorage result{
        .tabId = tab_id && extension->has_side_panel_override(*tab_id) ? tab_id : std::nullopt,
        .path = panel.path,
        .enabled = panel.enabled,
    };
    promise.resolve(v2::from_storage(result));
}

void
SidePanelImpl::setPanelBehavior(
    v2::Promise<void> promise, const v2::SidePanelBehavior& behavior)
{
    auto extension = panel_extension(promise.extension_id());
    if(!extension) {
        promise.reject("Extension is unavailable");
        return;
    }
    if(behavior.openPanelOnActionClick) {
        extension->open_side_panel_on_action_click = *behavior.openPanelOnActionClick;
    }
    promise.resolve();
}

void
SidePanelImpl::getPanelBehavior(v2::Promise<v2::SidePanelBehavior> promise)
{
    auto extension = panel_extension(promise.extension_id());
    if(!extension) {
        promise.reject("Extension is unavailable");
        return;
    }
    const v2::SidePanelBehaviorStorage result{
        .openPanelOnActionClick = extension->open_side_panel_on_action_click,
    };
    promise.resolve(v2::from_storage(result));
}

void
SidePanelImpl::watch_page_activation(orion::bridge::WebViewBridge& view, const std::vector<std::string>& matches)
{
    if(matches.empty()) return;
    struct Context {
        std::weak_ptr<orion::bridge::WebViewBridge> view;
        std::weak_ptr<orion::bridge::ProfileWorld> world;
    };
    constexpr auto script_world = "orion.sidePanel.activation";
    if(!view.web_view_register_script_message_handler("orionSidePanelActivation",
        [](const std::string&, void* data) {
            auto& context = *static_cast<Context*>(data);
            const auto view = context.view.lock();
            const auto world = context.world.lock();
            auto* runtime = world ? static_cast<WebExtensionsRuntimeImpl*>(world->runtime()) : nullptr;
            if(!view || !runtime) return;
            const auto id = view->web_view_security_origin_get_host();
            const auto extension = runtime->extension_for_id(orion::ExtensionId(id));
            if(!extension || !view->web_view_uri().starts_with(extension->resources().scheme() + "://" + id + "/")) return;
            runtime->grant_activation(*view, id, {});
        }, new Context{view.weak_from_this(), m_profile_world},
        [](void* data) { delete static_cast<Context*>(data); }, script_world)) return;

    view.web_view_add_script(matches, {}, R"js(
(function() {
    const onActivation = event => {
        if (event.isTrusted && navigator.userActivation.isActive)
            window.webkit.messageHandlers.orionSidePanelActivation.postMessage("");
    };
    window.addEventListener("click", onActivation, true);
    window.addEventListener("keydown", onActivation, true);
})();
)js", script_world, orion::WebViewScriptInjectionTime::document_start, orion::WebViewScriptFrames::top_frame);
}

void
SidePanelImpl::grant_activation(orion::bridge::WebViewBridge& view, const std::string& extension_id,
    const std::string& script_world)
{
    const auto now = std::chrono::steady_clock::now();
    for(auto it = m_activations.begin(); it != m_activations.end();) {
        std::erase_if(it->second, [now](const auto& entry) { return entry.second < now; });
        if(it->first.expired() || it->second.empty()) it = m_activations.erase(it);
        else ++it;
    }
    m_activations[view.weak_from_this()][{extension_id, script_world}] = now + std::chrono::seconds(5);
}

bool
SidePanelImpl::consume_activation(const v2::Promise<void>& promise)
{
    const auto view = m_activations.find(promise.webview());
    if(view == m_activations.end()) return false;
    const auto activation = view->second.extract({promise.extension_id(), promise.script_world()});
    if(view->second.empty()) m_activations.erase(view);
    return !activation.empty() && activation.mapped() >= std::chrono::steady_clock::now();
}

void
SidePanelImpl::__open(v2::Promise<void> promise, const v2::SidePanelOpenRequest& options)
{
    bool activated = consume_activation(promise);
    if(!activated && options.testGesture && *options.testGesture) {
        if(auto extension = panel_extension(promise.extension_id())) {
            const auto permissions = extension->permissions();
            activated = std::ranges::find(permissions, "debug") != permissions.end();
        }
    }
    if(!activated) {
        promise.reject("`sidePanel.open()` may only be called in response to a user gesture.");
        return;
    }
    set_open(std::move(promise), {.tabId = options.tabId, .windowId = options.windowId}, true);
}

void
SidePanelImpl::close(v2::Promise<void> promise, const v2::SidePanelTarget& options)
{
    set_open(std::move(promise), options, false);
}

void
SidePanelImpl::set_open(
    v2::Promise<void> promise, const v2::SidePanelTarget& options, bool open)
{
    if(!options.tabId && !options.windowId) {
        promise.reject("At least one of `tabId` and `windowId` must be provided");
        return;
    }
    auto world = m_profile_world.lock();
    if(!world) {
        promise.reject("Extension runtime is unavailable");
        return;
    }
    const auto tab_id = options.tabId ? std::optional(*options.tabId) : std::nullopt;
    const auto window_id = options.windowId ? std::optional(*options.windowId) : std::nullopt;
    auto check_window = [weak_world = m_profile_world, promise, tab_id, window_id, open](orion::WindowId id) {
        auto world = weak_world.lock();
        if(!world) {
            promise.reject("Extension runtime is unavailable");
            return;
        }
        world->core_api().get_windows({id}, [weak_world, promise, tab_id, window_id, open, id](orion::GetWindowsReply reply) {
            auto world = weak_world.lock();
            auto* runtime = world ? world->runtime() : nullptr;
            const orion::ExtensionId extension_id(promise.extension_id());
            auto extension = runtime ? runtime->extension_for_id(extension_id) : nullptr;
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
            if(tab_id && window_id && id.value != *window_id) {
                promise.reject("The specified tab does not belong to the specified window.");
                return;
            }
            const auto tab = tab_id && (open ? extension->has_side_panel_override(*tab_id) : true)
                ? std::optional{orion::TabId(*tab_id)} : std::nullopt;
            const auto uri = open ? extension->side_panel_uri(tab_id) : std::nullopt;
            const auto panel = runtime->side_panel(id);
            if(open ? !uri : (!panel || panel->extension_id != extension_id || panel->tab_id != tab)) {
                promise.reject(tab_id
                    ? std::string(open ? "No active side panel for tabId: " : "No active tab-specific side panel for tabId: ") + std::to_string(*tab_id)
                    : "No active side panel for windowId: " + std::to_string(id.value));
                return;
            }
            if(open) runtime->show_side_panel(id, {extension_id, tab, *uri});
            else runtime->dismiss_side_panel(id);
            promise.resolve();
        });
    };

    if(!tab_id) {
        check_window(orion::WindowId(*window_id));
        return;
    }
    world->core_api().get_tabs({orion::TabId(*tab_id)},
        [promise, tab_id, check_window = std::move(check_window)](orion::GetTabsReply reply) {
            if(reply.tabs.empty()) {
                promise.reject("No tab with id: " + std::to_string(*tab_id) + ".");
                return;
            }
            check_window(reply.tabs.front().window_id);
        });
}

} // namespace WebExtensions
