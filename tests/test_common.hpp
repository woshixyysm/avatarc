// SPDX-License-Identifier: AGPL-3.0-only
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>

#include "ysm2figura/common.hpp"
#include "ysm2figura/output.hpp"
#include "ysm2figura/zip_safe.hpp"
#include "ysm2figura/controller.hpp"
#include "ysm2figura/geometry.hpp"
#include "ysm2figura/preview.hpp"
#include "ysm2figura/molang.hpp"
#include "ysm2figura/project.hpp"
#include "ysm2figura/query.hpp"
#include "ysm2figura/to_bedrock.hpp"
#include "ysm2figura/skinpack.hpp"
#include "ysm2figura/scene_ir.hpp"
#include "ysm2figura/cpm_to_models.hpp"
#include "ysm2figura/nbs_convert.hpp"
#include "ysm2figura/figura_to_ysm.hpp"
#include "ysm2figura/model_convert.hpp"

using namespace ysm2f;


using namespace ysm2f;

inline int g_test_failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond << '\n'; ++g_test_failures; } } while (0)

void testMolang();
void testControllers();
void testGeometry();
void testProject();
void testSkinPackArray();
void testTimelineAndExport();
void testRuntimeRegressions();
void testCpmProject();
void testNbsConvert();
void testPreserveFlags();
void testGenericModelFormats();
void testOptimizeSourceToSource();
void testDiagnosticsAndOutput();
void testZipSafetyLimits();
void testManifestPathSecurity();
void testMolangAuditSemantics();
void testControllerOrderAndFallback();
void testBedrockExternalTextureSafety();
void testQueryRegistryAndShortestPath();
void testTypedSceneAndZipStreaming();
void testSkinPackImageBounds();
void testReview4Boundaries();
void testMolangRuntimeContracts();
void testReview6Boundaries();
void testWheelAndLocomotionSlots();
void testMetadataInheritance();

inline json sampleGeometry() {
    return json::parse(R"({
        "format_version":"1.12.0",
        "minecraft:geometry":[{
            "description":{"identifier":"geometry.test","texture_width":64,"texture_height":64},
            "bones":[
                {"name":"root","pivot":[0,0,0]},
                {"name":"body","parent":"root","pivot":[0,12,0],"rotation":[5,0,0],
                 "cubes":[{"origin":[-4,12,-4],"size":[8,8,8],"uv":[0,0]}]},
                {"name":"head","parent":"body","pivot":[0,20,0],
                 "cubes":[{"origin":[-4,20,-4],"size":[8,8,8],"uv":{"north":{"uv":[10,10],"uv_size":[8,8]}}}]}
            ]
        }]
    })");
}

inline void writeFile(const std::filesystem::path& p, const std::string& s) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary); f << s;
}
