#pragma once

#include <core/core_api.h>

namespace WebExtensions {

class SidePanelImpl : public v2::SidePanel {
public:
    static std::string script_source_for_extension(WebExtension*);
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);

    void setOptions(v2::Promise<void> promise, const v2::SidePanelOptions& options) override;
    void getOptions(v2::Promise<v2::SidePanelOptions> promise, const v2::SidePanelGetOptions& options) override;
    void setPanelBehavior(v2::Promise<void> promise, const v2::SidePanelBehavior& behavior) override;
    void getPanelBehavior(v2::Promise<v2::SidePanelBehavior> promise) override;
    void __open(v2::Promise<void> promise, const v2::SidePanelTarget& options) override;
    void close(v2::Promise<void> promise, const v2::SidePanelTarget& options) override;

private:
    std::shared_ptr<WebExtension> panel_extension(const std::string& extension_id) const;
    void set_open(v2::Promise<void> promise, const v2::SidePanelTarget& options, bool open);

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
};

} // namespace WebExtensions
