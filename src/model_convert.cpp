// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/model_convert.hpp"
#include "ysm2figura/output.hpp"
#include "ysm2figura/scene_ir.hpp"
#include "ysm2figura/to_bedrock.hpp"
#include "png_io.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <stdexcept>
#include <set>

namespace ysm2f {
namespace {

double clean4(double v) { return std::round(v * 10000.0) / 10000.0; }

std::string lowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string safeIdent(const std::string& raw, const std::string& fallback) {
    std::string out;
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') out.push_back(static_cast<char>(c));
    }
    return out.empty() ? fallback : out;
}

bool readBytes(const std::filesystem::path& p, std::vector<unsigned char>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return true;
}

bool readStr(const std::filesystem::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return true;
}

int nextPow2(int v) {
    int p = 16;
    while (p < v && p < 4096) p <<= 1;
    return p;
}

bool writeTextAt(const std::filesystem::path& p, const std::string& s) { return out::writeText(p, s); }

bool writeBytesAt(const std::filesystem::path& p, const std::vector<unsigned char>& b) { return out::writeBytes(p, b); }

std::vector<unsigned char> makePalettePng(int w, int h) {
    w = nextPow2(w); h = nextPow2(h);
    std::vector<unsigned char> px(static_cast<size_t>(w) * h * 4, 255);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            size_t i = (static_cast<size_t>(y) * w + x) * 4;
            bool cell = ((x / 4) + (y / 4)) % 2 == 0;
            px[i] = static_cast<unsigned char>((x * 255 / std::max(1, w) * 0.6 + (cell ? 60 : 20)));
            px[i + 1] = static_cast<unsigned char>((y * 255 / std::max(1, h) * 0.6 + (cell ? 70 : 25)));
            px[i + 2] = static_cast<unsigned char>((160 + (cell ? 50 : 10)));
            px[i + 3] = 255;
        }
    }
    std::vector<unsigned char> png;
    std::string err;
    if (pngio::encode(w, h, px, png, err)) return png;
    return {};
}

std::vector<std::string> tokenizeJava(const std::string& s) {
    std::vector<std::string> t;
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (std::isspace(c)) { ++i; continue; }
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            size_t nl = s.find('\n', i + 2);
            i = (nl == std::string::npos) ? n : nl + 1;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            size_t e = s.find("*/", i + 2);
            i = (e == std::string::npos) ? n : e + 2;
            continue;
        }
        if (c == '"' || c == '\'') {
            char q = static_cast<char>(c);
            size_t j = i + 1;
            std::string lit;
            while (j < n && s[j] != q) { lit.push_back(s[j]); ++j; }
            i = (j < n) ? j + 1 : j;
            t.push_back(std::string(1, q) + lit + std::string(1, q));
            continue;
        }
        if (std::isalpha(c) || c == '_' || c == '$') {
            size_t j = i + 1;
            while (j < n && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_' || s[j] == '$')) ++j;
            t.push_back(s.substr(i, j - i));
            i = j;
            continue;
        }
        if (std::isdigit(c) || (c == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(s[i + 1])))) {
            size_t j = i + 1;
            while (j < n && (std::isdigit(static_cast<unsigned char>(s[j])) || s[j] == '.' || s[j] == 'e' || s[j] == 'E')) ++j;
            while (j < n && (s[j] == 'f' || s[j] == 'F' || s[j] == 'd' || s[j] == 'D')) ++j;
            t.push_back(s.substr(i, j - i));
            i = j;
            continue;
        }
        t.push_back(std::string(1, s[i]));
        ++i;
    }
    return t;
}

double stripFloatSuffixNum(const std::string& raw) {
    std::string s = raw;
    while (!s.empty() && (s.back() == 'f' || s.back() == 'F' || s.back() == 'd' || s.back() == 'D')) s.pop_back();
    size_t pos = 0;
    double v = std::stod(s, &pos);
    if (pos != s.size()) throw std::runtime_error("bad number");
    return v;
}

