// SPDX-License-Identifier: AGPL-3.0-only
#include "test_common.hpp"

static void checkModelScaleHelper() {
    json bb = json::parse(R"JSON({
      "elements":[{"from":[0,2,4],"to":[2,4,8],"origin":[1,2,3],"inflate":0.5}],
      "outliner":[{"name":"Root","origin":[0,10,-2],"children":["uuid-str",{"name":"Child","origin":[1,2,3],"children":[]}]}],
      "animations":[{"name":"a","animators":{"u1":{"keyframes":[
        {"channel":"position","data_points":[{"x":"2","y":4,"z":"(v.h) + 1"}]},
        {"channel":"rotation","data_points":[{"x":"45","y":10,"z":0}]}
      ]}}}]
    })JSON");
    scaleFiguraBbmodel(bb, 2.0);
    CHECK(bb["elements"][0]["from"][1] == 4.0 && bb["elements"][0]["to"][2] == 16.0 && bb["elements"][0]["origin"][0] == 2.0 && bb["elements"][0]["inflate"] == 1.0);
    CHECK(bb["outliner"][0]["origin"][1] == 20.0 && bb["outliner"][0]["children"][1]["origin"][2] == 6.0);
    auto kfs = bb["animations"][0]["animators"]["u1"]["keyframes"];
    CHECK(kfs[0]["data_points"][0]["x"] == 4.0 && kfs[0]["data_points"][0]["y"] == 8.0);
    CHECK(kfs[0]["data_points"][0]["z"].is_string() && kfs[0]["data_points"][0]["z"].get<std::string>().find("*2") != std::string::npos);
    CHECK(kfs[1]["data_points"][0]["x"] == "45" && kfs[1]["data_points"][0]["y"] == 10);
}

