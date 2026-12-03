#include "gpu/sharp2d.h"

#include <algorithm>
#include <utility>

namespace gpu::sharp2d
{
    namespace
    {
        std::vector<Rule>& Registered()
        {
            static std::vector<Rule> rules;
            return rules;
        }
    }

    void RegisterRules(std::vector<Rule> rules)
    {
        Registered() = std::move(rules);
    }

    const Rule* FindRule(uint64_t pixelShader)
    {
        const std::vector<Rule>& rules = Registered();
        const auto it = std::find_if(rules.begin(), rules.end(), [&](const Rule& rule) { return rule.pixelShader == pixelShader; });
        return it != rules.end() ? &*it : nullptr;
    }
}
