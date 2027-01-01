// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/figura_to_ysm.hpp"
#include "ysm2figura/output.hpp"
#include "ysm2figura/zip_safe.hpp"
#include "ysm2figura/path_safety.hpp"
#include "ysm2figura/to_bedrock.hpp"
#include "png_io.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#endif

extern "C" {
#include "miniz.h"
}

namespace ysm2f {
namespace {

double cleanF(double v) {
    if (!std::isfinite(v)) return 0.0;
    double r = std::round(v * 10000.0) / 10000.0;
    if (std::abs(r - std::round(r)) < 1e-7) return std::round(r);
    return r;
}

bool toNumStrict(const json& j, double& out) {
    if (j.is_number()) { out = j.get<double>(); return std::isfinite(out); }
    if (j.is_string()) {
        std::string s = j.get<std::string>();
        if (s.empty()) return false;
        try {
            size_t pos = 0;
            double v = std::stod(s, &pos);
            while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) ++pos;
            if (pos != s.size()) return false;
            out = v; return std::isfinite(out);
        } catch (...) { return false; }
    }
    return false;
}

std::string timeKey(double t) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.4f", t);
    std::string s(buf);
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    if (s.empty() || s == "-0") s = "0";
    return s;
}

int nextPow2Int(int v) {
    int s = 16;
    while (s < v && s < (1 << 20)) s <<= 1;
    return s;
}

std::string sanitizeAsciiIdent(const std::string& s, const std::string& fallback) {
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') out.push_back(static_cast<char>(c));
    }
    return out.empty() ? fallback : out;
}

std::vector<unsigned char> decodeBase64(const std::string& in) {
    auto valOf = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+' || c == '-') return 62;
        if (c == '/' || c == '_') return 63;
        return -1;
    };
    std::vector<unsigned char> out;
    int val = 0, bits = -8;
    for (unsigned char c : in) {
        if (c == '=') break;
        int d = valOf(c);
        if (d < 0) continue;
        val = (val << 6) | d;
        bits += 6;
        if (bits >= 0) { out.push_back(static_cast<unsigned char>((val >> bits) & 0xFF)); bits -= 8; }
    }
    return out;
}

void blitInto(int cw, int ch, std::vector<unsigned char>& dst, int sw, int sh, const std::vector<unsigned char>& src, int ox, int oy) {
    for (int y = 0; y < sh; ++y) {
        int dy = oy + y;
        if (dy < 0 || dy >= ch) continue;
        for (int x = 0; x < sw; ++x) {
            int dx = ox + x;
            if (dx < 0 || dx >= cw) continue;
            size_t si = (static_cast<size_t>(y) * sw + x) * 4;
            size_t di = (static_cast<size_t>(dy) * cw + dx) * 4;
            std::memcpy(&dst[di], &src[si], 4);
        }
    }
}
std::map<std::string, std::vector<unsigned char>> readZipAllFiles(const std::filesystem::path& zipPath, std::string& err) {
    return readZipAllFilesSafe(zipPath, err);
}

std::filesystem::path findBbPathInDir(const std::filesystem::path& dir) {
    if (std::filesystem::exists(dir / "model.bbmodel")) return dir / "model.bbmodel";
    std::vector<std::filesystem::path> bbs;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        if (e.is_regular_file() && e.path().extension() == ".bbmodel") bbs.push_back(e.path());
    }
    std::sort(bbs.begin(), bbs.end());
    return bbs.empty() ? std::filesystem::path() : bbs.front();
}

} // namespace