void testGeometry() {
    checkModelScaleHelper();
    GeometryConverter conv;
    json geoInput = sampleGeometry();
    geoInput["minecraft:geometry"][0]["bones"][1]["cubes"][0]["origin"][0] = 3.0; // non-symmetric X mirror check
    auto g = conv.convert(geoInput, GeometryOptions{});
    CHECK(g.ok());
    CHECK(g.bbmodel["meta"]["format_version"].get<std::string>().rfind("4.", 0) == 0);
    CHECK(g.bbmodel["elements"].size() == 2);
    CHECK(g.bbmodel["outliner"].size() == 1);
    CHECK(g.boneUuids.count("head") == 1);
    CHECK(g.bbmodel["elements"][0]["from"][0].get<double>() == -11);
    CHECK(g.bbmodel["elements"][0]["to"][0].get<double>() == -3);
    CHECK(g.bbmodel["elements"][0]["from"][1].get<double>() == 12);
    CHECK(g.bbmodel["outliner"][0]["children"][0]["origin"][0].get<double>() == 0);
    CHECK(g.bbmodel["outliner"][0]["children"][0]["rotation"][0].get<double>() == -5);
    auto nuv = g.bbmodel["elements"][0]["faces"]["north"]["uv"];
    CHECK(nuv[2].get<double>() == nuv[0].get<double>() + 8 && nuv[3].get<double>() == nuv[1].get<double>() + 8);

    json directAnim = json::parse(R"({"animations":{"anim.direct":{"loop":true,"bones":{"body":{"scale":"v.roaming.cloth==0","position":{"0.0":0.0}}}}}})");
    {
        json bAnim = json::parse(R"JSON({"animations":{"a.vis":{"bones":{"body":{"scale":"v.roaming.cloth == 0"}}},"a.phys":{"bones":{"head":{"scale":"(1 - 0.002 * v.spring)"}}}}})JSON");
        std::vector<ScaleVisibilityBinding> vis;
        auto bc = conv.convertAnimations({bAnim}, g.boneUuids, false, 2, &vis);
        CHECK(bc.ok() && vis.size() == 1);
        CHECK(bc.animations[1]["animators"][g.boneUuids["body"]]["keyframes"][0]["data_points"][0]["x"] == 1);
        CHECK(bc.animations[0]["animators"][g.boneUuids["head"]]["keyframes"][0]["data_points"][0]["x"].is_string());
        auto bcNull = conv.convertAnimations({bAnim}, g.boneUuids, false, 2);
        CHECK(bcNull.ok() && bcNull.animations[1]["animators"][g.boneUuids["body"]]["keyframes"][0]["data_points"][0]["x"].is_string());
        // Literal constant scale=0 in a state animation (e.g. sleep closing eyes) is a pose track,
        // not a static visibility binding: it must stay a scale keyframe and produce no cond rule.
        json cAnim = json::parse(R"JSON({"animations":{"a.sleep":{"bones":{"head":{"scale":0.0}}},"a.blink":{"bones":{"head":{"scale":{"0.0":[1,1,1],"0.5":[1,0,1],"1.0":[1,1,1]}}}}}})JSON");
        std::vector<ScaleVisibilityBinding> cvis;
        auto bcConst = conv.convertAnimations({cAnim}, g.boneUuids, false, 2, &cvis);
        CHECK(bcConst.ok() && cvis.empty());
        bool foundZeroScale = false;
        for (const auto& a : bcConst.animations) {
            if (!a["animators"].contains(g.boneUuids["head"])) continue;
            if (a["animators"][g.boneUuids["head"]]["keyframes"].size() != 1) continue; // a.sleep, not a.blink
            for (const auto& k : a["animators"][g.boneUuids["head"]]["keyframes"]) {
                if (k.value("channel", std::string()) == "scale") {
                    const auto& dp = k["data_points"][0];
                    auto isZero = [](const json& v) { return (v.is_number() && v.get<double>() == 0.0) || (v.is_string() && (v.get<std::string>() == "0" || v.get<std::string>() == "0.0")); };
                    if (isZero(dp["x"]) && isZero(dp["y"]) && isZero(dp["z"])) foundZeroScale = true;
                }
            }
        }
        CHECK(foundZeroScale);
        // Single-animation constant numeric position offsets become static setPos offsets (x negated
        // like Figura's animPosition), not keyframes that would claim whole Part priority in Figura.
        json pAnim = json::parse(R"JSON({"animations":{"a.restore":{"bones":{"head":{"position":[114, -132, 157]}}},"a.other":{"bones":{"body":{"position":{"0.0":[5,0,0],"1.0":[9,0,0]}}}}}})JSON");
        auto pc = conv.convertAnimations({pAnim}, g.boneUuids, false, 2);
        CHECK(pc.ok() && pc.staticPositions.size() == 1);
        if (pc.staticPositions.size() == 1) {
            CHECK(pc.staticPositions[0].boneUuid == g.boneUuids["head"]);
            CHECK(std::abs(pc.staticPositions[0].x - (-114)) < 1e-6);
            CHECK(std::abs(pc.staticPositions[0].y - (-132)) < 1e-6);
            CHECK(std::abs(pc.staticPositions[0].z - 157) < 1e-6);
        }
    }
    auto da = conv.convertAnimations({directAnim}, g.boneUuids, false);
    CHECK(da.ok());
    const json& danim = da.animations[0];
    CHECK(danim["length"].get<double>() == 1.0); // inferred non-zero length for constant t=0 tracks
    CHECK(danim["animators"][g.boneUuids["body"]]["keyframes"].size() == 1); // direct string scale only; constant scalar position moved to staticPositions

    json animDoc = json::parse(R"({
      "animations": {
        "animation.test.idle": {
          "loop": true, "animation_length": 2.0,
          "bones": { "body": { "rotation": [0, "math.sin(q.anim_time * 90) * 5", "v.offset ?? 1"], "position": {"0.0": [0,0,0], "1.0": {"pre":[0,1,0],"post":[0,2,0]}} } }
        }
      }
    })");
    auto a = conv.convertAnimations({animDoc}, g.boneUuids, false);
    CHECK(a.ok());
    CHECK(a.animations.size() == 1);
    const auto& kfs = a.animations[0]["animators"][g.boneUuids["body"]]["keyframes"];
    CHECK(kfs.size() == 3); // rotation constant + position time 0 + position time 1 (pre/post share one keyframe)
    CHECK(kfs[1]["data_points"].size() == 1 && kfs[2]["data_points"].size() == 2);
    CHECK(kfs[2]["time"].get<double>() == 1.0);
    std::string yExpr = kfs[0]["data_points"][0]["y"].get<std::string>();
    CHECK(yExpr.find("math.sin") != std::string::npos);
    CHECK(yExpr.find("q.anim_time") == std::string::npos);

    json secondOrderAnim = json::parse(R"JSON({"animations":{"anim.second_order":{"bones":{"body":{"rotation":[0,"ysm.second_order('hair', q.ground_speed, 2, 0.6, 0)",0]}}}}})JSON");
    auto so = conv.convertAnimations({secondOrderAnim}, g.boneUuids, false);
    CHECK(so.ok());
    const auto& soX = so.animations[0]["animators"][g.boneUuids["body"]]["keyframes"][0]["data_points"][0]["y"].get<std::string>();
    CHECK(soX.find("__ysm_second_order(\"hair\", function() return ") != std::string::npos);

    json caseAnim = json::parse(R"({"animations":{"anim.case":{"bones":{"BODY":{"position":[5,6,7],"rotation":[10,20,30]}}}}})");
    auto ca = conv.convertAnimations({caseAnim}, g.boneUuids, false);
    CHECK(ca.ok());
    const auto& ckfs = ca.animations[0]["animators"][g.boneUuids.at("body")]["keyframes"];
    CHECK(ckfs.size() == 2);
    for (const auto& kf : ckfs) {
        const auto& dp = kf["data_points"][0];
        if (kf["channel"] == "position") {
            CHECK(dp["x"].get<std::string>() == "5");
            CHECK(dp["y"].get<std::string>() == "6");
        } else {
            CHECK(dp["x"].get<std::string>() == "10");
            CHECK(dp["y"].get<std::string>() == "20");
            CHECK(dp["z"].get<std::string>() == "30");
        }
    }
}

