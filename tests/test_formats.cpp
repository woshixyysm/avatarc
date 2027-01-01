// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/path_safety.hpp"
#include "test_common.hpp"
#include "../src/project_internal.hpp"

void testCpmProject() {
    auto base = std::filesystem::temp_directory_path() / "ysm2figura_cpm_unit";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base / "animations", ec);
    auto box = json::object();
    box["name"] = "HeadCube"; box["size"] = json::object({{"x", 8}, {"y", 8}, {"z", 8}});
    box["offset"] = json::object({{"x", -4}, {"y", -8}, {"z", -4}}); box["pos"] = json::object({{"x", 0}, {"y", 0}, {"z", 0}});
    box["rotation"] = json::object({{"x", 0}, {"y", 0}, {"z", 0}});
    box["scale"] = json::object({{"x", 1}, {"y", 1}, {"z", 1}}); box["rscale"] = json::object({{"x", 1}, {"y", 1}, {"z", 1}});
    box["u"] = 0; box["v"] = 0; box["textureSize"] = 1; box["texture"] = true; box["hidden"] = false; box["show"] = true; box["storeID"] = 12345LL;
    json head = json::object(); head["id"] = "head"; head["pos"] = json::object({{"x", 0}, {"y", 0}, {"z", 0}});
    head["rotation"] = json::object({{"x", 0}, {"y", 0}, {"z", 0}}); head["children"] = json::array({box});
    json cfg = json::object(); cfg["skinSize"] = json::object({{"x", 64}, {"y", 64}}); cfg["elements"] = json::array({head});
    { std::ofstream f(base / "config.json"); f << cfg.dump(); }
    json cp = json::object(); cp["rotation"] = json::object({{"x", 20}, {"y", 0}, {"z", 0}});
    cp["pos"] = json::object({{"x", 0}, {"y", 1}, {"z", 0}}); cp["scale"] = json::object({{"x", 1}, {"y", 1}, {"z", 1}});
    cp["show"] = true; cp["storeID"] = 12345LL;
    json frame = json::object(); frame["components"] = json::array({cp});
    json ad = json::object(); ad["duration"] = 1000; ad["loop"] = true; ad["interpolator"] = "poly_loop"; ad["additive"] = true; ad["frames"] = json::array({frame, frame});
    { std::ofstream f(base / "animations" / "v_walking__1111.json"); f << std::string("{\"duration\":1000,\"loop\":true,\"interpolator\":\"poly_loop\",\"additive\":true,\"frames\":[") << json({{"components", json::array({cp})}}).dump() << "," << json({{"components", json::array({cp})}}).dump() << "]}"; }

    CpmConvertOptions opts; opts.modelName = "testcpm"; opts.displayName = "CPM Test";
    auto r = convertCpmInput(base, opts);
    CHECK(r.ok());
    CHECK(r.mainAnims.contains("walk"));
    CHECK(r.texturePng.size() > 20);
    std::vector<Diagnostic> w;
    CHECK(writeCpmYsmProject(r, base / "out_ysm", w));
    CHECK(std::filesystem::exists(base / "out_ysm" / "ysm.json"));
    CHECK(writeCpmFiguraAvatar(r, base / "out_fig", w));
    CHECK(std::filesystem::exists(base / "out_fig" / "testcpm.bbmodel"));
    std::filesystem::remove_all(base, ec);
}

