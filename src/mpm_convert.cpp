// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/mpm_convert.hpp"
#include "ysm2figura/zip_safe.hpp"
#include "png_io.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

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

std::string cleanIdent(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') out.push_back(static_cast<char>(c));
    }
    return out.empty() ? std::string("part") : out;
}

std::string lowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string timeStr(double t) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.4f", t);
    std::string s(buf);
    while (s.size() > 1 && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s.empty() ? std::string("0") : s;
}

std::vector<unsigned char> readBytes(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::vector<unsigned char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::map<std::string, std::vector<unsigned char>> readEntries(const std::filesystem::path& input, std::string& err) {
    std::map<std::string, std::vector<unsigned char>> out;
    std::error_code ec;
    if (std::filesystem::is_directory(input, ec)) {
        for (const auto& e : std::filesystem::recursive_directory_iterator(input, ec)) {
            if (e.is_regular_file()) out[e.path().lexically_relative(input).generic_string()] = readBytes(e.path());
        }
        return out;
    }
    if (input.extension() == ".json") {
        std::string nm = input.filename().generic_string();
        out["parts/" + nm] = readBytes(input);
        return out;
    }
    return readZipAllFilesSafe(input, err);
}

int nextPow2(int v) {
    int s = 64;
    while (s < v && s < (1 << 20)) s <<= 1;
    return s;
}

struct Atlas {
    int w = 512, h = 512;
    std::vector<unsigned char> px;
    int curX = 132, curY = 0, rowH = 0;
    Atlas() : px(static_cast<size_t>(w) * h * 4, 0) {
        // Paint a clean solid neutral mannequin swatch in (0,0,128,64)
        for (int y = 0; y < 64; ++y) for (int x = 0; x < 128; ++x) {
            size_t o = (static_cast<size_t>(y) * w + x) * 4;
            px[o] = 192; px[o + 1] = 188; px[o + 2] = 184; px[o + 3] = 255;
        }
    }
    void ensure(int needW, int needH) {
        int nw = std::max(w, nextPow2(needW)), nh = std::max(h, nextPow2(needH));
        if (nw == w && nh == h) return;
        std::vector<unsigned char> np(static_cast<size_t>(nw) * nh * 4, 0);
        for (int y = 0; y < h; ++y) {
            std::memcpy(&np[static_cast<size_t>(y) * nw * 4], &px[static_cast<size_t>(y) * w * 4], static_cast<size_t>(w) * 4);
        }
        w = nw; h = nh; px.swap(np);
    }
    std::pair<int, int> place(int tw, int th, const std::vector<unsigned char>& src) {
        if (curX + tw + 2 > w) { curX = 4; curY += rowH + 4; rowH = 0; }
        ensure(curX + tw + 4, curY + th + 4);
        int ox = curX, oy = curY;
        for (int y = 0; y < th; ++y) {
            for (int x = 0; x < tw; ++x) {
                size_t si = (static_cast<size_t>(y) * tw + x) * 4;
                size_t di = (static_cast<size_t>(oy + y) * w + (ox + x)) * 4;
                std::memcpy(&px[di], &src[si], 4);
            }
        }
        curX += tw + 4;
        rowH = std::max(rowH, th);
        return {ox, oy};
    }
};

struct PartInfo {
    std::string pathKey;     // original zip path
    std::string assetId;     // e.g. moreplayermodels:parts/corvus_animal/bigfeline.json
    std::string stem;        // file stem e.g. bigfeline
    std::string name;
    std::string menu;
    std::string textureRef;
    std::string bodyPart;
    std::string parentRef;
    std::string animInherit;
    std::vector<std::string> hiddenParts;
    json renderData;
    json inlineAnimData;
    bool hasInlineAnim = false;
};

std::string resolveTexEntry(const std::string& prefix, const std::string& texRef) {
    std::string s = texRef;
    size_t colon = s.find(':');
    if (colon != std::string::npos) s = s.substr(colon + 1);
    if (s.rfind("textures/", 0) == 0) return prefix + s;
    return prefix + "textures/" + s;
}

std::string mountParentForBodyPart(const std::string& rawBp) {
    std::string bp = lowerStr(rawBp);
    if (bp == "head") return "Head";
    if (bp == "left_arm") return "LeftArm";
    if (bp == "right_arm") return "RightArm";
    if (bp == "left_leg") return "LeftLeg";
    if (bp == "right_leg") return "RightLeg";
    return "Body";
}

void addHiddenBoneNames(const std::vector<std::string>& hidden, std::set<std::string>& out) {
    for (const auto& h0 : hidden) {
        std::string h = lowerStr(h0);
        if (h == "head") out.insert("Head");
        else if (h == "body") out.insert("Body");
        else if (h == "arms" || h == "arm") { out.insert("LeftArm"); out.insert("RightArm"); }
        else if (h == "legs" || h == "leg") { out.insert("LeftLeg"); out.insert("RightLeg"); }
        else if (h == "left_arm") out.insert("LeftArm");
        else if (h == "right_arm") out.insert("RightArm");
        else if (h == "left_leg") out.insert("LeftLeg");
        else if (h == "right_leg") out.insert("RightLeg");
    }
}

void shiftCubeUv(json& c, int ox, int oy, bool hasSlot) {
    if (!hasSlot) { c["uv"] = json::array({4, 20}); return; }
    if (!c.contains("uv")) return;
    if (c["uv"].is_array() && c["uv"].size() >= 2 && c["uv"][0].is_number() && c["uv"][1].is_number()) {
        c["uv"][0] = cleanNum(c["uv"][0].get<double>() + ox);
        c["uv"][1] = cleanNum(c["uv"][1].get<double>() + oy);
    } else if (c["uv"].is_object()) {
        for (auto it = c["uv"].begin(); it != c["uv"].end(); ++it) {
            if (!it.value().is_object() || !it.value().contains("uv")) continue;
            auto& uj = it.value()["uv"];
            if (uj.is_array() && uj.size() >= 2 && uj[0].is_number() && uj[1].is_number()) {
                uj[0] = cleanNum(uj[0].get<double>() + ox);
                uj[1] = cleanNum(uj[1].get<double>() + oy);
            }
        }
    }
}

void appendBaseBody(json& bones, const std::set<std::string>& hiddenBones) {
    auto addB = [&](const std::string& name, const std::string& parent, std::array<double, 3> piv, bool cube, std::array<double, 3> org, std::array<double, 3> sz) {
        json b = json::object();
        b["name"] = name;
        if (!parent.empty()) b["parent"] = parent;
        b["pivot"] = json::array({piv[0], piv[1], piv[2]});
        if (cube && !hiddenBones.count(name)) {
            json c = json::object();
            c["origin"] = json::array({org[0], org[1], org[2]});
            c["size"] = json::array({sz[0], sz[1], sz[2]});
            c["uv"] = json::array({4, 20});
            b["cubes"] = json::array({c});
        }
        bones.push_back(b);
    };
    addB("Body", "", {0, 24, 0}, true, {-4, 12, -2}, {8, 12, 4});
    addB("Head", "Body", {0, 24, 0}, true, {-4, 24, -4}, {8, 8, 8});
    addB("LeftArm", "Body", {5, 22, 0}, true, {3, 10, -2}, {4, 12, 4});
    addB("RightArm", "Body", {-5, 22, 0}, true, {-7, 10, -2}, {4, 12, 4});
    addB("LeftLeg", "Body", {1.9, 12, 0}, true, {-0.1, 0, -2}, {4, 12, 4});
    addB("RightLeg", "Body", {-1.9, 12, 0}, true, {-3.9, 0, -2}, {4, 12, 4});
}

void mergePartGeometry(const PartInfo& part, int partIdx, const std::string& prefix,
                       const std::map<std::string, std::vector<unsigned char>>& entries,
                       Atlas& atlas, std::map<std::string, std::pair<int, int>>& texCache,
                       json& bonesOut, std::map<std::string, std::string>& origToNew) {
    std::pair<int, int> offset{0, 0};
    bool hasSlot = false;
    if (!part.textureRef.empty()) {
        std::string tkey = resolveTexEntry(prefix, part.textureRef);
        if (texCache.count(tkey)) { offset = texCache[tkey]; hasSlot = true; }
        else {
            auto itE = entries.find(tkey);
            if (itE != entries.end()) {
                int tw = 0, th = 0; std::vector<unsigned char> px; std::string werr;
                if (pngio::decode(itE->second, tw, th, px, werr)) {
                    offset = atlas.place(tw, th, px);
                    texCache[tkey] = offset;
                    hasSlot = true;
                }
            }
        }
    }
    std::string mount = mountParentForBodyPart(part.bodyPart);
    if (!part.renderData.contains("minecraft:geometry") || !part.renderData["minecraft:geometry"].is_array() || part.renderData["minecraft:geometry"].empty()) return;
    const auto& bonesArr = part.renderData["minecraft:geometry"][0].value("bones", json::array());
    if (!bonesArr.is_array()) return;
    std::set<std::string> ownNames;
    for (const auto& b : bonesArr) if (b.is_object() && b.contains("name")) ownNames.insert(b["name"].get<std::string>());
    for (const auto& b : bonesArr) {
        if (!b.is_object() || !b.contains("name")) continue;
        origToNew[b["name"].get<std::string>()] = cleanIdent(b["name"].get<std::string>()) + "_s" + std::to_string(partIdx);
    }
    for (const auto& b : bonesArr) {
        if (!b.is_object() || !b.contains("name")) continue;
        std::string origName = b["name"].get<std::string>();
        json outB = json::object();
        outB["name"] = origToNew[origName];
        std::string par = b.value("parent", std::string());
        if (par.empty() || !ownNames.count(par)) { if (!mount.empty()) outB["parent"] = mount; }
        else if (origToNew.count(par)) outB["parent"] = origToNew[par];
        outB["pivot"] = b.value("pivot", json::array({0, 0, 0}));
        if (b.contains("rotation") && b["rotation"].is_array()) outB["rotation"] = b["rotation"];
        if (b.contains("mirror") && b["mirror"].is_boolean() && b["mirror"].get<bool>()) outB["mirror"] = true;
        if (b.contains("cubes") && b["cubes"].is_array() && !b["cubes"].empty()) {
            json cs = json::array();
            for (auto c : b["cubes"]) { shiftCubeUv(c, offset.first, offset.second, hasSlot); cs.push_back(c); }
            outB["cubes"] = cs;
        }
        bonesOut.push_back(outB);
    }
}

struct AnimAcc {
    double lengthSec = 0.0;
    std::map<std::string, json> bones; // bone -> (channel -> (timeKey -> vec3))
};

json accToEntry(const AnimAcc& a) {
    json bonesObj = json::object();
    for (const auto& kv : a.bones) {
        if (kv.second.is_object() && !kv.second.empty()) bonesObj[kv.first] = kv.second;
    }
    json e = json::object();
    e["loop"] = true;
    e["animation_length"] = cleanNum(std::max(0.25, a.lengthSec));
    e["bones"] = bonesObj;
    return e;
}

std::string cleanAnimSlotKey(const std::string& key, bool& isExtra) {
    std::string k = lowerStr(key);
    isExtra = false;
    if (k == "idle") return "idle";
    if (k == "walk") return "walk";
    if (k == "run") return "run";
    if (k == "crouch" || k == "sneak") return "sneak";
    if (k == "swim") return "swim";
    if (k == "fly") return "fly";
    if (k == "sleep") return "sleep";
    if (k == "sit") return "sit";
    isExtra = true;
    return cleanIdent(key);
}

void accumulateMpmDoc(const json& mpmDoc, const std::map<std::string, std::string>& origToNew,
                      std::map<std::string, AnimAcc>& mainAcc, std::map<std::string, AnimAcc>& extraAcc) {
    if (!mpmDoc.is_object()) return;
    for (auto it = mpmDoc.begin(); it != mpmDoc.end(); ++it) {
        const json& ad = it.value();
        if (!ad.is_object() || !ad.contains("bones") || !ad["bones"].is_object()) continue;
        bool isExtra = false;
        std::string slotKey = cleanAnimSlotKey(it.key(), isExtra);
        double durLen = ad.value("animation_length", 1.0);
        if (durLen < 1.0) durLen = 1.0;
        int L = static_cast<int>(std::lround(durLen));
        if (L < 1) L = 1;
        double speed = ad.value("animation_speed", 1.0);
        if (speed <= 0.01) speed = 1.0;
        bool loop = ad.value("loop", true);
        int actualLen = loop ? L : (L > 2 ? L * 2 - 2 : L);
        double totalSec = cleanNum(actualLen / speed);

        std::map<std::string, AnimAcc>& pool = isExtra ? extraAcc : mainAcc;
        AnimAcc& acc = pool[slotKey];
        acc.lengthSec = std::max(acc.lengthSec, totalSec);

        for (int stepIdx = 0; stepIdx <= actualLen; ++stepIdx) {
            int s = (stepIdx < actualLen) ? stepIdx : 0;
            int idx = 0;
            if (loop) idx = s % L;
            else idx = (s < L) ? s : (2 * L - 2 - s);
            std::string tk = timeStr(stepIdx / speed);
            const auto& bobj = ad["bones"];
            for (auto bit = bobj.begin(); bit != bobj.end(); ++bit) {
                if (!origToNew.count(bit.key())) continue;
                std::string targetBone = origToNew.at(bit.key());
                const json& ba = bit.value();
                if (!ba.is_object()) continue;
                if (ba.contains("rotation") && ba["rotation"].is_array() && idx < static_cast<int>(ba["rotation"].size())) {
                    const json& rv = ba["rotation"][idx];
                    if (rv.is_array() && rv.size() >= 3 && rv[0].is_number()) {
                        acc.bones[targetBone]["rotation"][tk] = json::array({cleanNum(rv[0].get<double>()), cleanNum(rv[1].get<double>()), cleanNum(rv[2].get<double>())});
                    }
                }
                if (ba.contains("translate") && ba["translate"].is_array() && idx < static_cast<int>(ba["translate"].size())) {
                    const json& tv = ba["translate"][idx];
                    if (tv.is_array() && tv.size() >= 3 && tv[0].is_number()) {
                        acc.bones[targetBone]["position"][tk] = json::array({cleanNum(tv[0].get<double>()), cleanNum(tv[1].get<double>()), cleanNum(tv[2].get<double>())});
                    }
                }
            }
        }
    }
}

scene_ir::Scene buildOneMpmBundle(const std::vector<const PartInfo*>& sel, int bundleIdx,
                                   const std::string& prefix,
                                   const std::map<std::string, std::vector<unsigned char>>& entries,
                                   const std::map<std::string, json>& animLib,
                                   const MpmConvertOptions& opts) {
    Atlas atlas;
    std::map<std::string, std::pair<int, int>> texCache;
    json bonesJ = json::array();
    std::set<std::string> hiddenBones;
    for (const auto* p : sel) addHiddenBoneNames(p->hiddenParts, hiddenBones);
    if (opts.includeBaseBody) appendBaseBody(bonesJ, hiddenBones);

    std::map<std::string, AnimAcc> mainAcc, extraAcc;
    std::vector<std::map<std::string, std::string>> perPartOrigMaps(sel.size());
    for (size_t i = 0; i < sel.size(); ++i) {
        std::map<std::string, std::string>& m = perPartOrigMaps[i];
        mergePartGeometry(*sel[i], static_cast<int>(i), prefix, entries, atlas, texCache, bonesJ, m);
    }

    std::string baseModel = cleanIdent(opts.modelName);
    if (bundleIdx > 0 || opts.allParts) baseModel += "_" + std::to_string(bundleIdx);
    std::string namesJoin;
    for (const auto* p : sel) { if (!namesJoin.empty()) namesJoin += "+"; namesJoin += p->name.empty() ? p->stem : p->name; }
    const std::string modelNameV = baseModel;
    const std::string displayNameV = !opts.displayName.empty() ? (opts.allParts ? opts.displayName + "_" + std::to_string(bundleIdx) : opts.displayName)
                                             : namesJoin.substr(0, std::min<size_t>(namesJoin.size(), 48));

    // Gather inherited and inline part animations
    for (size_t i = 0; i < sel.size(); ++i) {
        const PartInfo* p = sel[i];
        if (!p->animInherit.empty()) {
            std::string key = p->animInherit;
            size_t colon = key.rfind(':');
            if (colon != std::string::npos) key = key.substr(colon + 1);
            size_t slash = key.rfind('/');
            if (slash != std::string::npos) key = key.substr(slash + 1);
            if (key.size() > 5 && key.compare(key.size() - 5, 5, ".json") == 0) key = key.substr(0, key.size() - 5);
            auto itA = animLib.find(key);
            if (itA != animLib.end()) accumulateMpmDoc(itA->second, perPartOrigMaps[i], mainAcc, extraAcc);
        }
        if (p->hasInlineAnim) accumulateMpmDoc(p->inlineAnimData, perPartOrigMaps[i], mainAcc, extraAcc);
    }

    json desc = json::object();
    desc["identifier"] = "geometry." + baseModel;
    desc["texture_width"] = atlas.w;
    desc["texture_height"] = atlas.h;
    desc["visible_bounds_width"] = 3.0;
    desc["visible_bounds_height"] = 4.0;
    desc["visible_bounds_offset"] = json::array({0.0, 1.6, 0.0});
    json geoObj = json::object();
    geoObj["description"] = desc;
    geoObj["bones"] = bonesJ;
    const json geomDoc = json{{"format_version", "1.12.0"}, {"minecraft:geometry", json::array({geoObj})}};

    std::vector<unsigned char> texBytes;
    std::string werr;
    (void)pngio::encode(atlas.w, atlas.h, atlas.px, texBytes, werr);

    json mainAnims = json::object();
    for (const auto& kv : mainAcc) {
        if (kv.second.bones.empty()) continue;
        mainAnims[kv.first] = accToEntry(kv.second);
    }
    auto copyMainAlias = [&](const std::string& a, const std::string& z) {
        if (mainAnims.contains(a) && !mainAnims.contains(z)) mainAnims[z] = mainAnims[a];
    };
    copyMainAlias("sneak", "sneaking");
    copyMainAlias("walk", "run");

    json extraAnims = json::object();
    json extraLabels = json::object();
    int ei = 0;
    for (const auto& kv : extraAcc) {
        if (kv.second.bones.empty()) continue;
        std::string key = "extra" + std::to_string(ei++);
        extraAnims[key] = accToEntry(kv.second);
        extraLabels[key] = kv.first;
    }
    const json extraArg = ei > 0 ? json(extraAnims) : json();
    return scene_ir::fromBedrockBridge(geomDoc, mainAnims, extraArg, extraLabels, modelNameV, displayNameV, texBytes);
}

} // namespace

