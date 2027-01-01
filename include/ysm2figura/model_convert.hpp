// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <filesystem>
#include <string>
#include <vector>
#include "ysm2figura/common.hpp"

namespace ysm2f {

struct ModelConvertOptions {
    std::string target = "fig";     // "ysm", "fig" (Figura avatar), "bedrock" (Bedrock 1.12 geometry JSON)
    std::string texturePath;        // optional override PNG texture
    std::string modelName;          // optional model/identifier stem
};

// Parse a Java entity model source file (Yarn ModelPartBuilder, Mojmap CubeListBuilder, etc.)
// into a Bedrock 1.12 geometry JSON document. Exposed for unit tests.
json parseJavaEntityToBedrock(const std::string& javaSource, const std::string& modelName,
                              int& outTexW, int& outTexH, std::vector<Diagnostic>& diags);

// Normalize modern or legacy Bedrock geometry documents into a 1.12 minecraft:geometry wrapper.
json normalizeBedrockGeometryDoc(const json& input, const std::string& modelName);

bool convertGenericModel(const std::filesystem::path& input, const std::filesystem::path& out,
                         const ModelConvertOptions& options, std::vector<Diagnostic>& diags);

} // namespace ysm2f