bool isNumericTok(const std::string& s) {
    if (s.empty()) return false;
    try { stripFloatSuffixNum(s); return true; } catch (...) { return false; }
}

std::vector<std::vector<std::string>> splitCommaTokens(const std::vector<std::string>& t, size_t beginIdx, size_t endIdx) {
    std::vector<std::vector<std::string>> out;
    std::vector<std::string> cur;
    int depth = 0;
    for (size_t i = beginIdx; i < endIdx && i < t.size(); ++i) {
        if (t[i] == "(" || t[i] == "[" || t[i] == "{") ++depth;
        else if (t[i] == ")" || t[i] == "]" || t[i] == "}") --depth;
        if (t[i] == "," && depth == 0) { out.push_back(cur); cur.clear(); }
        else cur.push_back(t[i]);
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool parseArgNumber(const std::vector<std::string>& sub, double& val) {
    int sgn = 1;
    bool rad = false;
    for (size_t k = 0; k < sub.size(); ++k) if (sub[k] == "toRadians") rad = true;
    for (size_t i = 0; i < sub.size(); ++i) {
        if (i + 2 < sub.size() && sub[i] == "(" && sub[i + 2] == ")") { ++i; ++i; continue; }
        if (sub[i] == "-") { sgn = -sgn; continue; }
        if (sub[i] == "+") continue;
        if (isNumericTok(sub[i])) {
            val = stripFloatSuffixNum(sub[i]) * (rad ? 0.017453292519943295 : 1.0);
            if (sgn < 0) val = -val;
            return true;
        }
    }
    return false;
}

std::vector<std::vector<std::string>> callArgsAt(const std::vector<std::string>& t, size_t nameIdx, size_t& closeIdx) {
    closeIdx = nameIdx;
    if (nameIdx + 1 >= t.size() || t[nameIdx + 1] != "(") return {};
    int depth = 0;
    for (size_t i = nameIdx + 1; i < t.size(); ++i) {
        if (t[i] == "(") ++depth;
        else if (t[i] == ")") {
            --depth;
            if (depth == 0) { closeIdx = i; return splitCommaTokens(t, nameIdx + 2, i); }
        }
    }
    return {};
}

std::string unquoteTok(const std::string& s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') return s.substr(1, s.size() - 2);
    return s;
}

struct JCubeSpec { double x = 0, y = 0, z = 0, w = 1, h = 1, d = 1, inf = 0; int u = 0, v = 0; };
struct JPartSpec {
    std::string varName, parentVar, boneName;
    double px = 0, py = 0, pz = 0, rx = 0, ry = 0, rz = 0;
    std::vector<JCubeSpec> cubes;
};

std::vector<JPartSpec> scanJavaParts(const std::vector<std::string>& t, std::map<std::string, std::string>& outVarToBone) {
    std::vector<JPartSpec> parts;
    std::set<std::string> usedNames;
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i] != "addChild" && t[i] != "addOrReplaceChild") continue;
        size_t closeIdx = i;
        auto args = callArgsAt(t, i, closeIdx);
        if (args.size() < 2 || args[0].empty() || args[0][0].empty() || args[0][0][0] != '"') continue;

        JPartSpec jp;
        jp.varName = "";
        if (i >= 2) {
            if (t[i - 2] == ")") jp.parentVar = "";
            else jp.parentVar = t[i - 2];
        }
        size_t backStart = i > 80 ? i - 80 : 0;
        for (size_t j = i - 1; j >= backStart; --j) {
            if (t[j] == ";" || t[j] == "{" || t[j] == "}") break;
            if (t[j] == "=" && j > 0) { jp.varName = t[j - 1]; break; }
            if (j == 0) break;
        }
        jp.boneName = unquoteTok(args[0][0]);
        if (jp.boneName.empty()) jp.boneName = "bone";
        std::string origName = jp.boneName;
        if (usedNames.count(origName)) {
            int n = 2;
            while (usedNames.count(origName + "_" + std::to_string(n))) ++n;
            jp.boneName = origName + "_" + std::to_string(n);
        }
        usedNames.insert(jp.boneName);

        const auto& b = args[1];
        double curU = 0, curV = 0;
        for (size_t k = 0; k < b.size(); ++k) {
            if ((b[k] == "uv" || b[k] == "texOffs") && k + 1 < b.size() && b[k + 1] == "(") {
                size_t cb = 0; auto ua = callArgsAt(b, k, cb);
                double u = 0, v = 0;
                if (ua.size() >= 2 && parseArgNumber(ua[0], u) && parseArgNumber(ua[1], v)) { curU = u; curV = v; }
                k = cb; continue;
            }
            if ((b[k] == "cuboid" || b[k] == "addBox") && k + 1 < b.size() && b[k + 1] == "(") {
                size_t cb = 0; auto ca = callArgsAt(b, k, cb);
                if (ca.size() >= 6) {
                    double vals[6] = {0, 0, 0, 1, 1, 1};
                    bool okAll = true;
                    for (int m = 0; m < 6; ++m) if (!parseArgNumber(ca[m], vals[m])) okAll = false;
                    if (okAll) {
                        JCubeSpec c;
                        c.x = vals[0]; c.y = vals[1]; c.z = vals[2];
                        c.w = vals[3]; c.h = vals[4]; c.d = vals[5];
                        c.u = static_cast<int>(std::lround(curU)); c.v = static_cast<int>(std::lround(curV));
                        jp.cubes.push_back(c);
                    }
                }
                k = cb; continue;
            }
        }

        for (size_t ai = 2; ai < args.size(); ++ai) {
            const auto& tr = args[ai];
            for (size_t k = 0; k < tr.size(); ++k) {
                if (tr[k] != "pivot" && tr[k] != "of" && tr[k] != "offset" && tr[k] != "offsetAndRotation") continue;
                size_t cb = 0; auto ta = callArgsAt(tr, k, cb);
                if (ta.size() >= 3) {
                    double v[6] = {0, 0, 0, 0, 0, 0};
                    for (size_t m = 0; m < ta.size() && m < 6; ++m) parseArgNumber(ta[m], v[m]);
                    jp.px = v[0]; jp.py = v[1]; jp.pz = v[2];
                    if (ta.size() >= 6) { jp.rx = v[3]; jp.ry = v[4]; jp.rz = v[5]; }
                    k = tr.size();
                }
                break;
            }
        }
        if (jp.boneName.empty()) jp.boneName = "bone";
        if (!jp.varName.empty()) outVarToBone[jp.varName] = jp.boneName;
        parts.push_back(jp);
    }
    return parts;
}

