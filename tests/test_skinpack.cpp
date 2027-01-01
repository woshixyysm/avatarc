// SPDX-License-Identifier: AGPL-3.0-only
#include "test_common.hpp"

void testSkinPackArray() {
    auto dir = std::filesystem::current_path() / "test_work" / "skinpack_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string pngB64 = "iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAYAAAAf8/9hAAAAJUlEQVR4nGO8o2Hzn4ECwESJ5lEDIICJgULANGoAw2gYMFAeBgBfqwJfRSguBAAAAABJRU5ErkJggg==";
    json faces = json::object();
    for (const std::string fn : {"north","south","east","west","up","down"})
        faces[fn] = {{"uv", {0, 0, 16, 16}}, {"texture", 0}};
    json cubeA = {{"uuid","a1"},{"type","cube"},{"from",{0,0,0}},{"to",{4,5,3}},{"faces",faces}};
    json cubeRot = {{"uuid","r1"},{"type","cube"},{"from",{5,0,0}},{"to",{8,4,3}},{"rotation",{10,0,20}},{"origin",{6.5,2,1.5}},{"faces",faces}};
    json guiCube = {{"uuid","g1"},{"type","cube"},{"from",{-20,0,-30}},{"to",{20,54,-30}},{"faces",faces}};
    json bb = json::object();
    bb["name"] = "alpha"; bb["resolution"] = {{"width",16},{"height",16}};
    bb["textures"] = json::array({json{{"source","data:image/png;base64," + pngB64},{"uv_width",16},{"uv_height",16}}});
    bb["elements"] = json::array({cubeA, cubeRot, guiCube});
    bb["outliner"] = json::array({
        json{{"name","LeftArm"},{"origin",{0,0,0}},{"children",json::array({"a1","r1"})}},
        json{{"name","Gui"},{"origin",{0,0,0}},{"children",json::array({"g1"})}}
    });
    writeFile(dir / "m1.bbmodel", bb.dump());
    bb["name"] = "beta";
    writeFile(dir / "m2.bbmodel", bb.dump());
    auto parsedItems = parseSkinPackArray(json::array({pathToUtf8(dir / "m1.bbmodel"), json{{"input", pathToUtf8(dir / "m2.bbmodel")}, {"name", "Second"}}}));
    CHECK(parsedItems.size() == 2 && parsedItems[1].name == "Second");
    SkinPackOptions so; so.outputDir = dir / "out_pack"; so.packName = "test_pack_x"; so.packDisplayName = "TestPack"; so.canonicalVanillaBones = true;
    auto r = BedrockSkinPackBuilder().build(parsedItems, so);
    CHECK(r.ok());
    for (const auto& d : r.diagnostics) if (d.severity == Severity::Error) std::cerr << d.message << '\n';
    if (r.ok()) {
        auto sk = ProjectCompiler::loadJsonFile(so.outputDir / "skins.json");
        CHECK(sk["skins"].size() == 2);
        std::ifstream gfs(so.outputDir / "geometry.json", std::ios::binary);
        std::string gtext((std::istreambuf_iterator<char>(gfs)), std::istreambuf_iterator<char>());
        if (gtext.size() >= 2 && gtext.compare(gtext.size() - 2, 2, ",}") == 0) gtext.erase(gtext.size() - 2, 1);
        auto gj = json::parse(gtext);
        int geomCount = 0;
        bool sawLeftArm = false;
        for (auto it = gj.begin(); it != gj.end(); ++it) if (it.key() != "format_version") {
            ++geomCount;
            std::set<std::string> boneNames;
            for (const auto& b : it.value()["bones"]) {
                std::string nm = b["name"].get<std::string>();
                CHECK(!boneNames.count(nm)); boneNames.insert(nm);
                CHECK(nm != "Gui");
                if (nm == "leftArm") sawLeftArm = true;
            }
        }
        CHECK(geomCount == 2 && sawLeftArm);
        for (const auto& s : sk["skins"]) {
            auto p = so.outputDir / utf8Path(s["texture"].get<std::string>());
            CHECK(std::filesystem::exists(p) && std::filesystem::file_size(p) > 32);
        }
    }
    // 1.8.0 poly_mesh skin-pack geometry output: bones/texturewidth/textureheight only, poly_mesh faces on cubes.
    SkinPackOptions so18 = so;
    so18.outputDir = dir / "out_pack_18";
    so18.formatVersion = "1.8.0";
    auto r18 = BedrockSkinPackBuilder().build(parsedItems, so18);
    CHECK(r18.ok());
    if (r18.ok()) {
        std::ifstream gfs(so18.outputDir / "geometry.json", std::ios::binary);
        std::string gtext((std::istreambuf_iterator<char>(gfs)), std::istreambuf_iterator<char>());
        if (gtext.size() >= 2 && gtext.compare(gtext.size() - 2, 2, ",}") == 0) gtext.erase(gtext.size() - 2, 1);
        auto gj = json::parse(gtext);
        CHECK(gj.value("format_version", std::string()) == "1.8.0");
        int pmBoneCount = 0;
        for (auto it = gj.begin(); it != gj.end(); ++it) if (it.key() != "format_version") {
            CHECK(it.value().contains("bones") && it.value().contains("texturewidth") && it.value().contains("textureheight"));
            CHECK(!it.value().contains("visible_bounds_width"));
            for (const auto& b : it.value()["bones"]) {
                CHECK(!b.contains("cubes"));
                if (!b.contains("poly_mesh")) continue;
                ++pmBoneCount;
                const auto& pm = b["poly_mesh"];
                CHECK(pm.value("normalized_uvs", false) == true);
                for (const auto& poly : pm["polys"])
                    for (const auto& vtx : poly) {
                        CHECK(vtx[0].get<int>() >= 0 && vtx[0].get<int>() < static_cast<int>(pm["positions"].size()));
                        CHECK(vtx[1].get<int>() >= 0 && vtx[1].get<int>() < static_cast<int>(pm["normals"].size()));
                        CHECK(vtx[2].get<int>() >= 0 && vtx[2].get<int>() < static_cast<int>(pm["uvs"].size()));
                    }
                for (const auto& uv : pm["uvs"]) {
                    CHECK(uv[0].get<double>() >= 0.0 && uv[0].get<double>() <= 1.0);
                    CHECK(uv[1].get<double>() >= 0.0 && uv[1].get<double>() <= 1.0);
                }
            }
        }
        CHECK(pmBoneCount > 0);
    }
}


