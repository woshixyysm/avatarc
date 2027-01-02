// SPDX-License-Identifier: AGPL-3.0-only
#include "project_internal.hpp"
#include "ysm2figura/path_safety.hpp"
#include "ysm2figura/output.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

namespace ysm2f {

json ProjectCompiler::loadJsonFile(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("file not found: " + pathToUtf8(path));
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB && static_cast<unsigned char>(content[2]) == 0xBF)
        content.erase(0, 3);
    try { return json::parse(content); }
    catch (const std::exception& e) { throw std::runtime_error("JSON parse failed in " + pathToUtf8(path) + ": " + e.what()); }
}


namespace project_internal {

// Single unified resolver for EVERY manifest-specified resource path (models, animations,
// controllers, textures, function_path). Rejects absolute/drive paths, embedded NUL and '..'
// segments, then verifies canonical component containment under root.
bool resolveManifestPath(const std::filesystem::path& root, const std::string& rel, const std::string& kind,
                         std::vector<Diagnostic>& diags, std::filesystem::path& out) {
    auto reject = [&](const std::string& why) {
        Diagnostic d;
        d.severity = Severity::Error; d.stage = "project.path"; d.context = kind;
        d.file = pathToUtf8(root / utf8Path(rel.empty() ? "." : rel)); d.resource = kind;
        d.message = "manifest " + kind + " path rejected (" + why + "): '" + rel + "'";
        diags.push_back(std::move(d));
        return false;
    };
    if (!isSafeRelativeResourcePath(rel)) return reject("empty/NUL/oversized/absolute/drive/'..' relative path policy violation");
    std::filesystem::path cand = root / utf8Path(rel);
    if (!containedCanonicalPath(root, cand, out))
        return reject("resolved path escapes model root, fails canonicalization, or traverses an unsafe symlink");
    return true;
}

std::vector<std::filesystem::path> modelPaths(const json& playerFiles, const std::filesystem::path& root,
                                             std::string& mainRel, std::vector<Diagnostic>& diags) {
    std::vector<std::filesystem::path> out;
    if (!playerFiles.contains("model")) return out;
    const auto& m = playerFiles["model"];
    std::filesystem::path rp;
    if (m.is_object()) {
        if (m.contains("main") && m["main"].is_string()) {
            if (resolveManifestPath(root, m["main"].get<std::string>(), "model.main", diags, rp)) {
                mainRel = m["main"].get<std::string>();
                out.push_back(rp);
            }
        }
        for (auto it = m.begin(); it != m.end(); ++it) {
            if (it.key() != "main" && it.value().is_string() &&
                resolveManifestPath(root, it.value().get<std::string>(), "model." + it.key(), diags, rp)) out.push_back(rp);
        }
    } else if (m.is_string()) {
        if (resolveManifestPath(root, m.get<std::string>(), "model", diags, rp)) {
            mainRel = m.get<std::string>();
            out.push_back(rp);
        }
    }
    return out;
}

std::vector<json> loadAnimationFiles(const json& playerFiles, const std::filesystem::path& root,
                                     std::vector<Diagnostic>& diags) {
    std::vector<json> docs;
    std::vector<std::pair<int, std::filesystem::path>> prioritized;
    if (playerFiles.contains("animation")) {
        const auto& a = playerFiles["animation"];
        std::filesystem::path rp;
        if (a.is_object()) {
            // Official YSM PLAYER_MAIN_ANIMATION_TYPES order (main first, arm second, then extra/tac/...).
            // Official loads in this order and overwrites by animation name, and ExpressionSet.MAIN
            // excludes only the "fp_arm" file. Non-listed custom keys are kept last for compatibility.
            auto animPrio = [](const std::string& k) -> int {
                if (k == "main") return 0;
                if (k == "arm") return 1;
                if (k == "extra") return 2;
                if (k == "tac") return 3;
                if (k == "carryon") return 4;
                if (k == "parcool") return 5;
                if (k == "swem") return 6;
                if (k == "slashblade") return 7;
                if (k == "tlm") return 8;
                if (k == "immersive_melodies") return 9;
                if (k == "irons_spell_books") return 10;
                return 100;
            };
            for (auto it = a.begin(); it != a.end(); ++it) {
                if (!it.value().is_string()) continue;
                const std::string& k = it.key();
                if (k == "fp_arm") continue;
                int prio = animPrio(k);
                if (resolveManifestPath(root, it.value().get<std::string>(), "animation." + k, diags, rp))
                    prioritized.push_back({prio, rp});
            }
        } else if (a.is_array()) {
            for (const auto& x : a) {
                if (x.is_string() && resolveManifestPath(root, x.get<std::string>(), "animation", diags, rp)) prioritized.push_back({1, rp});
            }
        } else if (a.is_string()) {
            if (resolveManifestPath(root, a.get<std::string>(), "animation", diags, rp)) prioritized.push_back({0, rp});
        }
    }
    if (hasErrors(diags)) return {};
    if (prioritized.empty()) {
        std::error_code ec;
        for (const auto& dir : {root, root / "animations"}) {
            if (!std::filesystem::is_directory(dir, ec)) continue;
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (pathToUtf8(entry.path().filename()).find("animation") != std::string::npos &&
                    entry.path().extension() == ".json") {
                    std::string fn = pathToUtf8(entry.path().filename());
                    int prio = (fn.rfind("main.", 0) == 0) ? 0 : ((fn.rfind("arm.", 0) == 0) ? 1 : 2);
                    std::filesystem::path canon;
                    if (containedCanonicalPath(root, entry.path(), canon)) prioritized.push_back({prio, canon});
                }
            }
        }
    }
    std::sort(prioritized.begin(), prioritized.end(), [](const auto& x, const auto& y) {
        if (x.first != y.first) return x.first < y.first;
        return x.second < y.second;
    });
    std::set<std::filesystem::path> seenPaths;
    for (const auto& pp : prioritized) {
        const auto& p = pp.second;
        if (!seenPaths.insert(p).second) continue;
        try { docs.push_back(ProjectCompiler::loadJsonFile(p)); }
        catch (const std::exception& e) { diags.push_back({Severity::Error, "project.io", "cannot read animation file " + pathToUtf8(p) + ": " + e.what(), {}, {}}); }
    }
    return docs;
}

} // namespace project_internal
} // namespace ysm2f