json assembleJavaBedrock(const std::vector<JPartSpec>& parts, const std::map<std::string, std::string>& varToBone,
                         const std::string& modelName, int texW, int texH) {
    std::map<std::string, std::string> parentOf;
    std::set<std::string> boneNames;
    for (const auto& p : parts) boneNames.insert(p.boneName);
    for (const auto& p : parts) {
        std::string par;
        if (!p.parentVar.empty()) {
            if (varToBone.count(p.parentVar)) par = varToBone.at(p.parentVar);
            else if (boneNames.count(p.parentVar)) par = p.parentVar;
        }
        if (par == p.boneName) par = "";
        parentOf[p.boneName] = par;
    }

    std::map<std::string, json> memoPiv;
    std::set<std::string> visiting;
    std::function<json(const std::string&)> calcPiv = [&](const std::string& bn) -> json {
        if (memoPiv.count(bn)) return memoPiv[bn];
        if (visiting.count(bn)) return json::array({0.0, 0.0, 0.0});
        visiting.insert(bn);
        const JPartSpec* part = nullptr;
        for (const auto& p : parts) if (p.boneName == bn) { part = &p; break; }
        double px = part ? part->px : 0, py = part ? part->py : 0, pz = part ? part->pz : 0;
        json out;
        if (part && !parentOf[bn].empty()) {
            json pp = calcPiv(parentOf[bn]);
            out = json::array({clean4(pp[0].get<double>() + px), clean4(pp[1].get<double>() + py), clean4(pp[2].get<double>() + pz)});
        } else {
            out = json::array({clean4(px), clean4(py), clean4(pz)});
        }
        visiting.erase(bn);
        memoPiv[bn] = out;
        return out;
    };

    json bones = json::array();
    for (const auto& p : parts) {
        json piv = calcPiv(p.boneName);
        double p0 = piv[0].get<double>(), p1 = piv[1].get<double>(), p2 = piv[2].get<double>();
        json b = json::object();
        b["name"] = p.boneName;
        if (!parentOf[p.boneName].empty()) b["parent"] = parentOf[p.boneName];
        b["pivot"] = piv;
        double rdeg[3] = {-p.rx * 57.29577951308232, -p.ry * 57.29577951308232, p.rz * 57.29577951308232};
        if (std::abs(rdeg[0]) > 1e-4 || std::abs(rdeg[1]) > 1e-4 || std::abs(rdeg[2]) > 1e-4)
            b["rotation"] = json::array({clean4(rdeg[0]), clean4(rdeg[1]), clean4(rdeg[2])});
        json cubes = json::array();
        for (const auto& c : p.cubes) {
            if (c.w <= 0 || c.h <= 0 || c.d <= 0) continue;
            json cj = json::object();
            cj["origin"] = json::array({clean4(p0 - (c.x + c.w)), clean4(p1 - (c.y + c.h)), clean4(p2 + c.z)});
            cj["size"] = json::array({clean4(c.w), clean4(c.h), clean4(c.d)});
            cj["uv"] = json::array({c.u, c.v});
            if (std::abs(c.inf) > 1e-6) cj["inflate"] = clean4(c.inf);
            cubes.push_back(cj);
        }
        if (!cubes.empty()) b["cubes"] = cubes;
        bones.push_back(b);
    }

    json desc = json::object();
    desc["identifier"] = "geometry." + modelName;
    desc["texture_width"] = texW > 0 ? texW : 64;
    desc["texture_height"] = texH > 0 ? texH : 64;
    desc["visible_bounds_width"] = 3.0;
    desc["visible_bounds_height"] = 4.0;
    desc["visible_bounds_offset"] = json::array({0.0, 1.6, 0.0});
    json g = json::object();
    g["description"] = desc;
    g["bones"] = bones;
    return json{{"format_version", "1.12.0"}, {"minecraft:geometry", json::array({g})}};
}

