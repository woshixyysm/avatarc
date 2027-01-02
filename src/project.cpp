// SPDX-License-Identifier: AGPL-3.0-only
#include "project_internal.hpp"
#include <cstdlib>
#include "ysm2figura/project.hpp"
#include "ysm2figura/output.hpp"
#include "ysm2figura/path_safety.hpp"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

namespace ysm2f {

using namespace project_internal;

ProjectResult ProjectCompiler::compile(const ProjectOptions& options) const {
    ProjectResult result;
    std::filesystem::path root = options.inputDir;
    if (!std::isfinite(options.firstPersonArmLift)) {
        result.diagnostics.push_back({Severity::Error, "project", "first-person arm lift must be a finite number", {}, {}});
        return result;
    }
    if (!std::isfinite(options.firstPersonArmScale) || options.firstPersonArmScale <= 0.05) {
        result.diagnostics.push_back({Severity::Error, "project", "first-person arm scale must be a finite number > 0.05", {}, {}});
        return result;
    }
    std::regex accessoryPattern;
    const bool stripAccessories = !options.stripAccessoryRegex.empty();
    if (stripAccessories) {
        try {
            accessoryPattern = std::regex(options.stripAccessoryRegex,
                std::regex_constants::ECMAScript | std::regex_constants::icase);
        } catch (const std::regex_error& e) {
            result.diagnostics.push_back({Severity::Error, "project", "invalid accessory bone regex: " + std::string(e.what()), {}, {}});
            return result;
        }
    }
    if (!std::filesystem::is_directory(root)) {
        result.diagnostics.push_back({Severity::Error, "project", "input directory does not exist: " + pathToUtf8(root), {}, {}});
        return result;
    }

    json manifest = json::object();
    bool modern = std::filesystem::exists(root / "ysm.json");
    if (modern) {
        std::filesystem::path canonManifest;
        if (!containedCanonicalPath(root, root / "ysm.json", canonManifest)) {
            result.diagnostics.push_back({Severity::Error, "project.path", "ysm.json resolves outside model root (unsafe symlink or canonicalization failure)", {}, {}});
            return result;
        }
        try { manifest = loadJsonFile(canonManifest); }
        catch (const std::exception& e) { result.diagnostics.push_back({Severity::Error, "project.json", std::string("invalid ysm.json: ") + e.what(), {}, {}}); return result; }
    }
    json playerFiles = modern && manifest.value("files", json::object()).is_object() ? manifest["files"].value("player", json::object()) : json::object();

    std::string mainRel;
    auto models = modelPaths(playerFiles, root, mainRel, result.diagnostics);
    if (hasErrors(result.diagnostics)) return result;
    if (models.empty()) {
        std::filesystem::path canonMain;
        if (std::filesystem::exists(root / "main.json") && containedCanonicalPath(root, root / "main.json", canonMain)) {
            mainRel = "main.json"; models.push_back(canonMain);
        } else if (std::filesystem::exists(root / "main.json")) {
            result.diagnostics.push_back({Severity::Error, "project.path", "legacy main.json fails root containment or canonicalization", {}, {}});
            return result;
        }
        else { result.diagnostics.push_back({Severity::Error, "project", "no main player model found (expected ysm.json files.player.model.main or legacy main.json)", {}, {}}); return result; }
    }

    GeometryConverter geoConverter;
    GeometryOptions geoOpts;
    geoOpts.modelName = options.modelName;
    geoOpts.strictMolang = options.strictMolang;
    geoOpts.optLevel = options.optLevel;
    geoOpts.ffmpegExecutable = options.ffmpegExecutable;

    std::vector<std::filesystem::path> textures;
    if (options.embedTextures && playerFiles.contains("texture")) {
        const auto& t = playerFiles["texture"];
        std::filesystem::path tp;
        if (t.is_string()) { if (resolveManifestPath(root, t.get<std::string>(), "texture", result.diagnostics, tp)) textures.push_back(tp); }
        else if (t.is_array()) {
            for (const auto& item : t) {
                if (item.is_string() && resolveManifestPath(root, item.get<std::string>(), "texture", result.diagnostics, tp)) textures.push_back(tp);
                else if (item.is_object() && item.contains("uv") && item["uv"].is_string() &&
                         resolveManifestPath(root, item["uv"].get<std::string>(), "texture.uv", result.diagnostics, tp)) textures.push_back(tp);
            }
        }
    }
    if (hasErrors(result.diagnostics)) return result;
    if (textures.empty() && !modern) {
        // Legacy packs have no manifest: choose the main player atlas deterministically and skip
        // auxiliary textures that belong to side geometry files (e.g. arrow.json + arrow.png).
        std::error_code ec;
        std::vector<std::filesystem::path> pngs;
        for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
            std::filesystem::path canonPng;
            if (entry.is_regular_file(ec) && entry.path().extension() == ".png" &&
                containedCanonicalPath(root, entry.path(), canonPng)) pngs.push_back(canonPng);
        }
        std::sort(pngs.begin(), pngs.end(), [](const auto& a, const auto& b) {
            return pathToUtf8(a.filename()) < pathToUtf8(b.filename());
        });
        auto lower = [](std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); return s; };
        std::filesystem::path chosen;
        for (const char* exact : {"texture", "default", "main"}) {
            for (const auto& p : pngs) {
                if (lower(pathToUtf8(p.stem())) == exact) { chosen = p; break; }
            }
            if (!chosen.empty()) break;
        }
        if (chosen.empty()) {
            std::set<std::string> auxStems;
            std::string mainStem = pathToUtf8(models.front().stem());
            for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
                if (!entry.is_regular_file(ec) || entry.path().extension() != ".json") continue;
                std::string js = pathToUtf8(entry.path().stem());
                if (js != mainStem) auxStems.insert(js);
            }
            std::vector<std::filesystem::path> candidates;
            for (const auto& p : pngs) {
                std::string stem = pathToUtf8(p.stem());
                if (stem != mainStem && auxStems.count(stem)) continue;
                candidates.push_back(p);
            }
            if (candidates.empty()) candidates = pngs;
            // The main player atlas is generally the largest PNG in the legacy pack.
            bool have = false;
            std::uintmax_t bestSize = 0;
            for (const auto& p : candidates) {
                std::error_code sec;
                std::uintmax_t sz = std::filesystem::file_size(p, sec);
                if (!have || (!sec && sz > bestSize)) {
                    chosen = p; bestSize = sec ? 0 : sz; have = true;
                }
            }
        }
        if (!chosen.empty()) textures.push_back(chosen);
    }
    geoOpts.textures = textures;

    json mainGeometry;
    try { mainGeometry = loadJsonFile(models.front()); }
    catch (const std::exception& e) { result.diagnostics.push_back({Severity::Error, "project.json", std::string("cannot read main geometry: ") + e.what(), {}, {}}); return result; }
    std::set<std::string> strippedBoneNames;
    if (stripAccessories) {
        strippedBoneNames = stripAccessoryBones(mainGeometry, accessoryPattern);
        if (strippedBoneNames.empty()) {
            result.diagnostics.push_back({Severity::Warning, "project", "accessory regex did not match any bone names: " + options.stripAccessoryRegex, {}, {}});
        }
    }
    GeometryResult geo;
    try { geo = geoConverter.convert(mainGeometry, geoOpts); }
    catch (const std::exception& e) { result.diagnostics.push_back({Severity::Error, "project.json", std::string("cannot convert main geometry: ") + e.what(), {}, {}}); return result; }
    result.diagnostics.insert(result.diagnostics.end(), geo.diagnostics.begin(), geo.diagnostics.end());
    if (models.size() > 1)
        result.diagnostics.push_back({Severity::Warning, "project", "multiple player models declared; main model is packed into the animated .bbmodel", {}, {}});

    // Keep the author's swim root pitch/position tracks intact (earlier overrides clobbered both
    // authored 72.5-degree root poses and Molang-script bones such as "molang" without parents).
    auto animDocs = loadAnimationFiles(playerFiles, root, result.diagnostics);
    if (hasErrors(result.diagnostics)) return result;
    stripAccessoryAnimationTracks(animDocs, strippedBoneNames);
    // Official YSM AnimationStore fallback: when a model omits swing_hand, SwingPredicate's default branch
    // resolves it from the built-in default animation library (builtin/default main.animation.json), whose
    // generic RightArm / RightForeArm tracks apply to standard-named arm bones. Appended last so model-local
    // definitions always win in convertAnimations and only bones present in this model are included.
    bool injectedFallbackSwingHand = false;
    {
        bool modelHasSwingHand = false;
        for (const auto& r : animDocs) {
            if (r.is_object() && r.contains("animations") && r["animations"].is_object() && r["animations"].contains("swing_hand")) {
                modelHasSwingHand = true; break;
            }
        }
        if (!modelHasSwingHand) {
            json fb = json::parse(R"SHJSON({"animations":{"swing_hand":{"animation_length":0.375,"bones":{"RightArm":{"rotation":{"0.0":{"post":[0,0,0],"lerp_mode":"catmullrom"},"0.0833":{"post":[3.52,-3.88,26.13],"lerp_mode":"catmullrom"},"0.1667":{"post":[-40.5,-27,28],"lerp_mode":"catmullrom"},"0.25":{"post":[-47.07,-27.77,9.3],"lerp_mode":"catmullrom"},"0.2917":{"post":[-37.62,-16.75,3.67],"lerp_mode":"catmullrom"},"0.3333":{"post":[-10.22,-7.69,1.48],"lerp_mode":"catmullrom"},"0.375":{"post":[0,0,0],"lerp_mode":"catmullrom"}}},"RightForeArm":{"rotation":{"0.0":{"post":[0,0,0],"lerp_mode":"catmullrom"},"0.0417":{"post":[-17.97,0,0],"lerp_mode":"catmullrom"},"0.0833":{"post":[-122.5,0,0],"lerp_mode":"catmullrom"},"0.2083":{"post":[-76.22,0,0],"lerp_mode":"catmullrom"},"0.25":{"post":[-15,0,0],"lerp_mode":"catmullrom"},"0.2917":{"post":[-0.78,0,0],"lerp_mode":"catmullrom"},"0.375":{"post":[0,0,0],"lerp_mode":"catmullrom"}}}}}}})SHJSON");
            auto& bones = fb["animations"]["swing_hand"]["bones"];
            json mappedBones = json::object();
            auto lowerStr = [](std::string s) { for (auto& ch : s) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a'); return s; };
            for (auto bit = bones.begin(); bit != bones.end(); ++bit) {
                std::string bn = bit.key();
                if (!geo.boneUuids.count(bn)) {
                    std::string want = lowerStr(bn);
                    for (const auto& kv : geo.boneUuids) if (lowerStr(kv.first) == want) { bn = kv.first; break; }
                }
                if (geo.boneUuids.count(bn)) mappedBones[bn] = bit.value();
            }
            if (!mappedBones.empty()) {
                bones = mappedBones;
                animDocs.push_back(fb);
                injectedFallbackSwingHand = true;
            }
        }
    }
    std::vector<ScaleVisibilityBinding> visBindings;
    auto animConv = geoConverter.convertAnimations(animDocs, geo.boneUuids, options.strictMolang, options.optLevel, &visBindings);
    result.diagnostics.insert(result.diagnostics.end(), animConv.diagnostics.begin(), animConv.diagnostics.end());
    geo.bbmodel["animations"] = animConv.animations;
    if (options.modelScale != 1.0) scaleFiguraBbmodel(geo.bbmodel, options.modelScale);
    // Apply manifest width_scale / height_scale (YSM scales model width on X/Z and height on Y) directly
    // into baked geometry and position keyframes so avatar dimensions match official YSM sizing.
    if (manifest.contains("properties") && manifest["properties"].is_object()) {
        double ws = manifest["properties"].value("width_scale", 1.0);
        double hs = manifest["properties"].value("height_scale", 1.0);
        if (std::isfinite(ws) && std::isfinite(hs) && ws > 0.0 && hs > 0.0 && (ws != 1.0 || hs != 1.0))
            scaleFiguraBbmodelAxes(geo.bbmodel, ws, hs, ws);
    }

    std::vector<AnimationController> controllers;
    ControllerCompileResult ctrlOut;
    if (!project_internal::buildProjectControllers(playerFiles, root, modern, options, geo.bbmodel["animations"],
                                                   animConv.shortToFull, animDocs, controllers, ctrlOut, result.diagnostics,
                                                   injectedFallbackSwingHand))
        return result;

    std::string functionDefs;
    std::vector<std::string> initScripts, updateScripts;
    if (!project_internal::loadProjectMolangFunctions(root, playerFiles, manifest, modern, options,
                                                      functionDefs, initScripts, updateScripts, result.diagnostics))
        return result;


    QueryLayer queryLayer(options.strictQueries || options.strictMolang);
    SemanticOptions sem = queryLayer.semanticOptions();
    sem.strictQueries = options.strictQueries || options.strictMolang;
    sem.strictMolang = options.strictMolang;
    LuaGenOptions lopts = queryLayer.luaOptions();
    lopts.optLevel = options.optLevel;

    std::string avatarLua;
    // Parallel head-pitch tracks (e.g. `-clamp(ysm.head_pitch) - (-q.head_y_rotation)`) are authored as
    // soft-limit COMPENSATION layered on top of Figura's vanilla Head offsetRot, not as a replacement
    // for it. Keep vanilla head pitch and only clamp the combined true rotation below.
    avatarLua += "_G.__ysm_parallel_head_pitch = false\n";
    // License boundary: avatarc itself is AGPL-3.0-only (see LICENSE), but standalone generated Lua output
    // is emitted WITHOUT an attached AGPL/copyright header by default. Keep emitted comments functional only.
    avatarLua += "-- Compiled by avatarc. Direct Lua + native Figura Animation API; no Molang interpreter.\n";
    if (options.hideVanilla) {
        // Must be the very first executable statements so later controller setup cannot prevent hiding.
        avatarLua += "vanilla_model.PLAYER:setVisible(false);\nvanilla_model.ARMOR:setVisible(false);\n";
        if (!options.showCape) avatarLua += "vanilla_model.CAPE:setVisible(false);\n";
        avatarLua += "vanilla_model.ELYTRA:setVisible(false);\n";
    }
    std::ostringstream armLiftVal;
    armLiftVal << options.firstPersonArmLift;
    avatarLua += "_G.__ysm_first_person_arm_lift = " + armLiftVal.str() + "\n";
    avatarLua += "_G.__ysm_first_person_arm_z = " + std::to_string(options.firstPersonArmZ) + "\n";
    {
        std::ostringstream armScaleVal;
        armScaleVal << options.firstPersonArmScale;
        avatarLua += "_G.__ysm_first_person_arm_scale = " + armScaleVal.str() + "\n";
    }
    avatarLua += std::string("_G.__ysm_first_person_arm_no_anim = ") + (options.firstPersonArmNoAnim ? "true\n" : "false\n");
    avatarLua += std::string("_G.__ysm_first_person_walk_arms = ") + (options.firstPersonWalkArms ? "true\n" : "false\n");
    // Bones driven by the model's dedicated fp_arm animation domain (official YSM first-person arm domain).
    // During FP bind-pose lock these bones still play FP-specific tracks; body-only animation channels are filtered.
    {
        std::set<std::string> fpBones;
        std::vector<Diagnostic> fpDiags;
        auto lowStr = [](std::string s) {
            for (auto& ch : s) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
            return s;
        };
        if (playerFiles.is_object() && playerFiles.contains("animation") && playerFiles["animation"].is_object()) {
            const auto& am = playerFiles["animation"];
            if (am.contains("fp_arm") && am["fp_arm"].is_string()) {
                std::filesystem::path fpFile;
                if (resolveManifestPath(root, am["fp_arm"].get<std::string>(), "animation.fp_arm", fpDiags, fpFile)) {
                    try {
                        json fdoc = loadJsonFile(fpFile);
                        if (fdoc.is_object() && fdoc.contains("animations") && fdoc["animations"].is_object()) {
                            for (auto ait = fdoc["animations"].begin(); ait != fdoc["animations"].end(); ++ait) {
                                const json& av = ait.value();
                                if (!av.is_object() || !av.contains("bones") || !av["bones"].is_object()) continue;
                                for (auto bit = av["bones"].begin(); bit != av["bones"].end(); ++bit) {
                                    std::string bn = bit.key();
                                    if (!geo.boneUuids.count(bn)) {
                                        std::string want = lowStr(bn);
                                        bn.clear();
                                        for (const auto& kv : geo.boneUuids) {
                                            if (lowStr(kv.first) == want) { bn = kv.first; break; }
                                        }
                                    }
                                    if (!bn.empty() && geo.boneUuids.count(bn)) fpBones.insert(bn);
                                }
                            }
                        }
                    } catch (...) {}
                }
            }
        }
        avatarLua += "_G.__ysm_fp_anim_bones = {";
        for (const auto& bn : fpBones) avatarLua += "[" + luaQuote(bn) + "]=true,";
        avatarLua += "}\n";
    }
    // View-layer glue (preRender matrix hooks, ParentType writes) keeps guarded boundaries and per-render
    // held-item visibility: engine item layers and bone customizations can interact per render pass, whereas
    // controller/entity-state helpers above/below use direct verified calls.
    avatarLua += R"LUA(function __ysm_reset_parent_types(part)
  if part == nil then return end
  local okPt, pt = pcall(function() return part:getParentType() end)
  local okN, nm = pcall(function() return part:getName() end)
  if okPt and pt and pt ~= 'None' and pt ~= 'Model' then
    -- Only Head keeps its vanilla ParentType (needed for vanilla head look). Arms must NOT keep LeftArm/RightArm:
    -- Figura's matrix-only pass (which builds RightItemPivot/LeftItemPivot matrices for held items) runs
    -- applyVanillaTransforms WITHOUT preRender, so vanilla arm walk/swing/item pose would still drive the held
    -- sword/item even when preRender cleared it for the visible model. Item pivots keep their own parent types.
    local keepRoot = false
    local keepPivot = (pt == 'RightItemPivot' or pt == 'LeftItemPivot')
    local keepArm = false
    if not keepRoot and not keepPivot and not keepArm then
      pcall(function() part:setParentType('Model') end)
    end
  end
  local ok, ch = pcall(function() return part:getChildren() end)
  if ok and type(ch) == 'table' then for _, c in pairs(ch) do __ysm_reset_parent_types(c) end end
end
local __ysm_arm_bp = {}
local __ysm_head_bp = {}
function __ysm_setup_head_limit()
  local function walk(p)
    if p == nil then return nil end
    if p.getName and p:getName() == 'Head' and p.setOffsetRot and p.setPreRender then return p end
    local ok, ch = pcall(function() return p:getChildren() end)
    if ok and type(ch) == 'table' then for _, c in pairs(ch) do local r = walk(c); if r then return r end end end
    return nil
  end
  local ok, head = pcall(function() return walk(models and (models.main or models[_G.__ysm_model_name])) end)
  if ok and head then
    pcall(function()
      head:setPreRender(function(delta, renderMode, part)
        pcall(function()
        if part:getParentType() ~= 'Model' then pcall(function() part:setParentType('Model') end) end
        local okR, r = pcall(function() return player:getRot(delta) end)
        if not okR or not r then okR, r = pcall(function() return player:getRot() end) end
        local okB, by = pcall(function() return player:getBodyYaw(delta) end)
        if not okB or by == nil then by = r and (r.y or 0) or 0 end
        if r then
          local yaw = ((tonumber(r.y) or 0) - (tonumber(by) or 0) + 180) % 360 - 180
          local pitch = tonumber(r.x) or 0
          if yaw > 80 then yaw = 80 elseif yaw < -80 then yaw = -80 end
          if pitch > 60 then pitch = 60 elseif pitch < -60 then pitch = -60 end
          -- Absolute offset (same sign mapping as Figura PartData.rot: -xRot, -yRot), never accumulates.
          part:setOffsetRot(-pitch, -yaw, 0)
        end
        end)
      end)
    end)
  end
end

__ysm_reset_parent_types(models and (models.main or models[_G and _G.__ysm_model_name]))
__ysm_setup_head_limit()
-- Generic first-person arm handling: per-bone static local matrix lock (blocks all animPos/animRot/animScale
-- channels via setMatrix dirty=false), rigid root lift and uniform scale around shoulder pivot, and stable
-- ParentType + FP hand-pass activation. Restores normal matrix recalculation and offsets on FP->TP transition.
local __ysm_lift_attached = false
-- Do NOT force renderer.renderLeftArm/renderRightArm: those flags force-render the arm pass even while holding
-- items or for an empty offhand. Leave them nil (native Figura/vanilla hand-pass scheduling: empty offhand stays
-- unrendered; main-hand pass renders normally). Reset once here in case an older script left overrides behind.
pcall(function() if renderer then renderer:setRenderLeftArm(nil); renderer:setRenderRightArm(nil) end end)
local function __ysm_ensure_arm_clean()
  if __ysm_lift_attached then return end
  local root = models and (models.main or models[_G and _G.__ysm_model_name])
  if not root then return end
  local found = {}
  local function walk(p)
    if not p then return end
    local okN, nm = pcall(function() return p:getName() end)
    if okN and (nm == 'LeftArm' or nm == 'RightArm') and not found[nm] and p.setPreRender and p.setMatrix then
      found[nm] = p
    end
    local ok, ch = pcall(function() return p:getChildren() end)
    if ok and type(ch) == 'table' then for _, c in pairs(ch) do walk(c) end end
  end
  pcall(function() walk(root) end)
  if not (found.LeftArm or found.RightArm) then return end
  __ysm_lift_attached = true
  for _, nm in ipairs({'LeftArm', 'RightArm'}) do
    local p = found[nm]
    if p then
      local sub = {}
      local function collect(q)
        sub[#sub + 1] = q
        local ok, ch = pcall(function() return q:getChildren() end)
        if ok and type(ch) == 'table' then for _, c in pairs(ch) do collect(c) end end
      end
      collect(p)
      local function resetOff()
        for _, bp in ipairs(sub) do
          pcall(function() bp:setOffsetRot(0, 0, 0); bp:setOffsetScale(1, 1, 1) end)
        end
      end
      local function invScale(v)
        v = tonumber(v) or 1
        if math.abs(v) < 0.0001 then return 1 end
        return 1 / v
      end
      p:setPreRender(function(delta, renderMode, part)
        local fp = (renderMode == 'FIRST_PERSON' or renderMode == 'FIRST_PERSON_WORLD')
        if not fp then
          resetOff()
          if part:getParentType() ~= 'Model' then pcall(function() part:setParentType('Model') end) end
          return
        end
        pcall(function() part:setParentType(nm) end)
        if _G.__ysm_first_person_arm_no_anim ~= false then
          local keep = _G.__ysm_fp_anim_bones or {}
          local rsc = tonumber(_G.__ysm_first_person_arm_scale) or 1.0
          for _, bp in ipairs(sub) do
            local ok, bn = pcall(function() return bp:getName() end)
            if ok and bn and keep[bn] then
              pcall(function() bp:setOffsetRot(0, 0, 0); bp:setOffsetScale(1, 1, 1) end)
            else
              pcall(function()
                local ar = bp:getAnimRot()
                local as = bp:getAnimScale()
                bp:setOffsetRot(0 - (ar.x or 0), 0 - (ar.y or 0), 0 - (ar.z or 0))
                local sx, sy, sz = invScale(as.x), invScale(as.y), invScale(as.z)
                if bp == part then sx, sy, sz = sx * rsc, sy * rsc, sz * rsc end
                bp:setOffsetScale(sx, sy, sz)
              end)
            end
          end
        else
          resetOff()
        end
      end)
    end
  end
end
pcall(__ysm_ensure_arm_clean)
-- With arm ParentType = LeftArm/RightArm, Figura applyVanillaTransforms adds vanilla arm rotations on top of
-- keyframed arm rotations unless overrideVanillaRot() (animationOverride bit 1) is set by a playing channel.
-- Enabling overrideRot on all avatar animations makes arm keyframe tracks win over vanilla walk/bow/attack poses
-- while keeping vanilla pivot positioning (overridePos untouched) used by first-person arm placement.
-- FP-only ParentType window: arm ParentType becomes LeftArm/RightArm only during FP child traversal; restored to Model afterwards.
pcall(function()
  local root = models and (models.main or models[_G and _G.__ysm_model_name])
  if not root or not root.setPreRender or not root.setPostRender then return end
  local armMap = {}
  local function walk(p)
    if not p then return end
    local okN, nm = pcall(function() return p:getName() end)
    if okN and (nm == 'LeftArm' or nm == 'RightArm') and not armMap[nm] then armMap[nm] = p end
    local ok, ch = pcall(function() return p:getChildren() end)
    if ok and type(ch) == 'table' then for _, c in pairs(ch) do walk(c) end end
  end
  walk(root)
  root:setPreRender(function(delta, renderMode, part)
    local fpPass = (renderMode == 'FIRST_PERSON' or renderMode == 'FIRST_PERSON_WORLD')
    for nm, p in pairs(armMap) do
      pcall(function()
        local want = fpPass and nm or 'Model'
        if p:getParentType() ~= want then p:setParentType(want) end
      end)
    end
  end)
  root:setPostRender(function(delta, renderMode, part)
    for _, p in pairs(armMap) do
      pcall(function() if p:getParentType() ~= 'Model' then p:setParentType('Model') end end)
    end
  end)
end)
pcall(function()
  if animations and animations.getAnimations then
    for _, a in ipairs(animations:getAnimations()) do
      pcall(function() a:setOverrideRot(true) end)
    end
  end
end)
)LUA";
    avatarLua += "_G.v = _G.v or {}; v = _G.v; local v = _G.v\n";
    avatarLua += "_G.__ysm = _G.__ysm or { time = 0 }\n";
    avatarLua += "_G.__ysm_ctrl = _G.__ysm_ctrl or {}; if _G.__ysm_ctrl.parcool_state == nil then _G.__ysm_ctrl.parcool_state = '' end\n";
    avatarLua += "_G.__ysm_ysm_state = _G.__ysm_ysm_state or {}\n";
    avatarLua += "_G.__ysm_model_name = " + luaQuote(options.modelName) + "\n";
    avatarLua += R"LUA(-- Compatibility helpers (plain math and verified Figura state queries, no Molang interpreter).
local function __num(v, d) return type(v) == 'number' and v or d end
)LUA";
    if (options.optLevel >= 2) avatarLua += R"LUA(local __ysm_hy_frame, __ysm_hy_val = -1, 0
