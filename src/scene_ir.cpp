// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/scene_ir.hpp"
#include "ysm2figura/geometry.hpp"
#include "ysm2figura/output.hpp"
#include <cmath>
#include <set>

namespace ysm2f {
namespace scene_ir {
namespace {

json num(double v) {
    if (std::isfinite(v) && std::floor(v) == v && std::abs(v) < 9e15) return json(static_cast<long long>(v));
    return json(v);
}

std::array<double, 3> vec3Of(const json& j) {
    std::array<double, 3> out{0, 0, 0};
    if (j.is_array()) for (size_t i = 0; i < 3 && i < j.size(); ++i) if (j[i].is_number()) out[i] = j[i].get<double>();
    return out;
}

std::array<double, 2> vec2Of(const json& j) {
    std::array<double, 2> out{0, 0};
    if (j.is_array()) for (size_t i = 0; i < 2 && i < j.size(); ++i) if (j[i].is_number()) out[i] = j[i].get<double>();
    return out;
}

json arr3(const std::array<double, 3>& a) { return json::array({num(a[0]), num(a[1]), num(a[2])}); }
json arr2(const std::array<double, 2>& a) { return json::array({num(a[0]), num(a[1])}); }

double numField(const json& j, const char* key, double def = 0.0) {
    return j.is_object() && j.contains(key) && j[key].is_number() ? j[key].get<double>() : def;
}

UvFace parseFace(const std::string& name, const json& fv) {
    UvFace f;
    f.name = name;
    f.extra = fv;
    if (fv.is_array()) {
        f.bareUvArray = true;
        f.uv = vec2Of(fv);
    } else if (fv.is_object()) {
        if (fv.contains("uv")) f.uv = vec2Of(fv["uv"]);
        if (fv.contains("uv_size")) { f.hasUvSize = true; f.uvSize = vec2Of(fv["uv_size"]); }
        if (fv.contains("uv_rotation") && fv["uv_rotation"].is_number()) { f.hasRotation = true; f.rotation = fv["uv_rotation"].get<int>(); }
    }
    return f;
}

json faceToJson(const UvFace& f) {
    if (f.bareUvArray) return arr2(f.uv);
    json out = f.extra.is_object() ? f.extra : json::object();
    out["uv"] = arr2(f.uv);
    if (f.hasUvSize) out["uv_size"] = arr2(f.uvSize);
    if (f.hasRotation) out["uv_rotation"] = f.rotation;
    return out;
}

CubeNode parseCube(const json& cj) {
    CubeNode c;
    c.extra = cj.is_object() ? cj : json::object();
    c.origin = vec3Of(cj.value("origin", json::array()));
    c.size = vec3Of(cj.value("size", json::array()));
    if (cj.contains("pivot")) { c.hasPivot = true; c.pivot = vec3Of(cj["pivot"]); }
    if (cj.contains("rotation")) { c.hasRotation = true; c.rotation = vec3Of(cj["rotation"]); }
    if (cj.contains("inflate")) { c.hasInflate = true; c.inflate = numField(cj, "inflate"); }
    if (cj.contains("mirror") && cj["mirror"].is_boolean()) { c.hasMirror = true; c.mirror = cj["mirror"].get<bool>(); }
    if (cj.contains("uv")) {
        c.hasUv = true;
        if (cj["uv"].is_array()) { c.boxUv = true; c.boxUvValue = vec2Of(cj["uv"]); }
        else if (cj["uv"].is_object()) for (auto it = cj["uv"].begin(); it != cj["uv"].end(); ++it) c.faces.push_back(parseFace(it.key(), it.value()));
    }
    return c;
}

json cubeToJson(const CubeNode& c) {
    json out = c.extra.is_object() ? c.extra : json::object();
    out["origin"] = arr3(c.origin);
    out["size"] = arr3(c.size);
    if (c.hasPivot) out["pivot"] = arr3(c.pivot); else out.erase("pivot");
    if (c.hasRotation) out["rotation"] = arr3(c.rotation); else out.erase("rotation");
    if (c.hasInflate) out["inflate"] = num(c.inflate); else out.erase("inflate");
    if (c.hasMirror) out["mirror"] = c.mirror; else out.erase("mirror");
    if (c.hasUv) {
        if (c.boxUv) out["uv"] = arr2(c.boxUvValue);
        else {
            json uv = json::object();
            for (const auto& f : c.faces) uv[f.name] = faceToJson(f);
            out["uv"] = uv;
        }
    } else out.erase("uv");
    return out;
}

BoneNode parseBone(const json& bj) {
    BoneNode b;
    b.extra = bj.is_object() ? bj : json::object();
    b.name = bj.value("name", std::string());
    if (bj.contains("parent") && bj["parent"].is_string()) { b.hasParent = true; b.parent = bj["parent"].get<std::string>(); }
    if (bj.contains("pivot")) { b.hasPivot = true; b.pivot = vec3Of(bj["pivot"]); }
    if (bj.contains("rotation")) { b.hasRotation = true; b.rotation = vec3Of(bj["rotation"]); }
    if (bj.contains("inflate")) { b.hasInflate = true; b.inflate = numField(bj, "inflate"); }
    if (bj.contains("mirror") && bj["mirror"].is_boolean()) { b.hasMirror = true; b.mirror = bj["mirror"].get<bool>(); }
    if (bj.contains("uv") && bj["uv"].is_array() && bj["uv"].size() >= 2) { b.hasUv = true; b.boneBoxUv = vec2Of(bj["uv"]); }
    if (bj.contains("cubes") && bj["cubes"].is_array()) {
        b.hasCubes = true;
        for (const auto& cj : bj["cubes"]) if (cj.is_object()) b.cubes.push_back(parseCube(cj));
    }
    if (bj.contains("poly_mesh") && bj["poly_mesh"].is_object()) { b.hasPolyMesh = true; b.polyMesh = bj["poly_mesh"]; }
    return b;
}

json boneToJson(const BoneNode& b) {
    json out = b.extra.is_object() ? b.extra : json::object();
    out["name"] = b.name;
    if (b.hasParent) out["parent"] = b.parent; else out.erase("parent");
    if (b.hasPivot) out["pivot"] = arr3(b.pivot); else out.erase("pivot");
    if (b.hasRotation) out["rotation"] = arr3(b.rotation); else out.erase("rotation");
    if (b.hasInflate) out["inflate"] = num(b.inflate); else out.erase("inflate");
    if (b.hasMirror) out["mirror"] = b.mirror; else out.erase("mirror");
    if (b.hasUv) out["uv"] = arr2(b.boneBoxUv); else out.erase("uv");
    if (b.hasCubes) {
        json arr = json::array();
        for (const auto& c : b.cubes) arr.push_back(cubeToJson(c));
        out["cubes"] = arr;
    }
    if (b.hasPolyMesh) out["poly_mesh"] = b.polyMesh;
    return out;
}

void ingestAnimDoc(const json& doc, const std::string& source, std::vector<AnimationClip>& out) {
    const json* table = &doc;
    if (doc.is_object() && doc.contains("animations") && doc["animations"].is_object()) table = &doc["animations"];
    if (!table->is_object()) return;
    for (auto it = table->begin(); it != table->end(); ++it) {
        const json& ad = it.value();
        if (!ad.is_object()) continue;
        AnimationClip clip;
        clip.name = it.key();
        clip.source = source;
        clip.extra = ad;
        if (ad.contains("animation_length") && ad["animation_length"].is_number()) { clip.hasLength = true; clip.length = ad["animation_length"].get<double>(); }
        if (ad.contains("loop")) {
            clip.hasLoop = true;
            clip.loopValue = ad["loop"];
            if (ad["loop"].is_boolean()) { clip.loopIsBool = true; clip.loopMode = ad["loop"].get<bool>() ? "loop" : "once"; }
            else if (ad["loop"].is_string()) clip.loopMode = ad["loop"].get<std::string>();
        }
        if (ad.contains("bones") && ad["bones"].is_object()) {
            clip.hasBones = true;
            for (auto bit = ad["bones"].begin(); bit != ad["bones"].end(); ++bit) {
                clip.boneOrder.push_back(bit.key());
                if (!bit.value().is_object()) continue;
                for (auto cit = bit.value().begin(); cit != bit.value().end(); ++cit) {
                    const json& cv = cit.value();
                    Channel ch;
                    ch.boneName = bit.key();
                    ch.target = cit.key();
                    if (cv.is_object() && !cv.contains("vector")) {
                        ch.isStatic = false;
                        for (auto kit = cv.begin(); kit != cv.end(); ++kit) {
                            Keyframe kf;
                            kf.timeKey = kit.key();
                            try { kf.time = std::stod(kit.key()); } catch (...) { kf.time = 0; }
                            kf.value = kit.value();
                            ch.keyframes.push_back(std::move(kf));
                        }
                    } else {
                        ch.isStatic = true;
                        ch.staticValue = cv;
                    }
                    clip.channels.push_back(std::move(ch));
                }
            }
        }
        if (ad.contains("timeline") && ad["timeline"].is_object()) {
            clip.hasTimeline = true;
            for (auto tit = ad["timeline"].begin(); tit != ad["timeline"].end(); ++tit) {
                TimelineEvent ev;
                ev.timeKey = tit.key();
                try { ev.time = std::stod(tit.key()); } catch (...) { ev.time = 0; }
                const auto& sv = tit.value();
                if (sv.is_array()) {
                    ev.wasArray = true;
                    for (const auto& x : sv) if (x.is_string()) ev.scripts.push_back(x.get<std::string>());
                } else if (sv.is_string()) {
                    ev.wasArray = false;
                    ev.scripts.push_back(sv.get<std::string>());
                }
                clip.timeline.push_back(std::move(ev));
            }
        }
        out.push_back(std::move(clip));
    }
}

json clipToJson(const AnimationClip& clip) {
    json out = clip.extra.is_object() ? clip.extra : json::object();
    if (clip.hasLength) out["animation_length"] = num(clip.length); else out.erase("animation_length");
    if (clip.hasLoop) out["loop"] = clip.hasLoop ? clip.loopValue : json(false); else out.erase("loop");
    if (clip.hasBones || !clip.channels.empty()) {
        json bones = json::object();
        for (const auto& bname : clip.boneOrder) bones[bname] = json::object();
        for (const auto& ch : clip.channels) {
            json cj = ch.isStatic ? ch.staticValue : json::object();
            if (!ch.isStatic) for (const auto& kf : ch.keyframes) cj[kf.timeKey] = kf.value;
            bones[ch.boneName][ch.target] = cj;
        }
        out["bones"] = bones;
    } else out.erase("bones");
    if (clip.hasTimeline || !clip.timeline.empty()) {
        json tl = json::object();
        for (const auto& ev : clip.timeline)
            tl[ev.timeKey] = ev.wasArray ? json(ev.scripts) : json(ev.scripts.empty() ? std::string() : ev.scripts.front());
        out["timeline"] = tl;
    } else out.erase("timeline");
    return out;
}

} // namespace

Scene fromBedrockBridge(const json& geometryDoc, const json& mainAnimDoc, const json& extraAnimDoc,
                        const json& extraLabels, const std::string& modelName,
                        const std::string& displayName, const std::vector<unsigned char>& texturePng,
                        const json& controllersDoc) {
    Scene s;
    s.modelName = modelName.empty() ? "model" : modelName;
    s.displayName = displayName.empty() ? "Model" : displayName;
    s.material.texturePng = texturePng;
    s.material.hasEmbeddedTexture = !texturePng.empty();

    s.geometry.present = geometryDoc.is_object();
    s.geometry.envelopeExtra = geometryDoc.is_object() ? geometryDoc : json::object();
    const json* gObj = nullptr;
    json innerObj = json::object();
    if (geometryDoc.is_object()) {
        if (geometryDoc.contains("minecraft:geometry") && geometryDoc["minecraft:geometry"].is_array()) {
            s.geometry.wrapperStyle = "mc12";
            s.geometry.formatVersion = geometryDoc.value("format_version", json("1.12.0"));
            const auto& arr = geometryDoc["minecraft:geometry"];
            if (!arr.empty() && arr[0].is_object()) innerObj = arr[0];
            for (size_t i = 1; i < arr.size(); ++i) if (arr[i].is_object()) s.geometry.additionalGeometryObjects.push_back(arr[i]);
        } else if (geometryDoc.contains("bones")) {
            s.geometry.wrapperStyle = "bare";
            innerObj = geometryDoc;
        } else {
            s.geometry.wrapperStyle = "keyed";
            for (auto it = geometryDoc.begin(); it != geometryDoc.end(); ++it) {
                if (it.key() != "format_version" && it.value().is_object() && it.value().contains("bones")) {
                    s.geometry.wrapperKey = it.key();
                    innerObj = it.value();
                    break;
                }
            }
            s.geometry.formatVersion = geometryDoc.value("format_version", json("1.12.0"));
        }
    }
    s.geometry.extra = innerObj;
    const json desc = innerObj.value("description", json::object());
    if (desc.is_object() && desc.contains("texture_width")) { s.geometry.hasTexWidth = true; s.geometry.texDimsInDescription = true; s.geometry.textureWidth = numField(desc, "texture_width"); }
    else if (innerObj.contains("texturewidth")) { s.geometry.hasTexWidth = true; s.geometry.texDimsInDescription = false; s.geometry.textureWidth = numField(innerObj, "texturewidth"); }
    if (desc.is_object() && desc.contains("texture_height")) { s.geometry.hasTexHeight = true; s.geometry.texDimsInDescription = true; s.geometry.textureHeight = numField(desc, "texture_height"); }
    else if (innerObj.contains("textureheight")) { s.geometry.hasTexHeight = true; s.geometry.texDimsInDescription = false; s.geometry.textureHeight = numField(innerObj, "textureheight"); }
    if (desc.is_object() && desc.contains("identifier") && desc["identifier"].is_string()) s.geometry.identifier = desc["identifier"].get<std::string>();
    s.material.width = s.geometry.textureWidth;
    s.material.height = s.geometry.textureHeight;
    if (innerObj.contains("bones") && innerObj["bones"].is_array())
        for (const auto& bj : innerObj["bones"]) if (bj.is_object()) s.geometry.bones.push_back(parseBone(bj));

    ingestAnimDoc(mainAnimDoc, "main", s.animations);
    ingestAnimDoc(extraAnimDoc, "extra", s.animations);
    s.hasExtraDocument = extraAnimDoc.is_object() && !extraAnimDoc.empty();
    if (extraLabels.is_object()) for (auto it = extraLabels.begin(); it != extraLabels.end(); ++it)
        if (it.value().is_string()) s.extraLabels[it.key()] = it.value().get<std::string>();

    if (controllersDoc.is_object()) {
        const json* table = &controllersDoc;
        if (controllersDoc.contains("animation_controllers") && controllersDoc["animation_controllers"].is_object())
            table = &controllersDoc["animation_controllers"];
        for (auto it = table->begin(); it != table->end(); ++it) {
            if (!it.value().is_object()) continue;
            ControllerSummary cs;
            cs.id = it.key();
            cs.initialState = it.value().value("initial_state", std::string("default"));
            if (it.value().contains("states") && it.value()["states"].is_object()) cs.stateCount = it.value()["states"].size();
            s.controllers.push_back(std::move(cs));
        }
    }
    return s;
}

json toBedrockGeometryJson(const Scene& s) {
    const auto& g = s.geometry;
    json inner = g.extra.is_object() ? g.extra : json::object();
    json desc = inner.value("description", json::object());
    if (!desc.is_object()) desc = json::object();
    if (g.hasTexWidth) { if (g.texDimsInDescription) desc["texture_width"] = num(g.textureWidth); else inner["texturewidth"] = num(g.textureWidth); }
    if (g.hasTexHeight) { if (g.texDimsInDescription) desc["texture_height"] = num(g.textureHeight); else inner["textureheight"] = num(g.textureHeight); }
    if (!desc.empty() || inner.contains("description")) inner["description"] = desc;
    json bones = json::array();
    for (const auto& b : g.bones) bones.push_back(boneToJson(b));
    inner["bones"] = bones;

    if (g.wrapperStyle == "bare") return inner;
    if (g.wrapperStyle == "keyed") {
        json env = g.envelopeExtra.is_object() ? g.envelopeExtra : json::object();
        if (g.envelopeExtra.value("format_version", json()).is_null()) env["format_version"] = g.formatVersion;
        env[g.wrapperKey.empty() ? "geometry.model" : g.wrapperKey] = inner;
        return env;
    }
    json env = g.envelopeExtra.is_object() ? g.envelopeExtra : json::object();
    env["format_version"] = g.formatVersion;
    json arr = json::array();
    arr.push_back(inner);
    for (const auto& extraG : g.additionalGeometryObjects) arr.push_back(extraG);
    env["minecraft:geometry"] = arr;
    return env;
}

json toBedrockAnimationTableJson(const Scene& s, bool extra) {
    const std::string src = extra ? "extra" : "main";
    json table = json::object();
    for (const auto& clip : s.animations) if (clip.source == src) table[clip.name] = clipToJson(clip);
    return table;
}

json toBedrockAnimationDoc(const Scene& s, bool extra) {
    return json{{"format_version", "1.8.0"}, {"animations", toBedrockAnimationTableJson(s, extra)}};
}

TypedScene extractTypedScene(const Scene& s) {
    TypedScene ts;
    ts.materials.push_back({s.geometry.textureWidth, s.geometry.textureHeight, s.material.hasEmbeddedTexture});
    for (const auto& b : s.geometry.bones) {
        ts.bones.push_back({b.name, b.parent, b.pivot, b.rotation});
        if (!b.cubes.empty()) {
            TypedMesh m; m.boneName = b.name; m.primitiveCount = b.cubes.size(); m.polyMesh = false;
            for (const auto& c : b.cubes) m.faceCount += c.boxUv ? 6 : (c.hasUv ? c.faces.size() : 6);
            ts.meshes.push_back(m);
        }
        if (b.hasPolyMesh) {
            TypedMesh m; m.boneName = b.name; m.polyMesh = true;
            if (b.polyMesh.contains("positions") && b.polyMesh["positions"].is_array()) m.primitiveCount = b.polyMesh["positions"].size();
            if (b.polyMesh.contains("polys") && b.polyMesh["polys"].is_array()) m.faceCount = b.polyMesh["polys"].size();
            ts.meshes.push_back(m);
        }
    }
    for (const auto& c : s.animations) {
        TypedAnimation ta;
        ta.name = c.name; ta.source = c.source; ta.loopMode = c.loopMode; ta.length = c.length;
        std::set<std::string> boneSet(c.boneOrder.begin(), c.boneOrder.end());
        for (const auto& ch : c.channels) boneSet.insert(ch.boneName);
        ta.boneTrackCount = boneSet.size();
        ts.animations.push_back(ta);
    }
    for (const auto& cs : s.controllers) ts.controllers.push_back({cs.id, cs.initialState, cs.stateCount});
    return ts;
}

bool writeToYsmProject(const Scene& s, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags) {
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    auto writeText = [&](const std::string& rel, const std::string& content) -> bool {
        return out::writeText(outDir / utf8Path(rel), content, &diags, "scene_ir");
    };
    auto writeBin = [&](const std::string& rel, const std::vector<unsigned char>& data) -> bool {
        return out::writeBytes(outDir / utf8Path(rel), data, &diags, "scene_ir");
    };

    bool ok = true;
    if (!s.material.texturePng.empty()) ok &= writeBin("textures/texture.png", s.material.texturePng);
    ok &= writeText("models/main.json", toBedrockGeometryJson(s).dump());
    ok &= writeText("animations/main.animation.json", toBedrockAnimationDoc(s, false).dump());

    const bool hasExtra = s.hasExtraDocument;
    if (hasExtra) ok &= writeText("animations/extra.animation.json", toBedrockAnimationDoc(s, true).dump());

    json root = json::object();
    root["spec"] = 2;
    json meta = json::object();
    meta["name"] = s.displayName.empty() ? std::string("Model") : s.displayName;
    // Model manifest license = MODEL ASSET license chosen by the model author, unrelated to the
    // generator's own AGPL-3.0 license. Never overwrite this with AGPL on behalf of avatarc.
    meta["license"] = json::object({{"type", "All Rights Reserved"}, {"desc", ""}});
    root["metadata"] = meta;
    json props = json::object();
    props["width_scale"] = 1.0;
    props["height_scale"] = 1.0;
    props["default_texture"] = "texture";
    if (hasExtra && !s.extraLabels.empty()) {
        json labels = json::object();
        for (const auto& kv : s.extraLabels) labels[kv.first] = kv.second;
        props["extra_animation"] = labels;
    }
    root["properties"] = props;
    json player = json::object();
    player["model"] = json::object({{"main", "models/main.json"}});
    json anims = json::object();
    anims["main"] = "animations/main.animation.json";
    if (hasExtra) anims["extra"] = "animations/extra.animation.json";
    player["animation"] = anims;
    player["animation_controllers"] = json::array();
    player["texture"] = json::array({json::object({{"uv", "textures/texture.png"}})});
    root["files"] = json::object({{"player", player}});
    ok &= writeText("ysm.json", root.dump(2));

    if (!ok) diags.push_back({Severity::Error, "scene_ir", "failed to write YSM project files", {}, {}});
    return ok;
}

bool writeToFiguraAvatar(const Scene& s, const std::filesystem::path& outDir, std::vector<Diagnostic>& diags,
                         const std::string& luaOverride) {
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);