void testTimelineAndExport() {
    GeometryConverter conv;
    GeometryOptions gopts; gopts.modelName = "main";
    json geo = json::parse(R"JSON({"minecraft:geometry":[{
      "description":{"identifier":"geometry.test_roundtrip","texture_width":64,"texture_height":64},
      "bones":[
        {"name":"Body","pivot":[0,20,0],"rotation":[5,-10,15],"cubes":[
          {"origin":[-2.5,18,-1.5],"size":[4,0,3],"uv":{"north":{"uv":[1,2],"uv_size":[4,3]},"south":{"uv":[10,2],"uv_size":[4,3]},"east":{"uv":[20,2],"uv_size":[3,3]},"west":{"uv":[30,2],"uv_size":[3,3]},"up":{"uv":[5,6],"uv_size":[4,3]},"down":{"uv":[15,6],"uv_size":[4,-3]}}},
          {"origin":[-5,20,-3],"size":[4,5,6],"pivot":[1,2,3],"rotation":[10,20,-30],"inflate":0.25,"uv":{"north":{"uv":[10,20],"uv_size":[4,5]},"south":{"uv":[30,20],"uv_size":[-4,5]},"up":{"uv":[5,6],"uv_size":[3,-2]}}},
          {"origin":[5,0,0],"size":[-2,3,4],"uv":[0,0]}
        ]},
        {"name":"Arm","parent":"Body","pivot":[3,22,0],"rotation":[-7,0,12],"cubes":[
          {"origin":[-6,20,-2],"size":[2,6,2],"mirror":true,"uv":[16,16]}
        ]}
      ]
    }]})JSON");
    auto g = conv.convert(geo, gopts);
    CHECK(g.ok());
    CHECK(g.bbmodel["elements"].size() == 4);
    // Zero-height flat cube keeps only up/down faces.
    for (const auto& el : g.bbmodel["elements"]) {
        double fx = el["from"][0].get<double>(), tx = el["to"][0].get<double>();
        double fy = el["from"][1].get<double>(), ty = el["to"][1].get<double>();
        CHECK(fx <= tx + 1e-6 && fy <= ty + 1e-6);
        if (el["name"] == "Body_cube_0") {
            CHECK(el["faces"].size() == 1);
            CHECK(el["faces"].contains("up"));
        }
    }

    json animDoc = json::parse(R"JSON({"animations":{"swing:sword":{
      "loop":"play_once","animation_length":0.5,"override_previous_animation":true,
      "bones":{"Body":{"rotation":{"0.0":[10,0,0],"0.5":[0,0,0]},"position":["math.pow(13, 2) + 14","v.x"]}},
      "timeline":{
        "0":["v.swing_sword=1;","v.a = 2;","ysm.particle('effect', 0, 1, 0);","/say hello"],
        "0.25":["v.swing_sword=0;"]
      }
    }}})JSON");
    auto a = conv.convertAnimations({animDoc}, g.boneUuids, false);
    CHECK(a.ok());
    const auto& anim = a.animations[0];
    CHECK(anim.contains("animators") && anim["animators"].contains("effects"));
    const auto& fxkfs = anim["animators"]["effects"]["keyframes"];
    CHECK(fxkfs.size() == 2);
    CHECK(fxkfs[0]["channel"] == "timeline");
    std::string s0 = fxkfs[0]["data_points"][0]["script"].get<std::string>();
    CHECK(s0.find("v[\"swing_sword\"] = 1") != std::string::npos);
    CHECK(s0.find("v[\"a\"] = 2") != std::string::npos);
    CHECK(s0.find("__ysm_particle") != std::string::npos);
    CHECK(s0.find("hello") == std::string::npos);
    CHECK(anim["override"].get<bool>());
    // Constant Molang math folds to plain numeric strings (Figura literal, zero instruction budget);
    // dynamic expressions stay Lua scripts.
    for (const auto& item : a.animations[0]["animators"].items()) {
        if (item.value().value("name", std::string()) == "Body") {
            for (const auto& kf : item.value()["keyframes"]) {
                if (kf["channel"] == "position") {
                    CHECK(std::abs(std::stod(kf["data_points"][0]["x"].get<std::string>()) - 183.0) < 1e-9);
                    CHECK(kf["data_points"][0]["y"].get<std::string>().find("v[") != std::string::npos);
                }
            }
        }
    }
    {
        json big = json::parse(R"JSON({"animations":{"ribbonphy_test":{"animation_length":1,"timeline":{}}}})JSON");
        json arr = json::array();
        for (int i = 0; i < 200; ++i) arr.push_back("v.x = v.x + 1;");
        big["animations"]["ribbonphy_test"]["timeline"]["0.5"] = arr;
        big["animations"]["ribbonphy_test"]["timeline"]["0.75"] = json::array({std::string(6001, 'a')});
        auto ba = conv.convertAnimations({big}, g.boneUuids, false);
        CHECK(ba.ok());
        CHECK(!ba.animations[0]["animators"].contains("effects"));
        bool warned = false;
        for (const auto& d : ba.diagnostics) if (d.stage == "animation.timeline") warned = true;
        CHECK(warned);
    }

    // Export with one embedded (signature-valid) PNG texture to verify texture extraction too.
    auto dir = std::filesystem::current_path() / "test_work" / "export_png";
    writeFile(dir / "tex.png", std::string("\x89PNG\r\n\x1a\n", 8) + std::string(32, '\0'));
    GeometryOptions gtex = gopts; gtex.textures = {dir / "tex.png"};
    auto g2 = conv.convert(geo, gtex);
    CHECK(g2.ok());
    BedrockExportOptions bopts; bopts.extractTextures = true;
    auto ex = BedrockExporter().convert(g2.bbmodel, bopts);
    CHECK(ex.ok());
    CHECK(ex.geometry["format_version"] == "1.12.0");
    CHECK(ex.geometry["minecraft:geometry"][0]["description"]["identifier"] == "geometry.test_roundtrip");
    CHECK(ex.textures.size() == 1 && ex.textures[0].second.size() >= 24);

    auto nearEq = [](const json& arr, double target) {
        return arr.is_array() && std::abs(arr[0].get<double>() - target) < 1e-3;
    };
    bool foundBody = false, foundArm = false, foundPlate = false;
    for (const auto& b : ex.geometry["minecraft:geometry"][0]["bones"]) {
        std::string bn = b["name"].get<std::string>();
        if (bn.rfind("Body__cube_", 0) == 0) {
            CHECK(b.value("parent", std::string()) == "Body");
            CHECK(b.contains("rotation") && std::abs(b["rotation"][0].get<double>() - 10.0) < 1e-3);
            if (b.contains("rotation")) CHECK(std::abs(b["rotation"][1].get<double>() - 20.0) < 1e-3);
            for (const auto& c : b.value("cubes", json::array())) {
                if (std::abs(c["size"][2].get<double>() - 6.0) < 1e-3) {
                    CHECK(!c.contains("rotation") && !c.contains("pivot"));
                    CHECK(std::abs(c["origin"][0].get<double>() - (-5.0)) < 1e-3);
                    CHECK(c.contains("uv") && c["uv"].is_object());
                    CHECK(std::abs(c["uv"]["north"]["uv_size"][0].get<double>() - 4.0) < 1e-3);
                    CHECK(std::abs(c["uv"]["south"]["uv_size"][0].get<double>() - (-4.0)) < 1e-3);
                    CHECK(std::abs(c["uv"]["up"]["uv_size"][1].get<double>() - (-2.0)) < 1e-3);
                }
            }
        } else if (bn == "Body") {
            foundBody = true;
            if (b.contains("rotation")) { CHECK(nearEq(b["rotation"], 5.0)); CHECK(std::abs(b["rotation"][1].get<double>() - (-10.0)) < 1e-3); }
            for (const auto& c : b.value("cubes", json::array())) {
                CHECK(!c.contains("rotation"));
                if (c.contains("size") && std::abs(c["size"][1].get<double>()) < 1e-6) foundPlate = true;
            }
        } else if (bn == "Arm") {
            foundArm = true;
            CHECK(b.value("parent", std::string()) == "Body");
        }
    }
    CHECK(foundBody && foundArm && foundPlate);
    {
        json pmBb = json::object();
        pmBb["name"] = "pmtest"; pmBb["model_identifier"] = "geometry.pmtest";
        pmBb["resolution"] = {{"width", 64}, {"height", 64}};
        json cEl = {{"type", "cube"}, {"uuid", "cu1"}, {"from", {0,0,0}}, {"to", {4,8,4}}};
        cEl["faces"]["north"]["uv"] = {0, 0, 4, 8};
        cEl["faces"]["south"]["uv"] = {0, 0, 4, 8};
        json mEl = {{"type", "mesh"}, {"uuid", "me1"}, {"origin", {0,0,0}}};
        mEl["vertices"] = {{"v1", {0,0,0}}, {"v2", {0,0,5}}, {"v3", {0,5,5}}, {"v4", {0,5,0}}};
        mEl["faces"]["f1"]["vertices"] = json::array({"v1", "v2", "v3", "v4"});
        mEl["faces"]["f1"]["uv"] = {{"v1", {0, 0}}, {"v2", {5, 0}}, {"v3", {5, 5}}, {"v4", {0, 5}}};
        pmBb["elements"] = json::array({cEl, mEl});
        json og = {{"name", "BoneA"}, {"uuid", "g1"}, {"origin", {0, 0, 0}}, {"children", json::array({"cu1", "me1"})}};
        pmBb["outliner"] = json::array({og});
        BedrockExportOptions po; po.formatVersion = "1.8.0";
        auto pr = BedrockExporter().convert(pmBb, po);
        CHECK(pr.ok());
        CHECK(pr.geometry.value("format_version", std::string()) == "1.8.0");
        const auto& gb = pr.geometry["geometry.pmtest"]["bones"][0];
        CHECK(!gb.contains("cubes") && gb.contains("poly_mesh"));
        const auto& pm = gb["poly_mesh"];
        CHECK(pm.value("normalized_uvs", false) == true);
        CHECK(pm["polys"].size() == 3); // 2 cube faces + 1 mesh face
        CHECK(!pm["positions"].empty() && pm["normals"].size() == pm["polys"].size());
        for (const auto& poly : pm["polys"]) {
            CHECK(poly.size() == 4);
            for (const auto& vtx : poly) {
                CHECK(vtx.size() == 3);
                CHECK(vtx[0].get<int>() >= 0 && vtx[0].get<int>() < static_cast<int>(pm["positions"].size()));
                CHECK(vtx[1].get<int>() >= 0 && vtx[1].get<int>() < static_cast<int>(pm["normals"].size()));
                CHECK(vtx[2].get<int>() >= 0 && vtx[2].get<int>() < static_cast<int>(pm["uvs"].size()));
            }
        }
        for (const auto& uv : pm["uvs"]) {
            CHECK(uv[0].get<double>() >= 0.0 && uv[0].get<double>() <= 1.0);
            CHECK(uv[1].get<double>() >= 0.0 && uv[1].get<double>() <= 1.0);
        }
    }

    // Legacy 1.11.0 identifier-keyed format output.
    BedrockExportOptions lopts; lopts.legacyFormat = true;
    auto lex = BedrockExporter().convert(g2.bbmodel, lopts);
    CHECK(lex.ok());
    CHECK(lex.geometry.value("format_version", std::string()) == "1.11.0");
    CHECK(lex.geometry.contains("geometry.test_roundtrip"));
    CHECK(lex.geometry["geometry.test_roundtrip"].contains("texturewidth"));
    CHECK(lex.geometry["geometry.test_roundtrip"].contains("bones"));

    // Crouch-jump fix: query.is_sneaking must require onGround + isCrouching, never isSneaking (isDiscrete).
    QueryLayer q(false);
    auto sne = compileMolang("query.is_sneaking", q.semanticOptions(), q.luaOptions(), MolangOutputMode::Expression);
    CHECK(sne.ok());
    CHECK(sne.lua.find("player:isOnGround()") != std::string::npos && sne.lua.find("player:isCrouching()") != std::string::npos);
    CHECK(sne.lua.find("player:isSneaking()") == std::string::npos);
}


