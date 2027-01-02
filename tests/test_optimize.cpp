// SPDX-License-Identifier: AGPL-3.0-only
#include "test_common.hpp"
#include "ysm2figura/optimize.hpp"
#include "../src/png_io.hpp"

namespace {
json makeRotKf(double t, double x, double y, double z) {
    json dp = json::object();
    dp["x"] = std::to_string(x);
    dp["y"] = std::to_string(y);
    dp["z"] = std::to_string(z);
    json k = json::object();
    k["time"] = t;
    k["channel"] = "rotation";
    k["data_points"] = json::array({dp});
    return k;
}

json loadJ(const std::filesystem::path& p) {
    std::ifstream f(p);
    json j;
    f >> j;
    return j;
}

json findGroupByUuid(const json& outliner, const std::string& uuid) {
    if (!outliner.is_array()) return nullptr;
    for (const auto& n : outliner) {
        if (!n.is_object()) continue;
        if (n.value("uuid", std::string()) == uuid) return n;
        if (n.contains("children") && n["children"].is_array()) {
            json r = findGroupByUuid(n["children"], uuid);
            if (!r.is_null()) return r;
        }
    }
    return nullptr;
}
} // namespace

void testOptimizeSourceToSource() {
    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / "avm_optimize_unit";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    // 1. bbmodel -> bbmodel
    json e1 = json::object();
    e1["uuid"] = "u1"; e1["name"] = "c1";
    e1["from"] = json::array({0, 0, 0}); e1["to"] = json::array({8, 8, 8});
    json e2 = json::object();
    e2["uuid"] = "u2"; e2["name"] = "flat";
    e2["from"] = json::array({1, 1, 1}); e2["to"] = json::array({1, 1, 1});

    json grp = json::object();
    grp["name"] = "Arm_Alpha"; grp["uuid"] = "g1"; grp["origin"] = json::array({0, 0, 0});
    grp["children"] = json::array({"u1", "u2"});

    json kfs = json::array({makeRotKf(0, 0, 0, 0), makeRotKf(0.2, 10, 0, 0), makeRotKf(0.4, 20, 0, 0),
                           makeRotKf(0.6, 30, 0, 0), makeRotKf(0.8, 40, 0, 0), makeRotKf(1.0, 50, 0, 0)});
    json an1 = json::object(); an1["keyframes"] = kfs;
    json aWalk = json::object(); aWalk["name"] = "walk"; aWalk["animators"] = json::object({{"u1", an1}});
    json aUse = json::object(); aUse["name"] = "use_mainhand:bow"; aUse["animators"] = json::object({{"u1", an1}});

    json bb = json::object();
    bb["meta"] = json::object({{"format_version", "4.10"}});
    bb["outliner"] = json::array({grp});
    bb["elements"] = json::array({e1, e2});
    bb["animations"] = json::array({aWalk, aUse});

    fs::path bbIn = root / "in.bbmodel";
    fs::path bbOut = root / "out.bbmodel";
    out::writeJson(bbIn, bb, -1);

    OptimizeOptions o1;
    o1.rotRdp = 0.5;
    o1.optCubes = true;
    o1.renameGroups = {{"^Arm_(.*)$", "Bone_$1"}};
    o1.writeNameMap = true;
    auto r1 = optimizeSourceToSource(bbIn, bbOut, o1);
    CHECK(r1.cubesRemoved == 1);
    CHECK(r1.keyframesDropped > 0);
    json bbRes = loadJ(bbOut);
    CHECK(bbRes["elements"].size() == 1);
    CHECK(bbRes["elements"][0]["from"] == json::array({0, 0, 0}));
    CHECK(bbRes["elements"][0]["to"] == json::array({8, 8, 8}));
    json gOut = findGroupByUuid(bbRes["outliner"], "g1");
    CHECK(!gOut.is_null() && gOut.value("name", std::string()) == "Bone_Alpha");
    for (const auto& a : bbRes["animations"]) {
        size_t n = a["animators"]["u1"]["keyframes"].size();
        if (a["name"] == "use_mainhand:bow") CHECK(n == 6);
        else {
            CHECK(n < 6);
            CHECK(n >= 2);
        }
    }
    CHECK(fs::exists(bbOut.parent_path() / "name_map.json"));

    // 2. Figura directory -> directory and deobf restore round trip
    fs::path fIn = root / "fig_in";
    fs::create_directories(fIn);
    bb["elements"] = json::array({e1});
    out::writeJson(fIn / "main.bbmodel", bb, -1);
    out::writeText(fIn / "main.lua", "local part = model:getBone('Arm_Alpha')\nprint(\"Arm_Alpha\")\n");

    OptimizeOptions o2;
    o2.renameGroups = {{"^Arm_(.*)$", "Bone_$1"}};
    o2.writeNameMap = true;
    fs::path fMid = root / "fig_mid";
    optimizeSourceToSource(fIn, fMid, o2);

    std::string midLua;
    {
        std::ifstream lf(fMid / "main.lua");
        midLua.assign(std::istreambuf_iterator<char>(lf), std::istreambuf_iterator<char>());
    }
    CHECK(midLua.find("Bone_Alpha") != std::string::npos);
    CHECK(midLua.find("'Arm_Alpha'") == std::string::npos);
    std::string srcLua;
    {
        std::ifstream lf(fIn / "main.lua");
        srcLua.assign(std::istreambuf_iterator<char>(lf), std::istreambuf_iterator<char>());
    }
    CHECK(srcLua.find("Arm_Alpha") != std::string::npos);

    OptimizeOptions o3;
    o3.nameMapPath = (fMid / "name_map.json").string();
    o3.invertNameMap = true;
    fs::path fRest = root / "fig_restored";
    optimizeSourceToSource(fMid, fRest, o3);
    json restBb = loadJ(fRest / "main.bbmodel");
    json restGrp = findGroupByUuid(restBb["outliner"], "g1");
    CHECK(!restGrp.is_null() && restGrp.value("name", std::string()) == "Arm_Alpha");

    // 3. YSM directory -> directory
    fs::path yIn = root / "ysm_in";
    fs::create_directories(yIn / "models");
    fs::create_directories(yIn / "animations");
    fs::create_directories(yIn / "textures");
    json yMeta = json::object();
    yMeta["name"] = "test";
    out::writeJson(yIn / "ysm.json", yMeta, 2);

    json cubeA = json::object();
    cubeA["origin"] = json::array({0, 0, 0});
    cubeA["size"] = json::array({4, 4, 4});
    json cubeZero = json::object();
    cubeZero["origin"] = json::array({0, 0, 0});
    cubeZero["size"] = json::array({0, 0, 0});

    json b0 = json::object();
    b0["name"] = "Cloth_Top";
    b0["pivot"] = json::array({0, 0, 0});
    b0["cubes"] = json::array({cubeA, cubeZero});
    json b1 = json::object();
    b1["name"] = "Ribbon";
    b1["parent"] = "Cloth_Top";
    b1["cubes"] = json::array({cubeA});

    json geoObj = json::object();
    geoObj["bones"] = json::array({b0, b1});
    json yGeo = json::object();
    yGeo["format_version"] = "1.12.0";
    yGeo["minecraft:geometry"] = json::array({geoObj});
    out::writeJson(yIn / "models" / "main.json", yGeo, 2);

    json chWalk = json::object();
    chWalk["0.0"] = json::array({0, 0, 0});
    json postMid = json::object();
    postMid["post"] = json::array({10, 0, 0});
    chWalk["0.5"] = postMid;
    json postEnd = json::object();
    postEnd["post"] = json::array({20, 0, 0});
    chWalk["1.0"] = postEnd;
    json bRotWalk = json::object();
    bRotWalk["rotation"] = chWalk;
    json walkBones = json::object();
    walkBones["Cloth_Top"] = bRotWalk;
    json animWalkObj = json::object();
    animWalkObj["bones"] = walkBones;

    json chUse = json::object();
    chUse["0.0"] = json::array({0, 0, 0});
    chUse["0.5"] = json::array({"v.angle", 0, 0});
    chUse["1.0"] = json::array({20, 0, 0});
    json bRotUse = json::object();
    bRotUse["rotation"] = chUse;
    json useBones = json::object();
    useBones["Cloth_Top"] = bRotUse;
    json animUseObj = json::object();
    animUseObj["bones"] = useBones;

    json allAnims = json::object();
    allAnims["walk"] = animWalkObj;
    allAnims["use_axe"] = animUseObj;
    json yAnim = json::object();
    yAnim["format_version"] = "1.8.0";
    yAnim["animations"] = allAnims;
    out::writeJson(yIn / "animations" / "main.animation.json", yAnim, 2);

    std::vector<uint8_t> rgba(32 * 32 * 4, 255);
    for (int i = 0; i < 32 * 32; ++i) {
        rgba[i * 4 + 0] = static_cast<uint8_t>((i * 7) % 251);
        rgba[i * 4 + 1] = static_cast<uint8_t>((i * 13) % 239);
        rgba[i * 4 + 2] = static_cast<uint8_t>((i * 29) % 233);
        rgba[i * 4 + 3] = (i % 7 == 0) ? 128 : 255;
    }
    std::vector<uint8_t> rawPng;
    std::string perr;
    CHECK(pngio::encode(32, 32, rgba, rawPng, perr));
    out::writeBytes(yIn / "textures" / "tex.png", rawPng);

    OptimizeOptions o4;
    o4.renameGroups = {{"^Cloth_(.*)$", "Fabric_$1"}};
    o4.optCubes = true;
    o4.rotSnap = 4.0;
    o4.texColors = 16;
    fs::path yOut = root / "ysm_out";
    auto r4 = optimizeSourceToSource(yIn, yOut, o4);
    CHECK(r4.cubesRemoved == 1);

    json ym = loadJ(yOut / "models" / "main.json");
    json bones = ym["minecraft:geometry"][0]["bones"];
    CHECK(bones[0].value("name", std::string()) == "Fabric_Top");
    CHECK(bones[1].value("parent", std::string()) == "Fabric_Top");
    CHECK(bones[0]["cubes"].size() == 1);

    json ya = loadJ(yOut / "animations" / "main.animation.json");
    json walkB = ya["animations"]["walk"]["bones"];
    CHECK(walkB.contains("Fabric_Top"));
    CHECK(!walkB.contains("Cloth_Top"));
    json chWOut = walkB["Fabric_Top"]["rotation"];
    CHECK(chWOut.contains("0.5") && chWOut["0.5"]["post"][0].is_number());
    CHECK(std::abs(chWOut["0.5"]["post"][0].get<double>() - 12.0) < 1e-6);
    json rotUseOut = ya["animations"]["use_axe"]["bones"]["Fabric_Top"]["rotation"];
    CHECK(rotUseOut["0.5"][0].is_string());

    std::vector<uint8_t> outPng;
    {
        std::ifstream f(yOut / "textures" / "tex.png", std::ios::binary);
        outPng.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    int dw = 0, dh = 0;
    std::vector<uint8_t> decRgba;
    CHECK(!outPng.empty() && outPng.size() < rawPng.size());
    CHECK(pngio::decode(outPng, dw, dh, decRgba, perr) && dw == 32 && dh == 32);

    fs::remove_all(root, ec);
}
