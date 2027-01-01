// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <filesystem>
#include <string>
#include <vector>
#include "common.hpp"

namespace ysm2f {

struct PreviewOptions {
    std::filesystem::path packDir;       // skin pack folder (reads skins.json + geometry.json + skin_*.png)
    std::filesystem::path geometryFile;  // alternative: single geometry json
    std::string geometryKey;             // geometry key inside geometryFile (e.g. geometry.n0); empty = first
    std::filesystem::path textureFile;   // texture png for geometryFile mode
    std::filesystem::path output;        // output PNG path
    double yaw = -22.0;                  // turntable yaw (degrees)
    double pitch = 12.0;                 // elevation angle (degrees)
    int cellW = 420;                     // per-skin cell width in pixels
    int cellH = 600;                     // per-skin cell height in pixels
    int skinIndex = -1;                  // render only specific skin index (-1 = all skins side by side)
};

// Software orthographic renderer (bone hierarchy + cube rotation + per-face/box UV sampling + Z-buffer).
// Renders one skin or a contact sheet of all skins in a pack so UV/geometry issues can be checked offline.
bool renderPreviewImage(const PreviewOptions& options, std::vector<Diagnostic>& diagnostics);

} // namespace ysm2f