function __ysm_head_yaw()
  local rf = rawget(_G, '__ysm_rf')
  if type(rf) == 'number' and rf == __ysm_hy_frame then return __ysm_hy_val end
  local res = 0
  if player and player:isLoaded() then
    local dlt = _G.delta or 1
    local r = player:getRot(dlt)
    local by = player:getBodyYaw(dlt)
    if r then
      if by == nil then by = r.y or 0 end
      local d = ((r.y or 0) - by + 180) % 360 - 180
      if d > 85 then d = 85 elseif d < -85 then d = -85 end
      res = -d
    end
  end
  if type(rf) == 'number' then __ysm_hy_frame = rf; __ysm_hy_val = res end
  return res
end)LUA";
    else avatarLua += R"LUA(function __ysm_head_yaw()
  if not (player and player:isLoaded()) then return 0 end
  local dlt = _G.delta or 1
  local r = player:getRot(dlt)
  local by = player:getBodyYaw(dlt)
  if not r then return 0 end
  if by == nil then by = r.y or 0 end
  local d = ((r.y or 0) - by + 180) % 360 - 180
  if d > 85 then d = 85 elseif d < -85 then d = -85 end
  return -d
end)LUA";
    avatarLua += R"LUA(
function __ysm_bone_vec(kind, name)
  local root = models and models[_G.__ysm_model_name]
  local part = root and root[name]
  if not part then return {x = 0, y = 0, z = 0} end
  local v
  if kind == 'rot' then v = part:getRot()
  elseif kind == 'pivot' then v = part:getPivot()
  elseif kind == 'scale' then v = part:getScale()
  else v = part:getPos() end
  if v then return {x = __num(v.x, 0), y = __num(v.y, 0), z = __num(v.z, 0)} end
  return {x = 0, y = 0, z = 0}
