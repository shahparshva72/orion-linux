#include <core/webextensions/private/side_panel.h>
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
        if(!navigator.userActivation.isActive)v2sidepanel") +
        (debug ? R"( && !implementations["Test.hasUserGesture"]?.())" : "") + R"v2sidepanel() {
            return Promise.reject(new Error("`sidePanel.open()` may only be called in response to a user gesture."));
        }
        return context.invokeNative("__open", context.args);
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
SidePanelImpl::__open(v2::Promise<void> promise, const v2::SidePanelTarget& options)
{
    set_open(std::move(promise), options, true);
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
    auto check_window = [weak_world = m_profile_world, promise, tab_id, open](orion::WindowId id) {
        auto world = weak_world.lock();
        if(!world) {
            promise.reject("Extension runtime is unavailable");
            return;
        }
        world->core_api().get_windows({id}, [weak_world, promise, tab_id, open, id](orion::GetWindowsReply reply) {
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
                promise.reject("No window with id: " + std::to_string(id.value) + ".");
                return;
            }
            const auto uri = extension->side_panel_uri(tab_id);
            if(!uri || (!open && tab_id && !extension->has_side_panel_override(*tab_id))) {
                promise.reject(tab_id
                    ? std::string(open ? "No active side panel for tabId: " : "No active tab-specific side panel for tabId: ") + std::to_string(*tab_id)
                    : "No active side panel for windowId: " + std::to_string(id.value));
                return;
            }
            const auto tab = tab_id && extension->has_side_panel_override(*tab_id)
                ? std::optional{orion::TabId(*tab_id)} : std::nullopt;
            runtime->on_side_panel_update(id, extension_id, tab, open ? uri : std::nullopt);
            promise.resolve();
        });
    };

    if(!tab_id) {
        check_window(orion::WindowId(*window_id));
        return;
    }
    world->core_api().get_tabs({orion::TabId(*tab_id)},
        [promise, tab_id, window_id, check_window = std::move(check_window)](orion::GetTabsReply reply) {
            if(reply.tabs.empty()) {
                promise.reject("No tab with id: " + std::to_string(*tab_id) + ".");
                return;
            }
            const auto id = reply.tabs.front().window_id;
            if(window_id && id.value != *window_id) {
                promise.reject("The specified tab does not belong to the specified window.");
                return;
            }
            check_window(id);
        });
}

} // namespace WebExtensions
