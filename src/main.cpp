// SPDX-License-Identifier: AGPL-3.0-only
#include <CLI/CLI.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>

#include "ysm2figura/common.hpp"
#include "ysm2figura/output.hpp"
#include "ysm2figura/controller.hpp"
#include "ysm2figura/geometry.hpp"
#include "ysm2figura/molang.hpp"
#include "ysm2figura/project.hpp"
#include "ysm2figura/query.hpp"
#include "ysm2figura/to_bedrock.hpp"
#include "ysm2figura/skinpack.hpp"
#include "ysm2figura/preview.hpp"
#include "ysm2figura/figura_to_ysm.hpp"
#include "ysm2figura/cpm_to_models.hpp"
#include "ysm2figura/mpm_convert.hpp"
#include "ysm2figura/nbs_convert.hpp"
#include "ysm2figura/model_convert.hpp"
#include "ysm2figura/optimize.hpp"

using namespace ysm2f;

namespace {

void printDiagnostics(const std::vector<Diagnostic>& diags, const std::string& file = "") {
    for (const auto& d : diags) {
        Diagnostic copy = d;
        if (copy.file.empty() && !file.empty()) copy.file = file;
        std::cerr << copy.format() << '\n';
    }
}

void writeOut(const std::filesystem::path& p, const std::string& content) {
    if (p.empty()) { std::cout << content << '\n'; return; }
    if (!out::writeText(p, content))
        throw std::runtime_error("cannot write output file: " + pathToUtf8(p));
}

std::string readText(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("cannot read file: " + pathToUtf8(p));
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

} // namespace

static int runMain(int argc, char** argv) {
    CLI::App app{"avatarc - ahead-of-time YSM/Bedrock to Figura compiler (C++20)"};
    app.name("avatarc");
    app.set_version_flag("--version", "0.1.0");
    app.require_subcommand(1, 1);
    app.fallthrough(false);

    // 1. Full YSM model folder -> Figura avatar directory (.bbmodel + main.lua + avatar.json)
    auto* compileCmd = app.add_subcommand("compile", "Compile an unpacked YSM folder into a Figura avatar directory");
    std::string inDir, outDir;
    std::string modelName = "main", ffmpegExe = "ffmpeg";
    std::string stripAccessoryRegex;
    bool noMetadataInherit = false;
    double firstPersonArmLift = 8.0, firstPersonArmZ = 0.0, firstPersonArmScale = 1.0;
    bool firstPersonArmModel = false, firstPersonArmNoAnim = false, firstPersonArmAnimOpt = false;
    bool showCape = false, firstPersonWalkArms = false, noActionWheel = false;
    bool emitIr = false, noControllers = false, noTextures = false, strictMolang = false, strictQueries = false, keepVanilla = false;
    compileCmd->add_option("-i,--input", inDir, "YSM model folder (containing ysm.json or legacy main.json)")->required();
    compileCmd->add_option("-o,--output", outDir, "Output Figura avatar directory (default: <input>/figura_out)");
    compileCmd->add_option("--model-name", modelName, "Output .bbmodel stem (animations.<model-name> namespace)")->default_val("main");
    compileCmd->add_flag("--emit-ir", emitIr, "Also emit IR JSON alongside generated avatar files");
    compileCmd->add_flag("--no-controllers", noControllers, "Skip animation controller compilation");
    compileCmd->add_flag("--no-textures", noTextures, "Do not embed PNG textures into .bbmodel");
    compileCmd->add_flag("--strict-molang", strictMolang, "Treat unknown query/Molang references as errors");
    compileCmd->add_flag("--strict-queries", strictQueries, "Treat unmapped query.* names as errors");
    compileCmd->add_flag("--keep-vanilla", keepVanilla, "Do not hide the vanilla player model via vanilla_model.ALL");
    compileCmd->add_option("--ffmpeg", ffmpegExe, "ffmpeg executable used at compile time to convert WebP/AVIF textures to PNG")->default_val("ffmpeg");
    compileCmd->add_option("--first-person-arm-lift", firstPersonArmLift, "First-person arm rigid lift in pixels (applied upward in FP, default 8)");
    compileCmd->add_option("--first-person-arm-z", firstPersonArmZ, "First-person arm depth offset in pixels (default 0)");
    compileCmd->add_option("--first-person-arm-scale", firstPersonArmScale, "First-person arm uniform scale around shoulder pivot in FP (default 1.0)");
    compileCmd->add_flag("--first-person-arm-model", firstPersonArmModel, "Treat model as a dedicated first-person arm model (visible only in first person)");
    compileCmd->add_flag("--no-first-person-arm-anim", firstPersonArmNoAnim, "Lock first-person arms to static bind pose (default off)");
    compileCmd->add_flag("--first-person-arm-anim", firstPersonArmAnimOpt, "Allow model animation sway on first-person arms (opt out of static lock)");
    compileCmd->add_flag("--show-cape", showCape, "Keep the vanilla cape visible when hiding other vanilla models");
    compileCmd->add_flag("--first-person-walk-arms", firstPersonWalkArms, "Apply vanilla walking motion to custom first-person arms");
    compileCmd->add_flag("--no-action-wheel", noActionWheel, "Omit generated action-wheel Lua");
    compileCmd->add_option("--strip-accessories", stripAccessoryRegex, "Remove geometry bones whose names match this case-insensitive regex, including descendants");
    bool noPreserveFile = false;
    compileCmd->add_flag("--no-preserve-file", noPreserveFile, "Do not write/embed ysm_preserve.json for round-trip preservation");
    compileCmd->add_flag("--no-metadata-inherit", noMetadataInherit, "Write an empty avatar.json instead of inheriting YesFigura-style card/owner metadata from ysm.json");
    int optLevel = 2;
    auto addOptLevel = [&optLevel](CLI::App* c) {
        c->add_option("-O,--opt-level", optLevel,
                      "Lua codegen optimization tier: 0=no opt (debug reference), 1=local constant fold/cond simplify, 2(default)=+closure-free numeric ternary & same-tick/frame memoization, 3=+controller weight inlining & 5-tick NBT cache")
            ->default_val(2)->check(CLI::Range(0, 3));
    };
    addOptLevel(compileCmd);
    double modelScale = 1.0, geoScale = 1.0;
    compileCmd->add_option("--model-scale", modelScale, "Uniform model scale factor applied to geometry, bone pivots, and position keyframes (default 1.0)")
        ->default_val(1.0)->check(CLI::Range(0.01, 100.0));

    // 2. Standalone Molang compiler (lex/parse/semantic/Lua)
    auto* molCmd = app.add_subcommand("molang", "Compile a Molang expression or script directly to Lua");
    std::string code, molFile, molMode = "expr", molOut, irOut;
    bool strictQ = false, molStrictMolang = false;
    molCmd->add_option("-c,--code", code, "Inline Molang source");
    molCmd->add_option("-f,--file", molFile, "Read Molang source from file");
    molCmd->add_option("-m,--mode", molMode, "Output mode: expr (Lua expression), program (value IIFE), chunk (Lua statements)")->default_val("expr");
    molCmd->add_flag("--strict-queries", strictQ, "Fail on unmapped query.* functions/properties");
    molCmd->add_flag("--strict-molang", molStrictMolang, "Reject lossy constructs such as Actor Reference '->' degradation");
    molCmd->add_option("-o,--output", molOut, "Write Lua output to file instead of stdout");
    molCmd->add_option("--emit-ir", irOut, "Write typed AST JSON IR to this file");
    addOptLevel(molCmd);

    // 3. Standalone Bedrock geometry/animation -> .bbmodel
    auto* geoCmd = app.add_subcommand("geometry", "Convert Bedrock geometry and optional animations to a Figura .bbmodel");
    std::string geoIn, geoOut;
    std::vector<std::string> geoTex, geoAnims;
    std::string geoModel = "main", geoFfmpeg = "ffmpeg";
    bool geoStrict = false;
    geoCmd->add_option("-i,--input", geoIn, "Bedrock geometry JSON file")->required();
    geoCmd->add_option("-o,--output", geoOut, "Output .bbmodel path")->required();
    geoCmd->add_option("-t,--texture", geoTex, "PNG texture(s) to embed (Figura does not load loose textures)")->expected(0, -1);
    geoCmd->add_option("--animations", geoAnims, "Bedrock animation JSON file(s) to convert into Lua keyframes")->expected(0, -1);
    geoCmd->add_option("--model-name", geoModel, "Model name")->default_val("main");
    geoCmd->add_flag("--strict-molang", geoStrict, "Fail on unmapped keyframe Molang queries");
    geoCmd->add_option("--ffmpeg", geoFfmpeg, "ffmpeg executable for non-PNG texture transcoding")->default_val("ffmpeg");
    addOptLevel(geoCmd);
    geoCmd->add_option("--model-scale", geoScale, "Uniform model scale factor applied to geometry, bone pivots, and position keyframes (default 1.0)")
        ->default_val(1.0)->check(CLI::Range(0.01, 100.0));

    // 4. Standalone animation controller JSON -> Lua state machine
    auto* ctrlCmd = app.add_subcommand("controller", "Compile Bedrock/YSM animation_controllers JSON to a native Lua state machine");
    std::string ctrlIn, ctrlOut, ctrlIr;
    std::string ctrlModel = "main";
    bool ctrlStrict = false;
    ctrlCmd->add_option("-i,--input", ctrlIn, "animation_controllers JSON file")->required();
    ctrlCmd->add_option("-o,--output", ctrlOut, "Output Lua module path")->required();
    ctrlCmd->add_option("--model-name", ctrlModel, "Model name under Figura's animations global")->default_val("main");
    ctrlCmd->add_option("--emit-ir", ctrlIr, "Write controller IR JSON to this path");
    ctrlCmd->add_flag("--strict-molang", ctrlStrict, "Fail on unknown query names");
    addOptLevel(ctrlCmd);

    // 5. Figura .bbmodel -> legacy Bedrock/YSM geometry JSON (geometry:1.12.0 per Microsoft schema)
    std::string tbIn, tbOut, tbFormat = "1.12.0", tbName, tbFfmpeg = "ffmpeg";
    bool tbNoTex = false, tbKeepCubeRot = false, tbLegacy = false, tbPolyMesh = false, tbAllowExtTex = false;
    auto addTbOptions = [&](const std::string& name, const std::string& desc) {
        auto* cmd = app.add_subcommand(name, desc);
        cmd->add_option("-i,--input", tbIn, "Input .bbmodel file or directory containing main.bbmodel")->required();
        cmd->add_option("-o,--output", tbOut, "Output directory (main.json + textures/) or a .json file path")->required();
        cmd->add_option("--format-version", tbFormat, "Bedrock geometry format_version (1.12.0, 1.16.0, 1.11.0 legacy, or 1.8.0 poly_mesh)")->default_val("1.12.0");
        cmd->add_flag("--poly-mesh", tbPolyMesh, "Output Bedrock 1.8.0 poly_mesh geometry (same as --format-version 1.8.0)");
        cmd->add_flag("--allow-external-textures", tbAllowExtTex, "Allow to-bedrock texture paths outside sourceDir (absolute/.. paths; default denied)");
        cmd->add_option("--model-name", tbName, "Override geometry identifier");
        cmd->add_option("--ffmpeg", tbFfmpeg, "ffmpeg executable (reserved for texture transcoding)")->default_val("ffmpeg");
        cmd->add_flag("--no-textures", tbNoTex, "Do not extract embedded PNG textures");
        cmd->add_flag("--keep-cube-rotation", tbKeepCubeRot, "Keep rotation on cubes instead of lifting it to helper bones");
        cmd->add_flag("--legacy", tbLegacy, "Output legacy 1.11.0 identifier-keyed Bedrock geometry format");
        return cmd;
    };
    auto* tbCmd1 = addTbOptions("to-bedrock", "Convert a Figura .bbmodel to legacy Bedrock/YSM geometry JSON");
    std::string f2yIn, f2yOut, f2yName;
    auto* f2yCmd = app.add_subcommand("figura2ysm", "Convert a Figura avatar (.zip / .bbmodel / folder) into a modern YSM spec-2 project");
    f2yCmd->add_option("-i,--input", f2yIn, "Input .zip avatar archive, .bbmodel file, or folder containing model.bbmodel")->required();
    f2yCmd->add_option("-o,--output", f2yOut, "Output YSM project directory")->required();
    f2yCmd->add_option("--name", f2yName, "Display name written into ysm.json metadata");
    bool f2yPB = false, f2yPL = false, f2yPG = false, f2yPM = false, f2yPAll = false;
    std::string f2yPFile;
    f2yCmd->add_flag("--preserve-bones,--pb", f2yPB, "Restore original bone names recorded by compile's ysm_preserve manifest");
    f2yCmd->add_flag("--preserve-labels,--pl", f2yPL, "Restore original extra_animation slots and labels");
    f2yCmd->add_flag("--preserve-groups,--pg", f2yPG, "Restore original bone parent-child group hierarchy");
    f2yCmd->add_flag("--preserve-meta,--pm", f2yPM, "Restore original ysm.json metadata, properties and geometry identifier");
    f2yCmd->add_flag("--preserve-all,--pa", f2yPAll, "Enable all four preserve flags at once");
    std::string f2yHideBones;
    bool f2yFillSlots = false, f2yNoSynthMotion = false;
    f2yCmd->add_option("--hide-bones", f2yHideBones, "Regex of bone names to force-hide (scale=0) across all converted animations");
    f2yCmd->add_flag("--fill-standard-slots", f2yFillSlots, "Fill standard YSM slots with minimal default-prop-hiding tracks");
    f2yCmd->add_flag("--no-synth-motion", f2yNoSynthMotion, "Do not heuristically synthesize missing idle/walk/run limb motion cycles");
    f2yCmd->add_option("--preserve-file", f2yPFile, "Explicit path to ysm_preserve.json manifest (auto-detected otherwise)");

    auto* f2yShort = app.add_subcommand("f2y", "Short alias of figura2ysm (Figura -> YSM)");
    f2yShort->add_option("-i,--input", f2yIn, "Input .zip avatar, .bbmodel or folder")->required();
    f2yShort->add_option("-o,--output", f2yOut, "Output YSM project directory")->required();
    f2yShort->add_option("--name", f2yName, "Display name");
    f2yShort->add_flag("--pb", f2yPB, "Preserve bone names");
    f2yShort->add_flag("--pl", f2yPL, "Preserve extra labels");
    f2yShort->add_flag("--pg", f2yPG, "Preserve bone groups");
    f2yShort->add_flag("--pm", f2yPM, "Preserve metadata");
    f2yShort->add_flag("--pa", f2yPAll, "Preserve all four");
    f2yShort->add_option("--hide-bones", f2yHideBones, "Regex of bones to hide via scale=0");
    f2yShort->add_flag("--fill-standard-slots", f2yFillSlots, "Fill standard slots with minimal prop tracks");
    f2yShort->add_flag("--no-synth-motion", f2yNoSynthMotion, "Disable heuristic idle/walk/run motion synthesis");

    auto* y2fShort = app.add_subcommand("y2f", "Short alias of compile (YSM -> Figura)");
    y2fShort->add_option("-i,--input", inDir, "Input YSM folder")->required();
    y2fShort->add_option("-o,--output", outDir, "Output Figura avatar directory");
    y2fShort->add_option("--model-name", modelName, "Model name");
    y2fShort->add_flag("--no-preserve-file", noPreserveFile, "Do not write preserve manifest");
    y2fShort->add_flag("--keep-vanilla", keepVanilla, "Do not hide vanilla player");
    y2fShort->add_flag("--no-textures", noTextures, "Do not embed textures");
    y2fShort->add_option("--first-person-arm-lift", firstPersonArmLift, "First-person arm rigid lift (px, default 8)");
    y2fShort->add_option("--first-person-arm-z", firstPersonArmZ, "First-person arm depth offset (px, default 0)");
    y2fShort->add_option("--first-person-arm-scale", firstPersonArmScale, "First-person arm uniform scale (default 1.0)");
    y2fShort->add_flag("--first-person-arm-model", firstPersonArmModel, "Dedicated first-person arm model (FP only)");
    y2fShort->add_flag("--no-first-person-arm-anim", firstPersonArmNoAnim, "Lock FP arms to static bind pose (default off)");
    y2fShort->add_flag("--first-person-arm-anim", firstPersonArmAnimOpt, "Allow model animation sway on FP arms (opt out of lock)");
    addOptLevel(y2fShort);
    y2fShort->add_option("--model-scale", modelScale, "Uniform model scale factor (default 1.0)")
        ->default_val(1.0)->check(CLI::Range(0.01, 100.0));

    std::string gmIn, gmOut, gmTo = "fig", gmTex, gmName;
    auto addGenericModelOpts = [&](const std::string& cmdName, const std::string& desc) -> CLI::App* {
        auto* c = app.add_subcommand(cmdName, desc);
        c->add_option("-i,--input", gmIn, "Input .java entity source, Bedrock new/old .json/.geo.json, .bbmodel, or folder")->required();
        c->add_option("-o,--output", gmOut, "Output directory (or .json file when -t bedrock)")->required();
        c->add_option("-t,--to", gmTo, "Target format: ysm | fig (Figura avatar) | bedrock (Bedrock 1.12 geometry JSON)")->default_val("fig");
        c->add_option("--texture", gmTex, "Optional PNG texture override");
        c->add_option("--name", gmName, "Model name/identifier stem");
        return c;
    };
    auto* modelCmd = addGenericModelOpts("model", "Universal model converter: Java entity / Bedrock (new & legacy) / Figura -> YSM, Figura, Bedrock");
    auto* mCmd = addGenericModelOpts("m", "Short alias of model (universal model converter)");
    std::string cpmIn, cpmOut, cpmName;
    auto* cpmYsmCmd = app.add_subcommand("cpm2ysm", "Convert a CPM .cpmproject (or project folder / config.json) to a YSM spec-2 project");
    cpmYsmCmd->add_option("-i,--input", cpmIn, "Input .cpmproject ZIP, unpacked folder, or config.json")->required();
    cpmYsmCmd->add_option("-o,--output", cpmOut, "Output YSM project directory")->required();
    cpmYsmCmd->add_option("--name", cpmName, "Display name");
    auto* cpmFigCmd = app.add_subcommand("cpm2fig", "Convert a CPM .cpmproject (or project folder / config.json) to a Figura avatar");
    cpmFigCmd->add_option("-i,--input", cpmIn, "Input .cpmproject ZIP, unpacked folder, or config.json")->required();
    cpmFigCmd->add_option("-o,--output", cpmOut, "Output Figura avatar directory")->required();
    cpmFigCmd->add_option("--name", cpmName, "Model name stem");

    std::string mpmIn, mpmOut, mpmName, mpmParts;
    bool mpmAll = false;
    auto addMpmOpts = [&](const std::string& name, const std::string& desc) {
        auto* c = app.add_subcommand(name, desc);
        c->add_option("-i,--input", mpmIn, "Input MPM zip pack or folder (containing parts/ and animations/)")->required();
        c->add_option("-o,--output", mpmOut, "Output directory")->required();
        c->add_option("--name", mpmName, "Model/display name prefix");
        c->add_option("--parts", mpmParts, "Comma-separated part names/stems to assemble together");
        c->add_flag("--all-parts", mpmAll, "Export every part in the pack as its own model");
        return c;
    };
    auto* mpmCmdY = addMpmOpts("mpm2ysm", "Convert MPM model parts pack to a YSM spec-2 project (or library of projects)");
    auto* mpmCmdF = addMpmOpts("mpm2fig", "Convert MPM model parts pack to a Figura avatar (or library of avatars)");

    std::string nbsIn, nbsOut, nbsInto;
    bool nbsLoop = false;
    auto* nbsCmdY = app.add_subcommand("nbs2ysm", "Convert an NBS song into a YSM music timeline (standalone or merged into an existing YSM model)");
    nbsCmdY->add_option("-i,--input", nbsIn, "Input .nbs song file")->required();
    nbsCmdY->add_option("-o,--output", nbsOut, "Output YSM project directory (required unless --into is used)");
    nbsCmdY->add_option("--into", nbsInto, "Merge as an extra animation (with label) into an existing YSM project folder");
    nbsCmdY->add_flag("--loop", nbsLoop, "Force loop playback");
    auto* nbsCmdF = app.add_subcommand("nbs2fig", "Convert an NBS song into a Figura music-player avatar (sounds:playSound)");
    nbsCmdF->add_option("-i,--input", nbsIn, "Input .nbs song file")->required();
    nbsCmdF->add_option("-o,--output", nbsOut, "Output Figura avatar directory")->required();
    nbsCmdF->add_flag("--loop", nbsLoop, "Force loop playback");

    auto* tbCmd3 = addTbOptions("bb2bedrock", "Alias of to-bedrock (bbmodel -> Bedrock geometry JSON)");

    // 6. Array of Figura .bbmodel models -> ONE Bedrock Persona skin pack with multiple skins (C++ native)
    std::vector<std::string> spInputs;
    std::string spArray, spOut, spPackName = "custom_multi", spPackDisplay;
    bool spKeepGui = false, spHideArmor = false, spCanonicalBones = false, spPolyMesh = false;
    std::string spFormat = "1.11.0";
    int spMaxAtlas = 128;
    auto addSpOptions = [&](const std::string& name, const std::string& desc) {
        auto* cmd = app.add_subcommand(name, desc);
        cmd->add_option("-i,--input", spInputs, "Input .bbmodel file or avatar folder (repeatable; can combine with --array)");
        cmd->add_option("--array", spArray, "JSON array file of model paths or {input,name,strip_bones} objects (or {models:[...]})");
        cmd->add_option("-o,--output", spOut, "Output Bedrock skin pack directory")->required();
        cmd->add_option("--pack-name", spPackName, "Skin pack serialize_name (drives UUID)")->default_val("custom_multi");
        cmd->add_option("--pack-display", spPackDisplay, "Pack display name in texts/en_US.lang");
        cmd->add_flag("--keep-gui", spKeepGui, "Keep default-hidden Gui helper bone subtree");
        cmd->add_flag("--hide-armor", spHideArmor, "Write hide_armor: true on skin entries");
        cmd->add_flag("--canonical-bones", spCanonicalBones, "Rename limb bones to vanilla camelCase names (experimental)");
        cmd->add_option("--max-atlas", spMaxAtlas, "Maximum per-skin texture atlas width/height in pixels")->default_val(128);
        cmd->add_option("--format-version", spFormat, "Skin pack geometry format_version (1.11.0 box-UV default, or 1.8.0 poly_mesh)")->default_val("1.11.0");
        cmd->add_flag("--poly-mesh", spPolyMesh, "Emit skin pack geometry as 1.8.0 poly_mesh (alias for --format-version 1.8.0)");
        return cmd;
    };
    auto* spCmd1 = addSpOptions("pack-bedrock", "Pack an array of Figura models into ONE Bedrock Persona skin pack (multiple skins)");
    auto* spCmd2 = addSpOptions("be-skinpack", "Alias of pack-bedrock");
    auto* spCmd3 = addSpOptions("pack-skinpack", "Alias of pack-bedrock");

    std::string prPack, prGeom, prKey, prTex, prOut;
    double prYaw = -22.0, prPitch = 12.0;
    int prSkinIdx = -1, prCellW = 420, prCellH = 600;
    auto* prCmd = app.add_subcommand("render-preview", "Offline software-render Bedrock skin pack geometry+UV textures to PNG");
    prCmd->add_option("--pack", prPack, "Bedrock skin pack directory (reads skins.json/geometry.json/PNGs)");
    prCmd->add_option("--geometry", prGeom, "Geometry JSON path (alternative to --pack)");
    prCmd->add_option("--key", prKey, "Geometry key inside --geometry (default: first geometry key)");
    prCmd->add_option("--texture", prTex, "Texture PNG for --geometry mode");
    prCmd->add_option("-o,--output", prOut, "Output PNG path")->required();
    prCmd->add_option("--yaw", prYaw, "View yaw angle in degrees")->default_val(-22.0);
    prCmd->add_option("--pitch", prPitch, "View pitch angle in degrees")->default_val(12.0);
    prCmd->add_option("--skin", prSkinIdx, "Render only this skin index (-1 = all skins)");
    prCmd->add_option("--cell-w", prCellW, "Per-skin render width")->default_val(420);
    prCmd->add_option("--cell-h", prCellH, "Per-skin render height")->default_val(600);

    std::string optzIn, optzOut, optzFormat = "auto", optzProtect = "^(use|swing)", optzMapPath;
    double optzRotRdp = 0.0, optzPosRdp = 0.0, optzRotSnap = 0.0, optzPosSnap = 0.0;
    bool optzFoldConst = false, optzCubes = false, optzInvertMap = false, optzWriteMap = false;
    int optzTexColors = 0;
    std::vector<std::string> optzRenGroup, optzRenCube;
    auto* optzCmd = app.add_subcommand("optimize", "Source-to-source optimizer: YSM->YSM, Figura->Figura, .bbmodel->.bbmodel, YSM/Bedrock .json->.json");
    optzCmd->add_option("-i,--input", optzIn, "Input YSM project dir, Figura avatar dir, .bbmodel file, or model/animation .json file")->required();
    optzCmd->add_option("-o,--output", optzOut, "Output directory or file (must differ from input)")->required();
    optzCmd->add_option("--format", optzFormat, "Override directory format: auto | ysm | figura | bbmodel")->default_val("auto");
    optzCmd->add_option("--rot-rdp", optzRotRdp, "Rotation chord RDP tolerance in degrees (default 0 = off)")->default_val("0");
    optzCmd->add_option("--pos-rdp", optzPosRdp, "Position chord RDP tolerance in px (default 0 = off)")->default_val("0");
    optzCmd->add_option("--rot-snap", optzRotSnap, "Rotation numeric grid step snap in degrees (default 0 = off)")->default_val("0");
    optzCmd->add_option("--pos-snap", optzPosSnap, "Position numeric grid step snap in px (default 0 = off)")->default_val("0");
    optzCmd->add_flag("--fold-const", optzFoldConst, "Collapse constant keyframe runs keeping endpoints");
    optzCmd->add_option("--protect-anim", optzProtect, "Regex of animation names never simplified/snapped (default ^(use|swing))")->default_val("^(use|swing)");
    optzCmd->add_flag("--opt-cubes", optzCubes, "Remove completely zero-size degenerate cubes and orphan refs");
    optzCmd->add_option("--rename-group", optzRenGroup, "Regex rename for groups/bones as PAT=REPL (repeatable, $1 supported)")->expected(0, -1);
    optzCmd->add_option("--rename-cube", optzRenCube, "Regex rename for cubes/elements as PAT=REPL (repeatable)")->expected(0, -1);
    optzCmd->add_option("--name-map", optzMapPath, "JSON object mapping old bone/group names to new names (updates references)");
    optzCmd->add_flag("--invert-name-map", optzInvertMap, "Invert --name-map direction (deobf / restore original names)");
    optzCmd->add_flag("--write-name-map", optzWriteMap, "Write name_map.json (old->new) for later restoration via --name-map --invert-name-map");
    optzCmd->add_option("--tex-colors", optzTexColors, "Palette-quantize PNGs to N colors (1..256, indexed PNG; only replaces when smaller; default 0 = off)")->default_val("0");

    // Accept lowercase `-o0`..`-o3` (and reject `-o4`.. as invalid opt level rather than silently treating as output dir "4")
    // by rewriting standalone `-o<digit>` / `-O<digit>` tokens to canonical `-O<digit>`. `-o <dir>` stays untouched.
    std::vector<std::string> normStorage;
    normStorage.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        std::string a = argv[i];
        if (a.size() == 3 && a[0] == '-' && (a[1] == 'o' || a[1] == 'O') && a[2] >= '0' && a[2] <= '9')
            a = std::string("-O") + a[2];
        normStorage.push_back(std::move(a));
    }
    std::vector<char*> normPtrs;
    normPtrs.reserve(normStorage.size());
    for (auto& a : normStorage) normPtrs.push_back(a.data());
    int normArgc = static_cast<int>(normPtrs.size());
    char** normArgv = normPtrs.data();
    CLI11_PARSE(app, normArgc, normArgv);