end
local __filters = {}
local __phys_last_clock = nil
-- Springs integrate ONCE per render frame for all registered filters; keyframe getters only update
-- inputs and read the latest simulated value (so multiple keyframes sharing a key never over-integrate).
local function __advance_filter(s, dt)
  if s.kind == 1 then
    local r = math.max(0.001, tonumber(s.b) or 1)
    local w = math.min(2, math.max(0, dt / r))
    s.value = (1 - w) * (s.value or 0) + w * (tonumber(s.input) or 0)
    return
  end
  local frequency = math.min(math.max(tonumber(s.a) or 1, 0.01), 5)
  local coefficient = math.min(math.max(tonumber(s.b) or 1, 0), 1)
  local response = tonumber(s.c) or 1
  local input = tonumber(s.input) or 0
  local k1 = coefficient / math.pi / frequency
  local k2 = 1 / (2 * math.pi * frequency) / (2 * math.pi * frequency)
  local k3 = response * coefficient / 2 / math.pi / frequency
  local inputFunctionDot = (input - (s.prev_input or 0)) / dt
  s.prev_input = input
  local maxTimeStep = math.sqrt(math.max(1e-12, 4 * k2 + k1 * k1)) - k1
  local cycleTime = (maxTimeStep > 1e-6) and math.ceil(dt / maxTimeStep) or 8
  if cycleTime < 1 then cycleTime = 1 elseif cycleTime > 64 then cycleTime = 64 end
  local h = dt / cycleTime
  local pos = s.pos or 0
  local vel = s.vel or 0
  for _ = 1, cycleTime do
    pos = pos + h * vel
    vel = vel + h * (k3 * inputFunctionDot + input - pos - k1 * vel) / k2
  end
  s.pos, s.vel, s.value = pos, vel, pos
