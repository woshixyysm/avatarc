// SPDX-License-Identifier: AGPL-3.0-only
#include "test_common.hpp"

int main() {
    testGenericModelFormats();
    testOptimizeSourceToSource();
    testPreserveFlags();
    testNbsConvert();
    testCpmProject();
    testRuntimeRegressions();
    testSkinPackArray();
    testMolang();
    testControllers();
    testGeometry();
    testProject();
    testTimelineAndExport();
    testDiagnosticsAndOutput();
    testZipSafetyLimits();
    testManifestPathSecurity();
    testMolangAuditSemantics();
    testControllerOrderAndFallback();
    testBedrockExternalTextureSafety();
    testQueryRegistryAndShortestPath();
    testTypedSceneAndZipStreaming();
    testSkinPackImageBounds();
    testReview4Boundaries();
    testMolangRuntimeContracts();
    testReview6Boundaries();
    testWheelAndLocomotionSlots();
    testMetadataInheritance();
    if (g_test_failures) { std::cerr << g_test_failures << " test(s) failed\n"; return 1; }
    std::cout << "All avatarc tests passed.\n";
    return 0;
}
