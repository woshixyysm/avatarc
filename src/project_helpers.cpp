// SPDX-License-Identifier: AGPL-3.0-only
#include "project_internal.hpp"
#include "ysm2figura/path_safety.hpp"
#include "ysm2figura/output.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

namespace ysm2f {
namespace project_internal {

void collectBoneArrays(json& node, std::vector<json*>& arrays) {
    if (node.is_array()) {
        for (auto& child : node) collectBoneArrays(child, arrays);
    } else if (node.is_object()) {
        for (auto it = node.begin(); it != node.end(); ++it) {
            if (it.key() == "bones" && it.value().is_array()) arrays.push_back(&it.value());
            else collectBoneArrays(it.value(), arrays);
        }
    }
}

std::string lowerAscii(std::string value) {
    for (char& c : value) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return value;
}

std::set<std::string> stripAccessoryBones(json& geometry, const std::regex& pattern) {
    std::vector<json*> arrays;
    collectBoneArrays(geometry, arrays);
    std::set<std::string> removed;
    for (const auto* bones : arrays) {
        for (const auto& bone : *bones) {
            if (!bone.is_object() || !bone.contains("name") || !bone["name"].is_string()) continue;
            std::string name = bone["name"].get<std::string>();
            if (std::regex_search(name, pattern)) removed.insert(name);
        }
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto* bones : arrays) {
            for (const auto& bone : *bones) {
                if (!bone.is_object() || !bone.contains("name") || !bone["name"].is_string() ||
                    !bone.contains("parent") || !bone["parent"].is_string()) continue;
                if (removed.count(bone["parent"].get<std::string>()) &&
                    removed.insert(bone["name"].get<std::string>()).second) changed = true;
            }
        }
    }
    for (auto* bones : arrays) {
        bones->erase(std::remove_if(bones->begin(), bones->end(), [&](const json& bone) {
            return bone.is_object() && bone.contains("name") && bone["name"].is_string() &&
                   removed.count(bone["name"].get<std::string>()) != 0;
        }), bones->end());
    }
    return removed;
}

void stripAccessoryAnimationTracks(std::vector<json>& docs, const std::set<std::string>& removedNames) {
    if (removedNames.empty()) return;
    std::set<std::string> lowered;
    for (const auto& name : removedNames) lowered.insert(lowerAscii(name));
    for (auto& doc : docs) {
        if (!doc.is_object() || !doc.contains("animations") || !doc["animations"].is_object()) continue;
        for (auto& animation : doc["animations"]) {
            if (!animation.is_object() || !animation.contains("bones") || !animation["bones"].is_object()) continue;
            auto& bones = animation["bones"];
            for (auto it = bones.begin(); it != bones.end();) {
                if (lowered.count(lowerAscii(it.key()))) it = bones.erase(it);
                else ++it;
            }
        }
    }
}

void writeText(const std::filesystem::path& path, const std::string& text) {
    if (!out::writeText(path, text))
        throw std::runtime_error("cannot write " + pathToUtf8(path));
}


std::string stripMcFormat(const std::string& in) {
    std::string out;
    const std::string mark("\xC2\xA7", 2);
    for (std::size_t i = 0; i < in.size();) {
        if (i + 3 <= in.size() && in.compare(i, 2, mark) == 0) { i += 3; continue; }
        out += in[i++];
    }
    return out;
}

std::string generateWheelLua(const json& properties, const std::string& modelName,
                             const SemanticOptions& sem, const LuaGenOptions& lopts,
                             std::vector<Diagnostic>& diags) {
    if (!properties.is_object()) return "";
    const json& topExtra = properties.contains("extra_animation") && properties["extra_animation"].is_object()
        ? properties["extra_animation"] : json();
    if (!topExtra.is_object() || topExtra.empty()) return "";

    struct Page { int parent = -1; std::vector<std::string> buttons; };
    std::vector<Page> pages;
    std::vector<std::string> cbDefs;
    int cbCounter = 0;
    auto newPage = [&](int parent) { pages.push_back({parent, {}}); return static_cast<int>(pages.size()) - 1; };
    auto addPing = [&](const std::string& body) {
        int id = cbCounter++;
        std::string sid = std::to_string(id);
        cbDefs.push_back("_G.__ysm_wheel_cb_" + sid + " = function()\n  local v = _G.v or {}\n" + body + "\nend\n");
        return std::string("_G.__ysm_wheel_cb_") + sid;
    };
    auto btnLine = [](int pageId, const std::string& title, const std::string& icon, const std::string& fn, const std::string& rfn = "") {
        return "  btn(pages[" + std::to_string(pageId) + "], " + luaQuote(stripMcFormat(title)) + ", " +
               luaQuote(icon) + ", " + fn + (rfn.empty() ? ")" : ", " + rfn + ")") + "\n";
    };

    std::function<const json(const std::string&)> findClassify = [&](const std::string& id) -> const json& {
        static const json empty;
        if (properties.contains("extra_animation_classify") && properties["extra_animation_classify"].is_array()) {
            for (const auto& c : properties["extra_animation_classify"])
                if (c.is_object() && c.value("id", std::string()) == id) return c;
        }
        return empty;
    };
    std::function<const json(const std::string&)> findConfigButton = [&](const std::string& id) -> const json& {
        static const json empty;
        if (properties.contains("extra_animation_buttons") && properties["extra_animation_buttons"].is_array()) {
            for (const auto& b : properties["extra_animation_buttons"])
                if (b.is_object() && b.value("id", std::string()) == id) return b;
        }
        return empty;
    };

    std::function<int(const std::string&, int, int)> buildConfig;
    std::function<int(const json&, int, int)> buildClassify;

    auto populateExtra = [&](auto&& self, const json& map, int pageId, int parentPageId, int depth) -> void {
        if (!map.is_object() || depth > 8) return;
        for (auto it = map.begin(); it != map.end(); ++it) {
            std::string key = it.key();
            std::string label = it.value().is_string() ? it.value().get<std::string>() : key;
            if (key == "#return") {
                pages[pageId].buttons.push_back(btnLine(pageId, label.empty() ? "返回" : label, "minecraft:arrow",
                    "function() _G.__ysm_wheel_go(" + std::to_string(parentPageId) + ") end"));
            } else if (key.rfind("#", 0) == 0) {
                std::string cid = key.substr(1);
                int child = buildClassify(cid, pageId, depth + 1);
                pages[pageId].buttons.push_back(btnLine(pageId, label, "minecraft:book",
                    "function() _G.__ysm_wheel_go(" + std::to_string(child) + ") end"));
            } else if (!label.empty() && label[0] == '#') {
                std::string cfgId = label.substr(1);
                int child = buildConfig(cfgId, pageId, depth + 1);
                pages[pageId].buttons.push_back(btnLine(pageId, label.substr(1), "minecraft:paper",
                    "function() _G.__ysm_wheel_go(" + std::to_string(child) + ") end"));
            } else {
                std::string args = luaQuote(key);
                if (!label.empty() && label[0] != '#' && label != key) args += ", " + luaQuote(label);
                std::string ping = addPing("  _G.__ysm_wheel_play_extra(" + args + ")");
                pages[pageId].buttons.push_back(btnLine(pageId, label, "minecraft:stick", ping, "_G.__ysm_wheel_stop_extra"));
            }
        }
    };

    buildConfig = [&](const std::string& id, int parentPageId, int depth) -> int {
        int pid = newPage(parentPageId);
        const json& btnInfo = findConfigButton(id);
        std::string pageLabel = btnInfo.is_object() ? btnInfo.value("name", id) : id;
        (void)pageLabel;
        if (depth < 8 && btnInfo.is_object() && btnInfo.contains("config_forms") && btnInfo["config_forms"].is_array()) {
            for (const auto& form : btnInfo["config_forms"]) {
                if (!form.is_object()) continue;
                std::string type = form.value("type", std::string());
                std::string title = form.value("title", std::string("配置"));
                std::string var = form.value("value", std::string());
                if (var.empty()) continue;
                auto vr = compileMolang(var, sem, lopts, MolangOutputMode::Expression);
                if (!vr.ok()) { diags.insert(diags.end(), vr.diagnostics.begin(), vr.diagnostics.end()); continue; }
                std::string key = var, tbl = "v";
                auto dot = key.find('.');
                std::string ns = dot == std::string::npos ? "" : key.substr(0, dot);
                if (ns == "v" || ns == "variable" || ns == "t" || ns == "temp") {
                    if (ns == "t" || ns == "temp") tbl = "t";
                    key = key.substr(dot + 1);
                }
                std::string lv = tbl + "[" + luaQuote(lowerAscii(key)) + "]";
                if (type == "radio" && form.contains("labels") && form["labels"].is_object()) {
                    int rpid = newPage(pid);
                    for (auto lit = form["labels"].begin(); lit != form["labels"].end(); ++lit) {
                        std::string script = lit.value().is_string() ? lit.value().get<std::string>() : "";
                        auto cr = compileMolang(script, sem, lopts, MolangOutputMode::StatementBlock);
                        for (auto d : cr.diagnostics) { d.context = "wheel.radio"; diags.push_back(d); }
                        if (!cr.ok()) continue;
                        LuaGenerator gen(lopts);
                        std::string body = "  local t = {}\n" + gen.generateChunk(cr.program);
                        std::string ping = addPing(body);
                        pages[rpid].buttons.push_back(btnLine(rpid, lit.key(), "minecraft:lime_dye", ping));
                    }
                    pages[pid].buttons.push_back(btnLine(pid, title, "minecraft:book",
                        "function() _G.__ysm_wheel_go(" + std::to_string(rpid) + ") end"));
                } else if (type == "checkbox") {
                    std::string ping = addPing("  local cur = tonumber(" + lv + ") or 0\n  " + lv + " = 1 - cur");
                    pages[pid].buttons.push_back(btnLine(pid, title, "minecraft:lever", ping));
                } else if (type == "range") {
                    double mn = form.value("min", 0.0), mx = form.value("max", 1.0), step = form.value("step", 0.1);
                    std::ostringstream os;
                    os << "  local cur = tonumber(" << lv << ") or " << mn << "\n"
                       << "  cur = cur + " << step << "; if cur > " << mx << " then cur = " << mn << " end\n"
                       << "  " << lv << " = cur";
                    std::string ping = addPing(os.str());
                    pages[pid].buttons.push_back(btnLine(pid, title, "minecraft:slime_ball", ping));
                }
            }
        }
        return pid;
    };

    buildClassify = [&](const std::string& id, int parentPageId, int depth) -> int {
        int pid = newPage(parentPageId);
        const json& c = findClassify(id);
        if (c.is_object() && c.contains("extra_animation"))
            populateExtra(populateExtra, c["extra_animation"], pid, parentPageId, depth);
        return pid;
    };

    newPage(-1);
    populateExtra(populateExtra, topExtra, 0, 0, 0);
    // Add explicit Back buttons to every non-root page.
    for (std::size_t i = 1; i < pages.size(); ++i) {
        int parent = pages[i].parent >= 0 ? pages[i].parent : 0;
        pages[i].buttons.push_back(btnLine(static_cast<int>(i), "返回", "minecraft:arrow",
            "function() _G.__ysm_wheel_go(" + std::to_string(parent) + ") end"));
    }

    std::ostringstream lua;
    lua << "pcall(function()\n"
        << "  if not action_wheel then return end\n"
        << "  local pages = {}\n"
        << "  local extraCache = {}\n"
        << "  local owned = _G.__ysm_wheel_owned or {}; _G.__ysm_wheel_owned = owned\n"
        << "  local curExtraName, curExtraAnim = nil, nil\n"
        << "  -- Controller base priorities span 1000..8500 (+ slot priority). Figura skips lower-priority\n"
        << "  -- tracks per part rather than blending across priorities, so wheel extra actions need priority above them.\n"
        << "  local WHEEL_PRIORITY = 100000\n"
        << "  local function resolveExtra(name, fallback)\n"
        << "    if extraCache[name] ~= nil then return extraCache[name] end\n"
        << "    local model = animations[" << luaQuote(modelName) << "]\n"
        << "    local short = name:match('%.([^%.]+)$') or name\n"
        << "    local a = model and (model[name] or model[short]) or nil\n"
        << "    if not a then for _, c in ipairs(animations:getAnimations()) do local n = c:getName(); if n == name or n == short then a = c; break end end end\n"
        << "    if not a and type(fallback) == 'string' and fallback ~= '' then\n"
        << "      local fb = fallback:match('%.([^%.]+)$') or fallback\n"
        << "      a = model and (model[fallback] or model[fb]) or nil\n"
        << "      if not a then for _, c in ipairs(animations:getAnimations()) do local n = c:getName(); if n == fallback or n == fb then a = c; break end end end\n"
        << "    end\n"
        << "    extraCache[name] = a or false; return a\n"
        << "  end\n"
        << "  local function releaseCurrent()\n"
        << "    if curExtraAnim then owned[curExtraAnim] = nil; curExtraAnim:stop() end\n"
        << "    curExtraName, curExtraAnim = nil, nil\n"
        << "  end\n"
        << "  local function stopExtra() releaseCurrent() end\n"
        << "  function _G.__ysm_wheel_play_extra(name, fallback)\n"
        << "    local a = resolveExtra(name, fallback); if not a then return end\n"
        << "    if curExtraAnim and curExtraAnim ~= a then releaseCurrent() end\n"
        << "    if curExtraName == name and curExtraAnim == a and not a:isStopped() then stopExtra(); return end\n"
        << "    owned[a] = true\n"
        << "    a:setPriority(WHEEL_PRIORITY)\n"
        << "    a:setBlend(1)\n"
        << "    a:restart()\n"
        << "    curExtraName, curExtraAnim = name, a\n"
        << "  end\n"
        << "  function _G.__ysm_wheel_stop_extra() stopExtra() end\n"
        << "  function _G.__ysm_extra_playing()\n"
        << "    -- ONCE animations stop() at end in Figura; release wheel lock automatically so flag never sticks.\n"
        << "    if curExtraAnim and curExtraAnim:isStopped() then owned[curExtraAnim] = nil; curExtraName, curExtraAnim = nil, nil end\n"
        << "    return curExtraAnim and 1 or 0\n"
        << "  end\n"
        << "  local function btn(page, title, icon, fn, rfn) local a = page:newAction(); pcall(function() a:setTitle(title) end); pcall(function() a:setItem(icon) end); a:setOnLeftClick(fn); if rfn and a.setOnRightClick then pcall(function() a:setOnRightClick(rfn) end) end end\n";
    for (std::size_t i = 0; i < pages.size(); ++i) lua << "  pages[" << i << "] = action_wheel:newPage()\n";
    lua << "  _G.__ysm_wheel_pages = pages\n"
           "  _G.__ysm_wheel_go = function(id) local ps = _G.__ysm_wheel_pages; if ps and ps[id] then action_wheel:setPage(ps[id]) end end\n";
    for (const auto& d : cbDefs) lua << d;
    for (const auto& p : pages) for (const auto& b : p.buttons) lua << b;
    lua << "  pcall(function() action_wheel:setPage(pages[0]) end)\nend)\n";
    return lua.str();
}

} // namespace project_internal
} // namespace ysm2f
