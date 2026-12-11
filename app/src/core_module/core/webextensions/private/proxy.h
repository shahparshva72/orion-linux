#pragma once

#include <core/webkit_bridge_v2_api.h>

namespace WebExtensions {

class ProxySettingsImpl : public v2::ChromeProxySettings, public v2::FirefoxProxySettings {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> world);
    void clear_extension(const std::string& extension_id);

    void get(v2::Promise<v2::ProxySetting>, const v2::ProxyGetDetails&) override;
    void set(v2::Promise<void>, const v2::ProxySetDetails&) override;
    void clear(v2::Promise<void>, const v2::ProxyClearDetails&) override;
    void getFirefox(v2::Promise<v2::ProxySetting>, const v2::ProxyGetDetails&) override;
    void setFirefox(v2::Promise<bool>, const v2::ProxySetDetails&) override;
    void clearFirefox(v2::Promise<bool>, const v2::ProxyClearDetails&) override;

private:
    std::weak_ptr<orion::bridge::ProfileWorld> m_world;
    std::string m_owner;
    orion::bridge::NetworkProxySettings m_settings;

    void get_settings(v2::Promise<v2::ProxySetting>, const v2::ProxyGetDetails&, bool firefox);
    std::variant<bool, std::string> set_settings(
        const std::string& extension_id, const v2::ProxySetDetails&, bool firefox);
    std::variant<bool, std::string> clear_settings(
        const std::string& extension_id, const std::string* scope);
    bool apply(const orion::bridge::NetworkProxySettings&);
};

} // namespace WebExtensions
