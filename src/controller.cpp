// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/controller.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>

namespace ysm2f {

namespace {

std::vector<std::string> stringList(const json& v) {
    std::vector<std::string> out;
    if (v.is_string()) out.push_back(v.get<std::string>());
    else if (v.is_array()) for (const auto& x : v) if (x.is_string()) out.push_back(x.get<std::string>());
    return out;
}

std::vector<AnimSlot> parseSlots(const json& v, std::vector<Diagnostic>& diags) {
    std::vector<AnimSlot> out;
    if (v.is_string()) out.push_back({v.get<std::string>(), "1", 0});
    else if (v.is_array()) {
        for (const auto& item : v) {
            auto more = parseSlots(item, diags);
            out.insert(out.end(), more.begin(), more.end());
        }
    } else if (v.is_object()) {
        for (auto it = v.begin(); it != v.end(); ++it) {
            if (it.value().is_string()) out.push_back({it.key(), it.value().get<std::string>(), 0});
            else if (it.value().is_boolean()) out.push_back({it.key(), it.value().get<bool>() ? "1" : "0", 0});
            else if (it.value().is_number()) out.push_back({it.key(), std::to_string(it.value().get<double>()), 0});
            else diags.push_back({Severity::Error, "controller.parse", "unsupported animation weight entry for '" + it.key() + "'", {}, {}});
        }
    } else if (!v.is_null()) {
        diags.push_back({Severity::Error, "controller.parse", "animations must be a string, object, or array", {}, {}});
    }
    return out;
}

std::vector<ControllerTransition> parseTransitions(const json& v, std::vector<Diagnostic>& diags) {
    std::vector<ControllerTransition> out;
    auto addObj = [&](const json& obj) {
        if (!obj.is_object()) return;
        if (obj.size() > 1)
            diags.push_back({Severity::Warning, "controller.semantic",
                "transitions object form iterates in lexicographic key order (not source priority); use array of single-key objects to preserve priority", {}, {}});
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            if (it.value().is_string()) out.push_back({it.key(), it.value().get<std::string>()});
            else diags.push_back({Severity::Error, "controller.parse", "transition condition to '" + it.key() + "' must be a Molang string", {}, {}});
        }
    };
    if (v.is_object()) addObj(v);
    else if (v.is_array()) for (const auto& x : v) addObj(x);
    else if (!v.is_null()) diags.push_back({Severity::Error, "controller.parse", "transitions must be an object or array of objects", {}, {}});
    return out;
}

} // namespace