end
function __ysm_physics_step()
  local now = (os ~= nil and type(os.clock) == 'function') and os.clock() or ((_G.__ysm and _G.__ysm.time) or 0)
  local dt = 1 / 60
  if __phys_last_clock and now > __phys_last_clock then dt = math.min(0.05, now - __phys_last_clock) end
  __phys_last_clock = now
  if dt < 0.0005 then dt = 0.0005 end
  for _, s in pairs(__filters) do __advance_filter(s, dt) end
end
function __ysm_first_order(key, input, response)
  local k = tostring(key or 'default')
  if type(input) == 'function' then input = input() end
  local s = __filters[k]
  if not s then s = {kind = 1, value = 0}; __filters[k] = s end
  s.kind = 1; s.input = tonumber(input) or 0; s.b = tonumber(response) or 1
  return s.value or 0
end
function __ysm_second_order(key, input, frequency, coefficient, response)
  local k = tostring(key or 'default')
  if type(input) == 'function' then input = input() end
  local s = __filters[k]
  if not s then s = {kind = 2, pos = 0, vel = 0, prev_input = 0, value = 0}; __filters[k] = s end
  s.kind = 2; s.input = tonumber(input) or 0
  s.a = tonumber(frequency) or 1; s.b = tonumber(coefficient) or 1; s.c = tonumber(response) or 1
  return s.value or 0