void testSkinPackImageBounds() {
    const auto dir = std::filesystem::current_path() / "test_work" / "skinpack_bounds_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string pngB64 = "iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAYAAAAf8/9hAAAAJUlEQVR4nGO8o2Hzn4ECwESJ5lEDIICJgULANGoAw2gYMFAeBgBfqwJfRSguBAAAAABJRU5ErkJggg==";
    json faces = json::object();
    for (const std::string fn : {"north","south","east","west","up","down"})
        faces[fn] = {{"uv", {0, 0, 16, 16}}, {"texture", 0}};
    // Extreme UV size must not cause overflow/UB or huge allocation in cropFace/quantize/uvSpanVal.
    faces["north"]["uv_size"] = json::array({1e12, -1e12});
    json cube = {{"uuid","c1"},{"type","cube"},{"from",{0,0,0}},{"to",{4,5,3}},{"faces",faces}};
    json bb = json::object();
    bb["name"] = "extreme"; bb["resolution"] = {{"width",16},{"height",16}};
    bb["textures"] = json::array({json{{"source","data:image/png;base64," + pngB64},{"uv_width",16},{"uv_height",16}}});
    bb["elements"] = json::array({cube});
    bb["outliner"] = json::array({json{{"name","Body"},{"origin",{0,0,0}},{"children",json::array({"c1"})}}});
    writeFile(dir / "m.bbmodel", bb.dump());
    SkinPackOptions so; so.outputDir = dir / "pack"; so.packName = "bound_pack";
    so.maxAtlasSize = 100000000; // absurd caller max-atlas option must be capped by hard atlas ceiling
    SkinPackResult r;
    try { r = BedrockSkinPackBuilder().build({SkinPackItem{pathToUtf8(dir / "m.bbmodel"), "m", {}, "none"}}, so); }
    catch (const std::exception& e) { std::cerr << "unexpected skinpack exception: " << e.what() << '\n'; CHECK(false); }
    if (r.ok()) {
        // Read output PNG IHDR dimensions and confirm bounded by hard atlas ceiling (8192).
        std::ifstream f(so.outputDir / "skin_0.png", std::ios::binary);
        std::vector<unsigned char> hdr(24, 0);
        f.read(reinterpret_cast<char*>(hdr.data()), 24);
        CHECK(f.gcount() == 24);
        auto be32 = [&](int o) -> unsigned int { return (static_cast<unsigned int>(hdr[o])<<24) | (static_cast<unsigned int>(hdr[o+1])<<16) | (static_cast<unsigned int>(hdr[o+2])<<8) | hdr[o+3]; };
        CHECK(be32(16) > 0 && be32(16) <= 8192 && be32(20) > 0 && be32(20) <= 8192);
    } else {
        CHECK(!r.diagnostics.empty());
    }
}
