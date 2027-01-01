// SPDX-License-Identifier: AGPL-3.0-only
#include "test_common.hpp"

void testRuntimeRegressions() {
    // ysm.particle script must compile into a Lua particle helper call instead of being rejected.
    QueryLayer ql(true);
    auto pr = compileMolang("v.r ? ysm.particle('minecraft:large_smoke', 0, 1.2, -1, 0.2, 0, 0.2, 0.1, 5, 60) : 0;",
                            ql.semanticOptions(), ql.luaOptions(), MolangOutputMode::StatementBlock);
    CHECK(pr.ok());
    CHECK(pr.lua.find("__ysm_particle") != std::string::npos);

    // sound_effects must become code keyframes on the effects animator; null animation_length must not throw.
    json animJson = {{"format_version", "1.8.0"}, {"animations", {
        {"swing_test", {
            {"animation_length", nullptr}, {"loop", true},
            {"bones", {{"Head", {{"rotation", {{"0.5", {0, 0, 0}}}}}}}},
            {"sound_effects", {{"0.25", {{"effect", "minecraft:item.trident.throw"}}}}}
        }}
    }}};
    std::map<std::string, std::string> boneUuids{{"Head", "bone-uuid-1"}};
    auto conv = GeometryConverter().convertAnimations({animJson}, boneUuids, false);
    CHECK(conv.ok());
    bool foundSound = false, lenOk = false;
    for (const auto& a : conv.animations) {
        if (a.value("name", std::string()) != "swing_test") continue;
        if (a.value("length", 0.0) >= 0.25) lenOk = true;
        if (a.contains("animators") && a["animators"].contains("effects")) {
            for (const auto& kf : a["animators"]["effects"]["keyframes"]) {
                if (kf.contains("data_points") && kf["data_points"][0].value("script", std::string()).find("minecraft:item.trident.throw") != std::string::npos)
                    foundSound = true;
            }
        }
    }
    CHECK(foundSound);
    CHECK(lenOk);

    // Controller state switching must not permanently negative-cache and must expose any_animation_finished.
    json ctrlJson = {{"animation_controllers", {
        {"c.test", {{"initial_state", "a"}, {"states", {
            {"a", {{"animations", "idle"}, {"transitions", json::array({json{{"b", "q.any_animation_finished"}}})}}},
            {"b", {{"animations", "walk"}}}
        }}}}
    }}};
    std::vector<Diagnostic> cd;
    auto cs = AnimationController::fromJson(ctrlJson, cd);
    ControllerCompileOptions co; co.modelName = "main";
    auto cr = ControllerCompiler(co).compile(cs);
    CHECK(cr.ok());
    CHECK(cr.lua.find("__ysm_any_anim_finished") != std::string::npos);
    CHECK(cr.lua.find("local cached") == std::string::npos);
}
