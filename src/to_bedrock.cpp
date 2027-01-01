// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/to_bedrock.hpp"
#include "ysm2figura/poly_mesh.hpp"
#include "ysm2figura/path_safety.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <functional>
#include <map>
#include <set>

namespace ysm2f {

namespace {

constexpr double kEps = 1e-6;

double cleanNum(double v) {
    if (!std::isfinite(v)) return 0.0;
    double r = std::round(v * 100000.0) / 100000.0;
    if (std::abs(r - std::round(r)) < 1e-9) return std::round(r);
    if (std::abs(r) < 1e-9) return 0.0;
    return r;
}

bool readArr3(const json& j, double& a, double& b, double& c) {
    if (!j.is_array() || j.size() < 3) return false;
    if (!j[0].is_number() || !j[1].is_number() || !j[2].is_number()) return false;
    a = j[0].get<double>(); b = j[1].get<double>(); c = j[2].get<double>();
    return true;
}

bool isZero3(double a, double b, double c) {
    return std::abs(a) < kEps && std::abs(b) < kEps && std::abs(c) < kEps;
}

// Invert our forward Blockbench internal mirror mapping (geometry.cpp):
//   bb origin = [-piv.x, piv.y, piv.z], bb rotation = [-rx, -ry, rz]
std::vector<double> invRotation(const json& elem) {
    double x = 0, y = 0, z = 0;
    if (elem.is_object() && elem.contains("rotation")) readArr3(elem["rotation"], x, y, z);
    return {cleanNum(-x), cleanNum(-y), cleanNum(z)};
}

std::vector<double> invPivot(const json& elem) {
    double x = 0, y = 0, z = 0;
    if (elem.is_object() && elem.contains("origin")) readArr3(elem["origin"], x, y, z);
    return {cleanNum(-x), cleanNum(y), cleanNum(z)};
}

std::vector<unsigned char> base64Decode(const std::string& in) {
    static const int8_t table[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
        -1,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    std::vector<unsigned char> out;
    uint32_t val = 0;
    int bits = -8;
    for (unsigned char ch : in) {
        if (ch == '=') break;
        int8_t d = table[ch];
        if (d == -1) continue; // ignore whitespace
        if (d < 0) continue;
        val = (val << 6) | static_cast<uint32_t>(d);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<unsigned char>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

bool isPng(const std::vector<unsigned char>& b) {
    return b.size() >= 24 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G';
}

std::string safeFileStem(std::string s) {
    for (char& c : s) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u < 32 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '_';
    }
    while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();
    if (s.empty()) s = "texture";
    if (s.size() >= 4) {
        std::string tail = s.substr(s.size() - 4);
        std::transform(tail.begin(), tail.end(), tail.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (tail == ".png") s.resize(s.size() - 4);
    }
    return s;
}

const std::vector<std::string>& faceNames() {
    static const std::vector<std::string> names = {"north", "south", "east", "west", "up", "down"};
    return names;
}

json convertFaceUv(const json& face, const std::string& faceName) {
    if (!face.is_object() || !face.contains("uv") || !face["uv"].is_array() || face["uv"].size() < 4) return json();
    if (!face["uv"][0].is_number() || !face["uv"][1].is_number() || !face["uv"][2].is_number() || !face["uv"][3].is_number())
        return json();
    double u0 = 0, v0 = 0, du = 0, dv = 0;
    if (faceName == "up" || faceName == "down") {
        // Forward conversion emitted [u0+du, v0+dv, u0, v0] for up/down (Blockbench parseCube).
        u0 = face["uv"][2].get<double>(); v0 = face["uv"][3].get<double>();
        du = face["uv"][0].get<double>() - u0; dv = face["uv"][1].get<double>() - v0;
    } else {
        u0 = face["uv"][0].get<double>(); v0 = face["uv"][1].get<double>();
        du = face["uv"][2].get<double>() - u0; dv = face["uv"][3].get<double>() - v0;
    }
    return json{{"uv", {cleanNum(u0), cleanNum(v0)}}, {"uv_size", {cleanNum(du), cleanNum(dv)}}};
}

} // namespace

BedrockExportResult BedrockExporter::convert(const json& bbmodel, const BedrockExportOptions& options) const {
    BedrockExportResult result;
    result.geometry = json::object();
    if (!bbmodel.is_object()) {
        result.diagnostics.push_back({Severity::Error, "to_bedrock", "input is not a .bbmodel JSON object", {}, {}});
        applyConversionFidelityTags(result.diagnostics);
    return result;
    }
    if (!bbmodel.contains("elements") || !bbmodel["elements"].is_array() || !bbmodel.contains("outliner") || !bbmodel["outliner"].is_array()) {
        result.diagnostics.push_back({Severity::Error, "to_bedrock", "bbmodel is missing elements/outliner arrays", {}, {}});
        applyConversionFidelityTags(result.diagnostics);
    return result;
    }

    const bool hasTexturesArray = bbmodel.contains("textures") && bbmodel["textures"].is_array() && !bbmodel["textures"].empty();

    std::map<std::string, json> elementsByUuid;
    for (const auto& e : bbmodel["elements"]) {
        if (e.is_object() && e.contains("uuid") && e["uuid"].is_string()) elementsByUuid[e["uuid"].get<std::string>()] = e;
    }

    std::string identifier = options.identifierOverride;
    if (identifier.empty() && bbmodel.contains("model_identifier") && bbmodel["model_identifier"].is_string())
        identifier = bbmodel["model_identifier"].get<std::string>();
    if (identifier.empty() || identifier == "geometry.unknown") {
        std::string nm = bbmodel.value("name", std::string("main"));
        identifier = nm.rfind("geometry.", 0) == 0 ? nm : ("geometry." + nm);
    }

    int texW = 0, texH = 0;
    if (bbmodel.contains("resolution") && bbmodel["resolution"].is_object()) {
        texW = bbmodel["resolution"].value("width", 0);
        texH = bbmodel["resolution"].value("height", 0);
    }
    if ((texW <= 0 || texH <= 0) && hasTexturesArray) {
        const auto& t0 = bbmodel["textures"][0];
        if (texW <= 0) texW = t0.value("uv_width", t0.value("width", 64));
        if (texH <= 0) texH = t0.value("uv_height", t0.value("height", 64));
    }
    if (texW <= 0) texW = 64;
    if (texH <= 0) texH = 64;

    json bones = json::array();
    std::map<std::string, int> nameCounts;
    std::set<std::string> emittedElementUuids;
    int skippedMeshCount = 0;
    int skippedMissingCubeCount = 0;

    auto makeUniqueBoneName = [&](const std::string& raw, std::string& outName) {
        std::string base = raw.empty() ? "bone" : raw;
        int& c = nameCounts[base];
        ++c;
        if (c == 1) { outName = base; return; }
        outName = base + "_" + std::to_string(c);
        result.diagnostics.push_back({Severity::Warning, "to_bedrock", "duplicate bone/group name '" + base + "' renamed to '" + outName + "'", {}, {}});
    };

    auto buildCubeJson = [&](const json& e, bool omitRotPivot = false) -> json {
        double fx = 0, fy = 0, fz = 0, tx = 0, ty = 0, tz = 0;
        if (!readArr3(e.value("from", json()), fx, fy, fz) || !readArr3(e.value("to", json()), tx, ty, tz))
            return json();
        double sx = tx - fx, sy = ty - fy, sz = tz - fz;
        json out = json::object();
        // Forward: from_bb = [-(ox+sx), oy, oz], size = [sx,sy,sz] -> inverse ox = -(from_bb.x + sx).
        out["origin"] = {cleanNum(-(fx + sx)), cleanNum(fy), cleanNum(fz)};
        out["size"] = {cleanNum(sx), cleanNum(sy), cleanNum(sz)};
        if (!omitRotPivot) {
            auto rot = invRotation(e);
            if (!isZero3(rot[0], rot[1], rot[2])) out["rotation"] = rot;
            auto piv = invPivot(e);
            if (e.contains("origin") && (e.contains("rotation") || !isZero3(piv[0], piv[1], piv[2]))) out["pivot"] = piv;
        }
        if (e.contains("inflate") && e["inflate"].is_number() && std::abs(e["inflate"].get<double>()) > kEps)
            out["inflate"] = cleanNum(e["inflate"].get<double>());

        json srcFaces = e.value("faces", json::object());
        json uvObj = json::object();
        if (srcFaces.is_object()) {
            for (const auto& fn : faceNames()) {
                if (!srcFaces.contains(fn) || !srcFaces[fn].is_object()) continue;
                const auto& f = srcFaces[fn];
                // Skip faces with an explicit null texture when the model has textures; they are hidden faces.
                if (hasTexturesArray && f.contains("texture") && f["texture"].is_null()) continue;
                json cuv = convertFaceUv(f, fn);
                if (cuv.is_object() && !cuv.empty()) uvObj[fn] = cuv;
            }
        }
        if (uvObj.empty()) {
            out["uv"] = {0, 0}; // placeholder box UV when no face UVs were present
        } else {
            out["uv"] = uvObj;
        }
        return out;
    };

    const bool polyMeshMode = (options.formatVersion == "1.8.0");

    auto cubeJsonToPolys = [&](const json& cj, std::vector<PmFace>& outPolys) {
        double ox = 0, oy = 0, oz = 0, sx = 0, sy = 0, sz = 0;
        if (!readArr3(cj.value("origin", json()), ox, oy, oz) || !readArr3(cj.value("size", json()), sx, sy, sz)) return;
        const double inf = cj.value("inflate", 0.0);
        std::map<std::string, std::array<double, 4>> rects;
        const json uv = cj.value("uv", json());
        if (uv.is_object()) {
            for (const auto& fn : faceNames()) {
                if (!uv.contains(fn) || !uv[fn].is_object()) continue;
                const auto& f = uv[fn];
                double u0 = 0, v0 = 0, du = 0, dv = 0;
                const json uvp = f.value("uv", json());
                const json usp = f.value("uv_size", json());
                if (uvp.is_array() && uvp.size() >= 2 && uvp[0].is_number() && uvp[1].is_number()) {
                    u0 = uvp[0].get<double>(); v0 = uvp[1].get<double>();
                }
                if (usp.is_array() && usp.size() >= 2 && usp[0].is_number() && usp[1].is_number()) {
                    du = usp[0].get<double>(); dv = usp[1].get<double>();
                }
                rects[fn] = {u0, v0, du, dv};
            }
        } else {
            const double u0 = (uv.is_array() && uv.size() >= 2 && uv[0].is_number()) ? uv[0].get<double>() : 0.0;
            const double v0 = (uv.is_array() && uv.size() >= 2 && uv[1].is_number()) ? uv[1].get<double>() : 0.0;
            const double xs = std::max(1.0, std::round(std::abs(sx)));
            const double ys = std::max(1.0, std::round(std::abs(sy)));
            const double zs = std::max(1.0, std::round(std::abs(sz)));
            rects["east"] = {u0, v0 + zs, zs, ys};
            rects["north"] = {u0 + zs, v0 + zs, xs, ys};
            rects["west"] = {u0 + zs + xs, v0 + zs, zs, ys};
            rects["south"] = {u0 + 2 * zs + xs, v0 + zs, xs, ys};
            rects["up"] = {u0 + zs, v0, xs, zs};
            rects["down"] = {u0 + zs + xs, v0, xs, zs};
        }
        std::vector<PmFace> cf;
        pmAppendCubePolys(cf, ox - inf, oy - inf, oz - inf, sx + 2 * inf, sy + 2 * inf, sz + 2 * inf, rects, false);
        if (cj.contains("rotation") && cj["rotation"].is_array() && cj["rotation"].size() >= 3) {
            const auto rv = cj["rotation"];
            std::array<double, 3> rot{rv[0].get<double>(), rv[1].get<double>(), rv[2].get<double>()};
            std::array<double, 3> piv{ox, oy, oz};
            if (cj.contains("pivot") && cj["pivot"].is_array() && cj["pivot"].size() >= 3)
                piv = {cj["pivot"][0].get<double>(), cj["pivot"][1].get<double>(), cj["pivot"][2].get<double>()};
            if (!isZero3(rot[0], rot[1], rot[2]))
                for (auto& f : cf) for (auto& c : f) pmRotateEuler(c.x, c.y, c.z, rot, piv);
        }
        for (auto& f : cf) outPolys.push_back(std::move(f));
    };

    auto meshElementToPolys = [&](const json& e, std::vector<PmFace>& outPolys) {
        std::map<std::string, std::array<double, 3>> vpos;
        if (e.contains("vertices") && e["vertices"].is_object()) {
            for (auto it = e["vertices"].begin(); it != e["vertices"].end(); ++it) {
                double bx = 0, by = 0, bz = 0;
                if (!readArr3(it.value(), bx, by, bz)) continue;
                double px = -bx, py = by, pz = bz; // Blockbench -> Bedrock x mirror (matches cube inverse)
                const auto rotA = invRotation(e), pivA = invPivot(e);
                if (!isZero3(rotA[0], rotA[1], rotA[2]))
                    pmRotateEuler(px, py, pz, {rotA[0], rotA[1], rotA[2]}, {pivA[0], pivA[1], pivA[2]});
                vpos[it.key()] = {pmClean(px), pmClean(py), pmClean(pz)};
            }
        }
        if (!e.contains("faces") || !e["faces"].is_object()) return;
        for (auto fit = e["faces"].begin(); fit != e["faces"].end(); ++fit) {
            const auto& f = fit.value();
            if (!f.is_object()) continue;
            if (hasTexturesArray && f.contains("texture") && f["texture"].is_null()) continue;
            const json vl = f.value("vertices", json());
            if (!vl.is_array() || vl.size() < 3) continue;
            PmFace pf;
            for (size_t vi = 0; vi < vl.size(); ++vi) {
                if (!vl[vi].is_string()) continue;
                const std::string vid = vl[vi].get<std::string>();
                auto vp = vpos.find(vid);
                if (vp == vpos.end()) continue;
                double u = 0, v = 0;
                const json fu = f.value("uv", json());
                if (fu.is_object() && fu.contains(vid) && fu[vid].is_array() && fu[vid].size() >= 2) {
                    if (fu[vid][0].is_number()) u = fu[vid][0].get<double>();
                    if (fu[vid][1].is_number()) v = fu[vid][1].get<double>();
                } else if (fu.is_array() && vi < fu.size() && fu[vi].is_array() && fu[vi].size() >= 2) {
                    if (fu[vi][0].is_number()) u = fu[vi][0].get<double>();
                    if (fu[vi][1].is_number()) v = fu[vi][1].get<double>();
                }
                pf.push_back({vp->second[0], vp->second[1], vp->second[2], u, v});
            }
            if (pf.size() < 3) continue;
            // x-mirror flips handedness; reversing corners restores outward winding with UV pairs intact.
            std::reverse(pf.begin(), pf.end());
            outPolys.push_back(std::move(pf));
        }
    };

    std::function<void(const json&, const std::string&)> addGroup =
        [&](const json& g, const std::string& parentName) {
            if (!g.is_object()) return;
            if (g.value("export", true) == false) return;
            std::string bname;
            makeUniqueBoneName(g.value("name", std::string("bone")), bname);
            json bone = json::object();
            bone["name"] = bname;
            if (!parentName.empty()) bone["parent"] = parentName;
            auto piv = invPivot(g);
            bone["pivot"] = piv;
            auto rot = invRotation(g);
            if (!isZero3(rot[0], rot[1], rot[2])) bone["rotation"] = rot;
            json myCubes = json::array();
            std::vector<PmFace> myPolys;
            json helperBones = json::array();
            int localIdx = 0;

            if (g.contains("children") && g["children"].is_array()) {
                for (const auto& child : g["children"]) {
                    if (child.is_string()) {
                        const std::string uuid = child.get<std::string>();
                        auto it = elementsByUuid.find(uuid);
                        if (it == elementsByUuid.end()) continue;
                        const json& e = it->second;
                        std::string type = e.value("type", std::string("cube"));
                        if (type != "cube") {
                            if (polyMeshMode && type == "mesh") { meshElementToPolys(e, myPolys); emittedElementUuids.insert(uuid); }
                            else if (type == "mesh") ++skippedMeshCount;
                            continue;
                        }
                        emittedElementUuids.insert(uuid);
                        int thisIdx = localIdx++;
                        // Legacy Bedrock / skin-pack geometry does not reliably rotate cubes (especially
                        // multi-axis or non-grid angles); bone rotation works. Lift non-zero cube rotation
                        // onto a helper child bone around the same pivot (origin/size stay unchanged).
                        auto crot = invRotation(e);
                        if (options.liftRotatedCubes && !isZero3(crot[0], crot[1], crot[2])) {
                            json cj = buildCubeJson(e, true);
                            if (!cj.is_null() && !cj.empty()) {
                                std::string rawHelper = bname + "__cube_" + std::to_string(thisIdx);
                                std::string helperName;
                                makeUniqueBoneName(rawHelper, helperName);
                                helperBones.push_back(json{
                                    {"name", helperName}, {"parent", bname},
                                    {"pivot", invPivot(e)}, {"rotation", crot},
                                    {"cubes", json::array({cj})}
                                });
                                continue;
                            }
                        }
                        json cj = buildCubeJson(e);
                        if (!cj.is_null() && !cj.empty()) myCubes.push_back(cj);
                        else ++skippedMissingCubeCount;
                    }
                }
            }
            if (polyMeshMode) {
                for (const auto& cj : myCubes) cubeJsonToPolys(cj, myPolys);
                if (!myPolys.empty()) bone["poly_mesh"] = buildPolyMeshJson(myPolys, texW, texH, true);
            } else if (!myCubes.empty()) bone["cubes"] = myCubes;
            bones.push_back(bone);
            for (auto hb : helperBones) {
                if (polyMeshMode && hb.contains("cubes")) {
                    std::vector<PmFace> hf;
                    for (const auto& cj : hb["cubes"]) cubeJsonToPolys(cj, hf);
                    hb.erase("cubes");
                    if (!hf.empty()) hb["poly_mesh"] = buildPolyMeshJson(hf, texW, texH, true);
                }
                bones.push_back(hb);
            }

            if (g.contains("children") && g["children"].is_array()) {
                for (const auto& child : g["children"]) {
                    if (child.is_object()) addGroup(child, bname);
                }
            }
        };

    for (const auto& item : bbmodel["outliner"]) {
        if (item.is_object()) addGroup(item, "");
        else if (item.is_string()) {
            // Loose root-level element: wrap under a root bone once.
            const std::string uuid = item.get<std::string>();
            auto it = elementsByUuid.find(uuid);
            if (it != elementsByUuid.end() && it->second.value("type", std::string("cube")) == "cube") {
                std::string bname; makeUniqueBoneName("__root", bname);
                emittedElementUuids.insert(uuid);
                bones.push_back(json{{"name", bname}, {"pivot", {0, 0, 0}}, {"cubes", json::array({buildCubeJson(it->second)})}});
            }
        }
    }

    // Any cube elements not referenced by the outliner: attach them under a fallback bone so nothing is lost.
    json loose = json::array();
    std::vector<PmFace> loosePolys;
    for (const auto& e : bbmodel["elements"]) {
        if (!e.is_object() || !e.contains("uuid") || !e["uuid"].is_string()) continue;
        const std::string uuid = e["uuid"].get<std::string>();
        if (emittedElementUuids.count(uuid)) continue;
        std::string type = e.value("type", std::string("cube"));
        if (type != "cube") {
            if (polyMeshMode && type == "mesh") { meshElementToPolys(e, loosePolys); emittedElementUuids.insert(uuid); }
            else if (type == "mesh") ++skippedMeshCount;
            continue;
        }
        emittedElementUuids.insert(uuid);
        json cj = buildCubeJson(e);
        if (!cj.is_null() && !cj.empty()) {
            if (polyMeshMode) cubeJsonToPolys(cj, loosePolys); else loose.push_back(cj);
        }
    }
    if (!loose.empty() || !loosePolys.empty()) {
        std::string bname; makeUniqueBoneName("__unassigned", bname);
        result.diagnostics.push_back({Severity::Warning, "to_bedrock", "some elements were not referenced in outliner; attached to bone '" + bname + "'", {}, {}});
        json lb = json{{"name", bname}, {"pivot", {0, 0, 0}}};
        if (!loosePolys.empty()) lb["poly_mesh"] = buildPolyMeshJson(loosePolys, texW, texH, true);
        else lb["cubes"] = loose;
        bones.push_back(lb);
    }

    if (skippedMeshCount > 0) {
        result.diagnostics.push_back({Severity::Warning, "to_bedrock", std::to_string(skippedMeshCount) + " mesh element(s) cannot be represented in Bedrock 1.12.0 cube geometry and were skipped", {}, {}});
    }
    if (skippedMissingCubeCount > 0) {
        result.diagnostics.push_back({Severity::Warning, "to_bedrock", std::to_string(skippedMissingCubeCount) + " invalid cube element(s) skipped", {}, {}});
    }

    // Bedrock allows bones without cubes (pivot-only locator bones); omit cubes key when empty (schema-legal).
    if (polyMeshMode) {
        // Bedrock 1.8.0 legacy keyed layout with poly_mesh bone payloads (bones/texturewidth/textureheight).
        json inner = {{"texturewidth", texW}, {"textureheight", texH}, {"bones", bones}};
        result.geometry = json{{"format_version", "1.8.0"}, {identifier, inner}};
    } else if (options.legacyFormat || options.formatVersion == "1.11.0") {
        // Legacy Bedrock / Persona skin-pack geometry: top-level "<identifier>": { texturewidth, ... , bones }.
        json inner = {
            {"identifier", identifier}, {"texturewidth", texW}, {"textureheight", texH},
            {"visible_bounds_width", 2}, {"visible_bounds_height", 2}, {"visible_bounds_offset", {0, 1, 0}},
            {"bones", bones}
        };
        result.geometry = json{{"format_version", "1.11.0"}, {identifier, inner}};
    } else {
        json geoObj = {
            {"description", {{"identifier", identifier}, {"texture_width", texW}, {"texture_height", texH}}},
            {"bones", bones}
        };
        result.geometry = json{{"format_version", options.formatVersion}, {"minecraft:geometry", json::array({geoObj})}};
    }

    if (options.extractTextures && hasTexturesArray) {
        std::set<std::string> usedNames;
        int idx = 0;
        for (const auto& t : bbmodel["textures"]) {
            ++idx;
            if (!t.is_object()) continue;
            std::string name = t.value("name", std::string("texture_" + std::to_string(idx)));
            std::vector<unsigned char> bytes;
            std::string rawTexPath;
            bool embeddedHandled = false, blockedTex = false;
            if (t.contains("source") && t["source"].is_string()) {
                std::string src = t["source"].get<std::string>();
                auto comma = src.find(',');
                if (src.rfind("data:", 0) == 0 && comma != std::string::npos) {
                    bytes = base64Decode(src.substr(comma + 1));
                    embeddedHandled = true;
                } else if (!src.empty()) rawTexPath = src;
            } else if (t.contains("relative_path") && t["relative_path"].is_string()) {
                rawTexPath = t["relative_path"].get<std::string>();
            }
            if (!embeddedHandled && !rawTexPath.empty()) {
                if (options.sourceDir.empty() && !options.allowExternalTextures) {
                    result.diagnostics.push_back({Severity::Error, "to_bedrock.path",
                        "external texture reference cannot be resolved safely: sourceDir is empty (refusing CWD fallback)", {}, {}});
                    blockedTex = true;
                }
                const std::filesystem::path baseDir = options.sourceDir;
                std::string norm = rawTexPath;
                std::replace(norm.begin(), norm.end(), '\\', '/');
                const bool absOrDrive = norm.front() == '/' || (norm.size() >= 2 && std::isalpha(static_cast<unsigned char>(norm[0])) && norm[1] == ':');
                std::filesystem::path chosen = utf8Path(rawTexPath).is_absolute() ? utf8Path(rawTexPath) : (baseDir / utf8Path(rawTexPath));
                if (!options.allowExternalTextures) {
                    bool bad = rawTexPath.find('\0') != std::string::npos || absOrDrive || utf8Path(rawTexPath).is_absolute() || !isPathWithin(baseDir, chosen);
                    if (bad) {
                        Diagnostic d;
                        d.severity = Severity::Error; d.stage = "to_bedrock.path";
                        d.message = "external texture path escapes sourceDir or is absolute (set allowExternalTextures / --allow-external-textures to allow): '" + rawTexPath + "'";
                        d.file = pathToUtf8(chosen); d.resource = "texture";
                        result.diagnostics.push_back(std::move(d));
                        blockedTex = true;
                    }
                }
                std::filesystem::path canonicalTex;
                if (!blockedTex && !options.allowExternalTextures &&
                    (!containedCanonicalPath(baseDir, chosen, canonicalTex) || !std::filesystem::is_regular_file(canonicalTex))) {
                    result.diagnostics.push_back({Severity::Error, "to_bedrock.path",
                        "external texture fails canonical containment or is not a regular file: '" + rawTexPath + "'", {}, {}});
                    blockedTex = true;
                }
                if (!blockedTex) {
                    std::ifstream f(canonicalTex.empty() ? chosen : canonicalTex, std::ios::binary);
                    if (f) bytes = std::vector<unsigned char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                }
            }
            std::string fname = safeFileStem(name) + ".png";
            if (usedNames.count(fname)) fname = safeFileStem(name) + "_" + std::to_string(idx) + ".png";
            usedNames.insert(fname);
            if (!isPng(bytes)) {
                if (!blockedTex)
                    result.diagnostics.push_back({Severity::Warning, "to_bedrock", "texture '" + name + "' is missing or not embedded PNG data; texture file not extracted", {}, {}});
                continue;
            }
            result.textures.emplace_back(fname, std::move(bytes));
        }
    }
    applyConversionFidelityTags(result.diagnostics);
    return result;
}

} // namespace ysm2f
