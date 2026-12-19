#pragma once

#include <functional>
#include <map>
#include <memory>
#include <vector>

#include <core/dto/profile_dto.h>
#include <core/dto/extension_dto.h>
#include <core/dto/window_dto.h>
#include <core/webextensions/extension.h>
#include <core/webextensions/multicast_delegate.h>
#include <core/private_mode.h>

namespace orion { class CoreApi; }
namespace orion::bridge { class ProfileWorld; class WebViewBridge; }

namespace WebExtensions {

class WebExtensionResources;
class WebExtension;

typedef std::vector<std::weak_ptr<WebExtension>> WebExtensionList;

struct SidePanelPresentation {
    orion::ExtensionId extension_id;
    std::optional<orion::TabId> tab_id;
    std::string uri;
    bool operator==(const SidePanelPresentation&) const = default;
};

class WebExtensionsRuntime {
public:
    virtual ~WebExtensionsRuntime() {};

    virtual orion::ProfileId profile_id() = 0;
    virtual orion::PrivateMode private_mode() = 0;

    typedef std::function<void(WebExtensionList)> GetExtensionsCompletionHandler;
    typedef GetExtensionsCompletionHandler OnExtensionsUpdateDelegate;

    MulticastDelegate<WebExtensionList> on_extensions_update;
    MulticastDelegate<orion::WindowId, orion::ExtensionId, std::optional<orion::TabId>,
                      std::optional<std::string>> on_side_panel_update;
    virtual std::optional<WebExtensionList> get_extensions() = 0;
    virtual bool is_ready() const = 0;
    virtual void when_ready(std::function<void()> reply) = 0;
    virtual std::shared_ptr<WebExtension> extension_for_id(
        orion::ExtensionId extension_id) const = 0;
    virtual std::optional<std::string> document_uri(
        orion::ExtensionId extension_id,
        WebExtensionDocumentKind kind) const = 0;

    virtual void configure_web_view(orion::bridge::WebViewBridge& web_view) = 0;
    virtual void document_ended(orion::bridge::WebViewBridge& web_view) = 0;
    virtual void update_content_scripts(
        orion::bridge::WebViewBridge& web_view, const WebExtensionList& added,
        const std::vector<orion::ExtensionId>& removed) = 0;
    virtual void click_action(const orion::ExtensionId& extension_id, orion::TabId tab_id) = 0;
    virtual bool open_side_panel_on_action_click(
        const orion::ExtensionId& extension_id, orion::WindowId window_id, orion::TabId tab_id) = 0;
    std::optional<SidePanelPresentation> side_panel(orion::WindowId window_id) const;
    void show_side_panel(orion::WindowId window_id, SidePanelPresentation presentation);
    void dismiss_side_panel(orion::WindowId window_id);
    void refresh_side_panels(const orion::ExtensionId& extension_id);

protected:
    static std::shared_ptr<WebExtension> make_extension(
        orion::ExtensionId extension_id,
        std::shared_ptr<WebExtensionResources> resources,
        bool debug_mode);

private:
    std::map<orion::WindowId, SidePanelPresentation> m_side_panels;
    virtual void initialize() = 0;
    static std::unique_ptr<WebExtensionsRuntime> create(
        orion::bridge::ProfileWorld& profile_world);

    friend class orion::bridge::ProfileWorld;
};

} // namespace WebExtensions

using WebExtensions::WebExtensionsRuntime;
using WebExtensions::WebExtensionList;