void testNbsConvert() {
    auto base = std::filesystem::temp_directory_path() / "ysm2figura_nbs_unit";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    std::vector<unsigned char> b;
    auto u8 = [&](int v) { b.push_back(static_cast<unsigned char>(v & 0xff)); };
    auto u16 = [&](int v) { u8(v); u8(v >> 8); };
    auto u32 = [&](unsigned v) { u8(v); u8(v >> 8); u8(v >> 16); u8(v >> 24); };
    auto str = [&](const std::string& s) { u32(static_cast<unsigned>(s.size())); for (char c : s) u8(static_cast<unsigned char>(c)); };
    u16(0); u8(4); u8(16); u16(20);
    u16(1);
    str("TestSong"); str("Author"); str(""); str("");
    u16(1000);
    u8(0); u8(0); u8(4);
    for (int i = 0; i < 5; ++i) u32(0);
    str("");
    u8(1); u8(0); u16(0);
    u16(2); u16(1); u8(0); u8(45); u8(100); u8(0); u16(0);
    u16(0); u16(0);
    str("Layer1"); u8(0); u8(80); u8(0);
    u8(0);
    std::filesystem::path nbsFile = base / "test_song.nbs";
    { std::ofstream f(nbsFile, std::ios::binary); f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size())); }

    auto readAll = [](const std::filesystem::path& p) { std::ifstream f(p, std::ios::binary); return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); };
    std::vector<Diagnostic> diags;
    NbsExportOptions opt;
    CHECK(convertNbsToYsm(nbsFile, base / "standalone", opt, diags));
    CHECK(std::filesystem::exists(base / "standalone" / "ysm.json"));
    bool foundPlay = false;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(base / "standalone")) {
        if (entry.is_regular_file() && entry.path().extension() == ".json") {
            std::string txt = readAll(entry.path());
            if (txt.find("ysm.play_sound") != std::string::npos && txt.find("minecraft:block.note_block.harp") != std::string::npos) foundPlay = true;
        }
    }
    CHECK(foundPlay);

    auto intoDir = base / "into_proj";
    std::filesystem::create_directories(intoDir / "animations", ec);
    { std::ofstream f(intoDir / "ysm.json"); f << "{\"files\":{\"player\":{\"animation\":{\"extra\":\"animations/ex.json\"}}},\"properties\":{}}"; }
    { std::ofstream f(intoDir / "animations" / "ex.json"); f << "{\"format_version\":\"1.8.0\",\"animations\":{\"extra0\":{\"loop\":true,\"animation_length\":1,\"timeline\":{}}}}"; }
    NbsExportOptions intoOpt; intoOpt.intoYsmProjectDir = intoDir.string();
    CHECK(convertNbsToYsm(nbsFile, base / "unused", intoOpt, diags));
    auto exDoc = json::parse(readAll(intoDir / "animations" / "ex.json"));
    CHECK(exDoc["animations"].contains("extra1"));
    auto yManifest = json::parse(readAll(intoDir / "ysm.json"));
    std::string lbl = yManifest["properties"]["extra_animation"]["extra1"].get<std::string>();
    CHECK(lbl == "TestSong");

    CHECK(convertNbsToFigura(nbsFile, base / "fig", opt, diags));
    std::string lua = readAll(base / "fig" / "main.lua");
    CHECK(lua.find("sounds:playSound") != std::string::npos);
    CHECK(lua.find("minecraft:block.note_block.harp") != std::string::npos);
    std::filesystem::remove_all(base, ec);
}

void testGenericModelFormats() {
    const char* javaSrc = R"JAVA(
public class Demo extends EntityModel<Demo> {
	public static TexturedModelData getTexturedModelData() {
		ModelData modelData = new ModelData();
		ModelPartData modelPartData = modelData.getRoot();
		ModelPartData bb_main = modelPartData.addChild("bb_main", ModelPartBuilder.create().uv(0, 0).cuboid(-1.0F, -2.0F, -1.0F, 2.0F, 2.0F, 2.0F, new Dilation(0.0F)), ModelTransform.pivot(0.0F, 24.0F, 0.0F));
		ModelPartData horn = bb_main.addChild("horn", ModelPartBuilder.create().uv(8, 8).cuboid(-1.0F, -6.0F, -1.0F, 2.0F, 4.0F, 2.0F), ModelTransform.pivot(0.0F, -2.0F, 0.0F));
		return TexturedModelData.of(modelData, 32, 32);
	}
}
)JAVA";
    std::vector<Diagnostic> diags;
    int tw = 0, th = 0;
    json jg = parseJavaEntityToBedrock(javaSrc, "demo", tw, th, diags);
    CHECK(jg.contains("minecraft:geometry"));
    CHECK(tw == 32 && th == 32);
    const auto& jb = jg["minecraft:geometry"][0]["bones"];
    CHECK(jb.size() == 2);
    CHECK(jb[0]["name"].get<std::string>() == "bb_main");
    CHECK(jb[0]["cubes"][0]["origin"][1].get<double>() == 24.0);
    CHECK(jb[0]["cubes"][0]["size"][0].get<double>() == 2.0);
    CHECK(jb[1]["parent"].get<std::string>() == "bb_main");

    json legacy = json::object({{"format_version", "1.10.0"},
        {"geometry.testmob", json::object({{"description", json::object({{"identifier", "geometry.testmob"}, {"texture_width", 64}, {"texture_height", 32}})}, {"bones", jb}})}});
    json norm = normalizeBedrockGeometryDoc(legacy, "fallback");
    CHECK(norm["minecraft:geometry"][0]["bones"].size() == 2);
    CHECK(norm["minecraft:geometry"][0]["description"]["texture_height"].get<int>() == 32);

    auto dir = std::filesystem::temp_directory_path() / "ysm2figura_model_unit";
    std::error_code ec; std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    std::ofstream f(dir / "mob.java", std::ios::binary); f << javaSrc; f.close();
    ModelConvertOptions mo;
    mo.modelName = "demo_java";
    mo.target = "ysm"; CHECK(convertGenericModel(dir / "mob.java", dir / "out_ysm", mo, diags));
    CHECK(std::filesystem::exists(dir / "out_ysm" / "ysm.json"));
    mo.target = "fig"; CHECK(convertGenericModel(dir / "mob.java", dir / "out_fig", mo, diags));
    CHECK(std::filesystem::exists(dir / "out_fig" / "main.lua"));
    mo.target = "bedrock"; CHECK(convertGenericModel(dir / "mob.java", dir / "out_be", mo, diags));
    CHECK(std::filesystem::exists(dir / "out_be" / "demo_java.geo.json"));
    CHECK(std::filesystem::exists(dir / "out_be" / "textures" / "texture.png"));

    // Generic timeline + generic set<Name>(bool) visibility mapping on a non-special model.
    json ggroup = json::object({{"name", "gun"}, {"origin", json::array({0, 20, 0})}, {"rotation", json::array({0, 0, 0})},
        {"uuid", "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"}, {"export", true}, {"children", json::array()}});
    // Build timeline keyframes and animators step-by-step for readability.
    json kf1 = json::object(); kf1["channel"] = "timeline"; kf1["time"] = 0.1; kf1["data_points"] = json::array({json::object({{"script", "setGun(true)"}})});
    json kf2 = json::object(); kf2["channel"] = "timeline"; kf2["time"] = 0.5; kf2["data_points"] = json::array({json::object({{"script", "customCommand(7)"}})});
    json kfs = json::array({kf1, kf2});
    json effAnimator = json::object({{"name", "effects"}, {"type", "effect"}, {"keyframes", kfs}});
    json animObj = json::object();
    animObj["name"] = "act_a"; animObj["length"] = 2.0; animObj["loop"] = "once";
    animObj["animators"] = json::object({{"eff", effAnimator}});
    json bb = json::object();
    bb["name"] = "gen"; bb["model_format"] = "free"; bb["resolution"] = json{{"width", 64}, {"height", 64}};
    bb["elements"] = json::array(); bb["outliner"] = json::array({ggroup});
    bb["animations"] = json::array({animObj});
    FiguraToYsmOptions fopts; fopts.synthesizeMotion = false;
    auto r = convertFiguraToYsm(bb, fopts);
    CHECK(r.ok());
    auto mdoc = json::parse(r.textFiles.at("animations/main.animation.json"));
    CHECK(mdoc["animations"].contains("act_a"));
    if (mdoc["animations"].contains("act_a")) {
        const auto& en = mdoc["animations"]["act_a"];
        CHECK(en.contains("timeline"));
        CHECK(en["bones"]["gun"]["scale"].size() > 0);
    }
    std::filesystem::remove_all(dir, ec);
}


