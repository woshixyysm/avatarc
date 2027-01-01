// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <filesystem>
#include <string>
#include <vector>
#include "ysm2figura/scene_ir.hpp"

namespace ysm2f {

struct MpmConvertOptions {
    std::vector<std::string> selectedParts; // comma-split by CLI or explicit list; empty => default preview preset
    bool allParts = false;                  // export every part in its own Bundle
    bool includeBaseBody = true;
    std::string modelName = "mpm_model";
    std::string displayName;
};

// Parses MPM module/resource packs (assets/moreplayermodels/parts/**/*.json + animations/*.json + textures).
// Produces typed Scene IR values ready for scene_ir::writeToYsmProject or scene_ir::writeToFiguraAvatar.
std::vector<scene_ir::Scene> buildMpmScenes(const std::filesystem::path& input,
                                             const MpmConvertOptions& options,
                                             std::vector<Diagnostic>& diags);

} // namespace ysm2f
