// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <filesystem>
#include <string>
#include <vector>
#include "common.hpp"
#include "controller.hpp"
#include "geometry.hpp"

namespace ysm2f {

struct ProjectOptions {
    std::filesystem::path inputDir;
    std::filesystem::path outputDir;
    std::string modelName = "main";
    bool emitIr = false;
    bool emitPreserveMeta = true;
    bool compileControllers = true;
    bool embedTextures = true;
    bool strictMolang = false;
    bool strictQueries = false;
    std::string ffmpegExecutable = "ffmpeg";
    bool hideVanilla = true;
    double firstPersonArmLift = 8.0;
    double firstPersonArmZ = 0.0;
    double firstPersonArmScale = 1.0;
    bool firstPersonArmModel = false;
    bool firstPersonArmNoAnim = false;
    bool showCape = false;
    bool firstPersonWalkArms = false;
    bool includeActionWheel = true;
    bool inheritMetadata = true;
    std::string stripAccessoryRegex;
    int optLevel = 2; // Lua codegen optimization tier (-O0..-O3)
    double modelScale = 1.0; // uniform scale applied to geometry, bone pivots, and position tracks
};

struct ProjectResult {
    std::vector<Diagnostic> diagnostics;
    std::vector<std::filesystem::path> writtenFiles;
    json ir;
    bool ok() const { return !hasErrors(diagnostics); }
};

class ProjectCompiler {
public:
    ProjectResult compile(const ProjectOptions& options) const;
    static json loadJsonFile(const std::filesystem::path& path);
};

} // namespace ysm2f