void testZipSafetyLimits() {
    auto makeZip = [](const std::vector<std::pair<std::string, std::vector<unsigned char>>>& entries, mz_uint level = 6) -> std::vector<unsigned char> {
        mz_zip_archive z;
        std::memset(&z, 0, sizeof(z));
        mz_zip_writer_init_heap(&z, 0, 0);
        for (const auto& kv : entries)
            mz_zip_writer_add_mem(&z, kv.first.c_str(), kv.second.data(), kv.second.size(), level);
        void* buf = nullptr; size_t bsz = 0;
        bool ok = mz_zip_writer_finalize_heap_archive(&z, &buf, &bsz);
        std::vector<unsigned char> outb;
        if (ok && buf && bsz) outb.assign(static_cast<unsigned char*>(buf), static_cast<unsigned char*>(buf) + bsz);
        if (buf) mz_free(buf);
        mz_zip_writer_end(&z);
        return outb;
    };
    auto saveZip = [](const std::filesystem::path& dir, const std::string& name, const std::vector<unsigned char>& bytes) {
        const auto p = dir / utf8Path(name);
        CHECK(out::writeBytes(p, bytes));
        return p;
    };
    const auto base = std::filesystem::current_path() / "test_work" / "zip_safety_test";
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base);
    const std::vector<unsigned char> small(64, 0x41);

    // 1. Normal archive with Chinese archive path (verifies _wfopen wide open on Windows) + model.bbmodel entry.
    {
        const std::vector<unsigned char> bb = {'{','"','n','a','m','e','"',':','"','z','"',',','"','e','l','e','m','e','n','t','s','"',':','[',']',',','"','o','u','t','l','i','n','e','r','"',':','[',']','}'};
        auto zp = saveZip(base, "中文模型包.zip", makeZip({{"model.bbmodel", bb}, {"textures/a.png", small}}));
        std::string err;
        auto files = readZipAllFilesSafe(zp, err);
        CHECK(err.empty() && files.size() == 2 && files.count("model.bbmodel") == 1);
        auto model = loadFiguraModelInput(zp, err);
        CHECK(err.empty() && model.is_object() && model.value("name", std::string()) == "z");
    }
    // 2. Max file count.
    {
        auto zp = saveZip(base, "many.zip", makeZip({{"a.txt", small}, {"b.txt", small}, {"c.txt", small}}));
        ZipLimits lim; lim.maxFiles = 2;
        std::string err;
        CHECK(readZipAllFilesSafe(zp, err, lim).empty() && !err.empty());
    }
    // 3. Single-file uncompressed size limit.
    {
        auto zp = saveZip(base, "single.zip", makeZip({{"big.bin", std::vector<unsigned char>(200, 7)}}, MZ_NO_COMPRESSION));
        ZipLimits lim; lim.maxSingleFileBytes = 100;
        std::string err;
        CHECK(readZipAllFilesSafe(zp, err, lim).empty() && err.find("single") != std::string::npos);
    }
    // 4. Total uncompressed size limit.
    {
        auto zp = saveZip(base, "total.zip", makeZip({{"a.bin", std::vector<unsigned char>(100, 1)}, {"b.bin", std::vector<unsigned char>(100, 2)}}, MZ_NO_COMPRESSION));
        ZipLimits lim; lim.maxTotalUncompBytes = 150;
        std::string err;
        CHECK(readZipAllFilesSafe(zp, err, lim).empty() && err.find("total") != std::string::npos);
    }
    // 5. Compression ratio anomaly (16 KiB zeros compress to a few dozen bytes).
    {
        auto zp = saveZip(base, "ratio.zip", makeZip({{"zeros.bin", std::vector<unsigned char>(16384, 0)}}, MZ_BEST_COMPRESSION));
        ZipLimits lim; lim.ratioMinUncompBytes = 1024; lim.maxCompressionRatio = 50.0;
        std::string err;
        CHECK(readZipAllFilesSafe(zp, err, lim).empty() && err.find("ratio") != std::string::npos);
    }
    // 6. Path length & component length & traversal/absolute entry names.
    {
        ZipLimits lim; lim.maxPathBytes = 32;
        std::string err;
        auto zp1 = saveZip(base, "longpath.zip", makeZip({{std::string(60, 'a') + ".txt", small}}));
        CHECK(readZipAllFilesSafe(zp1, err, lim).empty() && err.find("length") != std::string::npos);
        ZipLimits lim2; lim2.maxComponentBytes = 16;
        auto zp2 = saveZip(base, "longseg.zip", makeZip({{"dir/" + std::string(30, 'b') + ".txt", small}}));
        CHECK(readZipAllFilesSafe(zp2, err, lim2).empty() && err.find("segment") != std::string::npos);
        // Raw name validation directly (miniz writer itself refuses to emit leading-slash names):
        for (const std::string rawBad : {std::string("/abs.txt"), std::string("//unc.txt"), std::string(".."), std::string(std::string("a\0b", 3))}) {
            std::string nm = rawBad, ve;
            CHECK(!detail::validateZipEntryName(nm, ZipLimits{}, ve) && !ve.empty());
        }
        for (const std::string bad : {std::string("../evil.txt"), std::string("\\abs.txt"), std::string("C:/drive.txt"), std::string("a/../b.txt"), std::string("a//b.txt")}) {
            auto zp3 = saveZip(base, "badname.zip", makeZip({{bad, small}}));
            std::string e2;
            auto got = readZipAllFilesSafe(zp3, e2);
            if (!got.empty() || e2.empty()) {
                std::cerr << "ACCEPTED BAD NAME input=" << bad << " keys:";
                for (const auto& kv : got) std::cerr << " [" << kv.first << "]";
                std::cerr << "\n";
            }
            CHECK(got.empty() && !e2.empty());
        }
    }
    // 7. Extraction failure stops immediately and discards earlier partial results.
    {
        // First entry valid, second entry marked encrypted (unsupported by miniz) by patching its header flags.
        auto bytes = makeZip({{"01_good.bin", small}, {"02_bad.bin", small}});
        auto patchNth = [&](const char* sig, size_t flagOff, int nth) {
            int seen = 0;
            for (size_t i = 0; i + 4 < bytes.size(); ++i) {
                if (bytes[i] == static_cast<unsigned char>(sig[0]) && bytes[i+1] == static_cast<unsigned char>(sig[1]) &&
                    bytes[i+2] == static_cast<unsigned char>(sig[2]) && bytes[i+3] == static_cast<unsigned char>(sig[3])) {
                    if (++seen == nth) { bytes[i + flagOff] = static_cast<unsigned char>(bytes[i + flagOff] | 1); return; }
                }
            }
        };
        patchNth("PK\x03\x04", 6, 2);
        patchNth("PK\x01\x02", 8, 2);
        auto zp = saveZip(base, "partial_fail.zip", bytes);
        std::string err;
        auto res = readZipAllFilesSafe(zp, err);
        CHECK(res.empty() && !err.empty()); // must NOT return {01_good.bin: ...}
    }
}


