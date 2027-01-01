// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/nbs_convert.hpp"
#include "ysm2figura/output.hpp"
#include "ysm2figura/scene_ir.hpp"
#include "png_io.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>

namespace ysm2f {
namespace {

class BinReader {
public:
    explicit BinReader(const std::vector<unsigned char>& b) : d(b), pos(0) {}
    size_t left() const { return d.size() - pos; }
    size_t position() const { return pos; }
    void setPosition(size_t p) { pos = p; }
    uint8_t u8() { need(1); return d[pos++]; }
    uint16_t u16() { need(2); uint16_t v = static_cast<uint16_t>(d[pos] | (d[pos + 1] << 8)); pos += 2; return v; }
    int16_t i16() { return static_cast<int16_t>(u16()); }
    uint32_t u32() { need(4); uint32_t v = static_cast<uint32_t>(d[pos] | (d[pos + 1] << 8) | (d[pos + 2] << 16) | (static_cast<uint32_t>(d[pos + 3]) << 24)); pos += 4; return v; }
    std::string str() {
        uint32_t n = u32();
        if (n > 1024 * 1024) throw std::runtime_error("string length out of range");
        need(n);
        std::string s(reinterpret_cast<const char*>(d.data() + pos), n);
        pos += n;
        return s;
    }
private:
    const std::vector<unsigned char>& d;
    size_t pos;
    void need(size_t n) { if (pos > d.size() || d.size() - pos < n) throw std::runtime_error("unexpected EOF in .nbs"); }
};

struct RawNote {
    int64_t tick;
    int layer;
    int instrument;
    int key;
    int velocity;
    int finePitch;
};

struct NbsData {
    std::string title;
    std::string author;
    double tempo = 10.0;
    int version = 0;
    bool loop = false;
    int songLength = 0;
    std::vector<RawNote> notes;
    std::vector<int> layerVolumes;
    std::map<int, int> customRefPitch; // instrument index -> reference piano key
    std::map<int, std::string> customNames;
};

std::string vanillaSoundForIndex(int idx) {
    static const char* names[16] = {
        "harp", "bass", "basedrum", "snare", "hat", "guitar", "flute", "bell",
        "chime", "xylophone", "iron_xylophone", "cow_bell", "didgeridoo", "bit", "banjo", "pling"
    };
    int i = idx % 16; if (i < 0) i = 0;
    return std::string("minecraft:block.note_block.") + names[i];
}

std::string guessVanillaFromCustomName(const std::string& text, int fallbackIdx) {
    std::string s = text;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (s.find("flute") != std::string::npos) return "minecraft:block.note_block.flute";
    if (s.find("bell") != std::string::npos) return "minecraft:block.note_block.bell";
    if (s.find("bass") != std::string::npos) return "minecraft:block.note_block.bass";
    if (s.find("snare") != std::string::npos) return "minecraft:block.note_block.snare";
    if (s.find("hat") != std::string::npos) return "minecraft:block.note_block.hat";
    if (s.find("chime") != std::string::npos) return "minecraft:block.note_block.chime";
    if (s.find("xyl") != std::string::npos) return "minecraft:block.note_block.xylophone";
    if (s.find("guitar") != std::string::npos) return "minecraft:block.note_block.guitar";
    return vanillaSoundForIndex(fallbackIdx);
}

NbsData parseNbsBytes(const std::vector<unsigned char>& bytes) {
    BinReader r(bytes);
    NbsData nd;
    uint16_t firstShort = r.u16();
    int defInst = 10;
    if (firstShort == 0) {
        nd.version = r.u8();
        defInst = r.u8();
        nd.songLength = (nd.version >= 3) ? r.u16() : 0;
    } else {
        nd.version = 0;
        nd.songLength = firstShort;
    }
    (void)defInst;
    int songLayers = r.u16();
    nd.title = r.str();
    nd.author = r.str();
    r.str(); // original author
    r.str(); // description
    double tempo = r.u16() / 100.0;
    nd.tempo = (tempo > 0.05 && tempo < 1000.0) ? tempo : 10.0;
    r.u8(); r.u8(); r.u8(); // autoSave, autoSaveDuration, timeSignature
    r.u32(); r.u32(); r.u32(); r.u32(); r.u32(); // minutes/clicks/blocks
    r.str(); // song origin
    if (nd.version >= 4) {
        nd.loop = (r.u8() == 1);
        r.u8(); // maxLoopCount
        r.u16(); // loopStart
    }

    // Note blocks: outer tick jump loop, inner layer jump loop (same relative jump logic as pynbs)
    int64_t curTick = -1;
    while (true) {
        int16_t jump = r.i16();
        if (jump == 0) break;
        curTick += jump;
        int64_t curLayer = -1;
        while (true) {
            int16_t lj = r.i16();
            if (lj == 0) break;
            curLayer += lj;
            RawNote n;
            n.tick = curTick; n.layer = static_cast<int>(curLayer);
            n.instrument = r.u8();
            n.key = r.u8();
            n.velocity = (nd.version >= 4) ? r.u8() : 100;
            if (nd.version >= 4) { r.u8(); n.finePitch = r.i16(); } else n.finePitch = 0;
            nd.notes.push_back(n);
        }
    }

    // Tail metadata (layers, custom instruments) may be non-standard or truncated in exported files;
    // never discard already-parsed notes if tail parsing fails.
    try {
        for (int i = 0; i < songLayers && i < 4096; ++i) {
            r.str();
            if (nd.version >= 4) r.u8();
            int vol = r.u8();
            if (nd.version >= 2) r.u8(); // layer panning added in NBS v2
            nd.layerVolumes.push_back(vol);
        }
    } catch (...) { nd.layerVolumes.clear(); }
    try {
        if (r.left() >= 1) {
            int custCount = r.u8();
            for (int i = 0; i < custCount && i < 256; ++i) {
                if (r.left() < 4) break;
                std::string nm = r.str();
                r.str(); // sound file path
                int refP = r.u8();
                r.u8(); // pressKey
                int slot = 16 + i;
                nd.customRefPitch[slot] = refP;
                nd.customNames[slot] = nm;
            }
        }
    } catch (...) {}
    return nd;
}

std::string numLit(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.4f", v);
    std::string s(buf);
    while (s.size() > 1 && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s.empty() ? "0" : s;
}

std::string cleanSongLabel(const std::string& t, const std::string& fallback) {
    std::string out = t.empty() ? fallback : t;
    if (out.size() > 40) out = out.substr(0, 40);
    return out;
}

struct Ev { double t; std::string sound; double vol; double pitch; };

std::vector<Ev> buildEvents(const NbsData& nd) {
    std::vector<Ev> out;
    std::set<std::string> seen;
    std::vector<RawNote> sorted = nd.notes;
    std::stable_sort(sorted.begin(), sorted.end(), [](const RawNote& a, const RawNote& b) { return a.tick < b.tick; });
    for (const auto& n : sorted) {
        if (n.tick < 0 || n.velocity <= 0) continue;
        if (out.size() >= 40000) break;
        std::string snd;
        int refKey = 45;
        if (n.instrument < 16) {
            snd = vanillaSoundForIndex(n.instrument);
        } else {
            auto itP = nd.customRefPitch.find(n.instrument);
            if (itP != nd.customRefPitch.end()) refKey = itP->second;
            auto itN = nd.customNames.find(n.instrument);
            snd = guessVanillaFromCustomName(itN != nd.customNames.end() ? itN->second : "", n.instrument);
        }
        double semitones = (n.key - refKey) + (n.finePitch / 100.0);
        double pitch = std::pow(2.0, semitones / 12.0);
        if (pitch < 0.5) pitch = 0.5;
        if (pitch > 2.0) pitch = 2.0;
        double pitchR = std::round(pitch * 100.0) / 100.0;
        double t = static_cast<double>(n.tick) / nd.tempo;
        double tR = std::round(t * 100.0) / 100.0;
        std::string dkey = std::to_string(tR) + "|" + snd + "|" + numLit(pitchR);
        if (seen.count(dkey)) continue;
        seen.insert(dkey);
        int lv = (n.layer >= 0 && n.layer < static_cast<int>(nd.layerVolumes.size())) ? nd.layerVolumes[n.layer] : 100;
        double vol = (n.velocity / 100.0) * (lv / 100.0);
        if (vol < 0.05) vol = 0.05;
        if (vol > 1.0) vol = 1.0;
        Ev e;
        e.t = t; e.sound = snd; e.vol = vol; e.pitch = pitch;
        out.push_back(e);
    }
    return out;
}

json makeNbsYsmEntry(const std::vector<Ev>& evs, double durSec, bool loopFlag) {
    std::map<double, std::vector<std::string>> byT;
    int handle = 1000;
    for (const auto& e : evs) {
        handle += 7;
        std::string s = "ysm.play_sound(" + std::to_string(handle) + ", '" + e.sound + "', 0, " + numLit(e.vol) + ", " + numLit(e.pitch) + ");";
        byT[e.t].push_back(s);
    }
    json tl = json::object();
    std::set<std::string> usedTk;
    // Gson JsonObject orders keys lexicographically and YSM does not re-sort timelineEvents.
    // Fixed-width zero-padded keys make string order identical to numeric time order.
    for (const auto& kv : byT) {
        double t = kv.first;
        std::string tk;
        do {
            if (t < 0) t = 0;
            int whole = static_cast<int>(std::floor(t));
            int frac = static_cast<int>(std::llround((t - whole) * 10000.0));
            if (frac >= 10000) { whole += 1; frac -= 10000; }
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%06d.%04d", whole, frac);
            tk = buf;
            t += 0.0001;
        } while (usedTk.count(tk));
        usedTk.insert(tk);
        json arr = json::array();
        for (const auto& s : kv.second) arr.push_back(s);
        tl[tk] = arr;
    }
    json entry = json::object();
    entry["loop"] = loopFlag;
    entry["animation_length"] = std::round(durSec * 10000.0) / 10000.0;
    entry["timeline"] = tl;
    return entry;
}

// NBS_PART2_MARKER_UNUSED

} // namespace

bool writeTextFileSafe(const std::filesystem::path& p, const std::string& s, std::vector<Diagnostic>& diags, const std::string& tag) {
    return out::writeText(p, s, &diags, tag);
}

bool convertNbsToYsm(const std::filesystem::path& nbsPath, const std::filesystem::path& outDir,
                     const NbsExportOptions& options, std::vector<Diagnostic>& diags) {
    std::vector<unsigned char> bytes;
    {
        std::ifstream f(nbsPath, std::ios::binary);
        if (!f) { diags.push_back({Severity::Error, "nbs", "cannot open nbs file: " + pathToUtf8(nbsPath), {}, {}}); return false; }
        bytes.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }
    NbsData nd;
    try { nd = parseNbsBytes(bytes); }
    catch (const std::exception& e) { diags.push_back({Severity::Error, "nbs", std::string("nbs parse failed: ") + e.what(), {}, {}}); return false; }
    auto evs = buildEvents(nd);
    if (evs.empty()) { diags.push_back({Severity::Error, "nbs", "no playable notes found in nbs file", {}, {}}); return false; }

    int64_t maxTick = 0;
    for (const auto& n : nd.notes) if (n.tick > maxTick) maxTick = n.tick;
    double durSec = std::max(static_cast<double>(std::max(nd.songLength, static_cast<int>(maxTick))) / nd.tempo, 1.0);
    bool loopFlag = options.loopOverride ? options.forceLoop : nd.loop;
    json entry = makeNbsYsmEntry(evs, durSec, loopFlag);
    std::string label = cleanSongLabel(nd.title, nbsPath.stem().string());
    diags.push_back({Severity::Warning, "nbs", "loaded " + std::to_string(evs.size()) + " notes, tempo=" + numLit(nd.tempo) + " tps, duration=" + numLit(durSec) + "s", {}, {}});

    if (!options.intoYsmProjectDir.empty()) {
        std::filesystem::path targetDir = utf8Path(options.intoYsmProjectDir);
        std::filesystem::path manifestPath = targetDir / "ysm.json";
        json y;
        try {
            std::ifstream f(manifestPath, std::ios::binary);
            y = json::parse(f);
        } catch (const std::exception& e) {
            diags.push_back({Severity::Error, "nbs2ysm", std::string("cannot read target ysm.json: ") + e.what(), {}, {}});
            return false;
        }
        if (!y.contains("files") || !y["files"].is_object()) y["files"] = json::object();
        if (!y["files"].contains("player") || !y["files"]["player"].is_object()) y["files"]["player"] = json::object();
        json& player = y["files"]["player"];
        if (!player.contains("animation") || !player["animation"].is_object()) player["animation"] = json::object();
        json& pa = player["animation"];
        std::string exRel;
        if (pa.contains("extra") && pa["extra"].is_string()) exRel = pa["extra"].get<std::string>();
        else { exRel = "animations/nbs_extra.animation.json"; pa["extra"] = exRel; }

        json exDoc = json::object();
        std::filesystem::path exPath = targetDir / utf8Path(exRel);
        if (std::filesystem::exists(exPath)) {
            try { std::ifstream f(exPath, std::ios::binary); exDoc = json::parse(f); } catch (...) { exDoc = json::object(); }
        }
        if (!exDoc.is_object()) exDoc = json::object();
        exDoc["format_version"] = "1.8.0";
        if (!exDoc.contains("animations") || !exDoc["animations"].is_object()) exDoc["animations"] = json::object();
        json& exAnims = exDoc["animations"];
        if (!y.contains("properties") || !y["properties"].is_object()) y["properties"] = json::object();
        if (!y["properties"].contains("extra_animation") || !y["properties"]["extra_animation"].is_object()) y["properties"]["extra_animation"] = json::object();
        json& eaLabels = y["properties"]["extra_animation"];

        int k = 0;
        std::string exKey;
        do { exKey = "extra" + std::to_string(k++); } while (exAnims.contains(exKey) || eaLabels.contains(exKey));
        exAnims[exKey] = entry;
        eaLabels[exKey] = label;

        bool ok = writeTextFileSafe(exPath, exDoc.dump(2), diags, "nbs2ysm");
        ok = writeTextFileSafe(manifestPath, y.dump(2), diags, "nbs2ysm") && ok;
        return ok;
    }

    std::vector<unsigned char> texBytes, rgba(64 * 64 * 4, 255);
    for (size_t i = 0; i < rgba.size(); i += 4) { rgba[i] = 90; rgba[i + 1] = 110; rgba[i + 2] = 140; }
    std::string perr;
    pngio::encode(64, 64, rgba, texBytes, perr);

    json cube = json::object();
    cube["origin"] = json::array({-2.0, 0.0, -2.0});
    cube["size"] = json::array({4.0, 4.0, 4.0});
    cube["uv"] = json::array({4, 20});
    json bone = json::object();
    bone["name"] = "Box";
    bone["pivot"] = json::array({0.0, 2.0, 0.0});
    bone["cubes"] = json::array({cube});
    json desc = json::object();
    desc["identifier"] = "geometry.nbs_player";
    desc["texture_width"] = 64; desc["texture_height"] = 64;
    desc["visible_bounds_width"] = 2; desc["visible_bounds_height"] = 3;
    desc["visible_bounds_offset"] = json::array({0, 1, 0});
    json go = json::object(); go["description"] = desc; go["bones"] = json::array({bone});
    const json geomDoc = json{{"format_version", "1.12.0"}, {"minecraft:geometry", json::array({go})}};

    json mainA = json::object();
    json staticIdle = json{{"loop", true}, {"animation_length", 2.0}, {"bones", json::object()}};
    mainA["idle"] = staticIdle;
    auto scene = scene_ir::fromBedrockBridge(geomDoc, mainA, json::object({{"extra0", entry}}),
                                             json::object({{"extra0", label}}), "nbs_player", label, texBytes);
    return scene_ir::writeToYsmProject(scene, outDir, diags);
}

bool convertNbsToFigura(const std::filesystem::path& nbsPath, const std::filesystem::path& outDir,
                        const NbsExportOptions& options, std::vector<Diagnostic>& diags) {
    std::vector<unsigned char> bytes;
    {
        std::ifstream f(nbsPath, std::ios::binary);
        if (!f) { diags.push_back({Severity::Error, "nbs", "cannot open nbs file: " + pathToUtf8(nbsPath), {}, {}}); return false; }
        bytes.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }
    NbsData nd;
    try { nd = parseNbsBytes(bytes); }
    catch (const std::exception& e) { diags.push_back({Severity::Error, "nbs", std::string("nbs parse failed: ") + e.what(), {}, {}}); return false; }
    auto evs = buildEvents(nd);
    if (evs.empty()) { diags.push_back({Severity::Error, "nbs", "no playable notes found in nbs file", {}, {}}); return false; }

    std::vector<std::string> sounds;
    std::map<std::string, int> soundIdx;
    std::string packed;
    long long prevMs = 0;
    char buf[64];
    for (const auto& e : evs) {
        auto it = soundIdx.find(e.sound);
        int si;
        if (it == soundIdx.end()) {
            sounds.push_back(e.sound);
            si = static_cast<int>(sounds.size());
            soundIdx[e.sound] = si;
        } else si = it->second;
        long long ms = static_cast<long long>(std::llround(e.t * 1000.0));
        long long dt = ms - prevMs;
        if (dt < 0) dt = 0;
        prevMs = ms;
        std::snprintf(buf, sizeof(buf), "%lld,%d,%d,%d;", dt, si,
                      static_cast<int>(std::lround(e.vol * 100.0)),
                      static_cast<int>(std::lround(e.pitch * 1000.0)));
        packed += buf;
    }
    std::string soundTable = "{";
    for (size_t i = 0; i < sounds.size(); ++i) {
        if (i) soundTable += ",";
        soundTable += "'" + sounds[i] + "'";
    }
    soundTable += "}";

    int64_t maxTick = 0;
    for (const auto& n : nd.notes) if (n.tick > maxTick) maxTick = n.tick;
    double durSec = std::max(static_cast<double>(std::max(nd.songLength, static_cast<int>(maxTick))) / nd.tempo, 1.0);
    bool loopFlag = options.loopOverride ? options.forceLoop : nd.loop;
    long long totalMs = static_cast<long long>(std::llround(durSec * 1000.0)) + 300;

    std::string lua;
    // Standalone Lua output: do not append avatarc's AGPL license notice (see doc/licensing.md).
    lua += "-- Generated by avatarc (NBS -> Figura)\n";
    lua += "local SOUNDS = " + soundTable + "\n";
    lua += "local DATA = [[" + packed + "]]\n";
    lua += "local NOTES = {}\n";
    lua += "local prev = 0\n";
    lua += "for chunk in DATA:gmatch('([^;]+)') do\n";
    lua += "  local a, b, c, d = chunk:match('([^,]+),([^,]+),([^,]+),([^,]+)')\n";
    lua += "  if a then local t = prev + (tonumber(a) or 0); prev = t; table.insert(NOTES, { t = t, s = tonumber(b), v = tonumber(c) / 100, p = tonumber(d) / 1000 }) end\n";
    lua += "end\n";
    lua += "local totalMs = " + std::to_string(totalMs) + "\n";
    lua += "local loopSong = " + std::string(loopFlag ? "true" : "false") + "\n";
    lua += "local playing = true\nlocal startMs = nil\nlocal idx = 1\n";
    lua += "local function nowMs()\n";
    lua += "  local ok, t = pcall(function() return client:getSystemTime() end)\n";
    lua += "  if ok and t then return t end\n  return os.clock() * 1000\nend\n";
    lua += "function events.render()\n";
    lua += "  if not playing then return end\n  local n = nowMs()\n  if startMs == nil then startMs = n end\n";
    lua += "  local elapsed = n - startMs\n";
    lua += "  while idx <= #NOTES and NOTES[idx].t <= elapsed do\n";
    lua += "    local nt = NOTES[idx]\n    if elapsed - nt.t < 350 then\n";
    lua += "      pcall(function() sounds:playSound(SOUNDS[nt.s], player:getPos(), nt.v, nt.p) end)\n";
    lua += "    end\n    idx = idx + 1\n  end\n";
    lua += "  if elapsed > totalMs then\n    if loopSong then startMs = n; idx = 1 else playing = false end\n  end\nend\n";
    lua += "function pings.nbsToggle()\n  playing = not playing; if playing then startMs = nowMs(); idx = 1 end\nend\n";

    scene_ir::Scene s;
    s.modelName = "nbs_music";
    s.displayName = cleanSongLabel(nd.title, nbsPath.stem().string());
    bool ok = scene_ir::writeToFiguraAvatar(s, outDir, diags, lua);
    diags.push_back({Severity::Warning, "nbs2fig", "wrote Figura music avatar with " + std::to_string(evs.size()) + " notes to " + pathToUtf8(outDir), {}, {}});
    return ok;
}

} // namespace ysm2f
