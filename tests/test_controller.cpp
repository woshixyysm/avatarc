// SPDX-License-Identifier: AGPL-3.0-only
#include "test_common.hpp"

void testControllers() {
    json root = {
        {"format_version", "1.17.30"},
        {"animation_controllers", {
            {"controller.a", {{"initial_state", "idle"}, {"states", {
                {"idle", {{"animations", "idle_anim"}, {"transitions", json::array({{{"move", "q.ground_speed > 0.1"}}, {{"move", "q.is_sneaking"}}})}, {"blend_transition", 0.2}}},
                {"move", {{"animations", json::array({"base_pose", {{"walk", "q.ground_speed"}}})}, {"on_entry", "v.entered = 1"}, {"transitions", {{"idle", "q.ground_speed <= 0.1"}}}}}
            }}}},
            {"controller.b", {{"initial_state", "off"}, {"states", {{"off", {{"animations", json::array({"a1", "a2"})}}}}}}}
        }}
    };
    std::vector<Diagnostic> diags;
    auto cs = AnimationController::fromJson(root, diags);
    CHECK(diags.empty()); CHECK(cs.size() == 2);
    ControllerCompileOptions opts; opts.modelName = "main"; opts.strictMolang = false;
    opts.shortNames["idle_anim"] = "animation.test.idle_anim";
    auto r = ControllerCompiler(opts).compile(cs);
    if (!r.ok()) for (const auto& d : r.diagnostics) std::cerr << d.format() << '\n';
    CHECK(r.ok());
    CHECK(r.lua.find("local __switch") != std::string::npos);
    CHECK(r.lua.find("__cur[ctrlId] = target") != std::string::npos);
    CHECK(r.lua.find("or 0) ~= 0") != std::string::npos);
    CHECK(r.lua.find("__trans_factor") != std::string::npos);
    CHECK(r.lua.find("controller.b") != std::string::npos);
    CHECK(r.lua.find("local __watch = {}") < r.lua.find("function __ysm_any_anim_finished()"));
    CHECK(r.lua.find("__enter_fn[ctrlId .. string.char(10) .. target]") != std::string::npos);
    CHECK(r.lua.find(":setBlend(") != std::string::npos);
    CHECK(r.lua.find("a:stop()") != std::string::npos);
    CHECK(r.lua.find("if a:isStopped() or a:isHolding()") != std::string::npos);
    CHECK(r.lua.find("__apply_blends(dt)") != std::string::npos);
    CHECK(r.lua.find("__sync_slot(") != std::string::npos);
    CHECK(r.lua.find("a:setBlend(0); a:stop()") != std::string::npos);
    CHECK(r.lua.find("if __ysm_m[name] then return __ysm_m[name] end") != std::string::npos);
    CHECK(r.lua.find("__ysm_m[name] = a or false") == std::string::npos);
    CHECK(r.ir.is_array() && r.ir.size() == 2);
    {
        ControllerCompileOptions o0 = opts; o0.optLevel = 0;
        auto r0 = ControllerCompiler(o0).compile(cs);
        CHECK(r0.ok() && r0.lua.find("tonumber(") != std::string::npos);
        ControllerCompileOptions o3 = opts; o3.optLevel = 3;
        auto r3 = ControllerCompiler(o3).compile(cs);
        CHECK(r3.ok() && r3.lua.find("__slots[") == std::string::npos && r3.lua.find("__sync_slot(\"controller.b\"") != std::string::npos);
    }
    {
        json sRoot = json::parse(R"JSON({"animation_controllers":{"player.strict_x":{"initial_state":"a","states":{"a":{"animations":"anim_a","transitions":[{"b":"query.nonexistent_strict_probe_zz > 0"}]},"b":{"animations":"anim_a"}}}}})JSON");
        std::vector<Diagnostic> sd;
        auto scs = AnimationController::fromJson(sRoot, sd);
        CHECK(scs.size() == 1);
        ControllerCompileOptions sOpts; sOpts.strictMolang = true;
        auto srBad = ControllerCompiler(sOpts).compile(scs);
        CHECK(!srBad.ok() && hasErrors(srBad.diagnostics));
        ControllerCompileOptions lOpts; lOpts.strictMolang = false;
        auto srLenient = ControllerCompiler(lOpts).compile(scs);
        CHECK(srLenient.ok() && !hasErrors(srLenient.diagnostics));
        json synRoot = json::parse(R"JSON({"animation_controllers":{"player.strict_syn":{"initial_state":"a","states":{"a":{"animations":"anim_a","transitions":[{"b":"ctrl.idle +"}]},"b":{"animations":"anim_a"}}}}})JSON");
        auto scs2 = AnimationController::fromJson(synRoot, sd);
        auto srSyn = ControllerCompiler(sOpts).compile(scs2);
        CHECK(!srSyn.ok() && hasErrors(srSyn.diagnostics));
    }

    auto badJson = json::parse(R"({"animation_controllers":{"c":{"states":{"a":{"transitions":{"missing":"1"}}}}}})");
    diags.clear(); AnimationController::fromJson(badJson, diags);
    CHECK(!hasErrors(diags) && !diags.empty());
    auto implMul = compileMolang("0.5(v.x + 10)");
    CHECK(implMul.ok() && implMul.lua.find("*") != std::string::npos);
    auto parenAssign = compileMolang("(v.x=0)?0:1");
    CHECK(parenAssign.ok() && parenAssign.lua.find("v[\"x\"] = __av") != std::string::npos);
    {
    auto rnd = compileMolang("math.random_integer(1, 5)");
    // Lua 5.2 math.random(m, n) includes BOTH endpoints: Molang [low, high] must map to math.random(a, b).
    CHECK(rnd.ok() && rnd.lua.find("math.random(a, b)") != std::string::npos && rnd.lua.find("b - 1") == std::string::npos);
}
}