void testTypedSceneAndZipStreaming() {
    {
        const json geo = json::parse(R"JSON({"format_version": "1.12.0", "minecraft:geometry": [{"description": {"identifier": "geometry.s", "texture_width": 64, "texture_height": 32}, "bones": [{"name": "Body", "pivot": [0, 24, 0], "cubes": [{"origin": [-4, 20, -2], "size": [8, 12, 4], "uv": {"north": {"uv": [0, 0], "uv_size": [4, 4]}}}]}]}]})JSON");
        const json anim = json::parse(R"JSON({"format_version":"1.8.0","animations":{"walk":{"animation_length":2.5,"loop":true,"bones":{"a":{},"b":{}}}}})JSON");
        const json ctrl = json::parse(R"JSON({"animation_controllers":{"c1":{"initial_state":"idle","states":{"idle":{},"run":{}}}}})JSON");
        scene_ir::Scene s = scene_ir::fromBedrockBridge(geo, anim, json(), json(), "model", "Model", {1, 2, 3, 4}, ctrl);
        auto ts = scene_ir::extractTypedScene(s);
        CHECK(ts.bones.size() == 1 && ts.bones[0].name == "Body" && ts.bones[0].pivot[1] == 24.0);
        CHECK(ts.meshes.size() == 1 && !ts.meshes[0].polyMesh && ts.meshes[0].primitiveCount == 1);
        CHECK(ts.materials.size() == 1 && ts.materials[0].width == 64 && ts.materials[0].hasEmbeddedTexture);
        CHECK(ts.animations.size() == 1 && ts.animations[0].length == 2.5 && ts.animations[0].loopMode == "loop" && ts.animations[0].boneTrackCount == 2);
        CHECK(ts.controllers.size() == 1 && ts.controllers[0].stateCount == 2);
        // Typed Scene is the source of truth: boundary round-trip is lossless and typed mutations re-serialize.
        CHECK(scene_ir::toBedrockGeometryJson(s) == geo);
        CHECK(scene_ir::toBedrockAnimationTableJson(s, false) == anim["animations"]);
        s.geometry.bones[0].pivot[1] = 30.0;
        CHECK(scene_ir::toBedrockGeometryJson(s)["minecraft:geometry"][0]["bones"][0]["pivot"][1] == 30);
    }
    {
        std::vector<std::pair<std::string, std::vector<unsigned char>>> entries;
        unsigned int seed = 1234567;
        size_t total = 0;
        for (int k = 0; k < 6; ++k) {
            std::vector<unsigned char> v(4096 + k * 137);
            for (auto& b : v) { seed = seed * 1664525u + 1013904223u; b = static_cast<unsigned char>(seed >> 24); }
            total += v.size();
            entries.push_back({"part_" + std::to_string(k) + ".bin", v});
        }
        mz_zip_archive z; std::memset(&z, 0, sizeof(z));
        mz_zip_writer_init_heap(&z, 0, 0);
        for (const auto& kv : entries) mz_zip_writer_add_mem(&z, kv.first.c_str(), kv.second.data(), kv.second.size(), MZ_NO_COMPRESSION);
        void* raw = nullptr; size_t rawsz = 0;
        CHECK(mz_zip_writer_finalize_heap_archive(&z, &raw, &rawsz));
        std::vector<unsigned char> zipBytes(static_cast<unsigned char*>(raw), static_cast<unsigned char*>(raw) + rawsz);
        mz_free(raw); mz_zip_writer_end(&z);
        const auto zp = std::filesystem::current_path() / "test_work" / "zip_stream_test.zip";
        std::filesystem::create_directories(zp.parent_path());
        CHECK(out::writeBytes(zp, zipBytes));
        std::string err;
        ZipLimits lim; lim.maxTotalUncompBytes = total; lim.maxSingleFileBytes = 20000;
        auto got = readZipAllFilesSafe(zp, err, lim);
        CHECK(err.empty() && got.size() == entries.size());
        for (const auto& kv : entries) CHECK(got.count(kv.first) && got[kv.first] == kv.second);
        ZipLimits tight = lim; tight.maxTotalUncompBytes = total - 1;
        CHECK(readZipAllFilesSafe(zp, err, tight).empty() && !err.empty());
        std::filesystem::remove(zp);
    }
}


