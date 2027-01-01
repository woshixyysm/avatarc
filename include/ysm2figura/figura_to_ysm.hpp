// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "common.hpp"

namespace ysm2f {

struct FiguraToYsmOptions {
    std::string modelName = "Figura Model";     // display name written into ysm.json metadata
    std::string identifier = "geometry.unknown"; // geometry identifier in models/main.json
    bool synthesizeMotion = true;               // synthesize idle/walk/run aliases for YSM built-in slots
    double widthScale = 1.0;
    double heightScale = 1.0;
    bool preserveBones = false;
    bool preserveLabels = false;
    bool preserveGroups = false;
    bool preserveMeta = false;
    std::string hideBonesRegex;
    bool fillStandardSlots = false;
    json preserveData; // optional explicit manifest JSON (auto-detected from sidecar/bbmodel when null)
};

struct FiguraToYsmResult {
    std::map<std::string, std::string> textFiles;
    std::map<std::string, std::vector<unsigned char>> binaryFiles;
    std::vector<Diagnostic> diagnostics;
    bool ok() const {
        for (const auto& d : diagnostics) if (d.severity == Severity::Error) return false;
        return true;
    }
};

// Load a Figura model (.bbmodel, project folder containing model.bbmodel or *.bbmodel, or .zip avatar archive).
// Also extracts loose PNG textures alongside it for non-embedded texture sources if present.
json loadFiguraModelInput(const std::filesystem::path& input, std::string& err);

// Build a modern YSM (spec 2) project: ysm.json, models/main.json, animations/*.animation.json, textures/*.png.
FiguraToYsmResult convertFiguraToYsm(const json& bbmodel, const FiguraToYsmOptions& options);

// Write generated textFiles and binaryFiles to outDir (creating parent directories).
void applyFiguraPropsAndMusic(const json& bb, const std::string& songLua, const std::string& musicLua,
                              const std::set<std::string>& validBones, json& mainAnims,
                              const FiguraToYsmOptions& options, std::vector<Diagnostic>& diags);

bool writeYsmProjectFiles(const FiguraToYsmResult& result, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags);

} // namespace ysm2f