void testBedrockExternalTextureSafety() {
    const auto base = std::filesystem::current_path() / "test_work" / "bb_tex_safety";
    std::filesystem::remove_all(base);
    const auto dir = base / "model";
    std::filesystem::create_directories(dir);
    // A tiny valid 1x1 PNG signature isn't enough for real decode? BedrockExporter only checks PNG magic bytes (isPng) and extracts raw bytes.
    std::vector<unsigned char> png(32, 0);
    png[0] = 0x89; png[1] = 'P'; png[2] = 'N'; png[3] = 'G';
    CHECK(out::writeBytes(base / "outside_secret.png", png));

    json bb = {
        {"name", "texsec"}, {"model_identifier", "geometry.texsec"},
        {"resolution", {{"width", 16}, {"height", 16}}},
        {"elements", json::array()}, {"outliner", json::array()},
        {"textures", json::array({json{{"name", "evil"}, {"source", "../outside_secret.png"}}})}
    };
    {
        BedrockExportOptions o; o.sourceDir = dir; o.extractTextures = true; // allowExternalTextures defaults false
        auto r = BedrockExporter().convert(bb, o);
        CHECK(!r.ok() && r.textures.empty());
        bool sawPathErr = false;
        for (const auto& d : r.diagnostics) if (d.stage == "to_bedrock.path" && d.severity == Severity::Error) sawPathErr = true;
        CHECK(sawPathErr);
    }
    {
        // relative_path field goes through the exact same resolver
        bb["textures"] = json::array({json{{"name", "evil2"}, {"relative_path", "../outside_secret.png"}}});
        BedrockExportOptions o; o.sourceDir = dir; o.extractTextures = true;
        auto r = BedrockExporter().convert(bb, o);
        CHECK(!r.ok() && r.textures.empty());
    }
    {
        // Absolute path default rejected
        bb["textures"] = json::array({json{{"name", "abs"}, {"source", pathToUtf8(base / "outside_secret.png")}}});
        BedrockExportOptions o; o.sourceDir = dir; o.extractTextures = true;
        auto r = BedrockExporter().convert(bb, o);
        CHECK(!r.ok() && r.textures.empty());
    }
    {
        // Explicit opt-in allowExternalTextures=true permits external file and embeds its PNG bytes
        BedrockExportOptions o; o.sourceDir = dir; o.extractTextures = true; o.allowExternalTextures = true;
        auto r = BedrockExporter().convert(bb, o);
        CHECK(r.ok() && r.textures.size() == 1 && r.textures[0].second == png);
    }
}
