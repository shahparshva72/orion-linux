#pragma once

#include <core/core_api.h>

namespace WebExtensions {

struct ExtensionActionState;

class ActionV2Impl : public v2::Action, public v2::BrowserAction {
public:
    static std::string script_source_for_extension(WebExtension*);
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);
    void click_action(const orion::ExtensionId& extension_id, orion::TabId tab_id);

    void __setBadgeBackgroundColor(v2::Promise<void> promise, const v2::ActionBadgeBackgroundColorDetails& details) override;
    void getBadgeBackgroundColor(v2::Promise<rfl::Generic> promise, const v2::ActionBadgeDetails& details) override;
    void setBadgeText(v2::Promise<void> promise, const v2::ActionBadgeTextDetails& details) override;
    void __setIcon(v2::Promise<void> promise, const v2::ActionSetIconDetails& details) override;
    void setTitle(v2::Promise<void> promise, const v2::ActionTitleDetails& details) override;
    void setPopup(v2::Promise<void> promise, const v2::ActionPopupDetails& details) override;
    void getTitle(v2::Promise<std::string> promise, const v2::ActionTabDetails& details) override;
    void getPopup(v2::Promise<std::string> promise, const v2::ActionTabDetails& details) override;
    void getBadgeText(v2::Promise<std::string> promise, const v2::ActionBadgeDetails& details) override;
    void enable(v2::Promise<void> promise, const int* tab_id) override;
    void disable(v2::Promise<void> promise, const int* tab_id) override;
    void isEnabled(v2::Promise<bool> promise, const int* tab_id) override;

private:
    template<typename T, typename Operation>
    void with_action(v2::Promise<T> promise, std::optional<int64_t> tab_id,
        std::optional<int64_t> window_id, Operation operation);
    template<typename T>
    void update_action(v2::Promise<void> promise, const int* tab_id, const int* window_id,
        std::optional<T> ExtensionActionState::*member, T value);
    std::shared_ptr<WebExtension> extension_for(const std::string& extension_id) const;
    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
};

} // namespace WebExtensions
