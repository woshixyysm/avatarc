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

bool buildProjectControllers(const json& playerFiles, const std::filesystem::path& root, bool modern,
                             const ProjectOptions& options, const json& bbAnimations,
                             const std::map<std::string, std::string>& shortToFull,
                             const std::vector<json>& animDocs,
                             std::vector<AnimationController>& controllers,
                             ControllerCompileResult& ctrlOut, std::vector<Diagnostic>& diags,
                             bool injectedFallbackSwingHand) {
    if (options.compileControllers) {
        std::vector<std::filesystem::path> ctrlPaths;
        if (playerFiles.contains("animation_controllers")) {
            const auto& c = playerFiles["animation_controllers"];
            std::filesystem::path cp;
            if (c.is_string()) { if (resolveManifestPath(root, c.get<std::string>(), "animation_controllers", diags, cp)) ctrlPaths.push_back(cp); }
            else if (c.is_array()) for (const auto& x : c) if (x.is_string() &&
                resolveManifestPath(root, x.get<std::string>(), "animation_controllers", diags, cp)) ctrlPaths.push_back(cp);
        }
        if (hasErrors(diags)) return false;
        // Legacy fallback: look for *controller*.json next to common folders if manifest omits it.
        if (ctrlPaths.empty() && !modern) {
            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
                std::string fn = pathToUtf8(entry.path().filename());
                std::filesystem::path canonCtrl;
                if (fn.find("controller") != std::string::npos && entry.path().extension() == ".json" &&
                    containedCanonicalPath(root, entry.path(), canonCtrl)) ctrlPaths.push_back(canonCtrl);
            }
        }
        for (const auto& p : ctrlPaths) {
            try {
                std::vector<Diagnostic> cdiags;
                auto parsed = AnimationController::fromJson(ProjectCompiler::loadJsonFile(p), cdiags);
                tagDiagnostics(cdiags, pathToUtf8(p));
                diags.insert(diags.end(), cdiags.begin(), cdiags.end());
                for (auto& c : parsed) controllers.push_back(std::move(c));
            } catch (const std::exception& e) {
                diags.push_back({Severity::Error, "project.json", "cannot read controller file " + pathToUtf8(p) + ": " + e.what(), {}, {}});
            }
        }

        // YSM built-in discovery fallbacks (ParallelControllerDiscovery + AnimationRegister):
        // many models ship only empty pre_*/post_* hook controllers and rely on YSM's coded defaults.
        std::set<std::string> existingCtrlIds;
        for (const auto& c : controllers) existingCtrlIds.insert(c.id);
        std::set<std::string> nonEmptyAnims;
        for (const auto& a : bbAnimations) {
            if (a.contains("name") && a["name"].is_string() && a.contains("animators") &&
                a["animators"].is_object() && !a["animators"].empty()) {
                nonEmptyAnims.insert(a["name"].get<std::string>());
            }
        }
        json synthCtrls = json::object();
        // Animations already driven by an existing controller must NOT also get an auto controller:
        // two controllers blending the same Animation handle overwrite each other's blend weight.
        std::set<std::string> referencedAnims;
        for (const auto& c : controllers) {
            for (const auto& st : c.states) {
                for (const auto& slot : st.second.animations) {
                    referencedAnims.insert(slot.animation);
                    auto dotPos = slot.animation.find_last_of('.');
                    if (dotPos != std::string::npos) referencedAnims.insert(slot.animation.substr(dotPos + 1));
                }
            }
        }
        auto addAutoParallel = [&](const std::string& prefix, int i) {
            std::string animName = prefix + std::to_string(i);
            std::string ctrlId = "player." + animName;
            if (nonEmptyAnims.count(animName) && !existingCtrlIds.count(ctrlId) && !referencedAnims.count(animName)) {
                synthCtrls[ctrlId] = {
                    {"initial_state", "default"},
                    {"states", {{ "default", {
                        {"animations", json::array({animName})},
                        {"blend_transition", 0.0}
                    }}}}
                };
                existingCtrlIds.insert(ctrlId);
            }
        };
        for (int i = 0; i < 8; ++i) {
            addAutoParallel("parallel", i);
            addAutoParallel("pre_parallel", i);
        }
        if (!existingCtrlIds.count("player.main")) {
            json states = json::object();
            // YSM PlayerMainPredicate + AnimationRegister priority tiers (HIGHEST -> LOWEST): single-select
            // direct switch between main states. ctrl.* is one-hot, so listing all other states in priority
            // order switches directly in ONE tick (the old empty `transfer` hub caused a 1-tick bind-pose gap).
            // Only reference animation names that actually exist in the model (a 0-track `sneak` placeholder
            // animation is valid and intentionally keeps main off bones; a missing `sneak` name is not).
            std::set<std::string> existingAnimNames;
            for (const auto& a : bbAnimations) {
                if (a.is_object() && a.contains("name") && a["name"].is_string()) existingAnimNames.insert(a["name"].get<std::string>());
            }
            const std::vector<std::string> orderAll = {
                "death", "swim", "climb", "climbing", "fly", "elytra_fly", "swim_stand",
                "jump", "sneak", "sneaking", "run", "walk", "idle"
            };
            std::vector<std::string> order;
            for (const auto& name : orderAll) if (existingAnimNames.count(name)) order.push_back(name);
            for (const auto& name : order) {
                json trs = json::array();
                for (const auto& target : order) {
                    if (target == name) continue;
                    trs.push_back({{target, "ctrl." + target}});
                }
                states[name] = {
                    {"animations", json::array({name})},
                    {"blend_transition", 0.1},
                    {"transitions", trs}
                };
            }
            if (!order.empty()) {
                std::string initState = existingAnimNames.count("idle") ? "idle" : order.front();
                synthCtrls["player.main"] = {{"initial_state", initState}, {"states", states}};
            }
        }
        if (!injectedFallbackSwingHand && !existingCtrlIds.count("player.swing") && nonEmptyAnims.count("swing_hand")) {
            synthCtrls["player.swing"] = {
                {"initial_state", "default"},
                {"states", {
                    {"default", {{"animations", json::array()}, {"blend_transition", 0.0},
                                 {"transitions", json::array({{{"swing", "ctrl.swing && !ctrl.playing_extra_animation"}}})}}},
                    // Vanilla entity.swinging lasts ~6 ticks (~0.3s) while swing animations run ~1-1.6s.
                    // Official SwingPredicate returns PlayState.CONTINUE so PLAY_ONCE finishes naturally
                    // (reloading only on swingTime==0); do not abort on !ctrl.swing. Wheel extras may preempt.
                    {"swing", {{"animations", json::array({"swing_hand"})}, {"blend_transition", 0.05},
                               {"transitions", json::array({{{"default", "ctrl.playing_extra_animation || q.all_animations_finished"}}})}}}
                }}
            };
            existingCtrlIds.insert("player.swing");
        }
        if (!existingCtrlIds.count("player.use")) {
            // Official YSM UsePredicate + ConditionalUse: while isUsingItem() and not sleeping, select the
            // animation by active hand's used item via $id -> #tag -> :classify/UseAnim precedence, falling back
            // to generic use_mainhand / use_offhand on the active hand. Previously only a single generic state
            // was emitted, so drawing a bow played generic use_mainhand instead of use_mainhand:bow.
            struct UseCand { std::string anim; std::string cond; int tier; };
            std::vector<UseCand> ucands;
            std::set<std::string> seenUse;
            for (const auto& hSpec : {std::pair<const char*, const char*>{"mainhand", "use_mainhand"}, {"offhand", "use_offhand"}}) {
                const std::string handKey = hSpec.first;
                const std::string prefix = hSpec.second;
                for (const auto& a : bbAnimations) {
                    if (!a.is_object() || !a.contains("name") || !a["name"].is_string()) continue;
                    std::string nm = a["name"].get<std::string>();
                    if (nm.size() <= prefix.size() || nm.rfind(prefix, 0) != 0 || referencedAnims.count(nm) || !seenUse.insert(nm).second) continue;
                    char sep = nm[prefix.size()];
                    if (sep != '$' && sep != '#' && sep != ':') continue;
                    std::string rest = nm.substr(prefix.size() + 1);
                    if (rest.empty() || (sep == ':' && rest == "none")) continue;
                    std::string pat;
                    int tier = 2;
                    if (sep == '$') {
                        tier = 0;
                        if (rest.find(':') == std::string::npos) rest = "minecraft:" + rest;
                        pat = "$" + rest;
                    } else if (sep == '#') {
                        tier = 1;
                        pat = "#" + rest;
                    } else {
                        tier = 2;
                        pat = ":" + rest;
                    }
                    ucands.push_back({nm, "ctrl.use(" + luaQuote(handKey) + ", " + luaQuote(pat) + ")", tier});
                }
            }
            std::stable_sort(ucands.begin(), ucands.end(), [](const UseCand& x, const UseCand& y) { return x.tier < y.tier; });
            // Generic per-hand fallback states (ConditionalUse returns empty -> UsePredicate plays use_<hand>).
            // Passing empty pattern '' to __item_matches matches any non-empty stack on that active hand.
            for (const auto& fb : {std::pair<const char*, const char*>{"mainhand", "use_mainhand"}, {"offhand", "use_offhand"}}) {
                if (nonEmptyAnims.count(fb.second)) {
                    ucands.push_back({fb.second, std::string("ctrl.use(") + luaQuote(fb.first) + ", '')", 3});
                }
            }
            if (!ucands.empty()) {
                json uStates = json::object();
                json defaultTr = json::array();
                for (size_t i = 0; i < ucands.size(); ++i) {
                    defaultTr.push_back(json{{"use_" + std::to_string(i), ucands[i].cond}});
                    json trs = json::array();
                    for (size_t j = 0; j < ucands.size(); ++j) {
                        if (i == j) continue;
                        std::string cond = (j < i) ? ucands[j].cond : ("(" + ucands[j].cond + " && !(" + ucands[i].cond + "))");
                        trs.push_back(json{{"use_" + std::to_string(j), cond}});
                    }
                    trs.push_back(json{{"default", "!(" + ucands[i].cond + ")"}});
                    uStates["use_" + std::to_string(i)] = {{"animations", json::array({ucands[i].anim})},
                        {"blend_transition", 0.1}, {"transitions", trs}};
                }
                uStates["default"] = {{"animations", json::array()}, {"blend_transition", 0.1}, {"transitions", defaultTr}};
                synthCtrls["player.use"] = {{"initial_state", "default"}, {"states", uStates}};
                existingCtrlIds.insert("player.use");
            }
        }
        // YSM built-in swing:<cat>/swing$<id>/swing#<tag> trigger: item-suffix swing animations not driven
        // by any JSON controller state are triggered on main-hand swing so their bone/timeline tracks run.
        if (!existingCtrlIds.count("player.swing_items")) {
            struct SwingItemEntry { std::string anim; std::string pat; };
            std::vector<SwingItemEntry> swingItems;
            std::set<std::string> seenSwing;
            for (const auto& a : bbAnimations) {
                if (!a.is_object() || !a.contains("name") || !a["name"].is_string()) continue;
                std::string nm = a["name"].get<std::string>();
                if (nm.size() < 7 || nm.rfind("swing", 0) != 0 || referencedAnims.count(nm) || !seenSwing.insert(nm).second) continue;
                char sep = nm[5];
                if (sep != ':' && sep != '$' && sep != '#') continue;
                std::string rest = nm.substr(6);
                if (rest.empty()) continue;
                swingItems.push_back({nm, std::string(1, sep) + rest});
            }
            std::sort(swingItems.begin(), swingItems.end(), [](const SwingItemEntry& x, const SwingItemEntry& y) { return x.anim < y.anim; });
            if (!swingItems.empty() || injectedFallbackSwingHand) {
                auto holdC = [](const std::string& pat) { return std::string("ctrl.hold('mainhand', ") + luaQuote(pat) + ")"; };
                std::vector<std::string> fullCond(swingItems.size());
                for (size_t i = 0; i < swingItems.size(); ++i) {
                    fullCond[i] = "ctrl.swing && !ctrl.playing_extra_animation && " + holdC(swingItems[i].pat);
                }
                json stMap = json::object();
                json defaultTr = json::array();
                for (size_t i = 0; i < swingItems.size(); ++i) {
                    defaultTr.push_back(json{{"swing_" + std::to_string(i), fullCond[i]}});
                }
                for (size_t i = 0; i < swingItems.size(); ++i) {
                    std::string stName = "swing_" + std::to_string(i);
                    // Official SwingPredicate re-evaluates held item every tick: allow switching directly to
                    // another matching weapon's swing or to the default fallback while actively swinging,
                    // and exit when this branch's weapon is no longer held or the animation has finished.
                    // Do NOT exit merely on !ctrl.swing (vanilla swing flag lasts only ~0.3s).
                    json trs = json::array();
                    for (size_t j = 0; j < swingItems.size(); ++j) {
                        if (j != i) trs.push_back(json{{"swing_" + std::to_string(j), fullCond[j]}});
                    }
                    if (injectedFallbackSwingHand) {
                        std::string anyHold;
                        for (const auto& e : swingItems) { if (!anyHold.empty()) anyHold += " || "; anyHold += holdC(e.pat); }
                        std::string fbCond = "ctrl.swing && !ctrl.playing_extra_animation && !(" + anyHold + ")";
                        trs.push_back(json{{"swing_fallback", fbCond}});
                    }
                    trs.push_back(json{{"default", "q.all_animations_finished || ctrl.playing_extra_animation || !(" + holdC(swingItems[i].pat) + ")"}});
                    stMap[stName] = {{"animations", json::array({swingItems[i].anim})}, {"blend_transition", 0.0},
                                     {"transitions", trs}};
                }
                if (injectedFallbackSwingHand) {
                    defaultTr.push_back(json{{"swing_fallback", "ctrl.swing && !ctrl.playing_extra_animation"}});
                    json fbTrs = json::array();
                    for (size_t i = 0; i < swingItems.size(); ++i) {
                        fbTrs.push_back(json{{"swing_" + std::to_string(i), fullCond[i]}});
                    }
                    fbTrs.push_back(json{{"default", "ctrl.playing_extra_animation || q.all_animations_finished"}});
                    stMap["swing_fallback"] = {{"animations", json::array({"swing_hand"})}, {"blend_transition", 0.0},
                        {"transitions", fbTrs}};
                }
                if (!defaultTr.empty()) {
                    stMap["default"] = {{"animations", json::array()}, {"blend_transition", 0.0}, {"transitions", defaultTr}};
                    synthCtrls["player.swing_items"] = {{"initial_state", "default"}, {"states", stMap}};
                    existingCtrlIds.insert("player.swing_items");
                }
            }
        }
        // YSM built-in hold_mainhand / hold_offhand controllers (PlayerControllerCollection + ConditionalHold):
        // YSM always registers these in code even when absent from ysm.json animation_controllers. Without them,
        // hold_mainhand:sword etc. never play outside attack tracks while pre_parallel scale=0 keeps custom weapons hidden.
        // Priority comes from controller.cpp ("hold" -> 5000: above pre_parallel 1000, below swing 8000).
        for (const auto& hSpec : {std::pair<const char*, const char*>{"mainhand", "hold_mainhand"}, {"offhand", "hold_offhand"}}) {
            const std::string handKey = hSpec.first;
            const std::string prefix = hSpec.second;
            if (existingCtrlIds.count("player." + prefix)) continue;
            struct HoldCand { std::string anim; std::string cond; int tier; };
            std::vector<HoldCand> cands;
            std::set<std::string> seenHold;
            for (const auto& a : bbAnimations) {
                if (!a.is_object() || !a.contains("name") || !a["name"].is_string()) continue;
                std::string nm = a["name"].get<std::string>();
                if (nm.size() <= prefix.size() || nm.rfind(prefix, 0) != 0 || referencedAnims.count(nm) || !seenHold.insert(nm).second) continue;
                char sep = nm[prefix.size()];
                if (sep != '$' && sep != '#' && sep != ':') continue;
                std::string rest = nm.substr(prefix.size() + 1);
                if (rest.empty() || (sep == ':' && rest == "none")) continue;
                std::string pat;
                int tier = 2;
                if (sep == '$') {
                    tier = 0;
                    if (rest.find(':') == std::string::npos) rest = "minecraft:" + rest;
                    pat = "$" + rest;
                } else if (sep == '#') {
                    tier = 1;
                    pat = "#" + rest;
                } else {
                    tier = 2;
                    pat = ":" + rest;
                }
                cands.push_back({nm, "ctrl.hold(" + luaQuote(handKey) + ", " + luaQuote(pat) + ")", tier});
            }
            // Official ConditionalHold precedence: exact item id ($) -> tag (#) -> inner classify / UseAnim (:).
            std::stable_sort(cands.begin(), cands.end(), [](const HoldCand& x, const HoldCand& y) { return x.tier < y.tier; });
            if (!cands.empty()) {
                json stMap = json::object();
                json defaultTr = json::array();
                for (size_t i = 0; i < cands.size(); ++i) {
                    defaultTr.push_back(json{{"hold_" + std::to_string(i), cands[i].cond}});
                    json trs = json::array();
                    // Higher-priority states preempt directly whenever their condition matches; lower-priority
                    // states may only be entered when this state's own condition no longer matches. No default detours.
                    for (size_t j = 0; j < cands.size(); ++j) {
                        if (i == j) continue;
                        std::string cond = (j < i) ? cands[j].cond : ("(" + cands[j].cond + " && !(" + cands[i].cond + "))");
                        trs.push_back(json{{"hold_" + std::to_string(j), cond}});
                    }
                    trs.push_back(json{{"default", "!(" + cands[i].cond + ")"}});
                    stMap["hold_" + std::to_string(i)] = {{"animations", json::array({cands[i].anim})},
                        {"blend_transition", 0.1}, {"transitions", trs}};
                }
                stMap["default"] = {{"animations", json::array()}, {"blend_transition", 0.1}, {"transitions", defaultTr}};
                synthCtrls["player." + prefix] = {{"initial_state", "default"}, {"states", stMap}};
                existingCtrlIds.insert("player." + prefix);
            }
        }
        if (!synthCtrls.empty()) {
            auto added = AnimationController::fromJson({{"animation_controllers", synthCtrls}}, diags);
            for (auto& c : added) controllers.push_back(std::move(c));
        }
    }

    if (!controllers.empty()) {
        ControllerCompileOptions co;
        co.modelName = options.modelName;
        co.shortNames = shortToFull;
        for (const auto& doc : animDocs) {
            const json& an = doc.contains("animations") && doc["animations"].is_object() ? doc["animations"] : json::object();
            for (auto it = an.begin(); it != an.end(); ++it) {
                const json& b = it.value().is_object() ? it.value().value("bones", json::object()) : json::object();
                if (!b.is_object() || b.empty()) {
                    co.zeroBoneAnims.insert(it.key());
                    auto st = shortToFull.find(it.key());
                    if (st != shortToFull.end()) co.zeroBoneAnims.insert(st->second);
                }
            }
        }
        co.strictMolang = options.strictMolang || options.strictQueries;
        co.optLevel = options.optLevel;
        ctrlOut = ControllerCompiler(co).compile(controllers);

        diags.insert(diags.end(), ctrlOut.diagnostics.begin(), ctrlOut.diagnostics.end());
    }
    return true;
}