end
function __ysm_smooth_time()
  -- LuaJ's OsLib.clock() is wall-clock seconds: (System.currentTimeMillis() - t0) / 1000.0 (verified in LuaJ bytecode).
  if os ~= nil and type(os.clock) == 'function' then return os.clock() end
  return (_G.__ysm and _G.__ysm.time) or 0
end
local __permut = {}
do
  local base = {}
  for i = 0, 255 do base[i + 1] = i end
  local s = 12345
  for i = 256, 2, -1 do
    s = (s * 1103515245 + 12345) % 2147483648
    local j = (s % i) + 1
    base[i], base[j] = base[j], base[i]
  end
  for i = 1, 512 do __permut[i] = base[(i - 1) % 256 + 1] end
end
local function __pfade(t) return t * t * t * (t * (t * 6 - 15) + 10) end
local function __plerp(t, a, b) return a + t * (b - a) end
local function __pgrad(h, x, y, z)
  local m = h % 16
  local u = m < 8 and x or y
  local v = (m < 4) and y or ((m == 12 or m == 14) and x or z)
  return ((h % 2 == 0) and u or -u) + ((h % 4 == 0) and v or -v)
end
local function __perm(i) return __permut[(i % 256) + 1] end
function __ysm_perlin_noise(seed, x, y, z)
  local s = math.floor(tonumber(seed) or 0)
  local fx = (tonumber(x) or 0) + (s % 256) * 0.61803398875
  local fy = (tonumber(y) or 0) + (math.floor(s / 256) % 256) * 0.75487766624
  local fz = (tonumber(z) or 0) + (math.floor(s / 65536) % 256) * 0.56984029099
  local X = math.floor(fx) % 256; local Y = math.floor(fy) % 256; local Z = math.floor(fz) % 256
  fx = fx - math.floor(fx); fy = fy - math.floor(fy); fz = fz - math.floor(fz)
  local u = __pfade(fx); local v = __pfade(fy); local w = __pfade(fz)
  local A = __perm(X) + Y; local AA = __perm(A) + Z; local AB = __perm(A + 1) + Z
  local B = __perm(X + 1) + Y; local BA = __perm(B) + Z; local BB = __perm(B + 1) + Z
  return __plerp(w,
    __plerp(v, __plerp(u, __pgrad(__perm(AA), fx, fy, fz), __pgrad(__perm(BA), fx - 1, fy, fz)),
               __plerp(u, __pgrad(__perm(AB), fx, fy - 1, fz), __pgrad(__perm(BB), fx - 1, fy - 1, fz))),
    __plerp(v, __plerp(u, __pgrad(__perm(AA + 1), fx, fy, fz - 1), __pgrad(__perm(BA + 1), fx - 1, fy, fz - 1)),
               __plerp(u, __pgrad(__perm(AB + 1), fx, fy - 1, fz - 1), __pgrad(__perm(BB + 1), fx - 1, fy - 1, fz - 1))))
end
local function __slot_index(slot)
  if type(slot) == 'number' then return math.floor(slot) end
  local s = tostring(slot or 'mainhand')
  return ({mainhand=1, offhand=2, feet=3, legs=4, chest=5, head=6})[s] or 1
end
local function __item_cat_match_id(path, cat)
  if path == cat then return 1 end
  local suf = '_' .. cat
  if #path > #suf and path:sub(-#suf) == suf then return 1 end
  if cat == 'spear' and path == 'trident' then return 1 end
  if cat == 'sword' and path:find('sword', 1, true) then return 1 end
  return 0
end
local function __item_matches(stack, pat)
  local id = (stack and stack.id) and tostring(stack.id) or ''
  local empty = (id == '' or id == 'minecraft:air')
  if pat == nil or tostring(pat) == '' then return empty and 0 or 1 end
  local p = tostring(pat)
  if p == 'empty' or p == ':empty' then return empty and 1 or 0 end
  if empty then return 0 end
  if p:sub(1,1) == '$' then return id == p:sub(2) and 1 or 0 end
  if p:sub(1,1) == ':' then return __item_cat_match_id(id:match(':(.+)') or id, p:sub(2)) end
  if p:sub(1,1) == '#' then local tag = p:gsub('^#', ''):gsub('^.*:', ''); if tag:sub(-1) == 's' then tag = tag:sub(1, -2) end; return __item_cat_match_id(id:match(':(.+)') or id, tag) end
  if p:find(':') == nil then p = 'minecraft:' .. p end
  return id == p and 1 or 0
end
function _G.__ysm_particle(...)
  local a = {...}
  local id = a[1] and tostring(a[1]) or ''
  if id == '' then return 0 end
  if not (player and player:isLoaded()) then return 0 end
  local pp = player:getPos()
  if not pp then return 0 end
  local ox, oy, oz = tonumber(a[2]) or 0, tonumber(a[3]) or 0, tonumber(a[4]) or 0
  local dx, dy, dz = tonumber(a[5]) or 0, tonumber(a[6]) or 0, tonumber(a[7]) or 0
  local spd = tonumber(a[8]) or 0.05
  local cnt = math.max(1, math.min(20, math.floor(tonumber(a[9]) or 1)))
  _G.__ysm_pcd = _G.__ysm_pcd or {}
  local key = id .. ':' .. math.floor(ox * 4) .. ':' .. math.floor(oy * 4) .. ':' .. math.floor(oz * 4)
  local now = (_G.__ysm and _G.__ysm.time) or 0
  if now - (_G.__ysm_pcd[key] or -10) < 0.15 then return 0 end
  _G.__ysm_pcd[key] = now
  local okSpawn = pcall(function()
    particles:newParticle(id, vec(pp.x + ox, pp.y + oy, pp.z + oz), vec(dx * spd, dy * spd, dz * spd), cnt)
  end)
  if not okSpawn then
    pcall(function() particles:newParticle(id, pp.x + ox, pp.y + oy, pp.z + oz, dx * spd, dy * spd, dz * spd, cnt) end)
  end
  return 1
