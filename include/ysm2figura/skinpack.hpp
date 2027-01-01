// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <filesystem>
#include <string>
#include <vector>
#include "common.hpp"

namespace ysm2f {

struct SkinPackItem {
    std::string input;              // .bbmodel path or directory containing main.bbmodel
    std::string name;               // optional display/localization label (defaults to model stem or model0..)
    std::vector<std::string> stripBones; // extra root bone names to strip along with subtrees
    std::string personaBind = "none";    // "none" | "wrap" (insert standard-named wrapper bones) | "rename" (rename key bones to vanilla Persona names)
};

struct SkinPackOptions {
    std::filesystem::path outputDir;
    std::string packName = "custom_multi"; // skinpack serialize_name & manifest name (drives pack UUID)
    std::string packDisplayName;           // display name in lang file (defaults to packName)
    bool stripDefaultGui = true;           // strip default-hidden YSM Gui + pre_parallel scale=0 hidden helper/variant subtrees
    bool hideArmor = true;                 // emit hide_armor: true on skin entries (matches reference multi-skin packs)
    bool canonicalVanillaBones = false;    // optional rename LeftArm->leftArm (off by default: vanilla bone names can be hijacked by Bedrock)
    int maxAtlasSize = 128;                // cap per-skin atlas PNG to NxN (128 matches proven-working Persona slots)
    int atlasGap = 1;                      // pixel gap between packed face patches
    std::string formatVersion = "1.11.0";  // skin pack geometry format_version: 1.11.0 (box UV) or 1.8.0 (poly_mesh)
    bool polyMesh = false;                 // force 1.8.0 poly_mesh geometry output in the skin pack
};

struct SkinPackResult {
    std::vector<std::filesystem::path> writtenFiles;
    std::vector<Diagnostic> diagnostics;
    bool ok() const { return !hasErrors(diagnostics); }
};

// Parse a JSON array (or {"models": [...]}) into item specs. Elements can be strings
// (paths) or objects {"input": ..., "name": ..., "strip_bones": [...]}.
std::vector<SkinPackItem> parseSkinPackArray(const json& j);

class BedrockSkinPackBuilder {
public:
    // Converts an array of Figura .bbmodel models into ONE Bedrock Persona skin pack folder
    // with multiple skin entries (box-UV atlas per model, geometry.<name> + skin texture PNG each).
    SkinPackResult build(const std::vector<SkinPackItem>& items, const SkinPackOptions& options) const;
};

} // namespace ysm2f
