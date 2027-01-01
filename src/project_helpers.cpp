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
                             std::vector<Diagnostic>& diags, const std::filesystem::path& inputDir) {
    if (!properties.is_object()) return "";
    const json& topExtra = properties.contains("extra_animation") && properties["extra_animation"].is_object()
        ? properties["extra_animation"] : json();
    if (!topExtra.is_object() || topExtra.empty()) return "";

    // Load pack lang/*.json (static generation locale: zh_cn first, en_us fallback) so button titles match the
    // official roulette's LanguageManager lookups (properties.extra_animation.<key>, config_forms.<i>.title,
    // config_forms.<i>.labels.<j>) instead of leaving slots blank when ysm.json values are empty strings.
    auto loadLangFile = [&](const char* fileName) -> json {
        if (inputDir.empty()) return json::object();
        std::filesystem::path canon;
        const std::filesystem::path cand = inputDir / "lang" / fileName;
        if (!containedCanonicalPath(inputDir, cand, canon)) return json::object();
        try {
            std::ifstream f(canon, std::ios::binary);
            if (!f) return json::object();
            json j = json::parse(f);
            return j.is_object() ? j : json::object();
        } catch (...) {
            return json::object();
        }
    };
    json langZh = loadLangFile("zh_cn.json");
    json langEn = loadLangFile("en_us.json");
    bool hasZh = !langZh.empty();
    auto i18n = [&](const std::string& key, const std::string& fallback) -> std::string {
        auto pick = [&](const json& tbl) -> std::string {
            if (tbl.contains(key) && tbl[key].is_string()) {
                std::string s = tbl[key].get<std::string>();
                if (!s.empty()) return s;
            }
            return "";
        };
        std::string s = pick(langZh);
        if (s.empty()) s = pick(langEn);
        return s.empty() ? fallback : s;
    };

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

    // Official YSM roulette semantics (AnimationRouletteScreen): `key` is the playable animation name or
    // special key (#return, #classifyId); `value` optionally points to an inner config button ("#cfgId").
    // Label text comes from lang key properties.extra_animation.<key> with the value/button name as fallback.
    auto entryLabel = [&](const std::string& key, const std::string& val) -> std::string {
        std::string def = val;
        if (val.rfind("#", 0) == 0) {
            const json& bi = findConfigButton(val.substr(1));
            if (bi.is_object()) def = bi.value("name", std::string());
        }
        std::string t = i18n("properties.extra_animation." + key, def);
        if (t.empty() || t.rfind("#", 0) == 0) t = key;
        return t;
    };
    auto configLinkLabel = [&](const std::string& cfgId) -> std::string {
        const json& bi = findConfigButton(cfgId);
        std::string nm = bi.is_object() ? bi.value("name", std::string()) : "";
        std::string label = i18n("properties.extra_animation_buttons." + cfgId + ".title", nm);
        bool digitsOnly = !label.empty() && std::all_of(label.begin(), label.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
        if (label.empty() || digitsOnly) label = hasZh ? "轮盘配置" : "Wheel Config";
        return label;
    };

    std::function<int(const std::string&, int, int)> buildConfig;
    std::function<int(const std::string&, int, int)> buildClassify;
    std::set<std::string> clsActive;

    auto populateExtra = [&](auto&& self, const json& map, int pageId, int parentPageId, int depth) -> void {
        if (!map.is_object() || depth > 5) return;
        std::set<std::string> linkedCfg;
        for (auto it = map.begin(); it != map.end(); ++it) {
            std::string key = it.key();
            std::string val = it.value().is_string() ? it.value().get<std::string>() : "";
            if (key == "#return") {
                std::string backTitle = val.empty() ? std::string("返回") : val;
                pages[pageId].buttons.push_back(btnLine(pageId, backTitle, "minecraft:arrow",
                    "function() _G.__ysm_wheel_go(" + std::to_string(parentPageId) + ") end"));
            } else if (key.rfind("#", 0) == 0) {
                std::string cid = key.substr(1);
                int child = buildClassify(cid, pageId, depth + 1);
                if (child < 0) continue;
                std::string label = i18n("properties.extra_animation." + key, val.empty() ? cid : val);
                if (label.empty() || label.rfind("#", 0) == 0) label = cid;
                pages[pageId].buttons.push_back(btnLine(pageId, label, "minecraft:book",
                    "function() _G.__ysm_wheel_go(" + std::to_string(child) + ") end"));
            } else {
                // Every normal key plays the animation named by key (never by value).
                std::string title = entryLabel(key, val);
                std::string ping = addPing("  _G.__ysm_wheel_play_extra(" + luaQuote(key) + ")");
                pages[pageId].buttons.push_back(btnLine(pageId, title, "minecraft:stick", ping, "_G.__ysm_wheel_stop_extra"));
                // If value points to a config button (#cfgId), expose that config page as an additional action
                // since Figura's flat action wheel has no concentric inner ring like YSM's roulette GUI.
                if (val.rfind("#", 0) == 0) {
                    std::string cfgId = val.substr(1);
                    if (findConfigButton(cfgId).is_object() && !linkedCfg.count(cfgId)) {
                        linkedCfg.insert(cfgId);
                        int child = buildConfig(cfgId, pageId, depth);
                        pages[pageId].buttons.push_back(btnLine(pageId, configLinkLabel(cfgId), "minecraft:paper",
                            "function() _G.__ysm_wheel_go(" + std::to_string(child) + ") end"));
                    }
                }
            }
        }
    };

    buildConfig = [&](const std::string& id, int parentPageId, int depth) -> int {
        int pid = newPage(parentPageId);
        const json& btnInfo = findConfigButton(id);
        (void)depth;
        if (btnInfo.is_object() && btnInfo.contains("config_forms") && btnInfo["config_forms"].is_array()) {
            const json& forms = btnInfo["config_forms"];
            for (size_t fi = 0; fi < forms.size(); ++fi) {
                const json& form = forms[fi];
                if (!form.is_object()) continue;
                std::string type = form.value("type", std::string());
                std::string formTitle = form.value("title", std::string());
                std::string cfgKey = "properties.extra_animation_buttons." + id + ".config_forms." + std::to_string(fi);
                // Prefer inline titles/labels from ysm.json: trimmed/free manifests can carry fewer config_forms
                // than a full-edition lang file, so positional lang indices may point at a different option group.
                std::string title = formTitle;
                if (title.empty()) {
                    std::string fval = form.value("value", std::string());
                    std::string leaf = fval.empty() ? "" : fval.substr(fval.find_last_of('.') == std::string::npos ? 0 : fval.find_last_of('.') + 1);
                    title = leaf.empty() ? id : leaf;
                }
                (void)cfgKey;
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
                // Nested Molang variables (v.roaming.x) are stored as nested Lua tables, matching
                // Molang read (nestedFieldReadLua), radio assignment (emitAssignValue) and `??` fix below.
                std::vector<std::string> kparts;
                for (size_t p = 0; p <= key.size();) {
                    size_t q = key.find('.', p);
                    std::string seg = lowerAscii(q == std::string::npos ? key.substr(p) : key.substr(p, q - p));
                    kparts.push_back(seg);
                    if (q == std::string::npos) break;
                    p = q + 1;
                }
                std::string lv, initLv;
                if (kparts.size() <= 1) {
                    lv = tbl + "[" + luaQuote(kparts[0]) + "]";
                } else {
                    lv = tbl;
                    std::string cur = tbl;
                    for (size_t i = 0; i + 1 < kparts.size(); ++i) {
                        cur += "[" + luaQuote(kparts[i]) + "]";
                        lv += "[" + luaQuote(kparts[i]) + "]";
                        initLv += cur + " = (type(" + cur + ") == 'table') and " + cur + " or {}; ";
                    }
                    lv += "[" + luaQuote(kparts.back()) + "]";
                }
                if (type == "radio" && form.contains("labels") && form["labels"].is_object()) {
                    int rpid = newPage(pid);
                    for (auto lit = form["labels"].begin(); lit != form["labels"].end(); ++lit) {
                        std::string script = lit.value().is_string() ? lit.value().get<std::string>() : "";
                        auto cr = compileMolang(script, sem, lopts, MolangOutputMode::StatementBlock);
                        for (auto d : cr.diagnostics) { d.context = "wheel.radio"; diags.push_back(d); }
                        if (!cr.ok()) continue;
                        // labels.<N> in lang is keyed by label ordinal; scripts assign N explicitly, so extract the
                        // assigned constant to stay immune to object key ordering in nlohmann::json.
                        std::smatch am;
                        std::string idxStr;
                        if (std::regex_search(script, am, std::regex("=\\s*(-?[0-9]+)\\s*;?\\s*$"))) idxStr = am[1].str();
                        std::string lbl = lit.key();
                        if (lbl.empty() && !idxStr.empty()) lbl = i18n(cfgKey + ".labels." + idxStr, lit.key());
                        if (lbl.empty()) lbl = title;
                        LuaGenerator gen(lopts);
                        std::string body = "  local t = {}\n" + gen.generateChunk(cr.program);
                        std::string ping = addPing(body);
                        pages[rpid].buttons.push_back(btnLine(rpid, lbl, "minecraft:lime_dye", ping));
                    }
                    pages[pid].buttons.push_back(btnLine(pid, title, "minecraft:book",
                        "function() _G.__ysm_wheel_go(" + std::to_string(rpid) + ") end"));
                } else if (type == "checkbox") {
                    std::string ping = addPing("  " + initLv + "local cur = tonumber(" + lv + ") or 0\n  " + lv + " = 1 - cur");
                    pages[pid].buttons.push_back(btnLine(pid, title, "minecraft:lever", ping));
                } else if (type == "range") {
                    double mn = form.value("min", 0.0), mx = form.value("max", 1.0), step = form.value("step", 0.1);
                    // Neutral scale-like default 1 when inside [min,max] avoids jumping from model default 1 to min.
                    double defVal = (mn <= 1.0 && mx >= 1.0) ? 1.0 : mn;
                    std::ostringstream os, resetOs;
                    os << "  " << initLv << "local cur = tonumber(" << lv << ") or " << defVal << "\n"
                       << "  cur = cur + " << step << "; if cur > " << mx << " + 0.000001 then cur = " << mn << " end\n"
                       << "  " << lv << " = cur";
                    resetOs << "  " << initLv << lv << " = " << defVal;
                    std::string ping = addPing(os.str());
                    std::string rping = addPing(resetOs.str());
                    pages[pid].buttons.push_back(btnLine(pid, title, "minecraft:slime_ball", ping, rping));
                }
            }
        }
        return pid;
    };

    buildClassify = [&](const std::string& id, int parentPageId, int depth) -> int {
        // Official roulette caps classify stack depth at 5; also guard against cyclic classify references
        // that would otherwise expand pages exponentially during conversion.
        if (id.empty() || depth > 5 || clsActive.count(id)) return -1;
        clsActive.insert(id);
        int pid = newPage(parentPageId);
        const json& c = findClassify(id);
        if (c.is_object() && c.contains("extra_animation"))
            populateExtra(populateExtra, c["extra_animation"], pid, parentPageId, depth);
        clsActive.erase(id);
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
        << "    -- HOLD emotes otherwise freeze on their last frame at WHEEL_PRIORITY forever and keep ownership.\n"
        << "    if a:getLoop() == 'HOLD' then a:setLoop('ONCE') end\n"
        << "    a:restart()\n"
        << "    curExtraName, curExtraAnim = name, a\n"
        << "  end\n"
        << "  function _G.__ysm_wheel_stop_extra() stopExtra() end\n"
        << "  function _G.__ysm_extra_playing()\n"
        << "    -- ONCE animations stop() at end in Figura; release wheel lock automatically so flag never sticks.\n"
        << "    if curExtraAnim and (curExtraAnim:isStopped() or curExtraAnim:isHolding()) then owned[curExtraAnim] = nil; curExtraAnim:stop(); curExtraName, curExtraAnim = nil, nil end\n"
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

namespace {

std::string trimAscii(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && static_cast<unsigned char>(s[a]) <= 0x20) ++a;
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= 0x20) --b;
    return s.substr(a, b - a);
}

// Strip Minecraft section-sign formatting codes (UTF-8 '§' + code byte, plus bare 0xA7 fallback)
// so plain-text Figura Wardrobe labels/cards never display raw '§' sequences.
std::string stripMcFormatting(const std::string& in) {
    std::string out;
    for (size_t i = 0; i < in.size();) {
        const unsigned char c0 = static_cast<unsigned char>(in[i]);
        if (c0 == 0xC2 && i + 1 < in.size() && static_cast<unsigned char>(in[i + 1]) == 0xA7) {
            i += 2;
            // Only skip a following ASCII formatting code byte — never eat the lead byte of a UTF-8 CJK character.
            if (i < in.size() && static_cast<unsigned char>(in[i]) < 0x80) ++i;
            continue;
        }
        // Advance whole UTF-8 code point at once so continuation bytes (0x80-0xBF, e.g. the A7 inside U+89C9)
        // are never misread as a standalone Latin-1 section sign. 0xC2 itself is never a trail byte.
        size_t n = 1;
        if (c0 >= 0xC2 && c0 <= 0xDF) n = 2;
        else if (c0 >= 0xE0 && c0 <= 0xEF) n = 3;
        else if (c0 >= 0xF0 && c0 <= 0xF4) n = 4;
        if (i + n > in.size()) n = 1;
        for (size_t k = 0; k < n; ++k) out.push_back(in[i++]);
    }
    // Normalize line endings and collapse 3+ blank line runs
    std::string norm;
    for (size_t i = 0; i < out.size(); ++i) {
        char ch = out[i];
        if (ch == '\r') { if (i + 1 < out.size() && out[i + 1] == '\n') ++i; norm.push_back('\n'); }
        else norm.push_back(ch);
    }
    std::string res;
    int nl = 0;
    for (char ch : norm) {
        if (ch == '\n') { if (nl < 2) res.push_back(ch); ++nl; }
        else { nl = 0; res.push_back(ch); }
    }
    return trimAscii(res);
}

std::string normHexColor(const std::string& raw) {
    std::string s = trimAscii(raw);
    if (s.size() != 4 && s.size() != 7) return "";
    if (s[0] != '#') return "";
    for (size_t i = 1; i < s.size(); ++i) {
        char c = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return "";
    }
    std::string out = "#";
    for (size_t i = 1; i < s.size(); ++i) {
        char c = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
        out.push_back(c);
        if (s.size() == 4) out.push_back(c);
    }
    return out;
}

} // namespace

json buildAvatarMetadata(const json& metadata) {
    json out = json::object();
    if (!metadata.is_object()) return out;
    const json card = (metadata.contains("card") && metadata["card"].is_object()) ? metadata["card"] : json::object();

    auto jsonString = [](const json& j) -> std::string { return j.is_string() ? j.get<std::string>() : std::string(); };
    std::string name = stripMcFormatting(jsonString(metadata.value("name", json())));
    if (!name.empty()) out["name"] = name;

    std::string desc = stripMcFormatting(jsonString(metadata.value("description", json())));
    if (desc.empty()) desc = stripMcFormatting(jsonString(metadata.value("tips", json())));
    if (!desc.empty()) out["description"] = desc;

    // Native Figura `authors` MUST be an array of strings (AvatarMetadataParser joins with '\n').
    json authorsArr = json::array();
    std::vector<std::string> names;
    if (metadata.contains("authors") && metadata["authors"].is_array()) {
        for (const auto& a : metadata["authors"]) {
            std::string n = a.is_string() ? a.get<std::string>()
                : (a.is_object() ? jsonString(a.value("name", json())) : std::string());
            n = stripMcFormatting(n);
            if (n.empty() || std::find(names.begin(), names.end(), n) != names.end()) continue;
            names.push_back(n);
            authorsArr.push_back(n);
        }
    }
    if (names.empty()) {
        std::string single = stripMcFormatting(jsonString(metadata.value("author", json())));
        if (!single.empty()) { names.push_back(single); authorsArr.push_back(single); }
    }
    if (!names.empty()) {
        out["authors"] = authorsArr;
        out["author"] = names.front();
    }

    // Owner (所有者): prefer explicit metadata.owner (string or {name}); fall back to primary credited author.
    // Note: this is credit/ownership text in metadata, NOT a forged Minecraft player UUID.
    std::string owner = stripMcFormatting(jsonString(metadata.value("owner", json())));
    if (owner.empty() && metadata.contains("owner") && metadata["owner"].is_object())
        owner = stripMcFormatting(jsonString(metadata["owner"].value("name", json())));
    if (owner.empty() && !names.empty()) owner = names.front();
    if (!owner.empty()) out["owner"] = owner;

    // Version must satisfy Figura's Version parser (numeric dotted core); strip leading v/V, default 1.0 like YesFigura.
    std::string ver = trimAscii(jsonString(metadata.value("version", json())));
    if (ver.size() >= 2 && (ver[0] == 'v' || ver[0] == 'V') && ver[1] >= '0' && ver[1] <= '9') ver = ver.substr(1);
    static const std::regex verRe("^[0-9]+(\\.[0-9]+)*([+-][A-Za-z0-9.-]+)?$");
    out["version"] = std::regex_match(ver, verRe) ? ver : std::string("1.0");

    // Card accent color: YesFigura default #4a90d9 when model doesn't specify a valid hex color.
    std::string color = normHexColor(jsonString(card.value("color", json())));
    if (color.empty()) color = normHexColor(jsonString(metadata.value("color", json())));
    out["color"] = color.empty() ? std::string("#4a90d9") : color;

    // Card background: native Figura CardBackground enum values (metadata.background -> NBT "bg" and Wardrobe card background).
    static const std::set<std::string> allowedBg = {"DEFAULT", "CHEESE", "CLOUDS", "COOKIE", "RAINBOW", "INSCRYPTION", "SPACE", "FADE"};
    std::string bg = jsonString(card.value("background", json()));
    if (bg.empty()) bg = jsonString(metadata.value("background", json()));
    for (auto& ch : bg) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    bg = trimAscii(bg);
    if (allowedBg.count(bg) && bg != "DEFAULT") out["background"] = bg;

    // Native Figura badge color entries: AvatarMetadataParser copies any badge_color_* string key verbatim.
    for (const json* src : {&metadata, &card}) {
        if (!src->is_object()) continue;
        for (auto it = src->begin(); it != src->end(); ++it)
            if (it.key().rfind("badge_color_", 0) == 0 && it.value().is_string() && !it.value().get<std::string>().empty())
                out[it.key()] = it.value().get<std::string>();
    }

    // Lossless credit/link/asset-license extension keys: Gson ignores unknown fields on AvatarMetadataParser.Metadata,
    // so Figura loads cleanly while tools/users still have full author roles, contacts, links and model license.
    if (metadata.contains("link") && metadata["link"].is_object() && !metadata["link"].empty()) out["link"] = metadata["link"];
    if (metadata.contains("license") && (metadata["license"].is_object() || metadata["license"].is_string())) out["license"] = metadata["license"];
    if (metadata.contains("authors") && metadata["authors"].is_array() && !metadata["authors"].empty()) out["author_details"] = metadata["authors"];
    // Deliberately omit `autoScripts`: omitting it makes Figura initialize its default scripts (main.lua) cleanly.
    return out;
}

bool findAvatarIconPng(const json& metadata, const std::filesystem::path& root, std::vector<unsigned char>& outBytes,
                       const std::string& ffmpegExe) {
    outBytes.clear();
    if (!metadata.is_object()) return false;
    std::vector<std::string> candidates;
    auto pushStr = [&](const json& v) { if (v.is_string() && !v.get<std::string>().empty()) candidates.push_back(v.get<std::string>()); };
    pushStr(metadata.value("avatar", json()));
    pushStr(metadata.value("icon", json()));
    if (metadata.contains("card") && metadata["card"].is_object()) pushStr(metadata["card"].value("icon", json()));
    if (metadata.contains("authors") && metadata["authors"].is_array())
        for (const auto& a : metadata["authors"]) if (a.is_object()) pushStr(a.value("avatar", json()));

    static const unsigned char pngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    int transcodeAttempts = 0; // bound optional FFmpeg child spawns per avatar compile
    for (const auto& rel : candidates) {
        if (!isSafeRelativeResourcePath(rel)) continue;
        // Optional asset probe: isolate diagnostics so a missing/rejected optional icon never fails compilation.
        std::vector<Diagnostic> probeDiags;
        std::filesystem::path resolved;
        if (!resolveManifestPath(root, rel, "avatar_icon", probeDiags, resolved)) continue;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(resolved, ec) || ec) continue;
        const auto fsize = std::filesystem::file_size(resolved, ec);
        if (ec || fsize < sizeof(pngSig) || fsize > 16ull * 1024ull * 1024ull) continue;
        std::ifstream f(resolved, std::ios::binary);
        if (!f) continue;
        std::vector<unsigned char> bytes(static_cast<size_t>(fsize));
        f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!f || f.gcount() != static_cast<std::streamsize>(bytes.size())) continue;
        auto isPng = [](const std::vector<unsigned char>& b) {
            if (b.size() < 8) return false;
            for (size_t i = 0; i < 8; ++i) if (b[i] != pngSig[i]) return false;
            return true;
        };
        if (isPng(bytes)) { outBytes = std::move(bytes); return true; }
        // Model packs sometimes store AVIF/WebP/JPEG thumbnails with a .png suffix (e.g. ftypavif header).
        // Normalize via bounded compile-time FFmpeg transcode so avatar.png is always genuine PNG; on failure skip cleanly.
        if (transcodeAttempts < 2) {
            ++transcodeAttempts;
            std::vector<unsigned char> png = transcodeAssetToPng(resolved, ffmpegExe);
            if (isPng(png)) { outBytes = std::move(png); return true; }
        }
    }
    return false;
}

} // namespace project_internal
} // namespace ysm2f
