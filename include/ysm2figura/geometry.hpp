// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include "common.hpp"

namespace ysm2f {

struct GeometryOptions {
    std::string modelName = "main";
    std::vector<std::filesystem::path> textures; // embedded as PNG data URIs in the .bbmodel
    bool strictMolang = false; // animation keyframes often use GeckoLib/YSM query names
    std::string ffmpegExecutable = "ffmpeg"; // compile-time conversion of WebP/AVIF/etc. into real PNG
    int optLevel = 2; // Lua keyframe optimization tier (-O0..-O3)
};

// Uniformly scale a compiled Figura .bbmodel in model space: element from/to/origin/inflate, group origins,
// and position-channel keyframe coordinates (numeric values and Lua expressions). Rotations and UVs are unchanged.
void scaleFiguraBbmodel(json& bbmodel, double factor);
void scaleFiguraBbmodelAxes(json& bbmodel, double sx, double sy, double sz);

// Binary visibility-scale binding: a bone whose single-keyframe uniform 0/1 scale track was replaced by
// constant scale=1 and is instead driven via edge-triggered part:setVisible in generated Lua.
struct ScaleVisibilityBinding {
    std::string boneUuid;
    std::string luaExpr;
};

struct GeometryResult {
    json bbmodel;
    std::map<std::string, std::string> boneUuids;
    std::vector<Diagnostic> diagnostics;
    bool ok() const { return !hasErrors(diagnostics); }
};

struct AnimationConversionResult {
    json animations = json::array(); // Blockbench .bbmodel animation objects
    std::map<std::string, std::string> shortToFull; // controller short names -> .bbmodel animation names
    std::vector<Diagnostic> diagnostics;
    bool ok() const { return !hasErrors(diagnostics); }
};

// Compile-time FFmpeg transcode to verified PNG bytes (20 s timeout, 64 MiB stdout cap, argv-safe).
// Used for non-PNG texture conversion and optional avatar card icon normalization; never called by generated Lua.
std::vector<unsigned char> transcodeAssetToPng(const std::filesystem::path& input, const std::string& ffmpegExe = "ffmpeg");

class GeometryConverter {
public:
    GeometryResult convert(const json& bedrockGeometry, const GeometryOptions& options) const;

    // Converts Bedrock 1.8 animation JSON keyframes into Blockbench V4 keyframes.
    // Every Molang expression is compiled to Lua here (Figura evaluates V4 keyframes as Lua).
    AnimationConversionResult convertAnimations(
        const std::vector<json>& animationRoots,
        const std::map<std::string, std::string>& boneUuids,
        bool strictMolang = false, int optLevel = 2, std::vector<ScaleVisibilityBinding>* visOut = nullptr, const json* outlinerForLocators = nullptr) const;
};

} // namespace ysm2f