std::vector<scene_ir::Scene> buildMpmScenes(const std::filesystem::path& input,
                                             const MpmConvertOptions& options,
                                             std::vector<Diagnostic>& diags) {
    std::vector<scene_ir::Scene> out;
    std::string err;
    auto entries = readEntries(input, err);
    if (entries.empty()) { diags.push_back({Severity::Error, "mpm", err.empty() ? "empty input" : err, {}, {}}); return out; }

    std::string prefix;
    bool foundPrefix = false;
    for (const auto& kv : entries) {
        size_t p = kv.first.find("parts/");
        if (p != std::string::npos && kv.first.size() > 5 && kv.first.substr(kv.first.size() - 5) == ".json") {
            std::string cand = kv.first.substr(0, p);
            if (!foundPrefix || cand.size() < prefix.size()) { prefix = cand; foundPrefix = true; }
        }
    }
    if (!foundPrefix) { diags.push_back({Severity::Error, "mpm", "no parts/*.json found in MPM pack", {}, {}}); return out; }

    std::vector<PartInfo> parts;
    std::map<std::string, json> animLib;
    for (const auto& kv : entries) {
        if (kv.first.size() < 5 || kv.first.substr(kv.first.size() - 5) != ".json") continue;
        if (kv.first.rfind(prefix + "animations/", 0) == 0) {
            std::string stem = kv.first.substr((prefix + "animations/").size());
            stem = stem.substr(0, stem.size() - 5);
            try { animLib[stem] = json::parse(std::string(kv.second.begin(), kv.second.end())); } catch (...) {}
        }
    }
    for (const auto& kv : entries) {
        const std::string pk = prefix + "parts/";
        if (kv.first.rfind(pk, 0) != 0 || kv.first.size() <= pk.size() + 5) continue;
        if (kv.first.substr(kv.first.size() - 5) != ".json") continue;
        try {
            json d = json::parse(std::string(kv.second.begin(), kv.second.end()));
            if (!d.is_object() || !d.contains("render_type") || lowerStr(d.value("render_type", std::string())) != "bedrock") continue;
            if (!d.contains("render_data") || !d["render_data"].is_object()) continue;
            PartInfo p;
            p.pathKey = kv.first;
            std::string relP = kv.first.substr(pk.size());
            p.stem = relP.substr(relP.find_last_of('/') == std::string::npos ? 0 : relP.find_last_of('/') + 1);
            p.stem = p.stem.substr(0, p.stem.size() - 5);
            size_t pp = kv.first.find("parts/");
            p.assetId = "moreplayermodels:" + (pp != std::string::npos ? kv.first.substr(pp) : relP);
            p.name = d.value("name", p.stem);
            p.menu = d.value("menu", std::string());
            p.textureRef = d.value("texture", std::string());
            p.bodyPart = d.value("body_part", std::string("body"));
            p.parentRef = d.value("parent", std::string());
            p.animInherit = d.value("animation_inherit", std::string());
            if (d.contains("hidden_parts") && d["hidden_parts"].is_array()) {
                for (const auto& x : d["hidden_parts"]) if (x.is_string()) p.hiddenParts.push_back(x.get<std::string>());
            }
            p.renderData = d["render_data"];
            if (d.contains("animation_data") && d["animation_data"].is_object()) { p.inlineAnimData = d["animation_data"]; p.hasInlineAnim = true; }
            parts.push_back(std::move(p));
        } catch (const std::exception& e) {
            diags.push_back({Severity::Warning, "mpm", "skipped invalid part json " + kv.first + ": " + e.what(), {}, {}});
        }
    }
    if (parts.empty()) { diags.push_back({Severity::Error, "mpm", "no render_type=bedrock parts found", {}, {}}); return out; }

    if (options.allParts) {
        for (size_t i = 0; i < parts.size(); ++i) {
            MpmConvertOptions o2 = options;
            out.push_back(buildOneMpmBundle({&parts[i]}, static_cast<int>(i), prefix, entries, animLib, o2));
        }
        return out;
    }

    std::vector<const PartInfo*> selected;
    std::set<std::string> selectedKeys;
    if (!options.selectedParts.empty()) {
        for (const auto& rawSel : options.selectedParts) {
            size_t start = 0;
            while (start < rawSel.size()) {
                size_t comma = rawSel.find(',', start);
                if (comma == std::string::npos) comma = rawSel.size();
                std::string tok = lowerStr(rawSel.substr(start, comma - start));
                while (!tok.empty() && tok.front() == ' ') tok.erase(tok.begin());
                while (!tok.empty() && tok.back() == ' ') tok.pop_back();
                start = comma + 1;
                if (tok.empty()) continue;
                int exact = -1, fuzzy = -1;
                for (size_t i = 0; i < parts.size(); ++i) {
                    if (lowerStr(parts[i].name) == tok || lowerStr(parts[i].stem) == tok) { exact = static_cast<int>(i); break; }
                    if (fuzzy < 0 && (lowerStr(parts[i].name).find(tok) != std::string::npos || lowerStr(parts[i].stem).find(tok) != std::string::npos)) fuzzy = static_cast<int>(i);
                }
                int pick = exact >= 0 ? exact : fuzzy;
                if (pick >= 0) { selected.push_back(&parts[pick]); selectedKeys.insert(parts[pick].pathKey); }
            }
        }
        if (selected.empty()) { diags.push_back({Severity::Error, "mpm", "no part matched the given --parts filter", {}, {}}); return out; }
    } else {
        // Default preview: prefer one root part from an animal menu, else first root part
        int chosen = -1;
        for (size_t i = 0; i < parts.size(); ++i) {
            if (parts[i].parentRef.empty() && lowerStr(parts[i].menu).find("animal") != std::string::npos) { chosen = static_cast<int>(i); break; }
        }
        if (chosen < 0) for (size_t i = 0; i < parts.size(); ++i) if (parts[i].parentRef.empty()) { chosen = static_cast<int>(i); break; }
        if (chosen < 0) chosen = 0;
        selected.push_back(&parts[chosen]);
        diags.push_back({Severity::Warning, "mpm", "default export picked a single preview part (" + parts[chosen].name + "); pass --part/--parts to combine or --all-parts to export the whole library", {}, {}});
    }
    out.push_back(buildOneMpmBundle(selected, 0, prefix, entries, animLib, options));
    return out;
}

} // namespace ysm2f
