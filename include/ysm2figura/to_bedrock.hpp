// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>
#include "common.hpp"

namespace ysm2f {

struct BedrockExportOptions {
    std::string formatVersion = "1.12.0"; // geometry format_version: 1.12.0, 1.16.0, 1.11.0 legacy, or 1.8.0 poly_mesh
    std::string identifierOverride; // optional description.identifier override
    bool extractTextures = true; // decode embedded PNGs from bbmodel textures
    bool liftRotatedCubes = true; // lift non-zero cube rotation onto child helper bones (<bone>__cube_<i>)
    bool legacyFormat = false; // emit legacy Bedrock identifier-keyed format (format_version 1.11.0)
    std::filesystem::path sourceDir; // base directory for non-embedded relative texture paths
    bool allowExternalTextures = false; // false (default): restrict external texture paths to sourceDir (no absolute/.. or symlink escapes)
};

struct BedrockExportResult {
    json geometry; // complete { format_version, "minecraft:geometry": [...] } document
    std::vector<std::pair<std::string, std::vector<unsigned char>>> textures; // filename -> PNG bytes
    std::vector<Diagnostic> diagnostics;
    bool ok() const { return !hasErrors(diagnostics); }
};

class BedrockExporter {
public:
    // Converts a Figura/Blockbench V4 .bbmodel (cubes + outliner groups) into legacy Bedrock
    // geometry JSON per Microsoft geometry:1.12.0 schema (the format YSM uses in main.json).
    BedrockExportResult convert(const json& bbmodel, const BedrockExportOptions& options) const;
};

} // namespace ysm2f