    try {
        if (optzCmd->parsed()) {
            auto parsePairs = [](const std::vector<std::string>& raw) {
                std::vector<std::pair<std::string, std::string>> out;
                for (const auto& s : raw) {
                    size_t eq = s.find('=');
                    if (eq == std::string::npos) throw std::runtime_error("Expected PAT=REPL for rename option, got: " + s);
                    out.emplace_back(s.substr(0, eq), s.substr(eq + 1));
                }
                return out;
            };
            OptimizeOptions oo;
            oo.format = optzFormat;
            oo.rotRdp = optzRotRdp;
            oo.posRdp = optzPosRdp;
            oo.rotSnap = optzRotSnap;
            oo.posSnap = optzPosSnap;
            oo.foldConst = optzFoldConst;
            oo.protectAnimRegex = optzProtect;
            oo.optCubes = optzCubes;
            oo.renameGroups = parsePairs(optzRenGroup);
            oo.renameCubes = parsePairs(optzRenCube);
            oo.nameMapPath = optzMapPath;
            oo.invertNameMap = optzInvertMap;
            oo.writeNameMap = optzWriteMap || !optzMapPath.empty();
            oo.texColors = optzTexColors;
            auto r = optimizeSourceToSource(utf8Path(optzIn), utf8Path(optzOut), oo);
            std::cout << "OPTIMIZE_OK format=" << r.format
                      << " anims_simplified=" << r.animationsSimplified
                      << " kf_dropped=" << r.keyframesDropped
                      << " kf_snapped=" << r.keyframesSnapped
                      << " cubes_removed=" << r.cubesRemoved
                      << " names_renamed=" << r.namesRenamed
                      << " tex_optimized=" << r.texturesOptimized
                      << " tex_bytes_saved=" << r.textureBytesSaved << '\n';
            return 0;
        }
        if (compileCmd->parsed() || y2fShort->parsed()) {
            ProjectOptions opts;
            auto inPath = utf8Path(inDir); auto outPath = outDir.empty() ? std::filesystem::path() : utf8Path(outDir);
            opts.inputDir = inPath; opts.outputDir = outPath; opts.modelName = modelName;
            opts.emitIr = emitIr; opts.compileControllers = !noControllers; opts.embedTextures = !noTextures;
            opts.strictMolang = strictMolang; opts.strictQueries = strictQueries; opts.ffmpegExecutable = ffmpegExe;
            opts.hideVanilla = !keepVanilla;
            opts.firstPersonArmLift = firstPersonArmLift;
            opts.firstPersonArmZ = firstPersonArmZ;
            opts.firstPersonArmScale = firstPersonArmScale;
            opts.firstPersonArmModel = firstPersonArmModel;
            opts.firstPersonArmNoAnim = firstPersonArmNoAnim && !firstPersonArmAnimOpt;
            opts.showCape = showCape;
            opts.firstPersonWalkArms = firstPersonWalkArms;
            opts.includeActionWheel = !noActionWheel;
    opts.inheritMetadata = !noMetadataInherit;
            opts.stripAccessoryRegex = stripAccessoryRegex;
            opts.emitPreserveMeta = !noPreserveFile;
            opts.optLevel = optLevel;
            opts.modelScale = modelScale;
            auto r = ProjectCompiler().compile(opts);
            printDiagnostics(r.diagnostics);
            if (!r.ok()) return 1;
            std::cout << "Compiled Figura avatar (" << r.writtenFiles.size() << " files) into "
                      << pathToUtf8(outPath.empty() ? (inPath / "figura_out") : outPath) << '\n';
            return 0;
        }
        if (molCmd->parsed()) {
            std::string src = !code.empty() ? code : (molFile.empty() ? std::string() : readText(utf8Path(molFile)));
            if (src.empty()) { std::cerr << "error: provide --code or --file\n"; return 2; }
            QueryLayer q(strictQ);
            auto semOpts = q.semanticOptions();
            semOpts.strictMolang = molStrictMolang;
            LuaGenOptions molLopts = q.luaOptions();
            molLopts.optLevel = optLevel;
            auto r = compileMolang(src, semOpts, molLopts,
                                   molMode == "expr" ? MolangOutputMode::Expression : MolangOutputMode::StatementBlock);
            printDiagnostics(r.diagnostics);
            if (!r.ok()) return 1;
            if (!irOut.empty()) writeOut(utf8Path(irOut), programToJson(r.program).dump(2));
            std::string lua = r.lua;
            if (molMode == "chunk") { LuaGenerator gen(molLopts); lua = gen.generateChunk(r.program); }
            writeOut(utf8Path(molOut), lua);
            return 0;
        }
        if (geoCmd->parsed()) {
            GeometryConverter conv;
            GeometryOptions opts; opts.modelName = geoModel; opts.strictMolang = geoStrict; opts.ffmpegExecutable = geoFfmpeg; opts.optLevel = optLevel;
            for (const auto& t : geoTex) opts.textures.push_back(utf8Path(t));
            auto r = conv.convert(ProjectCompiler::loadJsonFile(utf8Path(geoIn)), opts);
            if (!geoAnims.empty()) {
                std::vector<json> docs;
                for (const auto& p : geoAnims) docs.push_back(ProjectCompiler::loadJsonFile(utf8Path(p)));
                auto a = conv.convertAnimations(docs, r.boneUuids, geoStrict, opts.optLevel);
                r.bbmodel["animations"] = a.animations;
                if (geoScale != 1.0) scaleFiguraBbmodel(r.bbmodel, geoScale);
                r.diagnostics.insert(r.diagnostics.end(), a.diagnostics.begin(), a.diagnostics.end());
            }
            if (geoScale != 1.0 && geoAnims.empty()) scaleFiguraBbmodel(r.bbmodel, geoScale);
            printDiagnostics(r.diagnostics, geoIn);
            if (!r.ok()) return 1;
            writeOut(utf8Path(geoOut), r.bbmodel.dump(2));
            return 0;
        }
        if (ctrlCmd->parsed()) {
            std::vector<Diagnostic> diags;
            auto cs = AnimationController::fromJson(ProjectCompiler::loadJsonFile(utf8Path(ctrlIn)), diags);
            ControllerCompileOptions opts; opts.modelName = ctrlModel; opts.strictMolang = ctrlStrict; opts.optLevel = optLevel;
            auto r = ControllerCompiler(opts).compile(cs);
            diags.insert(diags.end(), r.diagnostics.begin(), r.diagnostics.end());
            printDiagnostics(diags, ctrlIn);
            if (hasErrors(diags)) return 1;
            writeOut(utf8Path(ctrlOut), r.lua);
            if (!ctrlIr.empty()) writeOut(utf8Path(ctrlIr), r.ir.dump(2));
            return 0;
        }
        if (spCmd1->parsed() || spCmd2->parsed() || spCmd3->parsed()) {
            std::vector<SkinPackItem> items;
            if (!spArray.empty()) items = parseSkinPackArray(ProjectCompiler::loadJsonFile(utf8Path(spArray)));
            for (const auto& s : spInputs) { SkinPackItem it; it.input = s; items.push_back(it); }
            if (items.empty()) { std::cerr << "error: provide --array or at least one -i/--input model\n"; return 2; }
            SkinPackOptions so;
            so.outputDir = utf8Path(spOut); so.packName = spPackName; so.packDisplayName = spPackDisplay;
            so.stripDefaultGui = !spKeepGui; so.hideArmor = spHideArmor; so.canonicalVanillaBones = spCanonicalBones;
            so.maxAtlasSize = spMaxAtlas; so.formatVersion = spFormat; so.polyMesh = spPolyMesh;
            auto sr = BedrockSkinPackBuilder().build(items, so);
            printDiagnostics(sr.diagnostics);
            if (!sr.ok()) return 1;
            std::cout << "Built Bedrock Persona skin pack (" << items.size() << " skins, " << sr.writtenFiles.size() << " files) into " << spOut << '\n';
            return 0;
        }
        if (prCmd->parsed()) {
            PreviewOptions po;
            if (!prPack.empty()) po.packDir = utf8Path(prPack);
            if (!prGeom.empty()) po.geometryFile = utf8Path(prGeom);
            po.geometryKey = prKey;
            if (!prTex.empty()) po.textureFile = utf8Path(prTex);
            po.output = utf8Path(prOut);
            po.yaw = prYaw; po.pitch = prPitch; po.skinIndex = prSkinIdx; po.cellW = prCellW; po.cellH = prCellH;
            std::vector<Diagnostic> diags;
            bool ok = renderPreviewImage(po, diags);
            for (const auto& d : diags) std::cerr << d.format() << '\n';
            if (!ok) return 2;
            std::cout << "Rendered preview to " << prOut << "\n";
            return 0;
        }
        if (nbsCmdY->parsed() || nbsCmdF->parsed()) {
            bool toYsm = nbsCmdY->parsed();
            if (toYsm && nbsOut.empty() && nbsInto.empty()) { std::cerr << "error: nbs2ysm requires -o/--output or --into\n"; return 1; }
            NbsExportOptions no;
            no.loopOverride = nbsLoop; no.forceLoop = nbsLoop;
            no.intoYsmProjectDir = nbsInto;
            std::vector<Diagnostic> ndiags;
            bool ok = toYsm ? convertNbsToYsm(utf8Path(nbsIn), utf8Path(nbsOut), no, ndiags)
                            : convertNbsToFigura(utf8Path(nbsIn), utf8Path(nbsOut), no, ndiags);
            printDiagnostics(ndiags);
            if (!ok) return 1;
            std::cout << "Converted NBS to " << (toYsm ? (nbsInto.empty() ? "YSM project: " + nbsOut : "YSM extra animation in: " + nbsInto)
                                                              : "Figura avatar: " + nbsOut) << "\n";
            return 0;
        }
        if (mpmCmdY->parsed() || mpmCmdF->parsed()) {
            bool toYsm = mpmCmdY->parsed();
            MpmConvertOptions mo;
            mo.allParts = mpmAll;
            mo.displayName = mpmName;
            mo.modelName = mpmName.empty() ? std::string("mpm_model") : mpmName;
            if (!mpmParts.empty()) mo.selectedParts.push_back(mpmParts);
            std::vector<Diagnostic> mdiags;
            auto bundles = buildMpmScenes(utf8Path(mpmIn), mo, mdiags);
            printDiagnostics(mdiags);
            if (bundles.empty()) return 1;
            bool okAll = true;
            std::filesystem::path outBase = utf8Path(mpmOut);
            for (size_t bi = 0; bi < bundles.size(); ++bi) {
                std::filesystem::path dest = bundles.size() == 1 ? outBase : (outBase / bundles[bi].modelName);
                std::vector<Diagnostic> wdiags;
                bool ok = toYsm ? scene_ir::writeToYsmProject(bundles[bi], dest, wdiags) : scene_ir::writeToFiguraAvatar(bundles[bi], dest, wdiags);
                printDiagnostics(wdiags);
                okAll = okAll && ok;
            }
            if (!okAll) return 1;
            std::cout << "Converted MPM into " << bundles.size() << (toYsm ? " YSM project(s): " : " Figura avatar(s): ") << mpmOut << "\n";
            return 0;
        }
        if (cpmYsmCmd->parsed() || cpmFigCmd->parsed()) {
            bool toYsm = cpmYsmCmd->parsed();
            CpmConvertOptions copts;
            copts.displayName = cpmName;
            copts.modelName = cpmName.empty() ? std::string("cpm_model") : cpmName;
            auto cr = convertCpmInput(utf8Path(cpmIn), copts);
            printDiagnostics(cr.diagnostics);
            if (!cr.ok()) return 1;
            std::vector<Diagnostic> wdiags;
            bool ok = toYsm ? writeCpmYsmProject(cr, utf8Path(cpmOut), wdiags) : writeCpmFiguraAvatar(cr, utf8Path(cpmOut), wdiags);
            printDiagnostics(wdiags);
            if (!ok) return 1;
            std::cout << "Converted CPM project to " << (toYsm ? "YSM project: " : "Figura avatar: ") << cpmOut << "\n";
            return 0;
        }
        if (modelCmd->parsed() || mCmd->parsed()) {
            ModelConvertOptions mo;
            mo.target = gmTo;
            mo.texturePath = gmTex;
            mo.modelName = gmName;
            std::vector<Diagnostic> mdiags;
            bool ok = convertGenericModel(utf8Path(gmIn), utf8Path(gmOut), mo, mdiags);
            printDiagnostics(mdiags);
            if (!ok) return 1;
            std::cout << "Converted model to " << gmTo << " at " << gmOut << "\n";
            return 0;
        }
        if (f2yCmd->parsed() || f2yShort->parsed()) {
            std::string err;
            json bb = loadFiguraModelInput(utf8Path(f2yIn), err);
            if (err.size() && !bb.is_object()) { std::cerr << "error: " << err << '\n'; return 1; }
            if (!bb.is_object()) { std::cerr << "error: failed to load input model\n"; return 1; }
            FiguraToYsmOptions opts;
            opts.modelName = f2yName.empty() ? bb.value("name", std::string("Figura Model")) : f2yName;
            opts.identifier = "geometry.figura_model";
            opts.preserveBones = f2yPB || f2yPAll;
            opts.preserveLabels = f2yPL || f2yPAll;
            opts.preserveGroups = f2yPG || f2yPAll;
            opts.preserveMeta = f2yPM || f2yPAll;
            opts.hideBonesRegex = f2yHideBones;
            opts.fillStandardSlots = f2yFillSlots;
            opts.synthesizeMotion = !f2yNoSynthMotion;
            if (!f2yPFile.empty()) {
                try { opts.preserveData = json::parse(readText(utf8Path(f2yPFile))); }
                catch (const std::exception& e) { std::cerr << "error: cannot read --preserve-file: " << e.what() << '\n'; return 1; }
            }
            auto r = convertFiguraToYsm(bb, opts);
            printDiagnostics(r.diagnostics);
            if (!r.ok()) return 1;
            std::vector<Diagnostic> wdiags;
            if (!writeYsmProjectFiles(r, utf8Path(f2yOut), wdiags)) { printDiagnostics(wdiags); return 1; }
            std::cout << "Converted Figura model to YSM spec-2 project in " << f2yOut << "\n";
            return 0;
        }
        if (tbCmd1->parsed() || tbCmd3->parsed()) {
            auto inPath = utf8Path(tbIn);
            auto outPath = utf8Path(tbOut);
            if (std::filesystem::is_directory(inPath)) {
                auto candidate = inPath / "main.bbmodel";
                if (!std::filesystem::exists(candidate)) {
                    candidate.clear();
                    std::vector<std::filesystem::path> bbs;
                    for (const auto& entry : std::filesystem::directory_iterator(inPath))
                        if (entry.is_regular_file() && entry.path().extension() == ".bbmodel") bbs.push_back(entry.path());
                    std::sort(bbs.begin(), bbs.end());
                    if (!bbs.empty()) candidate = bbs.front();
                }
                if (candidate.empty() || !std::filesystem::exists(candidate)) {
                    std::cerr << "error: no .bbmodel file found in directory: " << tbIn << '\n';
                    return 2;
                }
                inPath = candidate;
            }
            BedrockExportOptions bopts;
            bopts.formatVersion = tbFormat;
            bopts.identifierOverride = tbName;
            bopts.extractTextures = !tbNoTex;
            bopts.liftRotatedCubes = !tbKeepCubeRot;
            bopts.legacyFormat = tbLegacy;
            if (tbPolyMesh) bopts.formatVersion = "1.8.0";
            bopts.allowExternalTextures = tbAllowExtTex;
            bopts.sourceDir = inPath.parent_path();
            BedrockExportResult br = BedrockExporter().convert(ProjectCompiler::loadJsonFile(inPath), bopts);
            printDiagnostics(br.diagnostics);
            if (!br.ok()) return 1;

            std::filesystem::path geoFile, texDir;
            if (outPath.extension() == ".json") {
                geoFile = outPath;
                texDir = outPath.parent_path() / "textures";
            } else {
                geoFile = outPath / "main.json";
                texDir = outPath / "textures";
            }
            writeOut(geoFile, br.geometry.dump());
            std::filesystem::create_directories(texDir);
            int texCount = 0;
            for (const auto& kv : br.textures) {
                if (!out::writeBytes(texDir / utf8Path(kv.first), kv.second)) {
                    std::cerr << "error [output] cannot write texture: " << pathToUtf8(texDir / utf8Path(kv.first)) << '\n';
                    return 1;
                }
                ++texCount;
            }
            std::size_t boneCount = 0;
            if (br.geometry.contains("minecraft:geometry")) boneCount = br.geometry["minecraft:geometry"][0]["bones"].size();
            else {
                for (auto it = br.geometry.begin(); it != br.geometry.end(); ++it)
                    if (it.key() != "format_version" && it.value().is_object() && it.value().contains("bones")) boneCount = it.value()["bones"].size();
            }
            std::cout << "Exported Bedrock geometry (" << boneCount
                      << " bones) to " << pathToUtf8(geoFile) << " and " << texCount << " texture(s)" << '\n';
            return 0;
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 2;
    }
    return 0;
}

#ifdef _WIN32
#include <windows.h>
int wmain(int argc, wchar_t* wargv[]) {
    std::vector<std::string> narrow;
    std::vector<char*> ptrs;
    narrow.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        int len = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s(len > 0 ? len - 1 : 0, '\0');
        if (len > 1) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), len, nullptr, nullptr);
        narrow.push_back(std::move(s));
    }
    ptrs.reserve(narrow.size());
    for (auto& s : narrow) ptrs.push_back(s.data());
    return runMain(argc, ptrs.data());
}
#else
int main(int argc, char** argv) { return runMain(argc, argv); }
#endif
