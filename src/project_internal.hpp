// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Internal cross-TU helpers for ProjectCompiler (split out of project.cpp).
#include <map>
#include <regex>
#include <set>
#include <string>
#include <vector>
#include "ysm2figura/project.hpp"
#include "ysm2figura/geometry.hpp"
#include "ysm2figura/controller.hpp"
#include "ysm2figura/molang.hpp"
#include "ysm2figura/query.hpp"

namespace ysm2f {
namespace project_internal {

bool resolveManifestPath(const std::filesystem::path& root, const std::string& rel, const std::string& kind,
                         std::vector<Diagnostic>& diags, std::filesystem::path& out);
std::vector<std::filesystem::path> modelPaths(const json& playerFiles, const std::filesystem::path& root,
                                              std::string& mainRel, std::vector<Diagnostic>& diags);
std::vector<json> loadAnimationFiles(const json& playerFiles, const std::filesystem::path& root,
                                     std::vector<Diagnostic>& diags);

std::string lowerAscii(std::string value);
std::set<std::string> stripAccessoryBones(json& geometry, const std::regex& pattern);
void stripAccessoryAnimationTracks(std::vector<json>& docs, const std::set<std::string>& removedNames);
std::string generateWheelLua(const json& properties, const std::string& modelName, const SemanticOptions& sem, const LuaGenOptions& lopts, std::vector<Diagnostic>& diags, const std::filesystem::path& inputDir = std::filesystem::path());
json buildAvatarMetadata(const json& metadata);
bool findAvatarIconPng(const json& metadata, const std::filesystem::path& root, std::vector<unsigned char>& outBytes,
                       const std::string& ffmpegExe = "ffmpeg");


void writeText(const std::filesystem::path& path, const std::string& text);

bool buildProjectControllers(const json& playerFiles, const std::filesystem::path& root, bool modern,
                             const ProjectOptions& options, const json& bbAnimations,
                             const std::map<std::string, std::string>& shortToFull,
                             const std::vector<json>& animDocs,
                             std::vector<AnimationController>& controllers,
                             ControllerCompileResult& ctrlOut, std::vector<Diagnostic>& diags,
                             bool injectedFallbackSwingHand = false);
bool loadProjectMolangFunctions(const std::filesystem::path& root, const json& playerFiles,
                                const json& manifest, bool modern, const ProjectOptions& options,
                                std::string& functionDefs, std::vector<std::string>& initScripts,
                                std::vector<std::string>& updateScripts, std::vector<Diagnostic>& diags);

} // namespace project_internal
} // namespace ysm2f
