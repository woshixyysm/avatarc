// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/cpm_to_models.hpp"
#include "ysm2figura/scene_ir.hpp"
#include "ysm2figura/geometry.hpp"
#include "ysm2figura/zip_safe.hpp"
#include "png_io.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>

extern "C" {
#include "miniz.h"
}

namespace ysm2f {
namespace {

double cleanNum(double v) {
    if (!std::isfinite(v)) return 0.0;
    double r = std::round(v * 10000.0) / 10000.0;
    return std::abs(r - std::round(r)) < 1e-7 ? std::round(r) : r;
}

std::string cleanBoneIdent(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') out.push_back(static_cast<char>(c));
    }
    return out;
}

std::string timeText(double t) {
    std::string s = std::to_string(cleanNum(t));
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return s.empty() ? "0" : s;
}

std::array<double, 3> vecFromMap(const json& j, double defVal = 0.0) {
    if (!j.is_object()) return {defVal, defVal, defVal};
    auto rd = [&](const char* k) { return (j.contains(k) && j[k].is_number()) ? j[k].get<double>() : defVal; };
    return {rd("x"), rd("y"), rd("z")};
}

std::vector<unsigned char> readFileBytes(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::vector<unsigned char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::map<std::string, std::vector<unsigned char>> loadProjectEntries(const std::filesystem::path& input, std::string& err) {
    std::map<std::string, std::vector<unsigned char>> files;
    std::error_code ec;
    if (std::filesystem::is_directory(input, ec)) {
        for (const auto& e : std::filesystem::recursive_directory_iterator(input, ec)) {
            if (!e.is_regular_file()) continue;
            std::string rel = e.path().lexically_relative(input).generic_string();
            files[rel] = readFileBytes(e.path());
        }
        return files;
    }
    auto bytes = readFileBytes(input);
    if (bytes.empty()) { err = "cannot read input file: " + pathToUtf8(input); return files; }
    if (input.extension() == ".json") {
        files["config.json"] = std::move(bytes);
        auto dir = input.parent_path();
        if (std::filesystem::exists(dir / "skin.png")) files["skin.png"] = readFileBytes(dir / "skin.png");
        if (std::filesystem::exists(dir / "animations")) {
            for (const auto& e : std::filesystem::directory_iterator(dir / "animations")) {
                if (e.is_regular_file()) files["animations/" + e.path().filename().generic_string()] = readFileBytes(e.path());
            }
        }
        return files;
    }
    return readZipAllFilesSafe(input, err);
}

// CPM coordinate convention: +x right/left as MC Java, +y down relative to hip root (ground = 24).
// Map to Bedrock model space (ground y = 0, +y up) via proper rotation diag(-1,-1,1) plus 24 shift:
std::array<double, 3> mapPivotToBed(const std::array<double, 3>& cp) {
    return {cleanNum(-cp[0]), cleanNum(24.0 - cp[1]), cleanNum(cp[2])};
}

std::array<double, 3> mapRotToBed(const std::array<double, 3>& cr) {
    return {cleanNum(-cr[0]), cleanNum(-cr[1]), cleanNum(cr[2])};
}

bool vanillaRootInfo(const std::string& id, std::array<double, 3>& baseCpm, std::string& bedName) {
    if (id == "head") { baseCpm = {0, 0, 0}; bedName = "Head"; return true; }
    if (id == "body") { baseCpm = {0, 0, 0}; bedName = "Body"; return true; }
    if (id == "left_arm") { baseCpm = {5, 2, 0}; bedName = "LeftArm"; return true; }
    if (id == "right_arm") { baseCpm = {-5, 2, 0}; bedName = "RightArm"; return true; }
    if (id == "left_leg") { baseCpm = {1.9, 12, 0}; bedName = "LeftLeg"; return true; }
    if (id == "right_leg") { baseCpm = {-1.9, 12, 0}; bedName = "RightLeg"; return true; }
    return false;
}

std::string armorAnchorVanillaId(const std::string& id) {
    if (id == "armor_helmet") return "head";
    if (id == "armor_body" || id == "armor_leggings_body") return "body";
    if (id == "armor_left_arm") return "left_arm";
    if (id == "armor_right_arm") return "right_arm";
    if (id == "armor_left_leg" || id == "armor_left_foot") return "left_leg";
    if (id == "armor_right_leg" || id == "armor_right_foot") return "right_leg";
    return "body";
}

json makeFaceUv(double u0, double v0, double vx, double vy, double vz, const json& faceUv) {
    double dx = std::ceil(vx), dy = std::ceil(vy), dz = std::ceil(vz);
    json uvObj = json::object();
    auto addFace = [&](const std::string& fn, double u, double v, double w, double h) {
        json f = json::object();
        json p = json::array(); p.push_back(cleanNum(u)); p.push_back(cleanNum(v));
        json s = json::array(); s.push_back(cleanNum(w)); s.push_back(cleanNum(h));
        f["uv"] = p; f["uv_size"] = s;
        uvObj[fn] = f;
    };
    addFace("west", u0, v0 + dz, dz, dy);
    addFace("north", u0 + dz, v0 + dz, dx, dy);
    addFace("east", u0 + dz + dx, v0 + dz, dz, dy);
    addFace("south", u0 + 2 * dz + dx, v0 + dz, dx, dy);
    addFace("up", u0 + dz + dx, v0, dx, dz);
    addFace("down", u0 + dz, v0, dx, dz);
    if (faceUv.is_object()) {
        for (auto it = faceUv.begin(); it != faceUv.end(); ++it) {
            const json& fv = it.value();
            if (!fv.is_object() || !uvObj.contains(it.key())) continue;
            if (fv.value("autoUV", false)) continue;
            double sx = fv.value("sx", 0.0), sy = fv.value("sy", 0.0), ex = fv.value("ex", sx), ey = fv.value("ey", sy);
            json& dst = uvObj[it.key()];
            dst["uv"] = json::array({cleanNum(std::min(sx, ex)), cleanNum(std::min(sy, ey))});
            dst["uv_size"] = json::array({cleanNum(std::abs(ex - sx)), cleanNum(std::abs(ey - sy))});
        }
    }
    (void)vx; (void)vy; (void)vz;
    return uvObj;
}

struct CpmBoneCtx {
    json bones = json::array();
    std::map<long long, std::string> storeToBone;
    std::map<std::string, std::array<double, 3>> bindPos;
    std::map<std::string, std::array<double, 3>> bindRot;
    std::set<std::string> used;
};

std::string uniqueBoneName(CpmBoneCtx& ctx, const std::string& want) {
    std::string base = cleanBoneIdent(want);
    if (base.empty()) base = "part";
    std::string n = base;
    int i = 2;
    while (ctx.used.count(n)) n = base + "_" + std::to_string(i++);
    ctx.used.insert(n);
    return n;
}

json makeCpmCube(const json& node, const std::array<double, 3>& pivBed) {
    auto sz = vecFromMap(node.value("size", json()), 1.0);
    auto off = vecFromMap(node.value("offset", json()), 0.0);
    auto msc = vecFromMap(node.value("scale", json()), 1.0);
    json mscDef = node.value("scale", json());
    if (!mscDef.is_object()) msc = {1, 1, 1};
    double ts = std::abs(node.value("textureSize", 1.0));
    if (ts < 1e-6) ts = 1.0;
    double ex = sz[0] * msc[0], ey = sz[1] * msc[1], ez = sz[2] * msc[2];
    // Local cube origin relative to node pivot mapped to Bedrock (+y down -> +y up, x mirror):
    // min corner offset in bedrock = (-(off.x + ex), -(off.y + ey), off.z)
    double u0 = node.value("u", 0.0) * ts;
    double v0 = node.value("v", 0.0) * ts;
    json c = json::object();
    c["origin"] = json::array({cleanNum(pivBed[0] - (off[0] + ex)), cleanNum(pivBed[1] - (off[1] + ey)), cleanNum(pivBed[2] + off[2])});
    c["size"] = json::array({cleanNum(ex), cleanNum(ey), cleanNum(ez)});
    json faceUv = node.contains("faceUV") ? node["faceUV"] : json();
    c["uv"] = makeFaceUv(u0, v0, node.value("size", json::object()).value("x", 1.0) * ts,
                         node.value("size", json::object()).value("y", 1.0) * ts,
                         node.value("size", json::object()).value("z", 1.0) * ts, faceUv);
    return c;
}

void buildBonesRec(const json& node, const std::string& parentBed, const std::array<double, 3>& parentPivCpm,
                   bool topLevel, CpmBoneCtx& ctx) {
    if (!node.is_object()) return;
    std::string id = node.value("id", std::string());
    auto pos = vecFromMap(node.value("pos", json()), 0.0);
    auto rot = vecFromMap(node.value("rotation", json()), 0.0);
    bool hidden = node.value("hidden", false);
    bool hasItemRenderer = node.contains("itemRenderer");
    auto sz = vecFromMap(node.value("size", json()), 1.0);
    bool hasSize = (std::abs(sz[0]) + std::abs(sz[1]) + std::abs(sz[2])) > 1e-5;
    bool hasKids = node.contains("children") && node["children"].is_array() && !node["children"].empty();
    if (!topLevel && !hasKids && (hidden || hasItemRenderer || !hasSize)) return;

    std::array<double, 3> pivCpm{};
    std::string bname, bedParent = parentBed;
    if (topLevel) {
        std::array<double, 3> baseCpm{};
        std::string canon;
        if (vanillaRootInfo(id, baseCpm, canon)) {
            pivCpm = {baseCpm[0] + pos[0], baseCpm[1] + pos[1], baseCpm[2] + pos[2]};
            bname = uniqueBoneName(ctx, canon);
            if (id == "head" || id == "left_arm" || id == "right_arm") bedParent = "Body";
            else if (id != "body") bedParent = "";
        } else {
            std::string ancId = armorAnchorVanillaId(id);
            std::string ancName;
            vanillaRootInfo(ancId, baseCpm, ancName);
            pivCpm = {baseCpm[0] + pos[0], baseCpm[1] + pos[1], baseCpm[2] + pos[2]};
            std::string nm = cleanBoneIdent(node.value("name", std::string()));
            bname = uniqueBoneName(ctx, nm.empty() ? id : nm);
            bedParent = ancName; // attach custom root to its vanilla anchor bone
        }
    } else {
        pivCpm = {parentPivCpm[0] + pos[0], parentPivCpm[1] + pos[1], parentPivCpm[2] + pos[2]};
        std::string nm = cleanBoneIdent(node.value("name", std::string()));
        bname = uniqueBoneName(ctx, nm.empty() ? (parentBed + "_part") : nm);
    }

    auto pivBed = mapPivotToBed(pivCpm);
    auto brot = mapRotToBed(rot);
    json b = json::object();
    b["name"] = bname;
    if (!bedParent.empty()) b["parent"] = bedParent;
    b["pivot"] = json::array({pivBed[0], pivBed[1], pivBed[2]});
    if (std::abs(brot[0]) + std::abs(brot[1]) + std::abs(brot[2]) > 1e-5) b["rotation"] = json::array({brot[0], brot[1], brot[2]});
    bool canCube = !hidden && !hasItemRenderer && hasSize && node.value("texture", true);
    if (canCube) {
        json cubes = json::array();
        cubes.push_back(makeCpmCube(node, pivBed));
        b["cubes"] = cubes;
    }
    if (node.value("mirror", false)) b["mirror"] = true;
    ctx.bones.push_back(b);
    ctx.bindPos[bname] = pos;
    ctx.bindRot[bname] = rot;
    if (node.contains("storeID") && node["storeID"].is_number()) {
        ctx.storeToBone[node["storeID"].get<long long>()] = bname;
    }

    if (hasKids) {
        for (const auto& ch : node["children"]) buildBonesRec(ch, bname, pivCpm, false, ctx);
    }
}

std::string cleanAnimFileLabel(const std::string& fileName) {
    std::string s = fileName;
    size_t sl = s.find_last_of('/');
    if (sl != std::string::npos) s = s.substr(sl + 1);
    if (s.size() > 5 && s.compare(s.size() - 5, 5, ".json") == 0) s = s.substr(0, s.size() - 5);
    size_t du = s.find("__");
    if (du != std::string::npos) s = s.substr(0, du);
    else {
        size_t us = s.find_last_of('_');
        if (us != std::string::npos && s.size() - us > 20) s = s.substr(0, us);
    }
    return s;
}

std::string poseToSlot(const std::string& poseLower) {
    struct M { const char* k; const char* v; };
    static const M map[] = {
        {"sneak_walk", "sneak_walk"}, {"standing", "idle"}, {"walking", "walk"}, {"running", "run"},
        {"sneaking", "sneaking"}, {"swimming", "swim"}, {"jumping", "jump"}, {"falling", "falling"},
        {"sleeping", "sleep"}, {"creative_flying", "fly"}, {"flying", "fly"}, {"riding", "sit"},
        {"dying", "death"}, {"punch_left", "swing_hand"}, {"punch_right", "swing_hand"},
        {"wearing_elytra", "elytra_fly"}
    };
    std::string lower = poseLower;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto& m : map) {
        size_t kl = std::strlen(m.k);
        if (lower.compare(0, kl, m.k) == 0) return m.v;
    }
    std::string id = cleanBoneIdent(poseLower);
    return id.empty() ? std::string("anim") : id;
}

bool convertOneCpmAnim(const std::string& fileName, const json& data, const CpmBoneCtx& ctx,
                       std::string& slotOut, json& entryOut, std::string& labelOut, bool& isExtraOut) {
    if (!data.is_object() || !data.contains("frames") || !data["frames"].is_array()) return false;
    const json& frames = data["frames"];
    size_t n = frames.size();
    if (n == 0) return false;
    std::string fn = cleanAnimFileLabel(fileName);
    std::string kind = (fn.size() >= 2 && fn[1] == '_') ? fn.substr(0, 1) : "c";
    std::string rest = (fn.size() >= 2 && fn[1] == '_') ? fn.substr(2) : fn;
    std::string nm = data.value("name", std::string());
    labelOut = !nm.empty() ? nm : rest;
    isExtraOut = (kind == "g" || kind == "c");
    if (kind == "v") slotOut = poseToSlot(rest);
    else slotOut = kind + "_" + cleanBoneIdent(rest);

    double durMs = (data.contains("duration") && data["duration"].is_number()) ? data["duration"].get<double>() : 1000.0;
    if (durMs < 20.0) durMs = 1000.0;
    double lenSec = cleanNum(durMs / 1000.0);
    if (lenSec < 0.02) lenSec = 1.0;
    bool loop = data.value("loop", false);
    std::string interp = data.value("interpolator", std::string());
    if (interp.find("loop") != std::string::npos) loop = true;
    if (kind == "v" && (slotOut == "idle" || slotOut == "walk" || slotOut == "run" || slotOut == "swim" || slotOut == "sneak" || slotOut == "sneaking")) loop = true;
    bool additive = data.value("additive", false);

    auto cpmArr = [](const std::array<double, 3>& v) {
        return json::array({cleanNum(v[0]), cleanNum(v[1]), cleanNum(v[2])});
    };

    // Pre-scan which bones need a scale track (visibility toggles or scale keys)
    std::map<std::string, bool> scaleNeeded;
    for (const auto& fr : frames) {
        if (!fr.is_object() || !fr.contains("components") || !fr["components"].is_array()) continue;
        for (const auto& cp : fr["components"]) {
            if (!cp.is_object() || !cp.contains("storeID") || !cp["storeID"].is_number()) continue;
            long long sid = cp["storeID"].get<long long>();
            auto itB = ctx.storeToBone.find(sid);
            if (itB == ctx.storeToBone.end()) continue;
            auto fsc = vecFromMap(cp.value("scale", json()), 1.0);
            bool show = cp.value("show", true);
            if (!show || std::abs(fsc[0] - 1.0) + std::abs(fsc[1] - 1.0) + std::abs(fsc[2] - 1.0) > 1e-4) scaleNeeded[itB->second] = true;
        }
    }

    json bonesJ = json::object();
    size_t totalSteps = loop ? n + 1 : n;
    for (size_t i = 0; i < totalSteps; ++i) {
        size_t fi = (i < n) ? i : 0;
        double t = (static_cast<double>(i) / static_cast<double>(n)) * lenSec;
        std::string tk = timeText(t);
        const json& fr = frames[fi];
        if (!fr.is_object() || !fr.contains("components") || !fr["components"].is_array()) continue;
        for (const auto& cp : fr["components"]) {
            if (!cp.is_object() || !cp.contains("storeID") || !cp["storeID"].is_number()) continue;
            long long sid = cp["storeID"].get<long long>();
            auto itB = ctx.storeToBone.find(sid);
            if (itB == ctx.storeToBone.end()) continue;
            const std::string& bn = itB->second;
            auto frP = vecFromMap(cp.value("pos", json()), 0.0);
            auto frR = vecFromMap(cp.value("rotation", json()), 0.0);
            auto bP = ctx.bindPos.count(bn) ? ctx.bindPos.at(bn) : std::array<double, 3>{0, 0, 0};
            auto bR = ctx.bindRot.count(bn) ? ctx.bindRot.at(bn) : std::array<double, 3>{0, 0, 0};
            auto refP = additive ? std::array<double, 3>{0, 0, 0} : bP;
            auto refR = additive ? std::array<double, 3>{0, 0, 0} : bR;
            std::array<double, 3> rBed = mapRotToBed({frR[0] - refR[0], frR[1] - refR[1], frR[2] - refR[2]});
            std::array<double, 3> pBed = {cleanNum(-(frP[0] - refP[0])), cleanNum(-(frP[1] - refP[1])), cleanNum(frP[2] - refP[2])};
            bonesJ[bn]["rotation"][tk] = cpmArr(rBed);
            bonesJ[bn]["position"][tk] = cpmArr(pBed);
            if (scaleNeeded.count(bn)) {
                bool show = cp.value("show", true);
                auto fsc = vecFromMap(cp.value("scale", json()), 1.0);
                    bonesJ[bn]["scale"][tk] = show ? cpmArr(fsc) : json::array({0, 0, 0});
            }
        }
    }
    json nonEmpty = json::object();
    for (auto it = bonesJ.begin(); it != bonesJ.end(); ++it) {
        if (!it.value().empty()) nonEmpty[it.key()] = it.value();
    }
    if (nonEmpty.empty()) return false;
    entryOut = json::object();
    entryOut["loop"] = loop;
    entryOut["animation_length"] = lenSec;
    entryOut["bones"] = nonEmpty;
    return true;
}

} // namespace

