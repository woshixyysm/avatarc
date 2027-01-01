// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <string>
#include <vector>
#include "molang.hpp"

namespace ysm2f {

// Maps Bedrock/YSM q.* and query.* expressions directly to verified Figura Lua API calls.
// The mapping is applied during code generation; there is no query VM or interpreter in Lua.
class QueryLayer {
public:
    explicit QueryLayer(bool strict = false);

    static std::string normalize(const std::string& name);
    bool isKnown(const std::string& name) const;
    SemanticOptions semanticOptions() const;
    LuaGenOptions luaOptions(LuaGenOptions base = {}) const;
    const std::vector<std::string>& supportedQueries() const;
    std::string preludeLua() const;

private:
    bool strict_;
    std::optional<std::string> resolveIdentifier(const std::string& name) const;
    std::optional<std::string> resolveCall(const std::string& callee,
                                           const std::vector<ExprPtr>& args) const;
};

} // namespace ysm2f
