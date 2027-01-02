// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ysm2f {

// Source-to-source optimizer options for YSM projects, Figura avatar dirs and .bbmodel files.
// Defaults are deliberately geometry-safe: cube from/to and position tracks are not moved unless requested.
struct OptimizeOptions {
    std::string format = "auto"; // auto | ysm | figura | bbmodel
    double rotRdp = 0.0;         // chord tolerance (degrees) for non-protected rotation tracks; 0 disables
    double posRdp = 0.0;         // chord tolerance (px) for non-protected position tracks; 0 disables
    double rotSnap = 0.0;        // numeric step snap for non-protected rotation values; 0 disables
    double posSnap = 0.0;        // numeric step snap for non-protected position values; 0 disables
    bool foldConst = false;      // collapse constant numeric tracks (keeping endpoints)
    std::string protectAnimRegex = "^(use|swing)"; // animation names matching this are never simplified/snapped
    bool optCubes = false;       // remove completely degenerate all-zero-size cubes and orphan refs
    std::vector<std::pair<std::string, std::string>> renameGroups; // regex -> replacement (ECMAScript, $1 etc.)
    std::vector<std::pair<std::string, std::string>> renameCubes;  // regex -> replacement
    std::string nameMapPath;     // optional JSON object {oldName: newName} applied to groups/bones
    bool invertNameMap = false;  // treat nameMapPath as {newName: oldName} (deobf/restore direction)
    bool writeNameMap = false;   // write name_map.json recording effective old->new group/bone renames
    int texColors = 0;           // palette colors (1..256) for PNG quantization; 0 disables texture pass
};

struct OptimizeResult {
    std::string format;
    int animationsSimplified = 0;
    int keyframesDropped = 0;
    int keyframesSnapped = 0;
    int cubesRemoved = 0;
    int namesRenamed = 0;
    int texturesOptimized = 0;
    long long textureBytesSaved = 0;
};

OptimizeResult optimizeSourceToSource(const std::filesystem::path& input,
                                      const std::filesystem::path& output,
                                      const OptimizeOptions& options);

} // namespace ysm2f
