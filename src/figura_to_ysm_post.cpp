// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include "ysm2figura/common.hpp"
#include "ysm2figura/figura_to_ysm.hpp"

namespace ysm2f {
namespace {

double round4(double v) { return std::round(v * 10000.0) / 10000.0; }

std::string trimCopy(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// Fixed-width zero-padded time key: Gson sorts keys lexicographically and YSM does not re-sort.
std::string timeKeyFixed(double t) {
    if (t < 0) t = 0;
    int whole = static_cast<int>(std::floor(t));
    int frac = static_cast<int>(std::llround((t - whole) * 10000.0));
    if (frac >= 10000) { whole += 1; frac -= 10000; }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%06d.%04d", whole, frac);
    return buf;
}

std::string numLit(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.4f", round4(v));
    std::string s(buf);
    while (s.size() > 1 && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s.empty() ? "0" : s;
}

std::string normAlnum(const std::string& s) {
    std::string out;
    for (unsigned char c : s) if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

void putScale(json& sc, double t, int v) {
    sc[timeKeyFixed(t)] = json::array({v, v, v});
}

int b64Digit(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

double numberAfterKey(const std::string& text, const std::string& key, double defVal) {
    size_t p = text.find(key);
    if (p == std::string::npos) return defVal;
    p = text.find('=', p + key.size());
    if (p == std::string::npos) return defVal;
    try { return std::stod(text.substr(p + 1)); } catch (...) { return defVal; }
}

// Generic parser for Lua song modules: an INSTRUMENTS table of {soundId, volume, ...} and
// base64-quantized note tuples (5 base64 chars per note: 12-bit dt, inst*4+vel, pitchKey, extra).
void collectInstruments(const std::string& lua, std::vector<std::string>& ids, std::vector<double>& vols) {
    size_t p0 = lua.find("INSTRUMENTS");
    if (p0 == std::string::npos) return;
    size_t openB = lua.find('{', p0);
    if (openB == std::string::npos) return;
    size_t closeB = lua.find('}', openB);
    std::string blk = closeB != std::string::npos ? lua.substr(openB, closeB - openB) : lua.substr(openB);
    size_t pos = 0;
    while ((pos = blk.find('"', pos)) != std::string::npos) {
        size_t endQ = blk.find('"', pos + 1);
        if (endQ == std::string::npos) break;
        std::string sid = blk.substr(pos + 1, endQ - pos - 1);
        pos = endQ + 1;
        if (sid.find(':') == std::string::npos) continue;
        double v = 1.0;
        size_t comma = blk.find(',', endQ);
        if (comma != std::string::npos) {
            std::string rest = trimCopy(blk.substr(comma + 1, 16));
            try { v = std::stod(rest); } catch (...) {}
        }
        ids.push_back(sid);
        vols.push_back(v);
    }
}

std::vector<int> extractNoteCodes(const std::string& lua) {
    std::vector<int> out;
    size_t p0 = lua.find("notes");
    if (p0 == std::string::npos) p0 = lua.find("NOTES");
    if (p0 == std::string::npos) return out;
    size_t endBlock = lua.find("})", p0);
    if (endBlock == std::string::npos) endBlock = std::min(lua.size(), p0 + 2000000);
    size_t pos = lua.find('"', p0);
    while (pos != std::string::npos && pos < endBlock) {
        size_t close = lua.find('"', pos + 1);
        if (close == std::string::npos || close > endBlock) break;
        for (size_t i = pos + 1; i < close; ++i) {
            int d = b64Digit(static_cast<unsigned char>(lua[i]));
            if (d >= 0) out.push_back(d);
        }
        pos = lua.find('"', close + 1);
    }
    return out;
}

json buildMelodyTimeline(const std::string& songLua, const std::string& musicLua, double& outLastSec) {
    std::vector<std::string> ids;
    std::vector<double> vols;
    collectInstruments(songLua, ids, vols);
    outLastSec = 0.0;
    if (ids.empty()) return json();
    double syncOff = numberAfterKey(musicLua, "SYNC_OFFSET_MS", 0.0);
    std::vector<int> codes = extractNoteCodes(songLua);
    std::map<double, std::vector<std::string>> buckets;
    double ms = 0.0;
    int handle = 1000;
    for (size_t p = 0; p + 4 < codes.size(); p += 5) {
        ms += codes[p] * 64 + codes[p + 1];
        double tSec = (ms - syncOff) / 1000.0;
        int c3 = codes[p + 2];
        int inst = c3 / 4;
        if (inst == 15) continue;
        if (inst < 0 || inst >= static_cast<int>(ids.size())) continue;
        double vol = vols[inst] * ((c3 % 4) + 1) * 0.25;
        if (vol > 1.0) vol = 1.0;
        if (vol < 0.05) vol = 0.05;
        double pitch = std::pow(2.0, (codes[p + 3] - 12) / 12.0);
        if (pitch < 0.5) pitch = 0.5;
        if (pitch > 2.0) pitch = 2.0;
        if (tSec < 0.0) tSec = 0.0;
        double qt = std::round(tSec * 40.0) / 40.0;
        outLastSec = std::max(outLastSec, qt);
        handle += 7;
        if (handle > 1000000000) handle = 1000;
        std::string script = "ysm.play_sound(" + std::to_string(handle) + ", '" + ids[inst] + "', 0, " + numLit(vol) + ", " + numLit(pitch) + ");";
        buckets[qt].push_back(script);
    }
    if (buckets.empty()) return json();
    json out = json::object();
    for (const auto& kv : buckets) {
        std::string key = timeKeyFixed(kv.first);
        while (out.contains(key)) key = timeKeyFixed(std::stod(key) + 0.0001);
        out[key] = kv.second;
    }
    return out;
}

struct SetCall {
    std::string target;
    std::vector<std::string> quals;
    bool value = false;
};

std::vector<SetCall> parseSetCalls(const std::string& s) {
    std::vector<SetCall> out;
    for (size_t p = 0; p + 4 < s.size(); ++p) {
        if (s.compare(p, 3, "set") != 0 || !std::isupper(static_cast<unsigned char>(s[p + 3]))) continue;
        if (p > 0 && (std::isalnum(static_cast<unsigned char>(s[p - 1])) || s[p - 1] == '_' || s[p - 1] == '.')) continue;
        size_t q = p + 3;
        while (q < s.size() && (std::isalnum(static_cast<unsigned char>(s[q])) || s[q] == '_')) ++q;
        std::string target = s.substr(p + 3, q - (p + 3));
        while (q < s.size() && std::isspace(static_cast<unsigned char>(s[q]))) ++q;
        if (q >= s.size() || s[q] != '(') continue;
        size_t close = s.find(')', q + 1);
        if (close == std::string::npos) continue;
        std::string inside = s.substr(q + 1, close - q - 1);
        SetCall call; call.target = target;
        size_t st = 0;
        bool hasBool = false;
        while (st < inside.size()) {
            size_t comma = inside.find(',', st);
            if (comma == std::string::npos) comma = inside.size();
            std::string tok = trimCopy(inside.substr(st, comma - st));
            st = comma + 1;
            if (tok == "true" || tok == "false") { call.value = (tok == "true"); hasBool = true; }
            else if (tok.size() >= 2 && tok.front() == '"' && tok.back() == '"') call.quals.push_back(tok.substr(1, tok.size() - 2));
        }
        if (hasBool && !target.empty()) out.push_back(call);
        p = close;
    }
    return out;
}

std::vector<std::string> matchBonesForCall(const SetCall& c, const std::set<std::string>& validBones) {
    std::vector<std::string> res;
    std::string nt = normAlnum(c.target);
    std::string fullKey = nt;
    for (const auto& q : c.quals) fullKey += normAlnum(q);
    // 1) Exact combined or target match first.
    for (const auto& b : validBones) {
        std::string nb = normAlnum(b);
        if (nb == fullKey || (c.quals.empty() && nb == nt)) res.push_back(b);
    }
    if (!res.empty()) return res;
    // 2) Prefix + optional qualifier substrings.
    for (const auto& b : validBones) {
        std::string nb = normAlnum(b);
        if (nb.rfind(nt, 0) != 0) continue;
        bool okQ = true;
        for (const auto& q : c.quals) if (nb.find(normAlnum(q)) == std::string::npos) okQ = false;
        if (okQ && (nt.size() >= 3 || c.quals.empty())) res.push_back(b);
    }
    return res;
}

const std::vector<std::string>& standardSlots() {
    static const std::vector<std::string> slots = {
        "idle", "walk", "run", "jump", "sneak", "sneaking", "swim", "swim_stand",
        "climb", "climbing", "fly", "elytra_fly", "sit", "ride", "boat", "sleep",
        "death", "attacked", "ladder_up", "ladder_down", "ladder_stillness", "sprinting"
    };
    return slots;
}

} // namespace

void applyFiguraPropsAndMusic(const json& bb, const std::string& songLua, const std::string& musicLua,
                              const std::set<std::string>& validBones, json& mainAnims,
                              const FiguraToYsmOptions& options, std::vector<Diagnostic>& diags) {
    std::map<std::string, std::map<double, std::vector<std::string>>> animTl;
    if (bb.contains("animations") && bb["animations"].is_array()) {
        for (const auto& a : bb["animations"]) {
            if (!a.is_object() || !a.contains("name") || !a["name"].is_string()) continue;
            std::string an = a["name"].get<std::string>();
            if (!a.contains("animators") || !a["animators"].is_object()) continue;
            for (auto ait = a["animators"].begin(); ait != a["animators"].end(); ++ait) {
                const json& av = ait.value();
                if (!av.is_object() || !av.contains("keyframes") || !av["keyframes"].is_array()) continue;
                for (const auto& kf : av["keyframes"]) {
                    if (!kf.is_object() || kf.value("channel", std::string()) != "timeline") continue;
                    if (!kf.contains("data_points") || !kf["data_points"].is_array()) continue;
                    double t = kf.value("time", 0.0);
                    for (const auto& dp : kf["data_points"]) {
                        if (dp.is_object() && dp.contains("script") && dp["script"].is_string())
                            animTl[an][t].push_back(dp["script"].get<std::string>());
                    }
                }
            }
        }
    }

    // Capability boundary diagnostics: Bedrock/YSM timeline entries are Molang strings, NOT Lua.
    {
        std::size_t totalScripts = 0, nonSetScripts = 0, luaLikeScripts = 0;
        std::string example;
        for (const auto& kv : animTl) for (const auto& ev : kv.second) for (const auto& s : ev.second) {
            ++totalScripts;
            if (parseSetCalls(s).empty()) ++nonSetScripts;
            if (s.find(':') != std::string::npos || s.find("local ") != std::string::npos || s.find("function") != std::string::npos || s.find("--") != std::string::npos) {
                ++luaLikeScripts;
                if (example.empty()) {
                    example = s.substr(0, std::min<size_t>(s.size(), 60));
                    for (char& ch : example) if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
                }
            }
        }
        if (totalScripts > 0) {
            diags.push_back({Severity::Warning, "figura2ysm.timeline",
                "collected " + std::to_string(totalScripts) + " timeline script(s) (" + std::to_string(nonSetScripts) + " non-set*, " + std::to_string(luaLikeScripts) + " Lua-like) and copied them verbatim into YSM timeline entries. YSM evaluates timeline strings as Molang, NOT Lua: Figura Lua API calls (" + (example.empty() ? std::string("e.g. method calls/local") : example) + ") may fail to parse or be inert in YSM; review manually",
                {}, {}, "timeline", ""});
        }
    }

    std::map<std::string, std::vector<std::string>> targetCache;
    auto targetsFor = [&](const SetCall& c) -> const std::vector<std::string>& {
        std::string key = c.target + "(" + std::to_string(c.quals.size());
        for (const auto& q : c.quals) key += "|" + q;
        auto it = targetCache.find(key);
        if (it != targetCache.end()) return it->second;
        auto ins = targetCache.emplace(key, matchBonesForCall(c, validBones)).first;
        return ins->second;
    };

    std::set<std::string> controlledSet;
    for (const auto& ait : animTl) {
        for (const auto& tt : ait.second) {
            for (const auto& sc : tt.second) {
                for (const auto& call : parseSetCalls(sc)) {
                    for (const auto& b : targetsFor(call)) controlledSet.insert(b);
                }
            }
        }
    }
    std::vector<std::string> ctrlBones(controlledSet.begin(), controlledSet.end());

    std::vector<std::string> regexHiddenBones;
    if (!options.hideBonesRegex.empty()) {
        try {
            std::regex re(options.hideBonesRegex, std::regex::icase);
            for (const auto& b : validBones) if (std::regex_search(b, re)) regexHiddenBones.push_back(b);
        } catch (const std::exception& e) {
            diags.push_back({Severity::Warning, "figura2ysm.timeline",
                "invalid hide-bones regex ignored ('" + options.hideBonesRegex + "'): " + e.what(), {}, {}, options.hideBonesRegex, ""});
        }
    }

    for (auto it = mainAnims.begin(); it != mainAnims.end(); ++it) {
        json& entry = it.value();
        if (!entry.contains("bones") || !entry["bones"].is_object()) entry["bones"] = json::object();
        json& bones = entry["bones"];
        double len = 1.0;
        if (entry.contains("animation_length") && entry["animation_length"].is_number()) len = entry["animation_length"].get<double>();

        auto tlIt = animTl.find(it.key());
        if (tlIt != animTl.end() && !tlIt->second.empty()) {
            json tlOut = json::object();
            for (const auto& ev : tlIt->second) {
                std::string k = timeKeyFixed(ev.first);
                while (tlOut.contains(k)) {
                    double nt = std::stod(k) + 0.0001;
                    k = timeKeyFixed(nt);
                }
                json arr = json::array();
                for (const auto& s : ev.second) arr.push_back(s);
                tlOut[k] = arr;
            }
            entry["timeline"] = tlOut;
        }

        if (!ctrlBones.empty()) {
            std::map<std::string, size_t> idxOf;
            for (size_t i = 0; i < ctrlBones.size(); ++i) idxOf[ctrlBones[i]] = i;
            std::vector<int> cur(ctrlBones.size(), 0);
            std::vector<std::vector<std::pair<double, int>>> hists(ctrlBones.size());
            for (auto& h : hists) h.push_back({0.0, 0});
            if (tlIt != animTl.end()) {
                for (const auto& ev : tlIt->second) {
                    double t = std::min(len, std::max(0.0, ev.first));
                    for (const auto& s : ev.second) {
                        for (const auto& call : parseSetCalls(s)) {
                            int nv = call.value ? 1 : 0;
                            for (const auto& bn : targetsFor(call)) {
                                size_t bi = idxOf[bn];
                                if (cur[bi] != nv) { hists[bi].push_back({t, nv}); cur[bi] = nv; }
                            }
                        }
                    }
                }
            }
            for (size_t i = 0; i < ctrlBones.size(); ++i) {
                json sc = json::object();
                const auto& h = hists[i];
                for (size_t j = 0; j < h.size(); ++j) {
                    double t = h[j].first;
                    int v = h[j].second;
                    if (j > 0 && v != h[j - 1].second) {
                        double preT = t - 0.002;
                        if (preT > h[j - 1].first) putScale(sc, preT, h[j - 1].second);
                    }
                    putScale(sc, t, v);
                }
                putScale(sc, len, h.back().second);
                bones[ctrlBones[i]]["scale"] = sc;
            }
        }

        for (const auto& rb : regexHiddenBones) {
            json sc = json::object();
            putScale(sc, 0.0, 0);
            putScale(sc, len, 0);
            bones[rb]["scale"] = sc;
        }
    }

    if (options.fillStandardSlots && (!ctrlBones.empty() || !regexHiddenBones.empty())) {
        for (const auto& slot : standardSlots()) {
            if (mainAnims.count(slot)) continue;
            json bones = json::object();
            for (const auto& bn : ctrlBones) { json sc = json::object(); putScale(sc, 0.0, 0); putScale(sc, 1.0, 0); bones[bn]["scale"] = sc; }
            for (const auto& bn : regexHiddenBones) { json sc = json::object(); putScale(sc, 0.0, 0); putScale(sc, 1.0, 0); bones[bn]["scale"] = sc; }
            json e = json::object();
            e["loop"] = true;
            e["animation_length"] = 1.0;
            e["bones"] = bones;
            mainAnims[slot] = e;
        }
    }

    // Heuristic set*() -> scale track mapping summary diagnostics (bounded to 1 aggregate warning).
    {
        std::size_t parsedCalls = 0, zeroMatch = 0, multiMatch = 0;
        for (const auto& kv : animTl) for (const auto& ev : kv.second) for (const auto& s : ev.second)
            for (const auto& c : parseSetCalls(s)) {
                ++parsedCalls;
                const auto& tg = targetsFor(c);
                if (tg.empty()) ++zeroMatch;
                else if (tg.size() > 1) ++multiMatch;
            }
        if (parsedCalls > 0 || !ctrlBones.empty()) {
            diags.push_back({Severity::Warning, "figura2ysm.timeline",
                "set*() visibility conversion is heuristic: " + std::to_string(parsedCalls) + " literal boolean set*() call(s) parsed (" + std::to_string(zeroMatch) + " matched 0 bones, " + std::to_string(multiMatch) + " ambiguous matches to multiple bones). Only double-quoted qualifiers and literal true/false are recognized (variable/single-quote/nested args ignored); synthesized 0/1 scale tracks on " + std::to_string(ctrlBones.size()) + " bone(s) replace their existing scale channels in all converted animations",
                {}, {}, "set*()", ""});
        }
    }

    if (!songLua.empty()) {
        double lastSec = 0.0;
        json mtl = buildMelodyTimeline(songLua, musicLua, lastSec);
        if (mtl.is_object() && !mtl.empty()) {
            std::string key = mainAnims.contains("music") ? "music_play" : "music";
            int n = 2;
            while (mainAnims.contains(key)) { key = "music_play_" + std::to_string(n++); }
            diags.push_back({Severity::Warning, "figura2ysm.timeline",
                "synthesized music animation '" + key + "' by heuristically decoding INSTRUMENTS/notes base64 note strings from Lua song data (5-char code packing and 25 ms time-bucket quantization heuristic, SYNC_OFFSET_MS scraped by text scan); this does not execute the avatar's Lua music engine",
                {}, {}, key, ""});
            json e = json::object();
            e["loop"] = false;
            e["animation_length"] = std::round((lastSec + 2.0) * 10000.0) / 10000.0;
            e["bones"] = json::object();
            e["timeline"] = mtl;
            mainAnims[key] = e;
        }
    }
}

} // namespace ysm2f