    json bbmodel = json::object();
    if (s.geometry.present) {
        std::filesystem::path tmpPng = outDir / "_ir_embed_skin.png";
        if (!s.material.texturePng.empty()) {
            if (!out::writeBytes(tmpPng, s.material.texturePng, &diags, "scene_ir")) return false;
        }
        GeometryOptions go;
        std::string mname;
        for (unsigned char c : s.modelName) if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') mname.push_back(static_cast<char>(c));
        if (mname.empty()) mname = "model";
        go.modelName = mname;
        if (!s.material.texturePng.empty()) go.textures = {tmpPng};
        GeometryConverter converter;
        auto gr = converter.convert(toBedrockGeometryJson(s), go);
        diags.insert(diags.end(), gr.diagnostics.begin(), gr.diagnostics.end());
        std::filesystem::remove(tmpPng, ec);
        if (!gr.ok() || gr.bbmodel.is_null()) return false;
        bbmodel = gr.bbmodel;

        std::vector<json> roots;
        json mIn = toBedrockAnimationTableJson(s, false);
        if (mIn.is_object() && !mIn.empty()) roots.push_back(json{{"format_version", "1.8.0"}, {"animations", mIn}});
        json eIn = toBedrockAnimationTableJson(s, true);
        if (eIn.is_object() && !eIn.empty()) roots.push_back(json{{"format_version", "1.8.0"}, {"animations", eIn}});
        if (!roots.empty()) {
            auto ac = converter.convertAnimations(roots, gr.boneUuids, false, 2, nullptr, &bbmodel["outliner"]);
            diags.insert(diags.end(), ac.diagnostics.begin(), ac.diagnostics.end());
            bbmodel["animations"] = ac.animations;
        }
    }