end
-- Fetch slot stack once per tick (cached via _G.__ysm._sc cleared at start of each controller tick).
-- Native Figura API: getHeldItem(false/true) and getItem(1..6); stacks fetched once per slot per tick.
)LUA";
    if (options.optLevel >= 1) avatarLua += R"LUA(local function __ysm_slot_stack(kind, s)
  local Y = _G.__ysm
  Y._sc = Y._sc or {}
  local ckey = (kind == 'use' and 'u:' or 'h:') .. s
  local cached = Y._sc[ckey]
  if cached ~= nil then return cached or nil end
  local stack = nil
  if kind == 'use' then
    if not player:isUsingItem() then stack = false; Y._sc[ckey] = false; return nil end
    local okH, ah = pcall(function() return player:getActiveHand() end)
    local activeSlot = (okH and ah == 'OFF_HAND') and 'offhand' or 'mainhand'
    if s ~= activeSlot then stack = false; Y._sc[ckey] = false; return nil end
    stack = player:getActiveItem()
    if not stack or stack.id == nil or stack.id == 'minecraft:air' then stack = player:getHeldItem(activeSlot == 'offhand') end
  elseif s == 'mainhand' then
    stack = player:getHeldItem(false)
  elseif s == 'offhand' then
    stack = player:getHeldItem(true)
  else
    stack = player:getItem(__slot_index(s))
  end
  Y._sc[ckey] = stack or false
  return stack
end
function __ysm_ctrl_item(kind, slot, pattern)
  if not player:isLoaded() then return 0 end
  kind = tostring(kind or 'hold')
  if kind == 'ride' then return 0 end
  local s = tostring(slot or 'mainhand')
  local Y = _G.__ysm
  Y._mc = Y._mc or {}
  local mkey = kind .. '|' .. s .. '|' .. tostring(pattern or '')
  local cached = Y._mc[mkey]
  if cached ~= nil then return cached end
  local res = __item_matches(__ysm_slot_stack(kind, s), pattern)
  Y._mc[mkey] = res
  return res
end
)LUA";
    else avatarLua += R"LUA(local function __ysm_slot_stack(kind, s)
  if kind == 'use' then
    if not player:isUsingItem() then return nil end
    local okH, ah = pcall(function() return player:getActiveHand() end)
    local activeSlot = (okH and ah == 'OFF_HAND') and 'offhand' or 'mainhand'
    if s ~= activeSlot then return nil end
    local stack = player:getActiveItem()
    if not stack or stack.id == nil or stack.id == 'minecraft:air' then stack = player:getHeldItem(activeSlot == 'offhand') end
    return stack
  elseif s == 'mainhand' then return player:getHeldItem(false)
  elseif s == 'offhand' then return player:getHeldItem(true)
  else return player:getItem(__slot_index(s)) end
end
function __ysm_ctrl_item(kind, slot, pattern)
  if not player:isLoaded() then return 0 end
  kind = tostring(kind or 'hold')
  if kind == 'ride' then return 0 end
  return __item_matches(__ysm_slot_stack(kind, tostring(slot or 'mainhand')), pattern)
end
)LUA";

    avatarLua += R"LUA(function __ysm_update_ysm_state()
  local S = _G.__ysm_ysm_state or {}; _G.__ysm_ysm_state = S
  if not (player and player:isLoaded()) then return end
  local function slotNotEmpty(i)
    local st = player:getItem(i)
    local id = (st and st.id) and tostring(st.id) or ''
    return (id ~= '' and id ~= 'minecraft:air') and 1 or 0
  end
  S.has_mainhand = slotNotEmpty(1)
  S.has_offhand = slotNotEmpty(2)
  S.has_boots = slotNotEmpty(3)
  S.has_leggings = slotNotEmpty(4)
  S.has_chest_plate = slotNotEmpty(5)
  S.has_helmet = slotNotEmpty(6)
  local sleeping = player:getPose():lower() == 'sleeping'
  S.is_sleep = sleeping and 1 or 0
  S.is_close_eyes = sleeping and 1 or 0
  S.is_sneak = player:isSneaking() and 1 or 0
  S.is_passenger = (player:getVehicle() ~= nil) and 1 or 0
  S.food_level = tonumber(player:getFood()) or 20
end
__ysm_update_ysm_state()
local function __update_ctrl_state()
  __ysm_update_ysm_state()
  -- Clear per-tick item/match memoization once per tick (shared by all controllers evaluated this tick).
  local Y = _G.__ysm
)LUA";
    if (options.optLevel >= 1) avatarLua += "  Y._sc = {}; Y._mc = {}\n";
    avatarLua += R"LUA(  local C = _G.__ysm_ctrl
  if not player:isLoaded() then return end
  local ground = player:isOnGround() and true or false
  local sprint = player:isSprinting() and true or false
  local sneak = player:isCrouching() and true or false
  local water = player:isInWater() and true or false
  local gliding = player:isGliding() and true or false
  local swimStroke = player:isVisuallySwimming() and true or false
  local climbable = player:isClimbing() and true or false
  local alive = player:isAlive() and true or false
  local sleeping = player:getPose():lower() == 'sleeping'
  local riding = player:getVehicle() ~= nil
  local vel = player:getVelocity()
  local vx = (vel and vel.x) or 0
  local vy = (vel and vel.y) or 0
  local vz = (vel and vel.z) or 0
  local hspeed = math.sqrt(vx * vx + vz * vz)
  local prevMoving = rawget(_G, '__ysm_moving_flag') and true or false
  local moving = prevMoving and (hspeed > 0.012) or (hspeed > 0.035)
  _G.__ysm_moving_flag = moving
  local flyAbil = false
)LUA";
    if (options.optLevel >= 3) avatarLua += R"LUA(  -- -O3: cache full-entity NBT serialization for 5 ticks (fly/attacked tolerate <=0.25s staleness).
  local nt = (Y._nt or 0) + 1
  Y._nt = nt
  local nbt = Y._nbt
  if nbt == nil or nt % 5 == 1 then nbt = player:getNbt(); Y._nbt = nbt end
)LUA";
    else avatarLua += "  local nbt = player:getNbt()\n";
    avatarLua += R"LUA(  if type(nbt) == 'table' and type(nbt.abilities) == 'table' then
    local fl = nbt.abilities.flying
    flyAbil = (fl == true or tonumber(fl) == 1)
  end
  if C.parcool_state == nil then C.parcool_state = '' end
  C.walk=0; C.run=0; C.sneak=0; C.sneaking=0; C.swim=0; C.swim_stand=0; C.climb=0; C.climbing=0
  C.death=0; C.jump=0; C.fly=0; C.elytra_fly=0; C.idle=0
  -- Mutually exclusive priority cascade mirroring YSM ControllerPredicateBuiltins.classify().
  local sel = 'idle'
  if not alive then sel = 'death'
  elseif swimStroke then sel = 'swim'
  elseif climbable and not ground and hspeed < 0.004 then sel = 'climbing'
  elseif climbable and not water then sel = 'climb'
  elseif flyAbil then sel = 'fly'
  elseif gliding then sel = 'elytra_fly'
  elseif water and not ground then sel = 'swim_stand'
  elseif not ground and not water then sel = 'jump'
  elseif ground and sneak and moving then sel = 'sneak'
  elseif ground and sneak then sel = 'sneaking'
  elseif ground and sprint then sel = 'run'
  elseif ground and moving then sel = 'walk'
  else sel = 'idle'
  end
  if (sel == 'idle' or sel == 'sneaking') and sleeping then sel = 'sleep' end
  C[sel] = 1
  C.sleep = sleeping and 1 or 0
  local hurtN = (type(nbt) == 'table') and (tonumber(nbt.HurtTime or nbt.hurtTime) or 0) or 0
  C.attacked = (hurtN > 0 and hurtN < 20) and 1 or 0
  C.riptide = player:riptideSpinning() and 1 or 0
  C.sit = (riding and not climbable) and 1 or 0
  C.use = player:isUsingItem() and 1 or 0
  C.ladder_up = (climbable and not ground and vy > 0.01) and 1 or 0
  C.ladder_down = (climbable and not ground and vy < -0.01) and 1 or 0
  C.ladder_stillness = (climbable and not ground and C.ladder_up == 0 and C.ladder_down == 0) and 1 or 0
  local mh = player:getHeldItem(false)
  local mhId = (mh and mh.id) and tostring(mh.id) or ''
  C.hold = (mhId ~= '' and mhId ~= 'minecraft:air') and 1 or 0
  C.swing = (player:isSwingingArm() and not sleeping) and 1 or 0
  do
    local swT = (C.swing == 1) and (tonumber(player:getSwingTime()) or 0) or 0
    local prevT = tonumber(rawget(_G, '__ysm_prev_swing_t') or -1) or -1
    local isNew = (C.swing == 1) and (prevT < 0 or swT < prevT or (swT == 0 and prevT ~= 0))
    rawset(_G, '__ysm_prev_swing_t', C.swing == 1 and swT or -1)
    C.swing_new = isNew and 1 or 0
  end
  C.playing_extra_animation = (type(_G.__ysm_extra_playing) == 'function') and _G.__ysm_extra_playing() or 0
