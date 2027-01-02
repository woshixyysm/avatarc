// SPDX-License-Identifier: AGPL-3.0-only
#include "test_common.hpp"
#include "../src/project_internal.hpp"

void testProject() {
    auto dir = std::filesystem::current_path() / "test_work" / "sample_ysm";
    std::error_code ec; std::filesystem::remove_all(dir.parent_path(), ec);
    std::filesystem::create_directories(dir);
    json manifest = {
        {"spec", 2}, {"metadata", {{"name", "Test"}}},
        {"properties", {{"extra_animation", {{"animation.test.idle", "Idle"}}},
            {"extra_animation_buttons", json::array({{{"config_forms", json::array({{{"type", "range"}, {"value", "v.player_size"}, {"min", 0.5}, {"max", 1.5}}})}}})}}},
        {"files", {{"player", {
            {"model", {{"main", "models/main.json"}}},
            {"animation", {{"main", "animations/main.animation.json"}}},
            {"animation_controllers", json::array({"controller/parallel.controller.json"})},
            {"texture", json::array({"textures/default.png"})}
        }}}}
    };
    writeFile(dir / "ysm.json", manifest.dump(2));
    json projectGeometry = sampleGeometry();
    auto& projectBones = projectGeometry["minecraft:geometry"][0]["bones"];
    projectBones.push_back({{"name", "Accessory"}, {"parent", "body"}, {"pivot", {0, 12, 0}},
        {"cubes", {{{"origin", {0, 12, 0}}, {"size", {1, 1, 1}}, {"uv", {0, 0}}}}}});
    projectBones.push_back({{"name", "AccessoryDetail"}, {"parent", "Accessory"}, {"pivot", {0, 12, 0}},
        {"cubes", {{{"origin", {1, 12, 0}}, {"size", {1, 1, 1}}, {"uv", {0, 0}}}}}});
    projectBones.push_back({{"name", "Root"}, {"parent", "body"}, {"pivot", {0, 12, 0}}});
    writeFile(dir / "models/main.json", projectGeometry.dump(2));
    writeFile(dir / "animations/main.animation.json", json::parse(R"JSON({"animations":{
      "animation.test.idle":{"loop":true,"bones":{"body":{"rotation":[0,"ysm.second_order('hair', q.ground_speed, 2, 0.6, 0)",0]}}},
      "swing_hand":{"loop":"once","bones":{"RightArm":{"rotation":[15,0,0]},"Accessory":{"rotation":[0,0,0]}}},
      "swim":{"loop":true,"bones":{"root":{"rotation":[72.5,0,0]}}},
      "swim_nested":{"loop":true,"bones":{"Root":{"rotation":[72.5,0,0]}}},
      "swim_stand":{"loop":true,"bones":{"root":{"rotation":[0,0,0]}}},
      "swim_with_pitch":{"loop":true,"bones":{"root":{"rotation":[72.5,0,0]},"body":{"rotation":["query.head_pitch",0,0]}}},
      "swing:blade":{"animation_length":0.25,"timeline":{"0":["v.x=1;"]}},
      "hold_mainhand:sword":{"loop":true,"bones":{"Accessory":{"rotation":[10,0,0],"scale":[1,1,1]}}},
      "hold_offhand:bow":{"loop":true,"bones":{"Accessory":{"rotation":[5,0,0],"scale":[1,1,1]}}},
      "use_mainhand":{"loop":true,"bones":{"RightArm":{"rotation":[5,0,0]}}},
      "use_mainhand:bow":{"loop":true,"bones":{"RightArm":{"rotation":[20,0,0]}}}
    }})JSON").dump(2));
    writeFile(dir / "controller/parallel.controller.json", json::parse(R"({"animation_controllers":{"controller.test":{"initial_state":"idle","states":{"idle":{"animations":["idle"]},"move":{"animations":[{"idle":"q.ground_speed"}]}}}}})").dump(2));
    writeFile(dir / "textures/default.png", std::string("\x89PNG\r\n\x1a\n", 8) + std::string(32, '\0'));
    writeFile(dir / "functions/add.molang", "return args[0] + 1;");

    ProjectOptions opts; opts.inputDir = dir; opts.outputDir = dir / "out"; opts.emitIr = true;
    opts.firstPersonArmLift = 6.0;
    opts.firstPersonArmNoAnim = true;
    opts.firstPersonArmScale = 1.25;
    opts.showCape = true;
    opts.firstPersonWalkArms = true;
    opts.includeActionWheel = false;
    opts.stripAccessoryRegex = "^Accessory$";
    auto r = ProjectCompiler().compile(opts);
    if (!r.ok()) for (const auto& d : r.diagnostics) std::cerr << d.format() << '\n';
    CHECK(r.ok());
    CHECK(std::filesystem::exists(dir / "out" / "main.bbmodel"));
    CHECK(std::filesystem::exists(dir / "out" / "main.lua"));
    CHECK(std::filesystem::exists(dir / "out" / "avatar.json"));
    CHECK(std::filesystem::exists(dir / "out" / "ysm2figura.ir.json"));
    std::ifstream mf(dir / "out/main.lua", std::ios::binary);
    std::string mainLua((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
    CHECK(mainLua.find("type(os.clock) == 'function'") != std::string::npos);
    CHECK(mainLua.find("function __ysm_physics_step()") != std::string::npos);
    CHECK(mainLua.find("__ysm_physics_step()") != std::string::npos);
    CHECK(mainLua.find("__ysm_filter_frame") == std::string::npos);
    CHECK(mainLua.find("getMainHandStack") == std::string::npos);
    // Slider binding fields ("value":"v.player_size") must NOT force v.player_size to 0 (breaks `v.player_size ?? 1`).
    CHECK(mainLua.find("v[\"player_size\"] = v[\"player_size\"] or 0") == std::string::npos);
    CHECK(mainLua.find("local __ysm_lift_attached = false\nlocal __ysm_lift_attached") == std::string::npos);
    CHECK(mainLua.find("function events.entity_init()\n") != std::string::npos);
    CHECK(mainLua.find("function events.tick()\n  __update_ctrl_state()") != std::string::npos);
    CHECK(mainLua.find("function events.render(delta, context, matrix)\n  __ysm_physics_step()") != std::string::npos);
    CHECK(mainLua.find("vanilla_model.PLAYER:setVisible(false);") != std::string::npos);
    CHECK(mainLua.find("vanilla_model.CAPE:setVisible(false);") == std::string::npos);
    CHECK(mainLua.find("__ysm_reset_parent_types") != std::string::npos);
    CHECK(mainLua.find("C.parcool_state") != std::string::npos);
    CHECK(mainLua.find("function __ysm_head_yaw") != std::string::npos);
    CHECK(mainLua.find("__ysm_rf") != std::string::npos);
    CHECK(mainLua.find("player:getPose():lower() == 'sleeping'") != std::string::npos);
    // Default tier is -O2: per-tick NBT stays fresh (5-tick NBT cache is an opt-in -O3 pass).
    CHECK(mainLua.find("nt % 5 == 1") == std::string::npos);
    CHECK(mainLua.find("local nbt = player:getNbt()") != std::string::npos);
    CHECK(mainLua.find("__ysm_setup_head_limit") != std::string::npos);
    CHECK(mainLua.find("_G.__ysm_first_person_walk_arms = true") != std::string::npos);
    CHECK(mainLua.find("_G.__ysm_first_person_arm_lift = 6") != std::string::npos);
    CHECK(mainLua.find("_G.__ysm_first_person_arm_no_anim = true") != std::string::npos);
    CHECK(mainLua.find("_G.__ysm_first_person_arm_scale = 1.25") != std::string::npos);
    CHECK(mainLua.find("bp:setOffsetScale(sx, sy, sz)") != std::string::npos);
    CHECK(mainLua.find("directKids") == std::string::npos);
    CHECK(mainLua.find("_G.__ysm_fp_anim_bones") != std::string::npos);
    CHECK(mainLua.find("__ysm_set_arm_parent_types") == std::string::npos);
    CHECK(mainLua.find("setRenderRightArm(nil)") != std::string::npos);
    CHECK(mainLua.find("__ysm_sync_fp_arm_pass") == std::string::npos);
    CHECK(mainLua.find("player.hold_mainhand") != std::string::npos);
    CHECK(mainLua.find("player.hold_offhand") != std::string::npos);
    CHECK(mainLua.find("hold_mainhand:sword") != std::string::npos);
    // Built-in UsePredicate / ConditionalUse: player.use must select use_mainhand:bow via ctrl.use item match,
    // not only play generic use_mainhand.
    CHECK(mainLua.find("player.use") != std::string::npos);
    CHECK(mainLua.find("n = \"use_mainhand:bow\"") != std::string::npos);
    CHECK(mainLua.find("__ysm_ctrl_item(\"use\", \"mainhand\", \":bow\")") != std::string::npos);
    // player.main fades must never freeze previous idle/walk via holdPose, and synthesized states
    // must not point to animation names absent from the model (this test model has no `sneak` anim).
    CHECK(mainLua.find("holdPose") == std::string::npos);
    CHECK(mainLua.find("__enter_fn[\"player.main\\nsneak\"]") == std::string::npos);
    // Default FP arm settings apply the default lift=8 / scale=1.0 with static lock off by default without per-model tuning.
    {
        ProjectOptions defOpts; defOpts.inputDir = dir; defOpts.outputDir = dir / "out_def";
        auto defRes = ProjectCompiler().compile(defOpts);
        CHECK(defRes.ok());
        std::ifstream df(defOpts.outputDir / "main.lua", std::ios::binary);
        std::string defLua((std::istreambuf_iterator<char>(df)), std::istreambuf_iterator<char>());
        CHECK(defLua.find("_G.__ysm_first_person_arm_lift = 8\n") != std::string::npos);
        CHECK(defLua.find("_G.__ysm_first_person_arm_scale = 1\n") != std::string::npos);
        CHECK(defLua.find("_G.__ysm_first_person_arm_no_anim = false\n") != std::string::npos);
    }
    CHECK(mainLua.find("player.swing_items") != std::string::npos);
    CHECK(mainLua.find("local firstPersonLift = firstPerson") == std::string::npos);


    CHECK(mainLua.find("swing_hand") != std::string::npos);
    CHECK(mainLua.find("__ysm_wheel_pages") == std::string::npos);
    CHECK(mainLua.find("__ysm_update_ysm_state") != std::string::npos);
    CHECK(mainLua.find("__can_switch_to") != std::string::npos);
    auto bb = ProjectCompiler::loadJsonFile(dir / "out/main.bbmodel");
    CHECK(bb.dump().find("__ysm_second_order") != std::string::npos);
    CHECK(bb.dump().find("function() return") != std::string::npos);
    CHECK(bb["textures"].size() == 1);
    CHECK(bb["animations"].size() == 11);
    CHECK(bb["elements"].size() == 2);
    auto rootPitch = [&](const json& model, const std::string& animationName) {
        for (const auto& animation : model["animations"]) {
            if (animation.value("name", std::string()) != animationName) continue;
            for (const auto& animator : animation["animators"].items()) {
                const auto name = animator.value().value("name", std::string());
                if (name != "root" && name != "Root") continue;
                for (const auto& keyframe : animator.value()["keyframes"]) {
                    if (keyframe.value("channel", std::string()) == "rotation")
                        return keyframe["data_points"][0]["x"].get<std::string>();
                }
            }
        }
        return std::string();
    };
    // Authored swim root pitch must be preserved verbatim (no forced pitch/head_pitch override).
    CHECK(rootPitch(bb, "swim") == "72.5");
    CHECK(rootPitch(bb, "swim_nested") == "72.5");
    CHECK(rootPitch(bb, "swim_with_pitch") == "72.5");
    CHECK(rootPitch(bb, "swim_stand") == "0");

    ProjectOptions fullOpts = opts;
    fullOpts.outputDir = dir / "out_full";
    fullOpts.stripAccessoryRegex.clear();
    fullOpts.includeActionWheel = true;
    fullOpts.showCape = false;
    fullOpts.firstPersonWalkArms = false;
    auto full = ProjectCompiler().compile(fullOpts);
    CHECK(full.ok());
    std::ifstream fullMf(dir / "out_full/main.lua", std::ios::binary);
    std::string fullLua((std::istreambuf_iterator<char>(fullMf)), std::istreambuf_iterator<char>());
    CHECK(fullLua.find("__ysm_wheel_pages") != std::string::npos);
    CHECK(fullLua.find("vanilla_model.CAPE:setVisible(false);") != std::string::npos);
    CHECK(fullLua.find("_G.__ysm_first_person_walk_arms = false") != std::string::npos);
    auto fullBb = ProjectCompiler::loadJsonFile(dir / "out_full/main.bbmodel");
    CHECK(fullBb["elements"].size() == 4);
    CHECK(fullLua.find("_G.__ysm_wheel_stop_extra") != std::string::npos);
    CHECK(fullLua.find("local keepRoot = false") != std::string::npos);
    CHECK(fullLua.find("root:setPostRender(function(delta, renderMode, part)") != std::string::npos);
    CHECK(fullLua.find("function __ysm_set_arm_parent_types(") == std::string::npos);
    CHECK(fullLua.find("__ysm_set_arm_parent_types(") == std::string::npos);
    CHECK(fullLua.find("not a:isStopped()") != std::string::npos);

    ProjectOptions badRegex = opts;
    badRegex.outputDir = dir / "bad_regex_out";
    badRegex.stripAccessoryRegex = "[";
    CHECK(!ProjectCompiler().compile(badRegex).ok());
}

void testPreserveFlags() {
    auto dir = std::filesystem::current_path() / "test_work" / "preserve_rt";
    std::error_code ec; std::filesystem::remove_all(dir.parent_path(), ec);
    std::filesystem::create_directories(dir / "models", ec);
    std::filesystem::create_directories(dir / "animations", ec);
    json manifest = {
        {"spec", 2},
        {"metadata", {{"name", "OrigModel"}, {"author", "Tester"}, {"skin_type", "slim"}}},
        {"properties", {{"width_scale", 1.25}, {"height_scale", 0.9}, {"extra_animation", {{"dance", "DanceLabel"}}}}},
        {"files", {{"player", {
            {"model", {{"main", "models/main.json"}}},
            {"animation", {{"extra", "animations/extra.animation.json"}}}
        }}}}
    };
    writeFile(dir / "ysm.json", manifest.dump(2));
    auto cube = json::object({{"origin", json::array({-4, 0, -2})}, {"size", json::array({8, 10, 4})}, {"uv", json::array({0, 0})}});
    json bones = json::array({
        json{{"name", "root"}, {"pivot", json::array({0, 0, 0})}},
        json{{"name", "body"}, {"parent", "root"}, {"pivot", json::array({0, 12, 0})}, {"cubes", json::array({cube})}},
        json{{"name", "skirt"}, {"parent", "body"}, {"pivot", json::array({0, 10, 0})}, {"cubes", json::array({cube})}},
        json{{"name", "skirt_sub"}, {"parent", "skirt"}, {"pivot", json::array({0, 5, 0})}, {"cubes", json::array({cube})}}
    });
    json desc = json::object({{"identifier", "geometry.orig_rt"}, {"texture_width", 64}, {"texture_height", 64}});
    json geoObj = json::object({{"description", desc}, {"bones", bones}});
    writeFile(dir / "models/main.json", json{{"format_version", "1.12.0"}, {"minecraft:geometry", json::array({geoObj})}}.dump(2));
    json rot = json::object({{"0", json::array({0, 0, 0})}, {"1", json::array({20, 0, 0})}});
    json boneTrack = json::object({{"rotation", rot}});
    json danceBones = json::object({{"skirt_sub", boneTrack}});
    json danceEntry = json::object({{"loop", true}, {"animation_length", 2.0}, {"bones", danceBones}});
    json animsObj = json::object({{"dance", danceEntry}});
    json extraDoc = json::object({{"format_version", "1.8.0"}, {"animations", animsObj}});
    writeFile(dir / "animations/extra.animation.json", extraDoc.dump(2));

    ProjectOptions popts; popts.inputDir = dir; popts.outputDir = dir / "fig_out"; popts.modelName = "main";
    auto pr = ProjectCompiler().compile(popts);
    CHECK(pr.ok());
    CHECK(std::filesystem::exists(popts.outputDir / "ysm_preserve.json"));

    std::string loadErr;
    json bb = loadFiguraModelInput(popts.outputDir, loadErr);
    CHECK(bb.is_object());
    CHECK(bb.contains("_preserveData"));

    // Simulate Blockbench/user rename and reparenting of skirt_sub group in outliner.
    std::function<bool(json&)> mutate = [&](json& node) -> bool {
        if (!node.is_object() || !node.contains("children") || !node["children"].is_array()) return false;
        for (auto& ch : node["children"]) {
            if (ch.is_object() && ch.value("name", std::string()) == "skirt_sub") { ch["name"] = "skirt_sub_ren"; return true; }
            if (mutate(ch)) return true;
        }
        return false;
    };
    for (auto& top : bb["outliner"]) if (mutate(top)) break;

    FiguraToYsmOptions defOpts; defOpts.preserveBones = false; defOpts.preserveGroups = false;
    defOpts.preserveLabels = false; defOpts.preserveMeta = false;
    auto defRes = convertFiguraToYsm(bb, defOpts);
    CHECK(defRes.ok());

    FiguraToYsmOptions keepOpts;
    keepOpts.preserveBones = true; keepOpts.preserveGroups = true;
    keepOpts.preserveLabels = true; keepOpts.preserveMeta = true;
    auto kr = convertFiguraToYsm(bb, keepOpts);
    CHECK(kr.ok());

    auto readJ = [&](const std::string& rel) { return json::parse(kr.textFiles.at(rel)); };
    auto gJ = readJ("models/main.json");
    std::map<std::string, json> byName;
    for (const auto& b : gJ["minecraft:geometry"][0]["bones"]) byName[b["name"].get<std::string>()] = b;
    CHECK(byName.count("skirt_sub") > 0);
    if (byName.count("skirt_sub")) CHECK(byName["skirt_sub"].value("parent", std::string()) == "skirt");
    CHECK(gJ["minecraft:geometry"][0]["description"]["identifier"].get<std::string>() == "geometry.orig_rt");

    auto yJ = readJ("ysm.json");
    CHECK(yJ["metadata"]["author"].get<std::string>() == "Tester");
    CHECK(yJ["properties"]["extra_animation"]["dance"].get<std::string>() == "DanceLabel");
    auto exJ = readJ("animations/extra.animation.json");
    CHECK(exJ["animations"].contains("dance"));
    std::filesystem::remove_all(dir.parent_path(), ec);
}


void testDiagnosticsAndOutput() {
    {
        Diagnostic d;
        d.severity = Severity::Error; d.stage = "molang.semantic"; d.message = "bad expression";
        d.pos.line = 3; d.pos.column = 5; d.file = "D:/models/anim.json"; d.resource = "player.main.idle";
        std::string f = d.format();
        CHECK(f.find("D:/models/anim.json") != std::string::npos);
        CHECK(f.find(":3:5:") != std::string::npos);
        CHECK(f.find("player.main.idle") != std::string::npos);
        std::vector<Diagnostic> list(2);
        tagDiagnostics(list, "D:/c.json", "controller.a");
        CHECK(list[0].file == "D:/c.json" && list[0].resource == "controller.a");
    }
    {
        const auto base = std::filesystem::current_path() / "test_work" / "output_layer_test";
        std::filesystem::remove_all(base);
        CHECK(out::writeText(base / "sub" / "a.txt", "hello world"));
        CHECK(out::writeJson(base / "b.json", json{{"ok", true}}, 2));
        std::ifstream in(base / "sub" / "a.txt", std::ios::binary);
        std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(s == "hello world");
        CHECK(out::writeJson(base / "c.json", json{{"k", 1}}));
        std::vector<Diagnostic> wdiags;
        // Parent path is an existing regular file -> directory creation/open must fail cleanly.
        const auto blocker = base / "blocker";
        CHECK(out::writeText(blocker, "x"));
        bool okBad = out::writeText(blocker / "child.txt", "y", &wdiags);
        CHECK(!okBad && hasErrors(wdiags));
        CHECK(!wdiags.empty() && !wdiags.back().file.empty() && wdiags.back().stage == "output");
        for (const auto& entry : std::filesystem::recursive_directory_iterator(base)) {
            const std::string fn = pathToUtf8(entry.path().filename());
            CHECK(fn.find(".tmp.") == std::string::npos && fn.find(".bak.") == std::string::npos);
        }
    }
}


void testManifestPathSecurity() {
    const auto base = std::filesystem::current_path() / "test_work" / "manifest_escape_test";
    std::filesystem::remove_all(base);
    const auto root = base / "model";
    const auto sibling = base / "model_evil"; // shares string prefix "model" with root!
    std::filesystem::create_directories(root / "sub");
    std::filesystem::create_directories(sibling);
    CHECK(out::writeText(sibling / "secret.json", "{\"secret\":true}"));
    CHECK(out::writeBytes(sibling / "secret.png", std::vector<unsigned char>{0x89,'P','N','G'}));
    CHECK(out::writeText(root / "main.json", R"({"format_version":"1.12.0","minecraft:geometry":[{"description":{"identifier":"geometry.t","texture_width":16,"texture_height":16},"bones":[]}]})"));

    auto compileManifest = [&](const json& playerFiles) -> ProjectResult {
        json manifest = {{"files", {{"player", playerFiles}}}};
        CHECK(out::writeJson(root / "ysm.json", manifest, 2));
        ProjectOptions po;
        po.inputDir = root;
        po.outputDir = root / "out";
        po.embedTextures = true;
        return ProjectCompiler().compile(po);
    };
    auto hasPathError = [](const ProjectResult& r) {
        for (const auto& d : r.diagnostics) if (d.stage == "project.path" && d.severity == Severity::Error) return true;
        return false;
    };
    const std::vector<std::pair<std::string, json>> cases = {
        {"model.main", {{"model", {{"main", "../model_evil/secret.json"}}}}},
        {"model.main.backslash", {{"model", {{"main", "..\\model_evil\\secret.json"}}}}},
        {"texture.sibling_prefix", {{"model", "main.json"}, {"texture", "../model_evil/secret.png"}}},
        {"texture.uv", {{"model", "main.json"}, {"texture", json::array({json{{"uv", "../../model_evil/secret.png"}}})}}},
        {"animation.mid_dotdot", {{"model", "main.json"}, {"animation", "sub/../../model_evil/secret.json"}}},
        {"animation_controllers", {{"model", "main.json"}, {"animation_controllers", json::array({"..\\model_evil\\secret.json"})}}},
        {"function_path", {{"model", "main.json"}, {"function_path", "../model_evil"}}},
        {"texture.absolute", {{"model", "main.json"}, {"texture", pathToUtf8(std::filesystem::absolute(sibling / "secret.png"))}}},
    };
    for (size_t i = 0; i < cases.size(); ++i) {
        std::error_code rec;
        std::filesystem::remove_all(root / "out", rec);
        auto r = compileManifest(cases[i].second);
        if (r.ok() || !hasPathError(r)) std::cerr << "FAILED MANIFEST CASE: " << cases[i].first << " ok=" << r.ok() << "\n";
        CHECK(!r.ok());
        CHECK(hasPathError(r));
        CHECK(!std::filesystem::exists(root / "out" / "main.lua"));
    }

    // Symlink directory escape WITHOUT any '..' segment (skipped gracefully if OS denies symlink creation).
    {
        std::error_code ec;
        std::filesystem::create_directory_symlink(sibling, root / "linkout", ec);
        if (!ec) {
            auto r = compileManifest(json{{"model", "main.json"}, {"texture", "linkout/secret.png"}});
            CHECK(!r.ok() && hasPathError(r));
            std::error_code rec;
            std::filesystem::remove(root / "linkout", rec); // remove symlink itself only
        }
    }
}


namespace {
std::string readTextForMetaTest(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
}

void testMetadataInheritance() {
    {
        json md = json::parse(R"JSON({
          "name": "§l§d古明地觉",
          "tips": "§e第一行介绍\r\n\r\n\r\n§4注意版权",
          "owner": "小明所有者",
          "version": "v1.2",
          "authors": [
            {"name": "墓野奈奈", "role": "模型+动画+控制器", "comment": "别乱用", "avatar": "avatar/墓野奈奈.png", "contact": {"Bilibili": "12345"}},
            {"name": "墓野奈奈"},
            {"name": "协助作者"}
          ],
          "link": {"Bilibili": "https://example.invalid/12345"},
          "license": {"type": "All Rights Reserved", "desc": "禁止商用"},
          "card": {"color": "#AbC", "background": "space", "badge_color_star": "#ffcc00"}
        })JSON");
        json aj = project_internal::buildAvatarMetadata(md);
        CHECK(aj.value("name", std::string()) == "古明地觉");
        std::string desc = aj.value("description", std::string());
        CHECK(desc.find("§") == std::string::npos && desc.find("第一行介绍") != std::string::npos && desc.find("\n\n\n") == std::string::npos);
        CHECK(aj.contains("authors") && aj["authors"].is_array() && aj["authors"].size() == 2);
        CHECK(aj["authors"][0].is_string() && aj["authors"][0].get<std::string>() == "墓野奈奈");
        CHECK(aj.value("author", std::string()) == "墓野奈奈");
        CHECK(aj.value("owner", std::string()) == "小明所有者");
        CHECK(aj.value("version", std::string()) == "1.2");
        CHECK(aj.value("color", std::string()) == "#aabbcc");
        CHECK(aj.value("background", std::string()) == "SPACE");
        CHECK(aj.value("badge_color_star", std::string()) == "#ffcc00");
        CHECK(aj.contains("link") && aj["link"].value("Bilibili", std::string()).find("https://") == 0);
        CHECK(aj.contains("license") && aj["license"].value("type", std::string()) == "All Rights Reserved");
        CHECK(aj.contains("author_details") && aj["author_details"].size() == 3);
        CHECK(!aj.contains("autoScripts"));

        json md2 = json{{"authors", json::array({json{{"name", "原作者"}}})}, {"background", "not_a_bg"}};
        json aj2 = project_internal::buildAvatarMetadata(md2);
        CHECK(aj2.value("owner", std::string()) == "原作者");
        CHECK(aj2.value("color", std::string()) == "#4a90d9");
        CHECK(aj2.value("version", std::string()) == "1.0");
        CHECK(!aj2.contains("background"));
    }
    {
        auto dir = std::filesystem::current_path() / "test_work" / "meta_inherit_test";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir / "avatar", ec);
        const std::string pngBytes = []() {
            const std::string b64 = "iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAYAAAAf8/9hAAAAJUlEQVR4nGO8o2Hzn4ECwESJ5lEDIICJgULANGoAw2gYMFAeBgBfqwJfRSguBAAAAABJRU5ErkJggg==";
            std::string bin; unsigned val = 0; int bits = -8;
            const std::string tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            for (char c : b64) { if (c == '=') break; auto p = tbl.find(c); if (p == std::string::npos) continue;
                val = (val << 6) | static_cast<unsigned>(p); bits += 6;
                if (bits >= 0) { bin.push_back(static_cast<char>((val >> bits) & 0xFF)); bits -= 8; } }
            return bin;
        }();
        writeFile(dir / "avatar/icon.png", pngBytes);
        writeFile(dir / "outside_evil.png", pngBytes);
        writeFile(dir / "models/main.json", sampleGeometry().dump());
        writeFile(dir / "animations/main.animation.json", R"({"format_version":"1.8.0","animations":{}})");
        json manifest = {
            {"spec", 2},
            {"metadata", {{"name", "§l测试模型"}, {"tips", "卡片描述"}, {"owner", "所有者甲"},
                          {"authors", json::array({json{{"name", "作者A"}, {"avatar", "avatar/icon.png"}}})}}},
            {"files", {{"player", {{"model", {{"main", "models/main.json"}}}, {"animation", {{"main", "animations/main.animation.json"}}}}}}},
            {"properties", json::object()}
        };
        writeFile(dir / "ysm.json", manifest.dump(2));

        ProjectOptions opts; opts.inputDir = dir; opts.outputDir = dir / "out1";
        opts.compileControllers = false; opts.includeActionWheel = false; opts.embedTextures = false;
        auto r = ProjectCompiler().compile(opts);
        if (!r.ok()) for (const auto& d : r.diagnostics) std::cerr << d.format() << '\n';
        CHECK(r.ok());
        auto aj = json::parse(readTextForMetaTest(dir / "out1" / "avatar.json"));
        CHECK(aj.value("name", std::string()) == "测试模型" && aj.value("owner", std::string()) == "所有者甲");
        CHECK(aj.value("description", std::string()) == "卡片描述" && aj.value("color", std::string()) == "#4a90d9");
        CHECK(std::filesystem::exists(dir / "out1" / "avatar.png"));
        {
            std::ifstream f1(dir / "out1" / "avatar.png", std::ios::binary), f2(dir / "avatar" / "icon.png", std::ios::binary);
            std::string s1((std::istreambuf_iterator<char>(f1)), {}), s2((std::istreambuf_iterator<char>(f2)), {});
            CHECK(!s1.empty() && s1 == s2);
        }
        bool listedIcon = false;
        for (const auto& p : r.writtenFiles) if (p.filename() == "avatar.png") listedIcon = true;
        CHECK(listedIcon);

        manifest["metadata"]["authors"][0]["avatar"] = "../outside_evil.png";
        writeFile(dir / "ysm.json", manifest.dump(2));
        ProjectOptions optsEsc = opts; optsEsc.outputDir = dir / "out_escape";
        auto rEsc = ProjectCompiler().compile(optsEsc);
        CHECK(rEsc.ok());
        CHECK(!std::filesystem::exists(dir / "out_escape" / "avatar.png"));

        ProjectOptions optsNo = opts; optsNo.outputDir = dir / "out_no"; optsNo.inheritMetadata = false;
        auto rNo = ProjectCompiler().compile(optsNo);
        CHECK(rNo.ok());
        auto ajNo = json::parse(readTextForMetaTest(dir / "out_no" / "avatar.json"));
        CHECK(ajNo.is_object() && ajNo.empty());
        std::filesystem::remove_all(dir, ec);
    }
}