void testControllerOrderAndFallback() {
    {
        // Multi-key object transitions: deterministic lexicographic order + explicit warning advising array form.
        json root = json::parse(R"JSON({"animation_controllers":{"c.obj":{"initial_state":"s","states":{"s":{"animations":"a","transitions":{"state_z":"1","state_a":"1"}},"state_z":{"animations":"a"},"state_a":{"animations":"a"}}}}})JSON");
        std::vector<Diagnostic> d;
        auto cs = AnimationController::fromJson(root, d);
        CHECK(cs.size() == 1 && cs[0].states.at("s").transitions.size() == 2);
        bool sawOrderWarn = false;
        for (const auto& x : d) if (x.severity == Severity::Warning && x.message.find("lexicographic") != std::string::npos) sawOrderWarn = true;
        CHECK(sawOrderWarn);
        // Array form preserves insertion order and emits no order warning.
        json arrRoot = json::parse(R"JSON({"animation_controllers":{"c.arr":{"initial_state":"s","states":{"s":{"animations":"a","transitions":[{"state_z":"1"},{"state_a":"1"}]},"state_z":{"animations":"a"},"state_a":{"animations":"a"}}}}})JSON");
        std::vector<Diagnostic> d2;
        auto cs2 = AnimationController::fromJson(arrRoot, d2);
        CHECK(cs2.size() == 1 && cs2[0].states.at("s").transitions[0].target == "state_z" && d2.empty());
    }
    {
        // Missing initial_state falls back deterministically (default -> idle -> first key) with explicit warning.
        json root = json::parse(R"JSON({"animation_controllers":{"c.fb":{"states":{"zeta":{"animations":"a"},"idle":{"animations":"b"}}}}})JSON");
        std::vector<Diagnostic> d;
        auto cs = AnimationController::fromJson(root, d);
        CHECK(cs.size() == 1 && cs[0].initialState == "idle");
        bool sawFbWarn = false;
        for (const auto& x : d) if (x.severity == Severity::Warning && x.message.find("fallback") != std::string::npos) sawFbWarn = true;
        CHECK(sawFbWarn);
    }
}


void testQueryRegistryAndShortestPath() {
    {
        QueryLayer ql(true);
        CHECK(ql.isKnown("query.get_body_yaw") && ql.isKnown("q.get_body_yaw") && ql.isKnown("get_body_yaw"));
        CHECK(!ql.isKnown("query.nonexistent_q_not_in_registry"));
        for (const auto& full : ql.supportedQueries()) {
            CHECK(ql.isKnown(full));
            CHECK(full.rfind("query.", 0) == 0);
        }
        auto sOpts = ql.semanticOptions();
        auto lOpts = ql.luaOptions();
        auto r0 = compileMolang("query.get_body_yaw()", sOpts, lOpts, MolangOutputMode::Expression);
        CHECK(r0.ok() && r0.lua.find("player:getBodyYaw()") != std::string::npos && r0.lua.find("__ysm_query") == std::string::npos);
        auto ri = compileMolang("query.get_body_yaw", sOpts, lOpts, MolangOutputMode::Expression);
        CHECK(ri.ok() && ri.lua.find("player:getBodyYaw()") != std::string::npos);
        auto r1 = compileMolang("query.get_body_yaw(0.5)", sOpts, lOpts, MolangOutputMode::Expression);
        CHECK(r1.ok() && r1.lua.find("player:getBodyYaw(") != std::string::npos);
        auto bad = compileMolang("query.nonexistent_q_not_in_registry()", sOpts, lOpts, MolangOutputMode::Expression);
        CHECK(!bad.ok());
    }
    {
        json root = json::parse(R"JSON({"animation_controllers":{"c.bvs":{"initial_state":"a","states":{"a":{"animations":"a1","blend_via_shortest_path":true,"transitions":[{"b":"1"}]},"b":{"animations":"a2"}}}}})JSON");
        std::vector<Diagnostic> d;
        auto cs = AnimationController::fromJson(root, d);
        CHECK(cs.size() == 1 && cs[0].toIr()["states"]["a"]["blend_via_shortest_path"] == true);
        bool sawBvsWarn = false;
        for (const auto& x : d) if (x.severity == Severity::Warning && x.message.find("blend_via_shortest_path") != std::string::npos) sawBvsWarn = true;
        CHECK(sawBvsWarn);
        ControllerCompileOptions co; co.strictMolang = false;
        auto cr = ControllerCompiler(co).compile(cs);
        CHECK(cr.ok());
    }
}