std::vector<AnimationController> AnimationController::fromJson(const json& root, std::vector<Diagnostic>& diags) {
    std::vector<AnimationController> result;
    const json* table = &root;
    if (root.is_object() && root.contains("animation_controllers")) table = &root["animation_controllers"];
    if (!table->is_object()) {
        diags.push_back({Severity::Error, "controller.parse", "expected animation_controllers object", {}, {}});
        return result;
    }
    for (auto it = table->begin(); it != table->end(); ++it) {
        const json& body = it.value();
        if (!body.is_object()) continue;
        AnimationController c;
        c.id = it.key();
        if (body.contains("initial_state") && body["initial_state"].is_string()) c.initialState = body["initial_state"].get<std::string>();
        if (!body.contains("states") || !body["states"].is_object()) {
            diags.push_back({Severity::Error, "controller.parse", "controller '" + c.id + "' has no states object", {}, {}});
            continue;
        }
        if (body["states"].empty()) {
            diags.push_back({Severity::Warning, "controller.semantic", "controller '" + c.id + "' has empty states and was skipped as a no-op", {}, {}});
            continue;
        }
        if (body["states"].contains(c.initialState) == false) {
            std::string fb;
            if (body["states"].contains("default")) fb = "default";
            else if (body["states"].contains("idle")) fb = "idle";
            else if (!body["states"].empty()) fb = body["states"].begin().key();
            if (!fb.empty()) {
                diags.push_back({Severity::Warning, "controller.semantic",
                    "controller '" + c.id + "' initial_state '" + c.initialState + "' not found in states; deterministic fallback to '" + fb +
                    "' (state object keys are lexicographically ordered, not source order)", {}, {}});
                c.initialState = fb;
            }
        }
        for (auto sit = body["states"].begin(); sit != body["states"].end(); ++sit) {
            ControllerState st;
            st.name = sit.key();
            const json& sb = sit.value();
            if (sb.contains("animations")) st.animations = parseSlots(sb["animations"], diags);
            if (sb.contains("transitions")) st.transitions = parseTransitions(sb["transitions"], diags);
            if (sb.contains("blend_transition") && sb["blend_transition"].is_number()) { const double bt = sb["blend_transition"].get<double>(); st.blendTransition = (std::isfinite(bt) && bt > 0.0) ? bt : 0.0; }
            if (sb.contains("blend_via_shortest_path") && sb["blend_via_shortest_path"].is_boolean()) st.blendViaShortestPath = sb["blend_via_shortest_path"].get<bool>();
            if (sb.contains("on_entry")) st.onEntry = stringList(sb["on_entry"]);
            if (sb.contains("on_exit")) st.onExit = stringList(sb["on_exit"]);
            for (auto& tr : st.transitions) {
                if (!c.states.count(tr.target) && body["states"].contains(tr.target) == false) {
                    // Filled after all states exist below.
                }
            }
            c.stateOrder.push_back(st.name);
            c.states[st.name] = std::move(st);
        }
        for (const auto& name : c.stateOrder) {
            auto& trs = c.states[name].transitions;
            for (const auto& tr : trs) {
                if (!c.states.count(tr.target))
                    diags.push_back({Severity::Warning, "controller.semantic", "state '" + name + "' transitions to missing state '" + tr.target + "'; transition pruned", {}, {}});
            }
            trs.erase(std::remove_if(trs.begin(), trs.end(), [&](const ControllerTransition& tr) { return !c.states.count(tr.target); }), trs.end());
        }
        {
            std::size_t bvsCount = 0;
            for (const auto& kv : c.states) if (kv.second.blendViaShortestPath) ++bvsCount;
            if (bvsCount > 0) {
                Diagnostic d;
                d.severity = Severity::Warning; d.stage = "controller.semantic"; d.resource = c.id;
                d.message = "controller '" + c.id + "' sets blend_via_shortest_path=true on " + std::to_string(bvsCount) +
                            " state(s); Figura's Animation API has no shortest-path flag, so linear channel blending is used (flag preserved in IR)";
                diags.push_back(std::move(d));
            }
        }
        result.push_back(std::move(c));
    }
    return result;
}

json AnimationController::toIr() const {
    json statesJson = json::object();
    for (const auto& name : stateOrder) {
        const auto& s = this->states.at(name);
        json slots = json::array();
        for (const auto& a : s.animations) slots.push_back({{"animation", a.animation}, {"weight", a.weight}, {"priority", a.priority}});
        json trs = json::array();
        for (const auto& t : s.transitions) trs.push_back({{"target", t.target}, {"condition", t.condition}});
        statesJson[name] = {{"animations", slots}, {"transitions", trs}, {"blend_transition", s.blendTransition},
                            {"blend_via_shortest_path", s.blendViaShortestPath}, {"on_entry", s.onEntry}, {"on_exit", s.onExit}};
    }
    return {{"id", id}, {"initial_state", initialState}, {"states", statesJson}};
}

ControllerCompiler::ControllerCompiler(ControllerCompileOptions options) : options_(std::move(options)) {}

