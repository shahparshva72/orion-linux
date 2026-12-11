#pragma once

#include <memory>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include <rfl/Generic.hpp>

#include <core/dto/profile_dto.h>
#include <core/dto/extension_dto.h>
#include <core/webextensions/multicast_delegate.h>

namespace orion { class CoreApi; }

namespace WebExtensions {

class WebExtensionResources;
struct WebExtensionResourceData;

enum class WebExtensionDocumentKind {
    popup,
    sidebar,
    background_page,
    background_service_worker
};

struct WebExtensionContentScript {
    orion::ExtensionId extension_id;
    std::vector<std::string> matches;
    std::vector<std::string> exclude_matches;
    std::vector<std::string> js;
    std::vector<std::string> css;
    std::optional<std::string> run_at;
    std::optional<std::string> world;
    bool all_frames = false;
};

struct ExtensionActionIcon {
    int width;
    int height;
    std::vector<uint8_t> data;
};

struct ExtensionActionState {
    std::optional<std::string> title;
    std::optional<std::string> popup;
    std::optional<std::string> badge_text;
    std::optional<rfl::Generic> badge_color;
    std::optional<rfl::Generic> icon_path;
    std::optional<ExtensionActionIcon> icon_data;
    std::optional<bool> enabled;
};

struct ExtensionSidePanelOptions {
    std::optional<std::string> path;
    std::optional<bool> enabled;
};

class WebExtension {
public:
    virtual ~WebExtension() {};

    virtual orion::ExtensionId extension_id() const = 0;
    virtual const WebExtensionResources& resources() const = 0;

    virtual std::optional<std::string> manifest_uri() const = 0;
    virtual std::optional<std::string> document_uri(WebExtensionDocumentKind kind) const = 0;
    virtual std::optional<std::string> default_popup_uri() const = 0;
    virtual std::optional<std::string> default_sidebar_uri() const = 0;
    virtual std::optional<std::string> background_page_uri() const = 0;
    virtual std::optional<std::string> background_service_worker_uri() const = 0;
    virtual bool uses_background_service_worker() const = 0;
    virtual std::vector<std::string> background_script_uris() const = 0;
    virtual std::vector<WebExtensionContentScript> content_scripts() const = 0;
    virtual std::vector<std::string> permissions() const = 0;

    virtual std::optional<std::string> default_title() const = 0;
    virtual std::optional<WebExtensionResourceData> default_icon_data() const = 0;

    virtual std::optional<std::string> default_locale() const = 0;

    ExtensionActionState& action_override(std::optional<int64_t> tab_id, std::optional<int64_t> window_id);
    ExtensionActionState action_state(std::optional<int64_t> tab_id, std::optional<int64_t> window_id) const;
    std::optional<std::string> action_popup_uri(std::optional<int64_t> tab_id, std::optional<int64_t> window_id) const;
    std::optional<WebExtensionResourceData> action_icon_data(const ExtensionActionState& state) const;
    MulticastDelegate<> on_action_update;

    ExtensionSidePanelOptions& side_panel_override(std::optional<int> tab_id);
    ExtensionSidePanelOptions side_panel_options(std::optional<int> tab_id) const;
    bool has_side_panel_override(int tab_id) const;
    std::optional<std::string> side_panel_uri(std::optional<int> tab_id) const;
    bool open_side_panel_on_action_click = false;

private:
    ExtensionActionState m_action_override;
    std::map<int64_t, ExtensionActionState> m_tab_action_overrides;
    std::map<int64_t, ExtensionActionState> m_window_action_overrides;
    ExtensionSidePanelOptions m_side_panel_override;
    std::map<int, ExtensionSidePanelOptions> m_tab_side_panel_overrides;

    static std::shared_ptr<WebExtension> create(
        orion::ExtensionId extension_id,
        std::shared_ptr<WebExtensionResources> resources,
        bool debug_mode);
    friend class WebExtensionsRuntime;
};

} // namespace WebExtensions

using WebExtensions::WebExtension;
using WebExtensions::WebExtensionContentScript;
using WebExtensions::WebExtensionDocumentKind;