void scanJavaTexDims(const std::string& src, int& texW, int& texH) {
    auto t = tokenizeJava(src);
    for (size_t i = 0; i + 3 < t.size(); ++i) {
        if (t[i] == "TexturedModelData" && t[i + 1] == "." && t[i + 2] == "of") {
            size_t cb = 0; auto args = callArgsAt(t, i + 2, cb);
            if (args.size() >= 3) {
                double w = 0, h = 0;
                if (parseArgNumber(args[args.size() - 2], w) && parseArgNumber(args.back(), h) && w >= 4 && h >= 4) {
                    texW = static_cast<int>(w); texH = static_cast<int>(h);
                }
            }
        }
    }
}

json localBonesOf(const json& j) {
    if (j.is_array()) return j.empty() ? json() : localBonesOf(j[0]);
    if (!j.is_object()) return json();
    if (j.contains("minecraft:geometry") && j["minecraft:geometry"].is_array() && !j["minecraft:geometry"].empty())
        return localBonesOf(j["minecraft:geometry"][0]);
    if (j.contains("bones") && j["bones"].is_array()) return j["bones"];
    if (j.contains("geometry") && j["geometry"].is_object()) { json b = localBonesOf(j["geometry"]); if (b.is_array()) return b; }
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (it.key().rfind("geometry.", 0) == 0 && it.value().is_object()) { json b = localBonesOf(it.value()); if (b.is_array()) return b; }
    }
    return json();
}

