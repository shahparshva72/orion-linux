#pragma once

#include <deque>
#include <functional>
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
    void rulesForMatch(v2::Promise<rfl::Generic> promise) override;

private:
    using RuleSet = std::map<int, v2::DnrRuleStorage>;
    using RuleOperation = std::function<void(RuleSet*, std::function<void()>)>;

    void with_dynamic_rules(const std::string& extension_id, RuleOperation operation);
    void finish_dynamic_operation(const std::string& extension_id);
    detached_task load_dynamic_rules(std::string extension_id,
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world);
    detached_task save_dynamic_rules(v2::Promise<void> promise, RuleSet* target,
        RuleSet rules, std::function<void()> done,
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world);

    static std::optional<std::string> apply_update(RuleSet& rules, bool session,
        const v2::DnrUpdateOptionsStorage& options);
    static void resolve_rules(v2::Promise<std::vector<v2::DnrRule>> promise,
        const RuleSet& rules, const std::optional<std::vector<int>>& ids);

    struct ExtensionRules {
        std::optional<RuleSet> dynamic;
        RuleSet session;
        std::deque<RuleOperation> pending;
    };
    std::map<std::string, ExtensionRules> m_rules;
    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    const std::shared_ptr<int> m_lifetime = std::make_shared<int>(0);
};

} // namespace WebExtensions