void testReview4Boundaries() {
    {
        CHECK(isSafeRelativeResourcePath("animations/main.animation.json"));
        CHECK(!isSafeRelativeResourcePath("../evil.json") && !isSafeRelativeResourcePath("a/../b") && !isSafeRelativeResourcePath("/abs/x") && !isSafeRelativeResourcePath(""));
        const auto dir = std::filesystem::current_path() / "test_work" / "review4_paths";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir / "pack");
        std::filesystem::create_directories(dir / "outside");
        CHECK(!isPathWithin(dir / "pack", dir / "outside"));
        // Legacy main.json symlink escaping model root must be rejected, never followed outside root.
        const json goodGeo = json::parse(R"JSON({"format_version":"1.12.0","minecraft:geometry":[{"description":{"identifier":"geometry.g","texture_width":16,"texture_height":16},"bones":[]}]})JSON");
        CHECK(out::writeJson(dir / "outside" / "secret_main.json", goodGeo, 2));
        std::error_code sec;
        std::filesystem::create_symlink(dir / "outside" / "secret_main.json", dir / "pack" / "main.json", sec);
        if (!sec) {
            ProjectOptions po; po.inputDir = dir / "pack"; po.outputDir = dir / "pack_out"; po.embedTextures = false;
            auto r = ProjectCompiler().compile(po);
            bool sawPath = false;
            for (const auto& d : r.diagnostics) if (d.stage == "project.path" && d.severity == Severity::Error) sawPath = true;
            CHECK(!r.ok() && sawPath && !std::filesystem::exists(po.outputDir / "main.lua"));
            std::filesystem::remove(dir / "pack" / "main.json", sec);
        }
        // Explicitly declared function_path missing on disk is fail-closed (not silently skipped).
        CHECK(out::writeText(dir / "pack" / "main.json", goodGeo.dump()));
        CHECK(out::writeJson(dir / "pack" / "ysm.json", json{{"files", {{"player", {{"model", {{"main", "main.json"}}}, {"function_path", "missing_fn_dir"}}}}}}, 2));
        {
            ProjectOptions po; po.inputDir = dir / "pack"; po.outputDir = dir / "pack_out2"; po.embedTextures = false;
            auto r = ProjectCompiler().compile(po);
            bool sawPath = false;
            for (const auto& d : r.diagnostics) if (d.stage == "project.path" && d.severity == Severity::Error) sawPath = true;
            CHECK(!r.ok() && sawPath);
        }
        // to_bedrock with empty sourceDir must refuse CWD fallback for non-embedded external textures.
        json bbTex = {{"name","t"},{"resolution",{{"width",16},{"height",16}}},{"elements",json::array()},{"outliner",json::array()},
                      {"textures",json::array({json{{"name","x"},{"source","local.png"}}})}};
        BedrockExportOptions beo; beo.extractTextures = true; // sourceDir intentionally left empty
        auto br = BedrockExporter().convert(bbTex, beo);
        CHECK(!br.ok() && br.textures.empty());
        // writeYsmProjectFiles must reject traversal keys before writing anything.
        FiguraToYsmResult fwr; fwr.textFiles["../escape_outside_test.txt"] = "bad";
        std::vector<Diagnostic> wdiags;
        CHECK(!writeYsmProjectFiles(fwr, dir / "pack" / "sub_out", wdiags));
        CHECK(!std::filesystem::exists(dir / "pack" / "escape_outside_test.txt") && !std::filesystem::exists(dir / "escape_outside_test.txt"));
    }
    {
        // Timeline + keyframe + Lua capability boundary diagnostics (Warnings, pass-through still preserved).
        json ggroup = json::object({{"name", "Arm"}, {"origin", json::array({0, 20, 0})}, {"rotation", json::array({0, 0, 0})},
            {"uuid", "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"}, {"export", true}, {"children", json::array()}});
        json kGood = json::object(); kGood["channel"] = "position"; kGood["time"] = 0.0; kGood["data_points"] = json::array({json::array({1, 2, 3})});
        json kExpr = json::object(); kExpr["channel"] = "position"; kExpr["time"] = 0.5; kExpr["data_points"] = json::array({json::array({"math.sin(t)", 0, 0})});
        json kTl = json::object(); kTl["channel"] = "timeline"; kTl["time"] = 0.25; kTl["data_points"] = json::array({json::object({{"script", "player:doThing(1)"}})});
        json boneAnim = json::object({{"name", "Arm"}, {"type", "bone"}, {"keyframes", json::array({kGood, kExpr})}});
        json fxAnim = json::object({{"name", "effects"}, {"type", "effect"}, {"keyframes", json::array({kTl})}});
        json animObj = json::object({{"name", "act_x"}, {"length", 2.0}, {"loop", "once"},
                                    {"animators", json::object({{"boneuuid", boneAnim}, {"fxuuid", fxAnim}})}});
        // Animator name matching bone name drives targetBone resolution; also set explicit name match.
        boneAnim["name"] = "Arm";
        json bb = json::object();
        bb["name"] = "diag"; bb["model_format"] = "free"; bb["resolution"] = json{{"width", 64}, {"height", 64}};
        bb["elements"] = json::array(); bb["outliner"] = json::array({ggroup});
        bb["animations"] = json::array({animObj});
        bb["_luaFileList"] = json::array({"main.lua", "modules/custom.lua"});
        FiguraToYsmOptions fo; fo.synthesizeMotion = false; fo.hideBonesRegex = "[invalid";
        auto r = convertFiguraToYsm(bb, fo);
        CHECK(r.ok());
        bool sawLua = false, sawKf = false, sawTl = false, sawRegex = false;
        for (const auto& d : r.diagnostics) {
            if (d.stage == "figura2ysm.lua") sawLua = true;
            if (d.stage == "figura2ysm.keyframe" && d.message.find("dropped 1") != std::string::npos) sawKf = true;
            if (d.stage == "figura2ysm.timeline" && d.message.find("Molang, NOT Lua") != std::string::npos) sawTl = true;
            if (d.stage == "figura2ysm.timeline" && d.message.find("hide-bones regex") != std::string::npos) sawRegex = true;
        }
        CHECK(sawLua && sawKf && sawTl && sawRegex);
        bool hasLossy = false, hasApprox = false;
        for (const auto& d : r.diagnostics) {
            if (d.fidelity == ConversionFidelity::Lossy) hasLossy = true;
            if (d.fidelity == ConversionFidelity::Approximate) hasApprox = true;
        }
        CHECK(hasLossy && hasApprox);
        auto mdoc = json::parse(r.textFiles.at("animations/main.animation.json"));
        CHECK(mdoc.dump().find("player:doThing(1)") != std::string::npos);
    }
    {
        // Structural guards for numeric codegen (numeric curves verified by tools/check_numeric_semantics.py in LuaJ).
        SemanticOptions so; LuaGenOptions lo;
        auto el = compileMolang("math.ease_in_elastic(0, 1, t.x)", so, lo, MolangOutputMode::Expression);
        CHECK(el.ok() && el.lua.find("-(2 ^") != std::string::npos && el.lua.find("1 - math.pow(2, -10") == std::string::npos);
        auto dr = compileMolang("math.die_roll_integer(3, t.a, t.b)", so, lo, MolangOutputMode::Expression);
        CHECK(dr.ok() && dr.lua.find("__lo > __hi") != std::string::npos && dr.lua.find("math.random(__lo, __hi)") != std::string::npos);
    }
}