json localDescOf(const json& j) {
    if (j.is_array()) return j.empty() ? json::object() : localDescOf(j[0]);
    if (!j.is_object()) return json::object();
    if (j.contains("minecraft:geometry") && j["minecraft:geometry"].is_array() && !j["minecraft:geometry"].empty())
        return localDescOf(j["minecraft:geometry"][0]);
    if (j.contains("description") && j["description"].is_object()) return j["description"];
    if (j.contains("geometry") && j["geometry"].is_object()) { json d = localDescOf(j["geometry"]); if (!d.empty()) return d; }
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (it.key().rfind("geometry.", 0) == 0 && it.value().is_object()) {
            json d = localDescOf(it.value());
            if (!d.empty()) return d;
        }
    }
    return json::object();
}

} // namespace

json parseJavaEntityToBedrock(const std::string& javaSource, const std::string& modelName,
                              int& outTexW, int& outTexH, std::vector<Diagnostic>& diags) {
    std::vector<std::string> t = tokenizeJava(javaSource);
    std::map<std::string, std::string> varMap;
    auto parts = scanJavaParts(t, varMap);
    outTexW = 64; outTexH = 64;
    scanJavaTexDims(javaSource, outTexW, outTexH);
    if (parts.empty()) {
        diags.push_back({Severity::Error, "model", "no Java ModelPartBuilder/CubeListBuilder addChild cuboids found", {}, {}});
        return json();
    }
    return assembleJavaBedrock(parts, varMap, modelName, outTexW, outTexH);
}

json normalizeBedrockGeometryDoc(const json& input, const std::string& modelName) {
    json bones = localBonesOf(input);
    if (!bones.is_array()) bones = json::array();
    json desc = localDescOf(input);
    if (!desc.is_object()) desc = json::object();
    if (!desc.contains("identifier")) desc["identifier"] = "geometry." + modelName;
    if (!desc.contains("texture_width")) desc["texture_width"] = 64;
    if (!desc.contains("texture_height")) desc["texture_height"] = 64;
    json g = json::object();
    g["description"] = desc;
    g["bones"] = bones;
    return json{{"format_version", "1.12.0"}, {"minecraft:geometry", json::array({g})}};
}