end
)LUA";
    avatarLua += "local __fn = _G.__fn or {}; _G.__fn = __fn\n";
    avatarLua += functionDefs;
    // Initialize roaming/config numeric variables to 0 so default ==0 outfit variants show while
    // optional variants (==1, ==2, ...) stay hidden until toggled in the wheel.
    std::set<std::string> defaultZeroVars;
    const std::regex roamingRe("v\\.roaming\\.[A-Za-z0-9_]+");
    std::function<void(const json&)> scanVars = [&](const json& node) {
        if (node.is_string()) {
            std::string s = node.get<std::string>();
            for (std::sregex_iterator it(s.begin(), s.end(), roamingRe), end; it != end; ++it)
                defaultZeroVars.insert(it->str().substr(2)); // strip "v."
        } else if (node.is_array()) for (const auto& x : node) scanVars(x);
        else if (node.is_object()) {
            // NOTE: do NOT pre-fill variables found in `"value": "v.xxx"` fields. In YSM properties / GUI
            // config forms (range sliders etc.), `"value"` is the BOUND VARIABLE NAME, not a usage implying
            // default 0 — pre-filling e.g. v.player_size breaks `v.player_size ?? 1` and scales Root to 0.
            // Only `v.roaming.*` toggle strings matched by roamingRe above default to 0.
            for (auto it = node.begin(); it != node.end(); ++it) scanVars(it.value());
        }
    };
    for (const auto& doc : animDocs) scanVars(doc);
    if (manifest.contains("properties")) scanVars(manifest["properties"]);
    for (const auto& key : defaultZeroVars) {
        // Match Molang nested variable layout: v.roaming.x lives at v["roaming"]["x"], not flat "roaming.x".
        std::vector<std::string> parts;
        for (size_t p = 0; p <= key.size();) {
            size_t q = key.find('.', p);
            parts.push_back(lowerAscii(q == std::string::npos ? key.substr(p) : key.substr(p, q - p)));
            if (q == std::string::npos) break;
            p = q + 1;
        }
        if (parts.size() == 1) {
            avatarLua += "v[" + luaQuote(parts[0]) + "] = v[" + luaQuote(parts[0]) + "] or 0\n";
        } else {
            std::string cur = "v", init;
            for (size_t i = 0; i + 1 < parts.size(); ++i) {
                cur += "[" + luaQuote(parts[i]) + "]";
                init += cur + " = (type(" + cur + ") == 'table') and " + cur + " or {}; ";
            }
            avatarLua += init + cur + "[" + luaQuote(parts.back()) + "] = " + cur + "[" + luaQuote(parts.back()) + "] or 0\n";
        }
    }

    if (!ctrlOut.lua.empty()) avatarLua += "local __fsm = (function()\n" + ctrlOut.lua + "\nend)()\n";
    if (options.includeActionWheel && modern && manifest.contains("properties")) {
        avatarLua += "local __wheel_setup = " + generateWheelLua(manifest["properties"], options.modelName, sem, lopts, result.diagnostics, options.inputDir);
    }
    {
        std::map<std::string, std::vector<std::string>> uuidToPath;
        std::function<void(const json&, std::vector<std::string>)> walkOut = [&](const json& node, std::vector<std::string> prefix) {
            if (!node.is_object()) return;
            std::vector<std::string> cur = prefix;
            cur.push_back(node.value("name", std::string()));
            if (node.contains("uuid") && node["uuid"].is_string()) uuidToPath[node["uuid"].get<std::string>()] = cur;
            if (node.contains("children") && node["children"].is_array())
                for (const auto& ch : node["children"]) walkOut(ch, cur);
        };
        for (const auto& g : geo.bbmodel["outliner"]) walkOut(g, {});
        auto pathTbl = [&](const std::vector<std::string>& path) {
            std::string out = "{";
            for (size_t i = 0; i < path.size(); ++i) { if (i) out += ", "; out += luaQuote(path[i]); }
            return out + "}";
        };
        std::set<std::string> condUuids;
        std::string condRows;
        int ruleCount = 0;
        for (const auto& b : visBindings) {
            auto it = uuidToPath.find(b.boneUuid);
            if (it == uuidToPath.end()) continue;
            condUuids.insert(b.boneUuid);
            condRows += "  { path = " + pathTbl(it->second) + ", cond = function() return (" + b.luaExpr + ") end },\n";
            ++ruleCount;
        }
        // Generic zero-animScale culling for all other scale-animated bones: animations still tick animScale on
        // invisible parts (AnimationPlayer has no visible check), so scale returning non-zero restores visibility.
        std::set<std::string> scaleUuids;
        for (const auto& a : geo.bbmodel.value("animations", json::array())) {
            if (!a.is_object() || !a.contains("animators") || !a["animators"].is_object()) continue;
            for (auto it = a["animators"].begin(); it != a["animators"].end(); ++it) {
                if (it.key() == "effects" || !it.value().is_object() || !it.value().contains("keyframes")) continue;
                bool hasScale = false;
                for (const auto& k : it.value()["keyframes"]) if (k.value("channel", std::string()) == "scale") { hasScale = true; break; }
                if (hasScale && !condUuids.count(it.key()) && uuidToPath.count(it.key())) scaleUuids.insert(it.key());
            }
        }
        std::string zsRows;
        for (const auto& u : scaleUuids) zsRows += "  { path = " + pathTbl(uuidToPath[u]) + " },\n";
        int zsCount = static_cast<int>(scaleUuids.size());
        std::string visLua = "-- Edge-triggered visibility sync (binary scale conditions + zero-animScale culling), per tick.\n"
            "local __ysm_vis_rules = {\n" + condRows + "}\n"
            "local __ysm_zs_rules = {\n" + zsRows + "}\n"
            "local __ysm_vis_last = {}\n"
            "local function __ysm_find_part(root, r)\n"
            "  if r.part ~= nil then return r.part end\n"
            "  local cur = root\n"
            "  for j = 1, #r.path do if cur ~= nil then cur = cur[r.path[j]] end end\n"
            "  if cur ~= nil then r.part = cur; return cur end\n"
            "  r.part = false; return nil\n"
            "end\n"
            "function __ysm_sync_visibility()\n"
            "  local root = models and (models.main or models[_G.__ysm_model_name])\n"
            "  if not root then return end\n"
            "  for i = 1, " + std::to_string(ruleCount) + " do\n"
            "    local r = __ysm_vis_rules[i]\n"
            "    local p = __ysm_find_part(root, r)\n"
            "    if p then\n"
            "      local ok, val = pcall(r.cond)\n"
            "      if ok then\n"
            "        local vis = (val == true) or ((tonumber(val) or 0) ~= 0)\n"
            "        if __ysm_vis_last[i] ~= vis then __ysm_vis_last[i] = vis; p:setVisible(vis) end\n"
            "      end\n"
            "    end\n"
            "  end\n"
            "  for i = 1, " + std::to_string(zsCount) + " do\n"
            "    local r = __ysm_zs_rules[i]\n"
            "    local p = __ysm_find_part(root, r)\n"
            "    if p then\n"
            "      local s = p:getAnimScale()\n"
            "      if s then\n"
            "        local vis = not (math.abs(s.x or 1) < 0.001 and math.abs(s.y or 1) < 0.001 and math.abs(s.z or 1) < 0.001)\n"
            "        if r.zlast ~= vis then r.zlast = vis; p:setVisible(vis) end\n"
            "      end\n"
            "    end\n"
            "  end\n"
            "end\n";
        avatarLua += visLua;
    }
    avatarLua += "function events.entity_init()\n";
    if (options.hideVanilla) {
        avatarLua += "  vanilla_model.PLAYER:setVisible(false);\n  vanilla_model.ARMOR:setVisible(false);\n";
        if (!options.showCape) avatarLua += "  vanilla_model.CAPE:setVisible(false);\n";
        avatarLua += "  vanilla_model.ELYTRA:setVisible(false);\n";
    }
    avatarLua += "  __ysm_reset_parent_types(models and (models.main or models[_G.__ysm_model_name]))\n  __ysm_setup_head_limit()\n  pcall(__ysm_ensure_arm_clean)\n";
    for (const auto& s : initScripts) avatarLua += s + "\n";
    avatarLua += "  vanilla_model.RIGHT_ITEM:setVisible(true)\n  vanilla_model.LEFT_ITEM:setVisible(true)\n";
    avatarLua += "end\nfunction events.tick()\n  __update_ctrl_state()\n  __ysm_sync_visibility()\n";
    for (const auto& s : updateScripts) avatarLua += s + "\n";
    if (!ctrlOut.lua.empty()) avatarLua += "  __fsm.tick(0.05, 1)\n";
    else avatarLua += "  _G.__ysm.time = (_G.__ysm.time or 0) + 0.05\n";
    // Physics step and frame delta once per render pass; vanilla hiding/held-item visibility are event-driven, not per-frame pcall loops.
        std::string renderTail = "end\nfunction events.render(delta, context, matrix)\n  __ysm_physics_step()\n  _G.delta = delta or 1\n  ";
    if (options.optLevel >= 2) renderTail += "_G.__ysm_rf = (rawget(_G, '__ysm_rf') or 0) + 1\n  ";
    renderTail += "  pcall(function() if vanilla_model.RIGHT_ITEM and vanilla_model.RIGHT_ITEM.setVisible then vanilla_model.RIGHT_ITEM:setVisible(true); vanilla_model.LEFT_ITEM:setVisible(true) end end)\n  pcall(__ysm_ensure_arm_clean)\nend\n\n";
    avatarLua += renderTail;
    std::filesystem::path outDir = options.outputDir.empty() ? (root / "figura_out") : options.outputDir;
    try {
        std::filesystem::create_directories(outDir);
        auto bbPath = outDir / (options.modelName + ".bbmodel");
        auto luaPath = outDir / "main.lua";
        if (options.emitPreserveMeta) {
            json pm = json::object();
            pm["format"] = "ysm2figura-preserve-v1";
            pm["geometryIdentifier"] = geo.bbmodel.value("model_identifier", std::string("geometry.main"));
            if (manifest.contains("metadata") && manifest["metadata"].is_object()) pm["metadata"] = manifest["metadata"];
            if (manifest.contains("properties") && manifest["properties"].is_object()) pm["properties"] = manifest["properties"];
            std::map<std::string, std::vector<std::string>> uuidsByName;
            std::function<void(const json&)> walkGroups = [&](const json& n) {
                if (!n.is_object()) return;
                if (n.contains("uuid") && n["uuid"].is_string() && n.contains("children")) {
                    if (n.contains("name") && n["name"].is_string()) uuidsByName[n["name"].get<std::string>()].push_back(n["uuid"].get<std::string>());
                    for (const auto& ch : n["children"]) if (ch.is_object()) walkGroups(ch);
                }
            };
            for (const auto& x : geo.bbmodel.value("outliner", json::array())) walkGroups(x);
            std::map<std::string, size_t> usedIdx;
            json pb = json::array();
            if (mainGeometry.contains("minecraft:geometry") && mainGeometry["minecraft:geometry"].is_array() && !mainGeometry["minecraft:geometry"].empty()) {
                for (const auto& b : mainGeometry["minecraft:geometry"][0].value("bones", json::array())) {
                    if (!b.is_object() || !b.contains("name")) continue;
                    std::string bn = b["name"].get<std::string>();
                    json be = json::object();
                    be["name"] = bn;
                    be["parent"] = b.value("parent", std::string());
                    std::string uuid;
                    size_t& idx = usedIdx[bn];
                    auto it = uuidsByName.find(bn);
                    if (it != uuidsByName.end() && idx < it->second.size()) { uuid = it->second[idx]; ++idx; }
                    be["uuid"] = uuid;
                    pb.push_back(be);
                }
            }
            pm["bones"] = pb;
            geo.bbmodel["ysm2figura_meta"] = pm;
            auto pmPath = outDir / "ysm_preserve.json";
            writeText(pmPath, pm.dump(2));
        }
        writeText(bbPath, geo.bbmodel.dump()); // compact: embedded base64 textures make pretty-printing wasteful
        writeText(luaPath, avatarLua);
        // YesFigura-style metadata inheritance: carry model name/tips/authors/owner/card color/background/links/license
        // into Figura's native avatar.json (plus avatar.png card icon), keeping JSON types Figura's Gson parser expects.
        json avatarMeta = json::object();
        if (options.inheritMetadata && manifest.contains("metadata") && manifest["metadata"].is_object())
            avatarMeta = buildAvatarMetadata(manifest["metadata"]);
        writeText(outDir / "avatar.json", avatarMeta.dump(2) + "\n");
        result.writtenFiles = {bbPath, luaPath, outDir / "avatar.json"};
        bool wroteIcon = false;
        if (options.inheritMetadata && manifest.contains("metadata") && manifest["metadata"].is_object()) {
            std::vector<unsigned char> iconBytes;
            if (findAvatarIconPng(manifest["metadata"], options.inputDir, iconBytes, options.ffmpegExecutable) &&
                out::writeBytes(outDir / "avatar.png", iconBytes, &result.diagnostics, "project")) {
                result.writtenFiles.push_back(outDir / "avatar.png");
                wroteIcon = true;
            }
        }
        if (options.emitPreserveMeta) result.writtenFiles.push_back(outDir / "ysm_preserve.json");
        result.ir = {
            {"format", "ysm2figura-ir-v1"}, {"source_manifest", modern ? "ysm.json" : "legacy"},
            {"model_name", options.modelName}, {"geometry_file", geo.bbmodel.value("model_identifier", std::string(""))},
            {"controllers", controllers.empty() ? json::array() : ctrlOut.ir},
            {"embedded_animations", animConv.animations.size()},
            {"embedded_textures", textures.size()},
            {"generated_files", wroteIcon ? json::array({"main.lua", options.modelName + ".bbmodel", "avatar.json", "avatar.png"})
                                                 : json::array({"main.lua", options.modelName + ".bbmodel", "avatar.json"})}
        };
        if (options.emitIr) {
            auto irPath = outDir / "ysm2figura.ir.json";
            writeText(irPath, result.ir.dump(2));
            result.writtenFiles.push_back(irPath);
        }
    } catch (const std::exception& e) {
        result.diagnostics.push_back({Severity::Error, "project.io", e.what(), {}, {}});
    }
    return result;
}

} // namespace ysm2f