bool loadProjectMolangFunctions(const std::filesystem::path& root, const json& playerFiles,
                                const json& manifest, bool modern, const ProjectOptions& options,
                                std::string& functionDefs, std::vector<std::string>& initScripts,
                                std::vector<std::string>& updateScripts, std::vector<Diagnostic>& diags) {
    // Compile YSM .molang custom functions and event functions to native Lua.
    std::string fnDirName = "functions";
    bool fnDirExplicit = false;
    if (playerFiles.contains("function_path") && playerFiles["function_path"].is_string()) { fnDirName = playerFiles["function_path"].get<std::string>(); fnDirExplicit = true; }
    else if (modern && manifest.contains("files") && manifest["files"].contains("function_path") && manifest["files"]["function_path"].is_string()) {
        fnDirName = manifest["files"]["function_path"].get<std::string>(); fnDirExplicit = true;
    }
    std::filesystem::path fnDir;
    if (!resolveManifestPath(root, fnDirName, "function_path", diags, fnDir)) return false;
    QueryLayer queryLayer(options.strictQueries || options.strictMolang);
    SemanticOptions sem = queryLayer.semanticOptions();
    sem.strictQueries = options.strictQueries || options.strictMolang;
    sem.strictMolang = options.strictMolang;
    LuaGenOptions lopts = queryLayer.luaOptions();
    lopts.optLevel = options.optLevel;

    std::error_code fnEc;
    const bool fnDirIsDir = std::filesystem::is_directory(fnDir, fnEc);
    if (fnDirExplicit && (!fnDirIsDir || fnEc)) {
        diags.push_back({Severity::Error, "project.path", "declared function_path is not a readable contained directory: " + fnDirName, {}, {}});
        return false;
    }
    if (fnDirIsDir) {
        std::vector<std::filesystem::path> molFiles;
        for (const auto& entry : std::filesystem::directory_iterator(fnDir, fnEc)) {
            if (fnEc || entry.path().extension() != ".molang") continue;
            std::filesystem::path canonMol;
            if (!containedCanonicalPath(root, entry.path(), canonMol) || !entry.is_regular_file(fnEc)) {
                diags.push_back({Severity::Error, "project.path", "function file fails root containment or is not a regular file (unsafe symlink?): " + pathToUtf8(entry.path()), {}, {}});
                return false;
            }
            molFiles.push_back(canonMol);
        }
        std::sort(molFiles.begin(), molFiles.end());
        for (const auto& f : molFiles) {
            std::string stem = pathToUtf8(f.stem());
            std::ifstream in(f, std::ios::binary);
            if (!in) {
                diags.push_back({Severity::Error, "project.io", "cannot read function file: " + pathToUtf8(f), {}, {}});
                return false;
            }
            std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (in.bad()) {
                diags.push_back({Severity::Error, "project.io", "I/O error reading function file: " + pathToUtf8(f), {}, {}});
                return false;
            }
            LuaGenerator gen(lopts);
            auto r = compileMolang(src, sem, lopts, MolangOutputMode::StatementBlock);
            for (auto d : r.diagnostics) { d.severity = Severity::Warning; d.file = pathToUtf8(f); d.resource = stem; diags.push_back(d); }
            if (!r.ok()) continue;
            std::string chunk = gen.generateChunk(r.program);
            std::size_t at = stem.find('@');
            if (at != std::string::npos) {
                std::string ev = stem.substr(at + 1);
                if (ev == "player_init") initScripts.push_back("local t = {}\n" + chunk);
                else if (ev == "player_update") updateScripts.push_back("local t = {}\n" + chunk);
                else diags.push_back({Severity::Warning, "project.fn", "unsupported YSM event function ignored: " + stem, {}, {}});
            } else {
                functionDefs += "__fn[" + luaQuote(stem) + "] = function(args) local t = {}\n" + chunk + "end\n";
            }
        }
    }

    return !hasErrors(diags);
}

} // namespace project_internal
} // namespace ysm2f
