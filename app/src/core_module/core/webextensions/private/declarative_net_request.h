#pragma once

#include <map>

#include <common/src/coroutine.h>
#include <core/core_api.h>

namespace WebExtensions {

class WebExtension;

class DeclarativeNetRequestImpl : public v2::DeclarativeNetRequest {
public:
    static std::string script_source_for_extension(WebExtension* extension);
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);

    void getDynamicRules(v2::Promise<std::vector<v2::DnrRule>> promise,
        const v2::DnrRuleFilter* filter) override;
    void getSessionRules(v2::Promise<std::vector<v2::DnrRule>> promise,
        const v2::DnrRuleFilter* filter) override;
    void updateRules(v2::Promise<void> promise, const bool& session,
        const v2::DnrUpdateOptions& options) override;
    void rulesForMatch(v2::Promise<rfl::Generic> promise, const std::string& url,
        const std::string& host, const std::string* initiatorHost) override;

private:
    using RuleSet = std::map<int, v2::DnrRuleStorage>;
    detached_task get_dynamic_rules(v2::Promise<std::vector<v2::DnrRule>> promise,
        std::optional<std::vector<int>> ids);
    detached_task rules_for_match(v2::Promise<rfl::Generic> promise, std::string url,
        std::string host, std::optional<std::string> initiator_host);

    static std::optional<RuleSet> decode_dynamic_rules(const std::optional<std::string>& value);
    static std::optional<std::string> apply_update(RuleSet& rules, bool session, bool chrome,
        const v2::DnrUpdateOptionsStorage& options);
    static void resolve_rules(v2::Promise<std::vector<v2::DnrRule>> promise,
        const RuleSet& rules, const std::optional<std::vector<int>>& ids);

    std::map<std::string, RuleSet> m_session_rules;
    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    const std::shared_ptr<int> m_lifetime = std::make_shared<int>(0);
};

} // namespace WebExtensions