CpmConvertResult convertCpmInput(const std::filesystem::path& input, const CpmConvertOptions& options) {
    CpmConvertResult res;
    res.modelName = cleanBoneIdent(options.modelName);
    if (res.modelName.empty()) res.modelName = "cpm_model";
    auto warn = [&](const std::string& m) { res.diagnostics.push_back({Severity::Warning, "cpm", m, {}, {}}); };
    auto errDiag = [&](const std::string& m) { res.diagnostics.push_back({Severity::Error, "cpm", m, {}, {}}); };

    std::string err;
    auto files = loadProjectEntries(input, err);
    if (files.find("config.json") == files.end()) { errDiag(err.empty() ? "input is missing config.json (expected .cpmproject ZIP or folder)" : err); return res; }
    json cfg;
    try { cfg = json::parse(files["config.json"]); }
    catch (const std::exception& e) { errDiag(std::string("config.json parse failed: ") + e.what()); return res; }

    res.texturePng = files["skin.png"];
    int texW = cfg.value("skinSize", json::object()).value("x", 128);
    int texH = cfg.value("skinSize", json::object()).value("y", 128);
    if (!res.texturePng.empty()) {
        std::vector<unsigned char> px;
        std::string werr;
        int pw = 0, ph = 0;
        if (pngio::decode(res.texturePng, pw, ph, px, werr)) { texW = pw; texH = ph; }
    } else {
        warn("skin.png not found in .cpmproject; using blank 64x64 texture");
        std::vector<unsigned char> rgba(64 * 64 * 4, 255);
        std::vector<unsigned char> enc;
                std::string eerr;
        pngio::encode(64, 64, rgba, enc, eerr);
        res.texturePng = enc;
    }
    res.displayName = options.displayName;
    if (res.displayName.empty() && files.count("description.json")) {
        try {
            json desc = json::parse(files["description.json"]);
            res.displayName = desc.value("name", std::string());
        } catch (...) {}
    }
    if (res.displayName.empty()) res.displayName = options.modelName;

    CpmBoneCtx ctx;
    std::string rootBedName = "CpmRoot";
    // Ensure root vanilla bones exist; build in two passes so Body exists before head/arms reference it.
    json rootBones = json::array();
    std::vector<json> orderedTop;
    if (cfg.contains("elements") && cfg["elements"].is_array()) {
        for (const auto& e : cfg["elements"]) if (e.value("id", std::string()) == "body") orderedTop.push_back(e);
        for (const auto& e : cfg["elements"]) if (e.value("id", std::string()) != "body") orderedTop.push_back(e);
    }
    for (const auto& top : orderedTop) buildBonesRec(top, "", {0, 0, 0}, true, ctx);
    rootBedName = "";

    json descJ = json::object();
    std::string safeId = "geometry." + res.modelName;
    descJ["identifier"] = safeId;
    descJ["texture_width"] = texW;
    descJ["texture_height"] = texH;
    descJ["visible_bounds_width"] = 2.5;
    descJ["visible_bounds_height"] = 3.5;
    json vbOff = json::array(); vbOff.push_back(0.0); vbOff.push_back(1.5); vbOff.push_back(0.0);
    descJ["visible_bounds_offset"] = vbOff;
    json geoBody = json::object();
    geoBody["description"] = descJ;
    geoBody["bones"] = ctx.bones;
    json geos = json::array(); geos.push_back(geoBody);
    json rootGeo = json::object();
    rootGeo["format_version"] = "1.12.0";
    rootGeo["minecraft:geometry"] = geos;
    res.geometry = rootGeo;

    res.mainAnims = json::object();
    json extraList = json::array();
    json extraLabelList = json::array();
    std::set<std::string> usedSlots;
    for (const auto& kv : files) {
        if (kv.first.rfind("animations/", 0) != 0 || kv.first.size() < 6 || kv.first.substr(kv.first.size() - 5) != ".json") continue;
        try {
            json ad = json::parse(kv.first.empty() ? "{}" : std::string(kv.second.begin(), kv.second.end()));
            std::string slot, label;
            json entry;
            bool isExtra = false;
            if (!convertOneCpmAnim(kv.first, ad, ctx, slot, entry, label, isExtra)) continue;
            if (isExtra) { extraList.push_back(entry); extraLabelList.push_back(label); }
            else {
                std::string base = cleanBoneIdent(slot);
                if (base.empty()) base = "anim";
                std::string key = base;
                int idx = 2;
                while (usedSlots.count(key) || res.mainAnims.contains(key)) key = base + "_" + std::to_string(idx++);
                usedSlots.insert(key);
                res.mainAnims[key] = entry;
            }
        } catch (const std::exception& e) { warn("skipped animation " + kv.first + ": " + e.what()); }
    }

    // Alias main slot names for YSM default main controller when only alternate names exist.
    auto aliasSlot = [&](const std::string& from, const std::string& to) {
        if (res.mainAnims.contains(from) && !res.mainAnims.contains(to)) res.mainAnims[to] = res.mainAnims[from];
    };
    aliasSlot("sneak_walk", "sneak");
    aliasSlot("sneaking", "sneak");

    if (!extraList.empty()) {
        json ea = json::object();
        json labels = json::object();
        for (size_t i = 0; i < extraList.size(); ++i) {
            std::string key = "extra" + std::to_string(i);
            ea[key] = extraList[i];
            labels[key] = extraLabelList[(size_t)i].get<std::string>();
        }
        res.extraAnims = ea;
        res.extraLabels = labels;
    }
    return res;
}

bool writeCpmYsmProject(const CpmConvertResult& r, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags) {
    const json extraArg = (r.extraAnims.is_object() && !r.extraAnims.empty()) ? r.extraAnims : json();
    auto scene = scene_ir::fromBedrockBridge(r.geometry, r.mainAnims, extraArg, r.extraLabels,
                                             r.modelName, r.displayName, r.texturePng);
    return scene_ir::writeToYsmProject(scene, outDir, diags);
}

bool writeCpmFiguraAvatar(const CpmConvertResult& r, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags) {
    const json extraArg = (r.extraAnims.is_object() && !r.extraAnims.empty()) ? r.extraAnims : json();
    auto scene = scene_ir::fromBedrockBridge(r.geometry, r.mainAnims, extraArg, r.extraLabels,
                                             r.modelName, r.displayName, r.texturePng);
    return scene_ir::writeToFiguraAvatar(scene, outDir, diags);
}

} // namespace ysm2f