json loadFiguraModelInput(const std::filesystem::path& input, std::string& err) {
    std::error_code ec;
    if (!std::filesystem::exists(input, ec)) { err = "input path does not exist: " + pathToUtf8(input); return json(); }
    if (std::filesystem::is_directory(input, ec)) {
        auto p = findBbPathInDir(input);
        if (p.empty()) { err = "no .bbmodel found in directory: " + pathToUtf8(input); return json(); }
        std::ifstream f(p, std::ios::binary);
        std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        try {
            json parsed = json::parse(s);
            const auto modelDir = p.parent_path();
            auto sideP = modelDir / "ysm_preserve.json";
            std::filesystem::path canonSide;
            if (std::filesystem::exists(sideP) && containedCanonicalPath(modelDir, sideP, canonSide)) {
                std::ifstream pf(canonSide, std::ios::binary);
                try { auto j = json::parse(pf); if (j.is_object()) parsed["_preserveData"] = j; } catch (...) {}
            }
            json luaFiles = json::array();
            for (const auto& sub : {modelDir, modelDir / "modules"}) {
                for (const auto& e : std::filesystem::directory_iterator(sub, ec)) {
                    if (e.path().extension() == ".lua" && e.path().filename() != "song_data.lua") luaFiles.push_back(pathToUtf8(e.path().filename()));
                }
            }
            if (!luaFiles.empty()) parsed["_luaFileList"] = luaFiles;
            return parsed;
        } catch (const std::exception& e) { err = std::string("parse model.bbmodel failed: ") + e.what(); return json(); }
    }
    if (input.extension() == ".zip") {
        auto files = readZipAllFiles(input, err);
        if (files.empty()) { if (err.empty()) err = "empty or unreadable zip"; return json(); }
        std::string bestKey;
        for (const auto& kv : files) {
            const std::string& n = kv.first;
            if (n.size() >= 13 && n.compare(n.size() - 13, 13, "/model.bbmodel") == 0) { if (bestKey.empty() || n.size() < bestKey.size()) bestKey = n; }
            else if (n == "model.bbmodel") bestKey = n;
        }
        if (bestKey.empty()) {
            for (const auto& kv : files) if (kv.first.size() > 8 && kv.first.compare(kv.first.size() - 8, 8, ".bbmodel") == 0) { if (bestKey.empty() || kv.first.size() < bestKey.size()) bestKey = kv.first; }
        }
        if (bestKey.empty()) { err = "zip does not contain model.bbmodel"; return json(); }
        std::string text(files[bestKey].begin(), files[bestKey].end());
        try {
            json parsedBb = json::parse(text);
            auto endsWith = [](const std::string& s, const std::string& suf) { return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0; };
            json luaFiles = json::array();
            for (const auto& kv : files) {
                const std::string& fn = kv.first;
                if (endsWith(fn, "modules/song_data.lua") || fn == "song_data.lua") parsedBb["_songLua"] = std::string(kv.second.begin(), kv.second.end());
                if (endsWith(fn, "modules/music.lua") || fn == "music.lua") parsedBb["_musicLua"] = std::string(kv.second.begin(), kv.second.end());
                if (endsWith(fn, ".lua") && !endsWith(fn, "song_data.lua")) luaFiles.push_back(fn);
            }
            if (!luaFiles.empty()) parsedBb["_luaFileList"] = luaFiles;
            std::string bestSide;
            for (const auto& kv : files) {
                const std::string& fn = kv.first;
                if (fn == "ysm_preserve.json" || endsWith(fn, "/ysm_preserve.json")) {
                    if (bestSide.empty() || fn.size() < bestSide.size()) bestSide = fn;
                }
            }
            if (!bestSide.empty()) {
                try {
                    auto sj = json::parse(std::string(files[bestSide].begin(), files[bestSide].end()));
                    if (sj.is_object() && !parsedBb.contains("_preserveData")) parsedBb["_preserveData"] = sj;
                } catch (...) {}
            }
            if (!parsedBb.contains("_songLua")) {
                for (const auto& kv : files) {
                    std::string fn = kv.first;
                    if (fn.size() < 4 || fn.substr(fn.size() - 4) != ".lua") continue;
                    std::string txt(kv.second.begin(), kv.second.end());
                    if (txt.find("INSTRUMENTS") != std::string::npos && txt.find("notes") != std::string::npos) {
                        parsedBb["_songLua"] = txt;
                        break;
                    }
                }
            }
            return parsedBb;
        } catch (const std::exception& e) { err = std::string("invalid bbmodel json in zip: ") + e.what(); return json(); }
    }
    std::ifstream f(input, std::ios::binary);
    if (!f) { err = "cannot open file: " + pathToUtf8(input); return json(); }
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    try {
        json parsed = json::parse(s);
        auto sideP = input.parent_path() / "ysm_preserve.json";
        if (std::filesystem::exists(sideP)) {
            std::ifstream pf(sideP, std::ios::binary);
            try { auto j = json::parse(pf); if (j.is_object()) parsed["_preserveData"] = j; } catch (...) {}
        }
        return parsed;
    } catch (const std::exception& e) { err = std::string("invalid bbmodel json: ") + e.what(); return json(); }
}

bool writeYsmProjectFiles(const FiguraToYsmResult& result, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags) {
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    // Validate EVERY output relative path before writing anything (zip-slip style write prevention).
    auto checkRel = [&](const std::string& rel, std::filesystem::path& canonDst) -> bool {
        if (!isSafeRelativeResourcePath(rel) || !containedCanonicalPath(outDir, outDir / utf8Path(rel), canonDst)) {
            diags.push_back({Severity::Error, "figura2ysm.path", "refusing unsafe output relative path: '" + rel + "'", {}, {}, rel, ""});
            return false;
        }
        return true;
    };
    for (const auto& kv : result.textFiles) { std::filesystem::path tmp; if (!checkRel(kv.first, tmp)) return false; }
    for (const auto& kv : result.binaryFiles) { std::filesystem::path tmp; if (!checkRel(kv.first, tmp)) return false; }
    bool ok = true;
    for (const auto& kv : result.textFiles) {
        std::filesystem::path dst;
        checkRel(kv.first, dst);
        std::filesystem::create_directories(dst.parent_path(), ec);
        if (ec || !out::writeText(dst, kv.second, &diags, "figura2ysm")) { ok = false; ec.clear(); }
    }
    for (const auto& kv : result.binaryFiles) {
        std::filesystem::path dst;
        checkRel(kv.first, dst);
        std::filesystem::create_directories(dst.parent_path(), ec);
        if (ec || !out::writeBytes(dst, kv.second, &diags, "figura2ysm")) { ok = false; ec.clear(); }
    }
    return ok;
}

