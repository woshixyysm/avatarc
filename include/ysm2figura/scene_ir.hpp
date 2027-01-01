// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Format-neutral Scene Intermediate Representation (IR) shared by YSM, Figura, Bedrock,
// CPM and MPM adapters. Producers/adapters normalize their input into typed Scene structs;
// writers consume typed Scene directly. Bedrock geometry/1.8 animation JSON exists ONLY at
// the boundary (fromBedrockBridge / toBedrock*), never as Scene's primary storage.

#include <array>
#include <cstddef>
#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include "ysm2figura/common.hpp"

namespace ysm2f {
namespace scene_ir {

// Numeric helpers for Bedrock-style 3-tuples.
using Vec3 = std::array<double, 3>;
using Vec2 = std::array<double, 2>;

struct UvFace {
    std::string name; // north/south/east/west/up/down (or top/bottom aliases preserved)
    Vec2 uv{0, 0};
    Vec2 uvSize{0, 0};
    int rotation = 0;
    bool hasUvSize = false, hasRotation = false, bareUvArray = false;
    json extra = json::object(); // original face JSON (bare [u,v] array or face object)
};

struct CubeNode {
    Vec3 origin{0, 0, 0}, size{0, 0, 0}, pivot{0, 0, 0}, rotation{0, 0, 0};
    double inflate = 0;
    bool mirror = false;
    bool hasPivot = false, hasRotation = false, hasInflate = false, hasMirror = false, hasUv = false;
    bool boxUv = false;
    Vec2 boxUvValue{0, 0};
    std::vector<UvFace> faces;
    json extra = json::object(); // unmodeled cube keys preserved (e.g. axis, shade, light_emission)
};

struct BoneNode {
    std::string name, parent;
    Vec3 pivot{0, 0, 0}, rotation{0, 0, 0};
    double inflate = 0;
    bool mirror = false;
    bool hasParent = false, hasPivot = false, hasRotation = false, hasInflate = false, hasMirror = false;
    bool hasUv = false, hasCubes = false, hasPolyMesh = false;
    Vec2 boneBoxUv{0, 0};
    std::vector<CubeNode> cubes;
    json polyMesh; // Bedrock poly_mesh object (positions/normals/uvs/polys leaf data)
    json extra = json::object(); // unmodeled bone keys (mirror_uv, never_render, etc.)
};

struct Geometry {
    bool present = false;
    std::string identifier;
    double textureWidth = 0, textureHeight = 0;
    bool hasTexWidth = false, hasTexHeight = false, texDimsInDescription = false;
    std::vector<BoneNode> bones;
    // Boundary round-trip state (wrapper form + unmodeled envelope fields, never read by writers directly).
    std::string wrapperStyle = "mc12"; // "mc12" | "bare" | "keyed"
    std::string wrapperKey;
    json formatVersion = "1.12.0";
    json envelopeExtra = json::object();
    std::vector<json> additionalGeometryObjects;
    json extra = json::object(); // inner geometry description/extra keys
};

struct Keyframe {
    std::string timeKey; // original JSON object key (keeps lexical format for lossless serialization)
    double time = 0;     // parsed numeric time in seconds
    json value;          // keyframe leaf: [x,y,z] (numbers and/or Molang strings) or {vector,pre,post,lerp_mode}
};

struct Channel {
    std::string boneName;
    std::string target; // "rotation" | "position" | "scale" (other channels also preserved)
    bool isStatic = false; // array/number/string constant or channel-level {vector:[...]}
    json staticValue;
    std::vector<Keyframe> keyframes; // time-keyed keyframes
};

struct TimelineEvent {
    std::string timeKey;
    double time = 0;
    std::vector<std::string> scripts;
    bool wasArray = true;
};

struct AnimationClip {
    std::string name;
    std::string source = "main"; // "main" or "extra"
    double length = 0;
    bool hasLength = false, hasLoop = false, loopIsBool = false;
    std::string loopMode = "once"; // semantic: "once" | "loop" | "hold" (or original string)
    json loopValue;                // original loop literal (bool or string) for exact boundary emission
    bool hasBones = false, hasTimeline = false;
    std::vector<Channel> channels;
    std::vector<std::string> boneOrder; // all bone keys present in bones map (including empty channel maps)
    std::vector<TimelineEvent> timeline;
    json extra = json::object(); // unmodeled animation-level keys (blend_weight, override, etc.)
};

struct ControllerSummary {
    std::string id, initialState = "default";
    std::size_t stateCount = 0;
};

struct Material {
    double width = 0, height = 0;
    bool hasEmbeddedTexture = false;
    std::vector<unsigned char> texturePng;
};

// The canonical, format-neutral Scene IR. Shared by every Scene-producing converter
// (CPM, MPM, NBS, generic model/Bedrock importer) and both Scene writers (YSM, Figura).
struct Scene {
    std::string modelName = "model";
    std::string displayName = "Model";
    Material material;                 // texture dimensions, embedded PNG, embed flag
    Geometry geometry;                 // typed bones/cubes/UV/poly_mesh; present=false for geometry-less scenes
    std::vector<AnimationClip> animations; // main + extra clips tagged by source
    std::map<std::string, std::string> extraLabels; // extra animation key -> label (ysm properties.extra_animation)
    std::vector<ControllerSummary> controllers;     // optional typed controller summaries
    bool hasExtraDocument = false;                  // whether an extra animation document was supplied
};

// Summary view kept for callers/tests that want quick aggregate counts (derived from typed Scene directly).
struct TypedBone { std::string name, parent; std::array<double, 3> pivot{0, 0, 0}, rotation{0, 0, 0}; };
struct TypedMesh { std::string boneName; std::size_t primitiveCount = 0, faceCount = 0; bool polyMesh = false; };
struct TypedMaterial { double width = 0, height = 0; bool hasEmbeddedTexture = false; };
struct TypedAnimation { std::string name, source, loopMode = "once"; double length = 0; std::size_t boneTrackCount = 0; };
struct TypedController { std::string id, initialState; std::size_t stateCount = 0; };
struct TypedScene {
    std::vector<TypedBone> bones;
    std::vector<TypedMesh> meshes;
    std::vector<TypedMaterial> materials;
    std::vector<TypedAnimation> animations;
    std::vector<TypedController> controllers;
};

// Boundary adapters: Bedrock JSON <-> typed Scene IR.
Scene fromBedrockBridge(const json& geometryDoc, const json& mainAnimDoc, const json& extraAnimDoc,
                        const json& extraLabels = json(), const std::string& modelName = "model",
                        const std::string& displayName = "Model", const std::vector<unsigned char>& texturePng = {},
                        const json& controllersDoc = json());
json toBedrockGeometryJson(const Scene& s);                       // original envelope shape preserved
json toBedrockAnimationTableJson(const Scene& s, bool extra);     // bare {name: entry} map from typed clips
json toBedrockAnimationDoc(const Scene& s, bool extra);           // {format_version:"1.8.0", animations:{...}}

TypedScene extractTypedScene(const Scene& s);

// Shared target writers (implemented once over the typed Scene IR).
bool writeToYsmProject(const Scene& s, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags);
bool writeToFiguraAvatar(const Scene& s, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags,
                         const std::string& luaOverride = std::string());

} // namespace scene_ir
} // namespace ysm2f