bool convertGenericModel(const std::filesystem::path& input, const std::filesystem::path& out,
                         const ModelConvertOptions& options, std::vector<Diagnostic>& diags) {
    std::error_code ec;
    std::filesystem::path file = input;
    if (std::filesystem::is_directory(input, ec)) {
        std::vector<std::filesystem::path> cands;
        for (const auto& e : std::filesystem::directory_iterator(input, ec)) if (e.is_regular_file()) cands.push_back(e.path());
        std::sort(cands.begin(), cands.end());
        file.clear();
        auto score = [](const std::filesystem::path& p) {
            std::string ext = lowerStr(p.extension().string());
            if (ext == ".java") return 0;
            if (ext == ".bbmodel") return 1;
            if (ext == ".json") return 2;
            return 9;
        };
        int best = 99;
        for (const auto& c : cands) {
            int s = score(c);
            if (s == 9) continue;
            if (lowerStr(c.filename().string()) == "ysm.json" || lowerStr(c.filename().string()) == "pack.json" || lowerStr(c.filename().string()) == "avatar.json") continue;
            if (s < best) { best = s; file = c; }
        }
        if (file.empty()) { diags.push_back({Severity::Error, "model", "no supported model file (.java/.json/.geo.json/.bbmodel) in folder", {}, {}}); return false; }
    }
    if (!std::filesystem::exists(file, ec)) { diags.push_back({Severity::Error, "model", "input not found: " + pathToUtf8(file), {}, {}}); return false; }

    std::string modelName = safeIdent(options.modelName.empty() ? file.stem().string() : options.modelName, "model");
    json geomDoc;
    std::vector<unsigned char> texBytes;

    std::string ext = lowerStr(file.extension().string());
    if (ext == ".java") {
        std::string src;
        if (!readStr(file, src)) { diags.push_back({Severity::Error, "model", "cannot read java file", {}, {}}); return false; }
        int tw = 64, th = 64;
        geomDoc = parseJavaEntityToBedrock(src, modelName, tw, th, diags);
        if (!geomDoc.is_object()) return false;
    } else if (ext == ".bbmodel") {
        std::string txt; if (!readStr(file, txt)) return false;
        json bb;
        try { bb = json::parse(txt); } catch (const std::exception& e) { diags.push_back({Severity::Error, "model", std::string("invalid bbmodel: ") + e.what(), {}, {}}); return false; }
        BedrockExportOptions bopts; bopts.liftRotatedCubes = false; bopts.extractTextures = true; bopts.identifierOverride = "geometry." + modelName;
        bopts.sourceDir = file.parent_path();
        auto br = BedrockExporter().convert(bb, bopts);
        diags.insert(diags.end(), br.diagnostics.begin(), br.diagnostics.end());
        if (!br.ok()) return false;
        geomDoc = br.geometry;
        if (!br.textures.empty()) texBytes = br.textures[0].second;
    } else {
        std::string txt; if (!readStr(file, txt)) return false;
        json j;
        try { j = json::parse(txt); } catch (const std::exception& e) { diags.push_back({Severity::Error, "model", std::string("invalid json: ") + e.what(), {}, {}}); return false; }
        json b = localBonesOf(j);
        if (!b.is_array() || b.empty()) { diags.push_back({Severity::Error, "model", "JSON does not contain Bedrock bones/minecraft:geometry", {}, {}}); return false; }
        geomDoc = normalizeBedrockGeometryDoc(j, modelName);
    }

    if (!options.texturePath.empty()) readBytes(utf8Path(options.texturePath), texBytes);
    if (texBytes.empty() && ext != ".bbmodel") {
        auto dir = file.parent_path();
        for (const auto& cand : {dir / (file.stem().string() + ".png"), dir / "texture.png", dir / "textures" / "texture.png"}) {
            if (std::filesystem::exists(cand) && readBytes(cand, texBytes)) break;
            texBytes.clear();
        }
    }

    json& desc = geomDoc["minecraft:geometry"][0]["description"];
    if (!texBytes.empty()) {
        int pw = 0, ph = 0; std::vector<unsigned char> rgba; std::string perr;
        if (pngio::decode(texBytes, pw, ph, rgba, perr) && pw > 0 && ph > 0) {
            desc["texture_width"] = pw; desc["texture_height"] = ph;
        }
    } else {
        int tw = desc.value("texture_width", 64), th = desc.value("texture_height", 64);
        texBytes = makePalettePng(tw, th);
    }

    scene_ir::Scene scene = scene_ir::fromBedrockBridge(geomDoc, json::object(), json(), json(), modelName, modelName, texBytes);

    std::string target = lowerStr(options.target);
    if (target == "ysm") return scene_ir::writeToYsmProject(scene, out, diags);
    if (target == "fig" || target == "figura") return scene_ir::writeToFiguraAvatar(scene, out, diags);
    if (target == "bedrock" || target == "be" || target == "json") {
        const json outGeom = scene_ir::toBedrockGeometryJson(scene);
        bool ok = true;
        if (out.extension() == ".json") {
            ok = writeTextAt(out, outGeom.dump(2));
            if (!scene.material.texturePng.empty()) ok = writeBytesAt(out.parent_path() / "texture.png", scene.material.texturePng) && ok;
        } else {
            ok = writeTextAt(out / (modelName + ".geo.json"), outGeom.dump(2));
            if (!scene.material.texturePng.empty()) ok = writeBytesAt(out / "textures" / "texture.png", scene.material.texturePng) && ok;
        }
        return ok;
    }
    diags.push_back({Severity::Error, "model", "unknown target format: " + options.target + " (expected ysm, fig or bedrock)", {}, {}});
    return false;
}

} // namespace ysm2f