namespace {

std::array<double, 3> arr3Num(const json& j) {
    double a = 0, b = 0, c = 0;
    if (j.is_array() && j.size() >= 3) { toNumStrict(j[0], a) || (a = 0); toNumStrict(j[1], b); toNumStrict(j[2], c); }
    return {cleanF(a), cleanF(b), cleanF(c)};
}

std::vector<std::string> findArmLegBoneNames(const std::set<std::string>& validBones, const std::string& sideKeyword, const std::string& kindKeyword) {
    std::vector<std::string> out;
    for (const auto& b : validBones) {
        std::string low = b;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        bool sideOk = low.find(sideKeyword) != std::string::npos;
        bool kindOk = low.find(kindKeyword) != std::string::npos && low.find("lower") == std::string::npos && low.find("fore") == std::string::npos && low.find("fp") == std::string::npos;
        if (sideOk && kindOk) out.push_back(b);
    }
    return out;
}

int applyPreserveHierarchy(json& outliner, const json& manifestBones, bool renameBones, bool reparentGroups) {
    if (!outliner.is_array() || !manifestBones.is_array() || manifestBones.empty()) return 0;
    std::map<std::string, std::string> uuidToName, uuidToParentName, nameToUuid;
    for (const auto& b : manifestBones) {
        if (!b.is_object()) continue;
        std::string u = b.value("uuid", std::string());
        std::string n = b.value("name", std::string());
        if (u.empty() || n.empty()) continue;
        uuidToName[u] = n;
        uuidToParentName[u] = b.value("parent", std::string());
        if (!nameToUuid.count(n)) nameToUuid[n] = u;
    }

    std::map<std::string, json> nodes;
    std::map<std::string, std::vector<std::string>> groupKids;
    std::map<std::string, json> elemKids;
    std::map<std::string, std::string> oldParent;
    std::vector<std::string> order;
    std::set<std::string> seenIds;

    std::function<void(const json&, const std::string&)> visit = [&](const json& n, const std::string& par) {
        if (!n.is_object() || !n.contains("uuid") || !n["uuid"].is_string()) return;
        std::string u = n["uuid"].get<std::string>();
        if (!seenIds.insert(u).second) return;
        oldParent[u] = par;
        order.push_back(u);
        json elems;
        if (n.contains("children") && n["children"].is_array()) {
            for (const auto& c : n["children"]) {
                if (c.is_object() && c.contains("uuid") && c["uuid"].is_string() && c.contains("children")) {
                    groupKids[u].push_back(c["uuid"].get<std::string>());
                    visit(c, u);
                } else if (c.is_object() && c.contains("uuid")) {
                    groupKids[u].push_back(c.value("uuid", std::string()));
                    visit(c, u);
                } else elems.push_back(c);
            }
        }
        elemKids[u] = elems;
        json copy = n;
        nodes[u] = copy;
    };
    for (const auto& x : outliner) {
        if (x.is_object() && x.contains("uuid")) visit(x, "");
    }

    std::map<std::string, std::string> desiredParent;
    std::map<std::string, std::vector<std::string>> newKids;
    for (const auto& u : order) {
        std::string p = oldParent.count(u) ? oldParent[u] : std::string();
        if (reparentGroups && uuidToParentName.count(u)) {
            std::string origParentName = uuidToParentName[u];
            std::string targetP;
            if (!origParentName.empty() && nameToUuid.count(origParentName)) {
                std::string pu = nameToUuid[origParentName];
                if (pu != u) targetP = pu;
            }
            p = targetP;
        }
        if (!p.empty() && !nodes.count(p)) p = "";
        desiredParent[u] = p;
        newKids[p].push_back(u);
    }

    std::set<std::string> built;
    std::function<json(const std::string&)> build = [&](const std::string& u) -> json {
        if (built.count(u)) return json();
        built.insert(u);
        json node = nodes[u];
        if (renameBones && uuidToName.count(u)) node["name"] = uuidToName[u];
        json ch = elemKids[u];
        for (const auto& c : newKids[u]) {
            json sub = build(c);
            if (!sub.is_null()) ch.push_back(sub);
        }
        node["children"] = ch;
        return node;
    };

    json result = json::array();
    for (const auto& u : order) {
        if (!built.count(u) && desiredParent[u].empty()) result.push_back(build(u));
    }
    for (const auto& u : order) {
        if (!built.count(u)) result.push_back(build(u));
    }
    outliner = result;
    return static_cast<int>(built.size());
}

} // namespace

