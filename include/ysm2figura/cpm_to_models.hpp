// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include "common.hpp"

namespace ysm2f {

struct CpmConvertOptions {
    std::string modelName = "main";   // internal Figura model/animation namespace stem
    std::string displayName;          // display name in ysm.json metadata or avatar
};

struct CpmConvertResult {
    json geometry;          // Bedrock 1.12 wrapper { format_version, minecraft:geometry:[...] }
    json mainAnims;         // Bedrock 1.8 { format_version:"1.8.0", animations:{...} }
    json extraAnims;        // Bedrock 1.8 or null when none
    json extraLabels;       // { "extra0": "Wave" } or null
    std::vector<unsigned char> texturePng;
    std::string modelName;
    std::string displayName;
    std::vector<Diagnostic> diagnostics;
    bool ok() const { return !hasErrors(diagnostics); }
};

// Accepts a CPM .cpmproject file (ZIP containing config.json, skin.png, animations/*.json),
// an unpacked directory with config.json, or a direct config.json file.
CpmConvertResult convertCpmInput(const std::filesystem::path& input, const CpmConvertOptions& options);

bool writeCpmYsmProject(const CpmConvertResult& r, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags);
bool writeCpmFiguraAvatar(const CpmConvertResult& r, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags);

} // namespace ysm2f