void testWheelAndLocomotionSlots() {
    // 1. Wheel Lua uses a priority above resident controllers and explicit handle ownership lock;
    // controller glue respects that lock instead of clobbering wheel priority/blend every tick.
    {
        json props = json{{"extra_animation", {{"emote_a", "Wave A"}, {"emote_b", "Wave B"}}}};
        std::vector<Diagnostic> ds;
        std::string wlua = project_internal::generateWheelLua(props, "main", SemanticOptions{}, LuaGenOptions{}, ds);
        CHECK(wlua.find("local WHEEL_PRIORITY = 100000") != std::string::npos);
        CHECK(wlua.find("_G.__ysm_wheel_owned = owned") != std::string::npos);
        CHECK(wlua.find("owned[a] = true") != std::string::npos && wlua.find("owned[curExtraAnim] = nil") != std::string::npos);
        CHECK(wlua.find("a:restart()") != std::string::npos);
        CHECK(wlua.find("ipairs(animations:getAnimations())") != std::string::npos);

        // Official roulette key/value roles: key plays the animation; value "#cfg" adds a config link.
        // Cyclic classify references must terminate without exponential page expansion or blank titles.
        json props2 = json::parse(R"({
            "extra_animation": {"e0": "#cfg1", "e1": "", "#sub": "Sub"},
            "extra_animation_buttons": [{"id": "cfg1", "name": "CfgOne",
                "config_forms": [{"type": "checkbox", "title": "Tog", "value": "v.opt_x"}]}],
            "extra_animation_classify": [{"id": "sub", "extra_animation": {"#sub": "Self"}}]
        })");
        std::vector<Diagnostic> ds2;
        std::string w2 = project_internal::generateWheelLua(props2, "main", SemanticOptions{}, LuaGenOptions{}, ds2);
        CHECK(w2.find("__ysm_wheel_play_extra(\"e0\")") != std::string::npos);
        CHECK(w2.find("__ysm_wheel_play_extra(\"e1\")") != std::string::npos);
        CHECK(w2.find("btn(pages[0], \"e1\", \"minecraft:stick\"") != std::string::npos);
        CHECK(w2.find(", \"minecraft:paper\", function() _G.__ysm_wheel_go(") != std::string::npos);
        CHECK(w2.find(", \"\", \"minecraft:") == std::string::npos);
        size_t pageCount = 0, pos = 0;
        while ((pos = w2.find("action_wheel:newPage()", pos)) != std::string::npos) { ++pageCount; pos += 20; }
        CHECK(pageCount <= 4);

        json cj = json::parse(R"({"animation_controllers":{"player.main":{"initial_state":"idle","states":{"idle":{"animations":"idle_a","blend_transition":0.1}}}}})");
        auto ctrls = AnimationController::fromJson(cj, ds);
        auto cr = ControllerCompiler().compile(ctrls);
        CHECK(cr.ok());
        CHECK(cr.lua.find("local function __wheel_owns(a)") != std::string::npos);
        CHECK(cr.lua.find("if not __wheel_owns(a) then a:setPriority(prio) end") != std::string::npos);
        CHECK(cr.lua.find("if a and not a:isStopped() and not __wheel_owns(a) then") != std::string::npos);
        CHECK(cr.lua.find("if __wheel_owns(f.a) then table.remove(__fading, i)") != std::string::npos);
        // Shared slot-weight closures + direct table dispatch: no write-only state tables or dead fade tick loops.
        CHECK(cr.lua.find("__state_anim_names") == std::string::npos && cr.lua.find("__slot_n") == std::string::npos);
        CHECK(cr.lua.find("__state_script_states") == std::string::npos && cr.lua.find("__tick_fading") == std::string::npos);
        CHECK(cr.lua.find("__apply_slots") != std::string::npos);
        CHECK(cr.lua.find("local mapped = ") < cr.lua.find("local function __get_anim"));
    }
    // 2. Figura -> YSM auto extra wheel slots exclude fly/run/locomotion and converter alias slots,
    // while keeping genuine long non-locomotion actions (and preserving explicit preserveLabels slots).
    {
        const std::string cu = "11111111-2222-3333-4444-555555555555";
        json bb = json::object();
        bb["name"] = "f2y_locomotion_test";
        bb["model_format"] = "free";
        bb["resolution"] = json{{"width", 64}, {"height", 64}};
        bb["elements"] = json::array({json{{"type", "cube"}, {"uuid", cu}, {"name", "cube1"},
                                          {"from", {0, 0, 0}}, {"to", {4, 4, 4}}, {"uv_offset", {0, 0}}}});
        bb["outliner"] = json::array({json{{"name", "body"}, {"uuid", "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"},
                                            {"origin", {0, 0, 0}}, {"children", {cu}}}});
        bb["animations"] = json::array();
        std::vector<std::pair<std::string, double>> specs = {
            {"fly", 6.0}, {"Run", 4.5}, {"main.run2", 5.5}, {"fly_up", 7.0},
            {"sneak", 4.2}, {"idle", 9.0}, {"swim_fast", 5.0}, {"dance_wave", 8.0}
        };
        for (const auto& sp : specs) {
            json kf = json{{"channel", "rotation"}, {"time", 0.0}, {"data_points", json::array({json{{"x", 1.0}, {"y", 2.0}, {"z", 0.0}}})}};
            json anim = json{{"name", sp.first}, {"length", sp.second}, {"loop", "loop"},
                             {"animators", json::object({{"bone1", json{{"name", "body"}, {"type", "bone"}, {"keyframes", {kf}}}}})}};
            bb["animations"].push_back(anim);
        }
        FiguraToYsmOptions fo; fo.synthesizeMotion = false;
        auto r = convertFiguraToYsm(bb, fo);
        CHECK(r.ok());
        CHECK(r.textFiles.count("animations/extra.animation.json") > 0);
        if (r.textFiles.count("animations/extra.animation.json")) {
            auto ex = json::parse(r.textFiles.at("animations/extra.animation.json"));
            auto yj = json::parse(r.textFiles.at("ysm.json"));
            CHECK(yj.contains("properties") && yj["properties"].contains("extra_animation"));
            std::set<std::string> extraSrcs;
            for (auto it = yj["properties"]["extra_animation"].begin(); it != yj["properties"]["extra_animation"].end(); ++it)
                if (it.value().is_string()) extraSrcs.insert(it.value().get<std::string>());
            for (const auto& banned : {"fly", "Run", "main.run2", "fly_up", "sneak", "idle", "swim_fast"}) {
                CHECK(!extraSrcs.count(banned));
            }
            CHECK(extraSrcs.count("dance_wave") == 1);
            CHECK(ex["animations"].size() == 1);
        }
        // Explicit preserveLabels manifest selection still wins even if a label happens to be fly.
        FiguraToYsmOptions fp = fo; fp.preserveLabels = true;
        fp.preserveData = json{{"properties", {{"extra_animation", {{"fly", "CustomFlyAction"}}}}}};
        auto rp = convertFiguraToYsm(bb, fp);
        CHECK(rp.ok());
        if (rp.ok()) {
            auto yp = json::parse(rp.textFiles.at("ysm.json"));
            CHECK(yp["properties"]["extra_animation"].value("fly", std::string()) == "CustomFlyAction");
        }
    }
}
