#include <core/webextensions/private/action_v2.h>
#include <core/webextensions/repository.h>
#include <core/webextensions/runtime_impl.h>

#include <algorithm>

namespace WebExtensions {

namespace {

std::optional<int64_t>
action_tab_id(const int* tab_id)
{
    return tab_id ? std::optional<int64_t>(*tab_id) : std::nullopt;
}

} // namespace

template<typename T, typename Operation>
void
ActionV2Impl::with_action(v2::Promise<T> promise, std::optional<int64_t> tab_id, Operation operation)
{
    auto extension = extension_for(promise.extension_id());
    auto world = m_profile_world.lock();
    if(!extension || !world) {
        promise.reject("Extension is unavailable");
        return;
    }
    if(!tab_id) {
        operation(*extension);
        return;
    }
    world->core_api().get_tabs({orion::TabId(*tab_id)},
        [weak_world = m_profile_world, promise, tab_id = *tab_id, operation = std::move(operation)](orion::GetTabsReply reply) {
            auto world = weak_world.lock();
            auto* runtime = world ? world->runtime() : nullptr;
            auto extension = runtime ? runtime->extension_for_id(orion::ExtensionId(promise.extension_id())) : nullptr;
            if(!extension) {
                promise.reject("Extension is unavailable");
                return;
            }
            if(reply.tabs.empty()) {
                promise.reject("No tab with id: " + std::to_string(tab_id) + ".");
                return;
            }
            operation(*extension);
        });
}

template<typename T>
void
ActionV2Impl::update_action(v2::Promise<void> promise, const int* tab_id,
    std::optional<T> ExtensionActionState::*member, T value)
{
    const auto id = action_tab_id(tab_id);
    with_action(promise, id, [promise, id, member, value = std::move(value)](WebExtension& extension) {
        extension.action_override(id).*member = value;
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
            if(std::ranges::find(permissions, "tabs") != permissions.end()) {
                result["url"] = tab.uri;
                result["title"] = tab.name;
            }
            if(extension->resources().manifest().manifest_version.value_or(2) == 3) {
                static_cast<v2::Action&>(*runtime).onClicked.notify_extension(extension_id.value, result);
            } else {
                static_cast<v2::BrowserAction&>(*runtime).onClicked.notify_extension(extension_id.value, result);
            }
        });
}

void
ActionV2Impl::setBadgeBackgroundColor(
    v2::Promise<void> promise,
    const v2::ActionBadgeBackgroundColorDetails& details)
{
    if(!std::holds_alternative<std::string>(details.color.variant()) &&
       !std::holds_alternative<std::vector<rfl::Generic>>(details.color.variant())) {
        promise.reject("A badge color must be a string or an RGBA array");
        return;
    }
    update_action(promise, details.tabId,
        &ExtensionActionState::badge_color, details.color);
}

void
ActionV2Impl::setBadgeText(
    v2::Promise<void> promise,
    const v2::ActionBadgeTextDetails& details)
{
    update_action(promise, details.tabId,
        &ExtensionActionState::badge_text, details.text);
}

void
ActionV2Impl::setIcon(
    v2::Promise<void> promise,
    const v2::ActionSetIconDetails& details)
{
    if(!details.path && !details.imageData) {
        promise.reject("Either path or imageData must be specified");
        return;
    }
    const auto id = action_tab_id(details.tabId);
    const auto path = details.path ? std::optional(*details.path) : std::nullopt;
    const auto data = details.imageData ? std::optional(*details.imageData) : std::nullopt;
    with_action(promise, id, [promise, id, path, data](WebExtension& extension) {
        auto& action = extension.action_override(id);
        action.icon_path = path;
        action.icon_data = data;
        extension.on_action_update();
        promise.resolve();
    });
}

void
ActionV2Impl::setTitle(v2::Promise<void> promise, const v2::ActionTitleDetails& details)
{
    update_action(promise, details.tabId,
        &ExtensionActionState::title, details.title);
}

void
ActionV2Impl::setPopup(v2::Promise<void> promise, const v2::ActionPopupDetails& details)
{
    update_action(promise, details.tabId,
        &ExtensionActionState::popup, details.popup);
}

void
ActionV2Impl::getTitle(v2::Promise<std::string> promise, const v2::ActionTabDetails& details)
{
    const auto id = action_tab_id(details.tabId);
    with_action(promise, id, [promise, id](WebExtension& extension) {
        promise.resolve(extension.action_state(id).title.value_or(""));
    });
}

void
ActionV2Impl::getPopup(v2::Promise<std::string> promise, const v2::ActionTabDetails& details)
{
    const auto id = action_tab_id(details.tabId);
    with_action(promise, id, [promise, id](WebExtension& extension) {
        promise.resolve(extension.action_state(id).popup.value_or(""));
    });
}

void
ActionV2Impl::getBadgeText(v2::Promise<std::string> promise, const v2::ActionTabDetails& details)
{
    const auto id = action_tab_id(details.tabId);
    with_action(promise, id, [promise, id](WebExtension& extension) {
        promise.resolve(extension.action_state(id).badge_text.value_or(""));
    });
}

void
ActionV2Impl::enable(v2::Promise<void> promise, const int* tab_id)
{
    update_action(promise, tab_id, &ExtensionActionState::enabled, true);
}

void
ActionV2Impl::disable(v2::Promise<void> promise, const int* tab_id)
{
    update_action(promise, tab_id, &ExtensionActionState::enabled, false);
}

void
ActionV2Impl::isEnabled(v2::Promise<bool> promise, const int* tab_id)
{
    const auto id = action_tab_id(tab_id);
    with_action(promise, id, [promise, id](WebExtension& extension) {
        promise.resolve(extension.action_state(id).enabled.value_or(true));
    });
}

} // namespace WebExtensions