    std::string stem;
    for (unsigned char c : s.modelName) if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') stem.push_back(static_cast<char>(c));
    if (stem.empty()) stem = "model";
    if (!bbmodel.is_null() && !bbmodel.empty()) {
        if (!out::writeText(outDir / (stem + ".bbmodel"), bbmodel.dump(), &diags, "scene_ir")) return false;
    }
    if (!out::writeText(outDir / "avatar.json", "{}\n", &diags, "scene_ir")) return false;
    std::string lua = luaOverride;
    if (lua.empty()) {
        // Shared-IR Lua backend output is standalone user code; keep header comment free of AGPL notices.
        lua = R"LUA(-- Generated by avatarc shared IR backend
local byName = {}
for _, a in ipairs(animations:getAnimations()) do
  local full = a:getName()
  local short = full:match('%.([^%.]+)$') or full
  if byName[short] == nil then byName[short] = a end
end
local function prepLoop(name)
  local a = byName[name]
  if a then pcall(function() a:setLoop('loop') end) end
end
for _, n in ipairs({'idle', 'walk', 'run', 'swim', 'sneak'}) do prepLoop(n) end
local curKey = nil
function events.entity_init()
  pcall(function() vanilla_model.PLAYER:setVisible(false) end)
  local key = byName['idle'] and 'idle' or 'walk'
  local a = byName[key]
  if a then a:setBlend(1); a:play(); curKey = key end
end
function events.tick()
  if not player:isLoaded() then return end
  local hs = 0
  local ok, vel = pcall(function() return player:getVelocity() end)
  if ok and vel then hs = math.sqrt((vel.x or 0)*(vel.x or 0) + (vel.z or 0)*(vel.z or 0)) end
  local target = 'idle'
  local inWater = false
  pcall(function() inWater = player:isInWater() end)
  if inWater and byName['swim'] then target = 'swim'
  elseif hs > 0.13 and byName['run'] then target = 'run'
  elseif hs > 0.004 and byName['walk'] then target = 'walk' end
  local curAnim = curKey and byName[curKey] or nil
  local wantAnim = byName[target]
  if curAnim ~= wantAnim then
    if curAnim and not curAnim:isStopped() then curAnim:stop() end
    if wantAnim then wantAnim:setBlend(1); wantAnim:play(); curKey = target end
  end
end
)LUA";
    }
    return out::writeText(outDir / "main.lua", lua, &diags, "scene_ir");
}

} // namespace scene_ir
} // namespace ysm2f
