// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <filesystem>
#include <string>
#include <vector>
#include "ysm2figura/common.hpp"

namespace ysm2f {

struct NbsExportOptions {
    bool forceLoop = false;          // override file header loop flag to true
    bool loopOverride = false;       // when true use forceLoop value explicitly
    std::string intoYsmProjectDir;   // optional existing YSM model folder to merge into
};

bool convertNbsToYsm(const std::filesystem::path& nbsPath, const std::filesystem::path& outDir,
                     const NbsExportOptions& options, std::vector<Diagnostic>& diags);
bool convertNbsToFigura(const std::filesystem::path& nbsPath, const std::filesystem::path& outDir,
                        const NbsExportOptions& options, std::vector<Diagnostic>& diags);

} // namespace ysm2f