ControllerCompileResult ControllerCompiler::compile(const std::vector<AnimationController>& controllers) const {
    ControllerCompileResult out;
    out.ir = json::array();
    for (const auto& c : controllers) out.ir.push_back(c.toIr());

    QueryLayer queries(options_.strictMolang);
    SemanticOptions sem = queries.semanticOptions();
    sem.strictQueries = options_.strictMolang;
    sem.strictMolang = options_.strictMolang;
    LuaGenOptions lopts = queries.luaOptions();
    lopts.optLevel = options_.optLevel;

    auto compileExpr = [&](const std::string& mol, const std::string& where) -> std::string {
        auto r = compileMolang(mol, sem, lopts, MolangOutputMode::Expression);
        for (auto d : r.diagnostics) { if (!options_.strictMolang && d.severity == Severity::Error) d.severity = Severity::Warning; d.context = where; d.resource = where; out.diagnostics.push_back(d); }
        return r.ok() ? r.lua : "0";
    };
    auto compileCond = [&](const std::string& mol, const std::string& where) -> std::string {
        auto r = compileMolang(mol, sem, lopts, MolangOutputMode::Expression);
        for (auto d : r.diagnostics) { if (!options_.strictMolang && d.severity == Severity::Error) d.severity = Severity::Warning; d.context = where; d.resource = where; out.diagnostics.push_back(d); }
        if (!r.ok()) return "false";
        LuaGenerator gen(lopts);
        return gen.generateProgramCondition(r.program);
    };
    auto compileChunk = [&](const std::string& mol, const std::string& where) -> std::string {
        auto r = compileMolang(mol, sem, lopts, MolangOutputMode::StatementBlock);
        for (auto d : r.diagnostics) { if (!options_.strictMolang && d.severity == Severity::Error) d.severity = Severity::Warning; d.context = where; d.resource = where; out.diagnostics.push_back(d); }
        if (!r.ok()) return "-- invalid Molang omitted\n";
        LuaGenerator gen(lopts);
        return gen.generateChunk(r.program);
    };

    std::ostringstream lua;
    // Standalone generated Lua module: intentionally carries NO AGPL/license banner by default.
    lua << "-- Generated by avatarc: ahead-of-time compiled animation controllers (no Molang runtime).\n";
    lua << "local __ysm = _G.__ysm or { time = 0 }; _G.__ysm = __ysm\n";
    lua << "local __watch = {}\nlocal __active_ctrl = nil\n";
    lua << "local function __anim_state_counts() local l = __watch[__active_ctrl] or {}; local n, done = 0, 0; for _, it in ipairs(l) do local w = type(it) == 'table' and it.w or 1; local a = type(it) == 'table' and it.a or it; if w > 0 and a and type(a) ~= 'boolean' then n = n + 1; if a:isStopped() or a:isHolding() then done = done + 1 end end end; return n, done end\n";
    lua << "function __ysm_any_anim_finished() local n, done = __anim_state_counts(); return (n == 0 or done > 0) and 1 or 0 end\n";
    lua << "local __ysm_ysm_state = __ysm_ysm_state or {}\nlocal __ysm_m = {}\n";
    // Build the short-name lookup map ONCE at module load (not per cache miss inside __get_anim).
    lua << "local mapped = {";
    bool firstMap = true;
    for (const auto& kv : options_.shortNames) {
        if (!firstMap) lua << ", ";
        firstMap = false;
        lua << "[" << luaQuote(kv.first) << "]=" << luaQuote(kv.second);
    }
    lua << "}\n"
           "local function __get_anim(name)\n"
           "  if __ysm_m[name] then return __ysm_m[name] end\n"
           "  local lookup = mapped[name] or name\n"
           "  local short = lookup:match('%.([^%.]+)$') or lookup\n"
        << "  local model = animations[" << luaQuote(options_.modelName) << "]\n"
           "  local a = (model and (model[lookup] or model[short])) or nil\n"
           "  if not a then\n"
           "    for _, candidate in ipairs(animations:getAnimations()) do\n"
           "      local n = candidate:getName()\n"
           "      if n == name or n == short or n == lookup then a = candidate; break end\n"
           "    end\n"
           "  end\n"
           "  if a then __ysm_m[name] = a end\n"
           "  return a or nil\n"
           "end\n"
           "local __cur = {}\n"
           "local __trans = {}\n"
           "local function __trans_factor(id) local tr = __trans[id]; if not tr or tr.d <= 0 then return 1 end; local f = tr.t / tr.d; if f < 0 then return 0 elseif f > 1 then return 1 else return f end end\n"
           "local __stime = {}\n"
           "local __fading = {}\n"
           "local __ctrl_vars = _G.__ysm_ctrl_vars or {}; _G.__ysm_ctrl_vars = __ctrl_vars\n"
           "local function __clamp_blend(v) v = tonumber(v) or 0; if v < 0 then return 0 elseif v > 1 then return 1 else return v end end\n"
           "local function __wheel_owns(a) return _G.__ysm_wheel_owned and _G.__ysm_wheel_owned[a] == true end\n"
           "local function __start(a, loopMode, prio)\n"
           "  if not a then return end\n"
           "  if not __wheel_owns(a) then a:setPriority(prio) end\n"
           "  if loopMode == 'LOOP' then a:setLoop('LOOP')\n"
           "  elseif loopMode == 'ONCE' then a:setLoop('ONCE')\n"
           "  elseif loopMode == 'HOLD' then a:setLoop('HOLD') end\n"
           "  if a:isStopped() or a:isHolding() then a:stop(); a:play() end\n"
           "end\n"
           "local function __other_active_claim(a, selfCid)\n"
           "  for cid, l in pairs(__watch) do if cid ~= selfCid then for _, it in ipairs(l) do if it.a == a and (it.w or 0) > 0 then return true end end end end\n"
           "  return false\n"
           "end\n"
           "local function __schedule_fade(a, duration, ctrl)\n"
           "  if not a then return end\n"
           "  for i = #__fading, 1, -1 do if __fading[i].a == a then table.remove(__fading, i) end end\n"
           "  if __other_active_claim(a, ctrl) then return end\n"
           "  local from = a:getBlend()\n"
           "  if duration <= 0 then a:setBlend(0); a:stop(); return end\n"
           "  table.insert(__fading, {a = a, from = from, t = 0, duration = duration, ctrl = ctrl})\n"
           "end\n"
           "local function __ysm_anim_finished()\n"
           "  local n, done = __anim_state_counts()\n"
           "  return (done == n) and 1 or 0\n"
           "end\n"
           "local __enter_fn = {}\n"
           "local __vis = {} -- per-hop visited states preventing multi-hop cycles within one controller tick\n"
           "local __slots = {}\n"
           "local function __can_switch_to(ctrlId, target)\n"
           "  if __cur[ctrlId] == target or __vis[target] then return false end\n"
           "  return __enter_fn[ctrlId .. string.char(10) .. target] ~= nil\n"
           "end\n"
           "local __tick_fn = {}\nlocal __switch\n";
    // All controller-driven slots share ONE Figura animation priority (Figura's default = 0).
    // Figura's AnimationPlayer gates per Part via `lastAnimationPriority > anim.priority`, not per channel:
    // a higher-priority rotation-only track (e.g. parallel at 6000) otherwise causes scale/position tracks of
    // lower-priority visibility/pose animations (pre_parallel at 1000, post_main at 4000) on the same bone to
    // be skipped wholesale (e.g. `scale=0` hide tracks ignored, limbs cut or extra blocks visible).
    // At equal priority, `merge = true` makes Figura blend channels individually: rotation/position offsets
    // accumulate weighted by `blend` (`strength` scales value from 0) and scales multiply around 1 (a scale=0
    // track yields factor 0 and reliably hides the bone). This mirrors YSM/GeckoLib per-channel blending.
    constexpr int kUniformSlotPriority = 0;
    // Loop semantics mirror official YSM: coded controllers override loopType (AnimationRegister loops all
    // main states except death (HOLD pose retained) / attacked (play once); hold & use predicates loop;
    // SwingPredicate plays once), while JSON controller states pass no override and keep declared loop.
    auto slotLoopMode = [](const std::string& cid, const std::string& anim) {
        std::string k = cid;
        for (auto& ch : k) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
        if (k.rfind("player.", 0) == 0) k = k.substr(7);
        else if (k.rfind("controller.", 0) == 0) k = k.substr(11);
        std::string an = anim;
        for (auto& ch : an) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
        auto sw = [&](const char* p) { return k.rfind(p, 0) == 0; };
        if (k == "main") {
            if (an == "death") return std::string("HOLD");
            if (an == "attacked") return std::string("ONCE");
            return std::string("LOOP");
        }
        if (k == "swing_items" || k == "swing" || sw("pre_swing") || sw("post_swing")) return std::string("ONCE");
        if (sw("hold") || sw("pre_hold") || sw("post_hold") || sw("use") || sw("pre_use") || sw("post_use")) return std::string("LOOP");
        return std::string("DECLARED");
    };
    // Official YSM layer hierarchy main < hold < use < swing: upper pose layers override lower layers on
    // shared arm/body bones (merge=false per part) instead of summing rotations (walk arm raise + bow/sword pose).
    // Permanent parallel/pre_parallel and main stay at priority 0 so always-on rotation tracks never mask
    // scale=0 visibility tracks on hair/accessory parts.
    auto slotPriority = [&](const std::string& cid) {
        std::string k = cid;
        for (auto& ch : k) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
        if (k.rfind("player.", 0) == 0) k = k.substr(7);
        else if (k.rfind("controller.", 0) == 0) k = k.substr(11);
        if (k == "swing_items" || k == "swing") return kUniformSlotPriority + 20;
        if (k == "use") return kUniformSlotPriority + 10;
        if (k == "hold_mainhand" || k == "hold_offhand") return kUniformSlotPriority + 5;
        return kUniformSlotPriority;
    };
    auto restartOnSwing = [&](const std::string& cid, const std::string& anim) {
        std::string k = cid;
        for (auto& ch : k) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
        if (k.rfind("player.", 0) == 0) k = k.substr(7);
        else if (k.rfind("controller.", 0) == 0) k = k.substr(11);
        if (k != "swing_items" && k != "swing") return false;
        return slotLoopMode(cid, anim) == "ONCE";
    };
    // Once a non-looping animation finishes on its own (ONCE stops in Figura, HOLD enters HOLDING), do not
    // restart it every tick; continuous LOOP handles are restarted only if unexpectedly stopped.
    lua << "local function __sync_slot(cid, a, w0, prio, zn, lm, rs)\n"
            "  if not a then return end\n"
            "  lm = lm or 'DECLARED'\n"
            "  local l = __watch[cid] or {}\n"
            "  __watch[cid] = l\n"
            "  local it0 = nil\n"
            "  for _, it in ipairs(l) do if it.a == a then it0 = it; break end end\n"
            "  if w0 <= 0 then if it0 then it0.w = 0 end; return end\n"
            "  local isLoop = (lm == 'LOOP') or (lm == 'DECLARED' and a:getLoop() == 'LOOP')\n"
            "  if not it0 or (a:isStopped() and isLoop) then\n"
            "    local from = (not a:isStopped()) and a:getBlend() or 0\n"
            "    for i = #__fading, 1, -1 do if __fading[i].a == a then table.remove(__fading, i) end end\n"
            "    __start(a, lm, prio)\n"
            "    a:setBlend(from)\n"
            "    if it0 then it0.w = w0; it0.from = from; it0.zn = zn else table.insert(l, { a = a, w = w0, from = from, zn = zn }) end\n"
            "  else\n"
            "    if rs and ((__ysm_ctrl and __ysm_ctrl[\"swing_new\"]) or 0) == 1 and not __wheel_owns(a) then a:stop(); a:play() end\n"
            "    if not __wheel_owns(a) then a:setPriority(prio) end\n"
            "    it0.w = w0\n"
            "    if __trans_factor(cid) >= 1 then it0.from = w0 end\n"
            "  end\n"
            "end\n";
    if (options_.optLevel < 3) {
        lua << "local function __apply_slots(cid, key, t, delta)\n"
               "  for _, s in ipairs(__slots[key] or {}) do __sync_slot(cid, __get_anim(s.n), s.w(t, delta), s.p, s.z, s.l, s.r) end\n"
               "end\n";
    }
    // Compile each slot weight expression ONCE into a closure parameterised on (t, delta) and share it
    // between enter and tick. This also removes write-only state tables (__state_anim_names/__slot_n/etc.).
    for (const auto& c : controllers) {
        for (const auto& sn : c.stateOrder) {
            const auto& s = c.states.at(sn);
            std::string key = luaQuote(c.id + "\n" + sn);
            const bool inlineSlots = options_.optLevel >= 3;
            if (!inlineSlots) {
                lua << "__slots[" << key << "] = {";
                for (std::size_t ai = 0; ai < s.animations.size(); ++ai) {
                    const auto& a = s.animations[ai];
                    if (ai) lua << ", ";
                    lua << "{n = " << luaQuote(a.animation) << ", p = " << slotPriority(c.id)
                        << ", z = " << (options_.zeroBoneAnims.count(a.animation) ? "true" : "false")
                        << ", l = " << luaQuote(slotLoopMode(c.id, a.animation))
                        << ", r = " << (restartOnSwing(c.id, a.animation) ? "true" : "false")
                        << ", w = function(t, delta) return __clamp_blend(" << compileExpr(a.weight, c.id + "." + sn) << ") end}";
                }
                lua << "}\n";
            }
            auto emitInlineSlots = [&]() {
                for (const auto& a : s.animations) {
                    lua << "  do local a = __get_anim(" << luaQuote(a.animation) << "); __sync_slot(" << luaQuote(c.id)
                        << ", a, __clamp_blend(" << compileExpr(a.weight, c.id + "." + sn) << "), "
                        << slotPriority(c.id) << ", "
                        << (options_.zeroBoneAnims.count(a.animation) ? "true" : "false") << ", "
                        << luaQuote(slotLoopMode(c.id, a.animation)) << ", "
                        << (restartOnSwing(c.id, a.animation) ? "true" : "false") << ") end\n";
                }
            };
            lua << "__enter_fn[" << key << "] = function()\n";
            lua << "  local t = {}\n  __watch[" << luaQuote(c.id) << "] = {}\n";
            for (const auto& script : s.onEntry) lua << "  " << compileChunk(script, c.id + "." + sn + ".on_entry");
            if (inlineSlots) { lua << "  local delta = 0\n"; emitInlineSlots(); }
            else lua << "  __apply_slots(" << luaQuote(c.id) << ", " << key << ", t, 0)\n";
            lua << "end\n";
            lua << "__tick_fn[" << key << "] = function(dt)\n";
            lua << "  local t = {}\n  local delta = dt * 20\n";
            if (inlineSlots) emitInlineSlots();
            else lua << "  __apply_slots(" << luaQuote(c.id) << ", " << key << ", t, delta)\n";
            for (const auto& tr : s.transitions) {
                lua << "  if __can_switch_to(" << luaQuote(c.id) << ", " << luaQuote(tr.target) << ") and "
                    << compileCond(tr.condition, c.id + "." + sn) << " then __switch("
                    << luaQuote(c.id) << ", " << luaQuote(tr.target) << "); return true end\n";
            }
            lua << "  return false\n";
            lua << "end\n";
        }
    }
    out.lua = lua.str();

    // Dispatch switch: exit current state, schedule old state's animations to fade, enter target.
    std::string tail;
    tail += "__switch = function(ctrlId, target)\n  if __cur[ctrlId] == target then return end\n";
    tail += "  local t = {}\n  local blend = 0\n  local oldAnims = nil\n  local oldExit = nil\n";
    for (const auto& c : controllers) {
        tail += "  if ctrlId == " + luaQuote(c.id) + " then\n";
        for (const auto& sn : c.stateOrder) {
            const auto& s = c.states.at(sn);
            tail += "    if target == " + luaQuote(sn) + " then blend = " + std::to_string(s.blendTransition) + " end\n";
        }
        for (const auto& sn : c.stateOrder) {
            const auto& s = c.states.at(sn);
            tail += "    if __cur[ctrlId] == " + luaQuote(sn) + " then\n";
            for (const auto& a : s.animations) tail += "      __schedule_fade(__get_anim(" + luaQuote(a.animation) + "), blend, ctrlId)\n";
            for (const auto& script : s.onExit) tail += "      " + compileChunk(script, c.id + "." + sn + ".on_exit");
            tail += "    end\n";
        }
        tail += "  end\n";
    }
    tail += "  __cur[ctrlId] = target; __stime[ctrlId] = 0; __trans[ctrlId] = { t = 0, d = blend }\n";
    tail += "  __enter_fn[ctrlId .. string.char(10) .. target]()\n";
    tail += "end\n";
    tail += "local function __tick_state(dt)\n";
    for (const auto& c : controllers) {
        tail += "  do __active_ctrl = " + luaQuote(c.id) + "; __vis = {}\n";
        tail += "    for __hop = 1, 16 do\n";
        tail += "      local __before = __cur[" + luaQuote(c.id) + "]; __vis[__before] = true\n";
        tail += "      local __did = false\n";
        tail += "      local __tf = __tick_fn[" + luaQuote(c.id) + " .. string.char(10) .. __before]; if __tf then __did = __tf(dt) or false end\n";
        tail += "      if not __did then break end\n";
        tail += "      local __after = __cur[" + luaQuote(c.id) + "]\n";
        tail += "      if #(__watch[" + luaQuote(c.id) + "] or {}) > 0 then break end\n";
        tail += "    end\n";
        tail += "  end\n";
    }
    tail += "end\n";
    for (const auto& c : controllers) {
        tail += "__cur[" + luaQuote(c.id) + "] = " + luaQuote(c.initialState) + "; __stime[" + luaQuote(c.id) + "] = 0\n";
        tail += "__enter_fn[" + luaQuote(c.id + "\n" + c.initialState) + "]()\n";
    }
    // Faded-out animations must always finish fading and stop. Never freeze a previous main
    // animation at full blend during zero-bone/empty placeholder states (e.g. a 0-track `sneak`
    // pose placeholder): a still-playing high-priority idle/walk animation keeps overriding bones
    // and blocks pre_main / post_main layers from applying the actual crouch pose.
    tail += "local function __apply_blends(dt)\n"
            "  for id, tr in pairs(__trans) do if tr.t < tr.d then tr.t = math.min(tr.d, tr.t + dt) end end\n"
            "  for i = #__fading, 1, -1 do local f = __fading[i]; if __wheel_owns(f.a) then table.remove(__fading, i) elseif __other_active_claim(f.a, f.ctrl) then table.remove(__fading, i) else f.t = f.t + dt; if f.t >= f.duration then f.a:setBlend(0); f.a:stop(); table.remove(__fading, i) else f.a:setBlend(f.from * (1 - f.t / f.duration)) end end end\n"
            "  for cid, l in pairs(__watch) do local f = __trans_factor(cid); for _, it in ipairs(l) do local a = it.a; if a and not a:isStopped() and not __wheel_owns(a) then if (it.w or 0) <= 0 and f >= 1 then a:setBlend(0); a:stop() elseif f >= 1 then a:setBlend(it.w or 1) else a:setBlend((it.from or 0) + ((it.w or 1) - (it.from or 0)) * f) end end end end\n"
            "end\n";
    tail += "return {\n"
            "  tick = function(dt, deltaFrame)\n"
            "    dt = dt or 0.05; __ysm.time = (__ysm.time or 0) + dt\n";
    for (const auto& c : controllers) tail += "    __stime[" + luaQuote(c.id) + "] = (__stime[" + luaQuote(c.id) + "] or 0) + dt\n";
    tail += "    local delta = deltaFrame\n"
            "    __tick_state(dt)\n"
            "    __apply_blends(dt)\n"
            "  end,\n"
            "  state = function(id) return __cur[id or " + luaQuote(controllers.empty() ? "" : controllers.front().id) + "] end,\n"
            "  timeInState = function(id) return __stime[id or " + luaQuote(controllers.empty() ? "" : controllers.front().id) + "] or 0 end\n"
            "}\n";
    out.lua += tail;
    return out;
}

} // namespace ysm2f