FiguraToYsmResult convertFiguraToYsm(const json& bbmodel, const FiguraToYsmOptions& options) {
    FiguraToYsmResult res;
    json bb = bbmodel;
    std::string songLua = bb.value("_songLua", std::string());
    std::string musicLua = bb.value("_musicLua", std::string());
    if (bb.contains("_luaFileList") && bb["_luaFileList"].is_array() && !bb["_luaFileList"].empty()) {
        const auto& lf = bb["_luaFileList"];
        std::string sample;
        for (size_t i = 0; i < lf.size() && i < 3; ++i) { if (!sample.empty()) sample += ", "; if (lf[i].is_string()) sample += lf[i].get<std::string>(); }
        res.diagnostics.push_back({Severity::Warning, "figura2ysm.lua",
            "Figura avatar contains " + std::to_string(lf.size()) + " Lua script file(s) (" + sample + "): general Figura Lua logic (main.lua, events.tick, procedural tweens, animations:play state machines) is NOT transpiled; only bbmodel bone keyframes and timeline channel scripts are converted",
            {}, {}, "main.lua", ""});
        bb.erase("_luaFileList");
    }
    bb.erase("_songLua");
    bb.erase("_musicLua");
    json preserveData = json::object();
    if (options.preserveData.is_object()) preserveData = options.preserveData;
    else if (bb.contains("_preserveData") && bb["_preserveData"].is_object()) preserveData = bb["_preserveData"];
    else if (bb.contains("ysm2figura_meta") && bb["ysm2figura_meta"].is_object()) preserveData = bb["ysm2figura_meta"];
    bb.erase("_preserveData");
    auto warn = [&](const std::string& msg) { res.diagnostics.push_back({Severity::Warning, "figura2ysm", msg, {}, {}}); };
    auto errDiag = [&](const std::string& msg) { res.diagnostics.push_back({Severity::Error, "figura2ysm", msg, {}, {}}); };

    // 1. Merge Figura's top-level groups[] metadata into the uuid-based outliner tree.
    std::map<std::string, json> groupMeta;
    if (bb.contains("groups") && bb["groups"].is_array()) {
        for (const auto& g : bb["groups"]) if (g.is_object() && g.contains("uuid")) groupMeta[g["uuid"].get<std::string>()] = g;
    }
    std::map<std::string, json> outChildren;
    std::function<void(const json&)> collectOut = [&](const json& n) {
        if (!n.is_object()) return;
        if (n.contains("uuid") && n["uuid"].is_string() && n.contains("children")) outChildren[n["uuid"].get<std::string>()] = n["children"];
        if (n.contains("children") && n["children"].is_array()) for (const auto& ch : n["children"]) if (ch.is_object()) collectOut(ch);
    };
    for (const auto& x : bb.value("outliner", json::array())) if (x.is_object()) collectOut(x);

    std::function<json(const json&, std::set<std::string>&)> expandNode;
    expandNode = [&](const json& node, std::set<std::string>& stack) -> json {
        std::string id = node.is_string() ? node.get<std::string>() : (node.is_object() ? node.value("uuid", std::string()) : std::string());
        bool isGroup = !id.empty() && groupMeta.count(id) > 0;
        if (!isGroup) return node;
        if (stack.count(id)) return json();
        stack.insert(id);
        const json& gm = groupMeta[id];
        json out = node.is_object() ? node : json::object();
        if (!out.contains("name")) out["name"] = gm.value("name", std::string("bone"));
        if (!out.contains("origin")) out["origin"] = gm.value("origin", json::array({0, 0, 0}));
        if (!out.contains("rotation")) out["rotation"] = gm.value("rotation", json::array({0, 0, 0}));
        if (gm.contains("export") && !out.contains("export")) out["export"] = gm["export"];
        json childSrc = out.value("children", json::array());
        if (childSrc.is_array()) {
            json nc = json::array();
            for (const auto& ch : childSrc) {
                json childOut = expandNode(ch, stack);
                if (!childOut.is_null()) nc.push_back(childOut);
            }
            out["children"] = nc;
        }
        stack.erase(id);
        return out;
    };
    json normOut = json::array();
    for (const auto& x : bb.value("outliner", json::array())) {
        std::set<std::string> st;
        json e = expandNode(x, st);
        if (!e.is_null()) normOut.push_back(e);
    }
    bb["outliner"] = normOut;
    if (options.preserveBones || options.preserveGroups) {
        applyPreserveHierarchy(bb["outliner"], preserveData.value("bones", json::array()), options.preserveBones, options.preserveGroups);
    }

    // 2. Pack primary texture and auxiliary textures into one 256xN canvas, remap non-primary face UVs.
    const auto texs = bb.value("textures", json::array());
    std::vector<int> faceCountByTex(texs.is_array() ? texs.size() : 0, 0);
    for (const auto& e : bb.value("elements", json::array())) {
        if (!e.is_object() || !e.contains("faces") || !e["faces"].is_object()) continue;
        for (const auto& f : e["faces"].items()) {
            if (!f.value().is_object()) continue;
            int ti = 0;
            if (f.value().contains("texture") && f.value()["texture"].is_number()) ti = f.value()["texture"].get<int>();
            if (ti >= 0 && ti < static_cast<int>(faceCountByTex.size())) faceCountByTex[ti] += 1;
        }
    }
    int primIdx = 0;
    for (size_t i = 1; i < faceCountByTex.size(); ++i) if (faceCountByTex[i] > faceCountByTex[primIdx]) primIdx = static_cast<int>(i);
    if (faceCountByTex.empty()) primIdx = 0;

    std::vector<int> tw(texs.size(), 0), th(texs.size(), 0), slotX(texs.size(), 0), slotY(texs.size(), 0);
    std::vector<std::vector<unsigned char>> texPx(texs.size());
    std::string wicErr;
    for (size_t i = 0; i < texs.size(); ++i) {
        bool needed = (static_cast<int>(i) == primIdx) || (i < faceCountByTex.size() && faceCountByTex[i] > 0);
        if (!needed) continue;
        if (!texs[i].contains("source") || !texs[i]["source"].is_string()) { warn("texture missing embedded source: index " + std::to_string(i)); continue; }
        std::string srcStr = texs[i]["source"].get<std::string>();
        size_t commaPos = srcStr.find(',');
        if (commaPos != std::string::npos) srcStr = srcStr.substr(commaPos + 1);
        std::vector<unsigned char> rawPng = decodeBase64(srcStr);
        if (!pngio::decode(rawPng, tw[i], th[i], texPx[i], wicErr)) { warn("failed decoding texture index " + std::to_string(i) + ": " + wicErr); continue; }
    }

    const int primW = primIdx < static_cast<int>(tw.size()) ? std::max(16, tw[primIdx]) : 64;
    const int primH = primIdx < static_cast<int>(th.size()) ? std::max(16, th[primIdx]) : 64;
    int curX = primW + 8, curY = 0, rowH = 0;
    if (primIdx < slotX.size()) { slotX[primIdx] = 0; slotY[primIdx] = 0; }
    for (size_t i = 0; i < texs.size(); ++i) {
        if (static_cast<int>(i) == primIdx || tw[i] <= 0) continue;
        if (curX + tw[i] > 256 && curX > primW + 8) { curX = primW + 8; curY += rowH + 4; rowH = 0; }
        slotX[i] = curX; slotY[i] = curY;
        curX += tw[i] + 4;
        rowH = std::max(rowH, th[i]);
    }
    int maxRight = primW, maxBottom = primH;
    for (size_t i = 0; i < texs.size(); ++i) {
        if (tw[i] <= 0) continue;
        maxRight = std::max(maxRight, slotX[i] + tw[i]);
        maxBottom = std::max(maxBottom, slotY[i] + th[i]);
    }
    const int canvasW = nextPow2Int(maxRight), canvasH = nextPow2Int(maxBottom);
    std::vector<unsigned char> canvasPx(static_cast<size_t>(canvasW) * canvasH * 4, 0);
    if (primIdx < static_cast<int>(tw.size()) && tw[primIdx] > 0)
        blitInto(canvasW, canvasH, canvasPx, tw[primIdx], th[primIdx], texPx[primIdx], 0, 0);
    for (size_t i = 0; i < texs.size(); ++i) {
        if (static_cast<int>(i) == primIdx || tw[i] <= 0) continue;
        blitInto(canvasW, canvasH, canvasPx, tw[i], th[i], texPx[i], slotX[i], slotY[i]);
    }

    if (!bb.contains("elements") || !bb["elements"].is_array()) bb["elements"] = json::array();
    for (auto& e : bb["elements"]) {
        if (!e.is_object() || !e.contains("faces") || !e["faces"].is_object()) continue;
        for (auto f : e["faces"].items()) {
            if (!f.value().is_object()) continue;
            if (f.value().contains("texture") && f.value()["texture"].is_null()) continue; // hidden face
            int ti = 0;
            if (f.value().contains("texture") && f.value()["texture"].is_number()) ti = f.value()["texture"].get<int>();
            if (ti != primIdx && ti >= 0 && ti < static_cast<int>(slotX.size()) && tw[ti] > 0) {
                json fcopy = f.value();
                json uv = fcopy.value("uv", json::array());
                if (uv.is_array() && uv.size() >= 4 && uv[0].is_number() && uv[1].is_number() && uv[2].is_number() && uv[3].is_number()) {
                    uv[0] = cleanF(uv[0].get<double>() + slotX[ti]);
                    uv[2] = cleanF(uv[2].get<double>() + slotX[ti]);
                    uv[1] = cleanF(uv[1].get<double>() + slotY[ti]);
                    uv[3] = cleanF(uv[3].get<double>() + slotY[ti]);
                    fcopy["uv"] = uv;
                }
                fcopy["texture"] = 0;
                e["faces"][f.key()] = fcopy;
            }
        }
    }

    json texArr = json::array();
    json t0 = json::object();
    t0["name"] = "texture.png"; t0["width"] = canvasW; t0["height"] = canvasH;
    texArr.push_back(t0);
    bb["textures"] = texArr;
    json resJ = json::object(); resJ["width"] = canvasW; resJ["height"] = canvasH;
    bb["resolution"] = resJ;

    BedrockExportOptions bopts;
    bopts.formatVersion = "1.12.0";
    bopts.identifierOverride = options.identifier;
    bopts.liftRotatedCubes = true;
    bopts.extractTextures = false;
    auto br = BedrockExporter().convert(bb, bopts);
    res.diagnostics.insert(res.diagnostics.end(), br.diagnostics.begin(), br.diagnostics.end());
    if (!br.ok() || !br.geometry.contains("minecraft:geometry") || br.geometry["minecraft:geometry"].empty()) {
        errDiag("geometry conversion to Bedrock failed");
        applyConversionFidelityTags(res.diagnostics);
    return res;
    }
    json geomFile = br.geometry;
    json& geo0 = geomFile["minecraft:geometry"][0];
    geo0["description"]["texture_width"] = canvasW;
    geo0["description"]["texture_height"] = canvasH;
    geo0["description"]["visible_bounds_width"] = 2.5;
    geo0["description"]["visible_bounds_height"] = 3.5;
    geo0["description"]["visible_bounds_offset"] = json::array({0.0, 1.6, 0.0});
    res.textFiles["models/main.json"] = geomFile.dump();

    std::vector<unsigned char> mergedPng;
    if (!pngio::encode(canvasW, canvasH, canvasPx, mergedPng, wicErr)) {
        errDiag("PNG encode for merged texture failed: " + wicErr);
        applyConversionFidelityTags(res.diagnostics);
    return res;
    }
    res.binaryFiles["textures/texture.png"] = std::move(mergedPng);

    std::set<std::string> validBones;
    for (const auto& b : geo0.value("bones", json::array())) if (b.is_object() && b.contains("name")) validBones.insert(b["name"].get<std::string>());
    auto resolveBone = [&](const std::string& nm) -> std::string {
        if (validBones.count(nm)) return nm;
        std::string prefix = nm + "_";
        for (const auto& b : validBones) if (b.compare(0, prefix.size(), prefix) == 0) return b;
        return std::string();
    };

    // 5. Convert exported bbmodel animations to Bedrock 1.8.0 animation entries.
    json mainAnims = json::object();
    std::vector<std::pair<std::string, double>> longAnimCandidates;
    std::size_t kfDroppedTotal = 0, kfDroppedShown = 0, kfWarnedAnims = 0;
    for (const auto& a : bb.value("animations", json::array())) {
        if (!a.is_object() || !a.contains("animators") || !a["animators"].is_object()) continue;
        std::string animName = a.value("name", std::string("anim"));
        if (animName.empty() || animName.find("-=") != std::string::npos) continue;
        json bonesJ = json::object();
        double maxKfTime = 0.0;
        std::size_t droppedKf = 0, nonBoneAnimators = 0;
        for (auto ait = a["animators"].begin(); ait != a["animators"].end(); ++ait) {
            const json& av = ait.value();
            if (!av.is_object()) continue;
            if (av.contains("type") && av["type"].is_string() && av["type"].get<std::string>() != "bone") { ++nonBoneAnimators; continue; }
            std::string rawBone = av.value("name", std::string());
            std::string targetBone = resolveBone(rawBone);
            if (targetBone.empty()) continue;
            if (!av.contains("keyframes") || !av["keyframes"].is_array()) continue;
            for (const auto& kf : av["keyframes"]) {
                if (!kf.is_object() || !kf.contains("channel") || !kf["channel"].is_string()) continue;
                std::string ch = kf["channel"].get<std::string>();
                if (ch != "position" && ch != "rotation" && ch != "scale") continue;
                double kt = kf.value("time", 0.0);
                if (!std::isfinite(kt) || kt < 0.0) { ++droppedKf; continue; }
                const json* dp = nullptr;
                if (kf.contains("data_points") && kf["data_points"].is_array() && !kf["data_points"].empty()) dp = &kf["data_points"][0];
                else if (kf.contains("data_points") && kf["data_points"].is_object()) dp = &kf["data_points"];
                if (!dp) { ++droppedKf; continue; }
                double vx = 0, vy = 0, vz = 0;
                bool okKf = false;
                if (dp->is_array() && dp->size() >= 3) {
                    okKf = toNumStrict((*dp)[0], vx) && toNumStrict((*dp)[1], vy) && toNumStrict((*dp)[2], vz);
                } else if (dp->is_object()) {
                    if (dp->contains("vector") && (*dp)["vector"].is_array() && (*dp)["vector"].size() >= 3) {
                        const json& v = (*dp)["vector"];
                        okKf = toNumStrict(v[0], vx) && toNumStrict(v[1], vy) && toNumStrict(v[2], vz);
                    } else {
                        okKf = toNumStrict((*dp).value("x", json(0)), vx) && toNumStrict((*dp).value("y", json(0)), vy) && toNumStrict((*dp).value("z", json(0)), vz);
                    }
                }
                if (!okKf) { ++droppedKf; continue; }
                double outX = vx, outY = vy, outZ = vz;
                if (ch == "position") outX = -vx;
                else if (ch == "rotation") { outX = -vx; outY = -vy; }
                json vec = json::array({cleanF(outX), cleanF(outY), cleanF(outZ)});
                bonesJ[targetBone][ch][timeKey(kt)] = vec;
                if (kt > maxKfTime) maxKfTime = kt;
            }
        }
        kfDroppedTotal += droppedKf;
        if ((droppedKf > 0 || nonBoneAnimators > 0) && kfWarnedAnims < 8) {
            ++kfWarnedAnims; kfDroppedShown += droppedKf;
            res.diagnostics.push_back({Severity::Warning, "figura2ysm.keyframe",
                "animation '" + animName + "': dropped " + std::to_string(droppedKf) + " position/rotation/scale keyframe(s) (only numeric literal x/y/z are convertible; Molang/Lua expression strings and script-driven values are skipped) and skipped " + std::to_string(nonBoneAnimators) + " non-bone animator(s); Figura easing/interpolation curves are approximated by linear YSM tracks",
                {}, {}, animName, ""});
        }
        if (bonesJ.empty()) {
            bool hasTimelineKf = false;
            for (auto ait2 = a["animators"].begin(); ait2 != a["animators"].end() && !hasTimelineKf; ++ait2) {
                if (!ait2.value().is_object() || !ait2.value().contains("keyframes") || !ait2.value()["keyframes"].is_array()) continue;
                for (const auto& kf : ait2.value()["keyframes"]) {
                    if (kf.is_object() && kf.value("channel", std::string()) == "timeline") { hasTimelineKf = true; break; }
                }
            }
            if (!hasTimelineKf) continue;
        }
        double len = a.value("length", 0.0);
        if (!std::isfinite(len)) len = 0.0;
        len = std::max(len, maxKfTime);
        if (len <= 1e-4) len = 1.0;
        bool loop = false;
        if (a.contains("loop")) {
            if (a["loop"].is_string()) loop = (a["loop"].get<std::string>() == "loop");
            else if (a["loop"].is_boolean()) loop = a["loop"].get<bool>();
        }
        json entry = json::object();
        entry["loop"] = loop;
        entry["animation_length"] = cleanF(len);
        entry["bones"] = bonesJ;
        mainAnims[animName] = entry;
        if (len >= 2.0) longAnimCandidates.push_back({animName, len});
    }

    auto copyAlias = [&](const std::string& src, const std::string& dst) {
        if (mainAnims.contains(src) && !mainAnims.contains(dst)) mainAnims[dst] = mainAnims[src];
    };
    copyAlias("crouch", "sneak");
    copyAlias("crouch", "sneaking");
    copyAlias("climb", "climbing");
    copyAlias("swim", "swimming_up");
    copyAlias("elytra", "elytra_fly");
    copyAlias("hurt", "attacked");
    copyAlias("sit", "boat");

    // Synthesize simple cyclic idle/walk/run on Figura limb groups if missing.
    auto synthMove = [&](const std::string& name, double period, double deg) {
        if (mainAnims.contains(name)) return;
        auto la = findArmLegBoneNames(validBones, "left", "arm");
        auto ra = findArmLegBoneNames(validBones, "right", "arm");
        auto ll = findArmLegBoneNames(validBones, "left", "leg");
        auto rl = findArmLegBoneNames(validBones, "right", "leg");
        if (la.empty() && ra.empty() && ll.empty() && rl.empty()) return;
        json bones = json::object();
        auto putRot = [&](const std::vector<std::string>& bonesList, double sgn) {
            for (const auto& bn : bonesList) {
                bones[bn]["rotation"][timeKey(0.0)] = json::array({cleanF(deg * sgn), 0, 0});
                bones[bn]["rotation"][timeKey(period * 0.25)] = json::array({0, 0, 0});
                bones[bn]["rotation"][timeKey(period * 0.5)] = json::array({cleanF(-deg * sgn), 0, 0});
                bones[bn]["rotation"][timeKey(period * 0.75)] = json::array({0, 0, 0});
                bones[bn]["rotation"][timeKey(period)] = json::array({cleanF(deg * sgn), 0, 0});
            }
        };
        putRot(ll, 1.0); putRot(rl, -1.0);
        putRot(la, -0.8); putRot(ra, 0.8);
        json e = json::object();
        e["loop"] = true;
        e["animation_length"] = period;
        e["bones"] = bones;
        mainAnims[name] = e;
    };
    if (options.synthesizeMotion) {
        const size_t beforeSynth = mainAnims.size();
        synthMove("idle", 4.0, 2.5);
        synthMove("walk", 1.0, 28.0);
        synthMove("run", 0.6, 45.0);
        if (mainAnims.size() > beforeSynth) {
            res.diagnostics.push_back({Severity::Warning, "figura2ysm",
                "synthesized " + std::to_string(mainAnims.size() - beforeSynth) + " missing idle/walk/run animation(s) using heuristic left/right arm/leg bone-name matching (disable with --no-synth-motion)",
                {}, {}, "", ""});
        }
    }

    applyFiguraPropsAndMusic(bb, songLua, musicLua, validBones, mainAnims, options, res.diagnostics);

    if (kfDroppedTotal > kfDroppedShown) {
        res.diagnostics.push_back({Severity::Warning, "figura2ysm.keyframe",
            "additional converted/skipped animations also dropped non-numeric/expression keyframes: total dropped position/rotation/scale keyframes across all animations = " + std::to_string(kfDroppedTotal) + " (only the first 8 per-animation details are listed)",
            {}, {}, "animations", ""});
    }

    // 6. Extra wheel animations and ysm.json (spec 2).
    std::sort(longAnimCandidates.begin(), longAnimCandidates.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    json extraAnims = json::object();
    json extraLabels = json::object();
    int extraCount = 0;
    std::set<std::string> usedExtraSrc;
    // Locomotion and built-in state animations (including converter-generated copyAlias/synthMove slots
    // and directional/variant run/fly/walk/swim names) belong to YSM's state controllers, NOT independent
    // extra_animation roulette slots. Preserved manifest extra_animation labels below still take precedence.
    auto isStandardLocomotionAnim = [](const std::string& rawName) {
        std::string s = rawName;
        auto dot = s.rfind('.');
        if (dot != std::string::npos && dot + 1 < s.size()) s = s.substr(dot + 1);
        for (auto& ch : s) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
        static const std::set<std::string> exact = {
            "idle", "walk", "walking", "run", "running", "sprint", "sprinting",
            "fly", "flying", "elytra", "elytra_fly", "glide", "gliding",
            "swim", "swimming", "swim_stand", "swimming_up", "swim_idle",
            "climb", "climbing", "sneak", "sneaking", "crouch", "crouching",
            "ladder_up", "ladder_down", "ladder_stillness", "jump", "fall", "falling",
            "sit", "boat", "passenger", "attacked", "hurt", "death", "sleep", "sleeping"
        };
        if (exact.count(s)) return true;
        static const char* prefixes[] = {
            "fly_", "flying_", "run_", "walk_", "sprint_", "swim_", "swimming_",
            "climb_", "ladder_", "elytra_", "glide_", "sneak_", "crouch_"
        };
        for (const char* p : prefixes) {
            size_t n = std::strlen(p);
            if (s.size() > n && s.compare(0, n, p) == 0) return true;
        }
        static const char* stems[] = {"walk", "run", "fly", "swim", "sprint", "climb", "sneak"};
        for (const char* st : stems) {
            size_t n = std::strlen(st);
            if (s.size() > n && s.compare(0, n, st) == 0) {
                bool digits = true;
                for (size_t k = n; k < s.size(); ++k) if (s[k] < '0' || s[k] > '9') { digits = false; break; }
                if (digits) return true;
            }
        }
        return false;
    };
    for (const auto& cand : longAnimCandidates) {
        if (extraCount >= 8) break;
        const std::string& src = cand.first;
        if (isStandardLocomotionAnim(src)) continue;
        if (usedExtraSrc.count(src) || !mainAnims.contains(src)) continue;
        usedExtraSrc.insert(src);
        std::string slot = "extra" + std::to_string(extraCount);
        extraAnims[slot] = mainAnims[src];
        extraLabels[slot] = src;
        ++extraCount;
    }
    json preservedProps = preserveData.value("properties", json::object());
    if (options.preserveLabels && preservedProps.is_object()) {
        json origLabels = preservedProps.value("extra_animation", json::object());
        if (origLabels.is_object() && !origLabels.empty()) {
            json keepAnims = json::object();
            json keepLabels = json::object();
            for (auto it = origLabels.begin(); it != origLabels.end(); ++it) {
                if (!it.value().is_string() || !mainAnims.contains(it.key())) continue;
                keepAnims[it.key()] = mainAnims[it.key()];
                keepLabels[it.key()] = it.value();
            }
            if (!keepAnims.empty()) {
                extraAnims = keepAnims;
                extraLabels = keepLabels;
                extraCount = static_cast<int>(extraAnims.size());
            } else {
                warn("preserve-labels: original extra slots not found in converted animations; kept auto labels");
            }
        }
    }

    json mainDoc = json::object();
    mainDoc["format_version"] = "1.8.0";
    mainDoc["animations"] = mainAnims;
    res.textFiles["animations/main.animation.json"] = mainDoc.dump();

    bool hasExtra = extraCount > 0;
    if (hasExtra) {
        json extraDoc = json::object();
        extraDoc["format_version"] = "1.8.0";
        extraDoc["animations"] = extraAnims;
        res.textFiles["animations/extra.animation.json"] = extraDoc.dump();
    }

    std::string geomIdent = options.identifier.empty() ? std::string("geometry.kaguya") : options.identifier;
    json geomCopy = br.geometry;
    if (options.preserveMeta && geomCopy.contains("minecraft:geometry") && geomCopy["minecraft:geometry"].is_array()) {
        std::string gid = preserveData.value("geometryIdentifier", std::string());
        if (!gid.empty()) geomCopy["minecraft:geometry"][0]["description"]["identifier"] = gid;
    }
    // Rewrite model identifier cleanly for YSM player model (no spaces/dots issues handled by exporter).
    res.textFiles["models/main.json"] = geomCopy.dump();

    json root = json::object();
    root["spec"] = 2;
    json meta = json::object();
    meta["name"] = options.modelName.empty() ? std::string("Figura Model") : options.modelName;
    meta["author"] = "avatarc (from Figura)";
    meta["license"] = "";
    meta["skin_type"] = "default";
    root["metadata"] = meta;

    json props = json::object();
    props["width_scale"] = options.widthScale;
    props["height_scale"] = options.heightScale;
    props["default_texture"] = "texture";
    if (hasExtra) props["extra_animation"] = extraLabels;
    if (options.preserveMeta) {
        if (preserveData.contains("metadata") && preserveData["metadata"].is_object()) meta = preserveData["metadata"];
        root["metadata"] = meta;
        if (preserveData.contains("properties") && preserveData["properties"].is_object()) {
            json origProps = preserveData["properties"];
            if (props.contains("extra_animation")) origProps["extra_animation"] = props["extra_animation"];
            else origProps.erase("extra_animation");
            props = origProps;
        }
    }
    root["properties"] = props;

    json player = json::object();
    json pm = json::object(); pm["main"] = "models/main.json";
    player["model"] = pm;
    json pa = json::object();
    pa["main"] = "animations/main.animation.json";
    if (hasExtra) pa["extra"] = "animations/extra.animation.json";
    player["animation"] = pa;
    player["animation_controllers"] = json::array();
    json texItem = json::object(); texItem["uv"] = "textures/texture.png";
    player["texture"] = json::array({texItem});
    json filesP = json::object(); filesP["player"] = player;
    root["files"] = filesP;
    res.textFiles["ysm.json"] = root.dump();

    (void)geomIdent;
    applyConversionFidelityTags(res.diagnostics);
    return res;
}

} // namespace ysm2f
