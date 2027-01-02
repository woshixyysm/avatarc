// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/optimize.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

#include "miniz.h"
#include "png_io.hpp"
#include "ysm2figura/common.hpp"
#include "ysm2figura/output.hpp"

namespace ysm2f {
namespace {

namespace fs = std::filesystem;

std::string readTextFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("Cannot read file: " + pathToUtf8(p));
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::vector<uint8_t> readBinaryFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("Cannot read file: " + pathToUtf8(p));
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

json loadJsonFile(const fs::path& p) {
    try {
        return json::parse(readTextFile(p));
    } catch (const std::exception& e) {
        throw std::runtime_error("Invalid JSON in " + pathToUtf8(p) + ": " + e.what());
    }
}

// ---------------- base64 ----------------

const char kB64Table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string b64Encode(const std::vector<uint8_t>& data) {
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < data.size()) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < data.size()) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kB64Table[(v >> 18) & 63]);
        out.push_back(kB64Table[(v >> 12) & 63]);
        out.push_back(i + 1 < data.size() ? kB64Table[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < data.size() ? kB64Table[v & 63] : '=');
    }
    return out;
}

std::vector<uint8_t> b64Decode(const std::string& in) {
    static const int8_t tbl[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
        -1,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    std::vector<uint8_t> out;
    uint32_t val = 0;
    int bits = -8;
    for (unsigned char c : in) {
        int d = tbl[c];
        if (d == -1) continue;
        if (d == -2) break;
        val = (val << 6) | static_cast<uint32_t>(d);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<uint8_t>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

// ---------------- Indexed PNG encoder (PLTE + tRNS + zlib deflate) ----------------

void putBe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void addPngChunk(std::vector<uint8_t>& png, const char type[4], const std::vector<uint8_t>& payload) {
    putBe32(png, static_cast<uint32_t>(payload.size()));
    size_t start = png.size();
    for (int i = 0; i < 4; ++i) png.push_back(static_cast<uint8_t>(type[i]));
    png.insert(png.end(), payload.begin(), payload.end());
    uint32_t crc = static_cast<uint32_t>(mz_crc32(mz_crc32(0, nullptr, 0), png.data() + start, 4 + payload.size()));
    putBe32(png, crc);
}

std::vector<uint8_t> encodeIndexedPng(int w, int h,
                                      const std::vector<uint8_t>& palette, // N*4 RGBA
                                      const std::vector<uint8_t>& indices) {
    std::vector<uint8_t> png = {137, 80, 78, 71, 13, 10, 26, 10};
    std::vector<uint8_t> ihdr;
    putBe32(ihdr, static_cast<uint32_t>(w));
    putBe32(ihdr, static_cast<uint32_t>(h));
    ihdr.push_back(8); // bit depth
    ihdr.push_back(3); // color type: indexed
    ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    addPngChunk(png, "IHDR", ihdr);

    int palCount = static_cast<int>(palette.size() / 4);
    std::vector<uint8_t> plte;
    plte.reserve(static_cast<size_t>(palCount) * 3);
    for (int i = 0; i < palCount; ++i) {
        plte.push_back(palette[i * 4 + 0]);
        plte.push_back(palette[i * 4 + 1]);
        plte.push_back(palette[i * 4 + 2]);
    }
    addPngChunk(png, "PLTE", plte);

    int lastAlpha = -1;
    for (int i = 0; i < palCount; ++i) {
        if (palette[i * 4 + 3] != 255) lastAlpha = i;
    }
    if (lastAlpha >= 0) {
        std::vector<uint8_t> trns(palette.begin() + 3, palette.begin() + (lastAlpha + 1) * 4);
        // compact stride: pick only alpha bytes
        std::vector<uint8_t> alphaOnly;
        for (int i = 0; i <= lastAlpha; ++i) alphaOnly.push_back(palette[i * 4 + 3]);
        (void)trns;
        addPngChunk(png, "tRNS", alphaOnly);
    }

    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(w + 1) * h);
    for (int y = 0; y < h; ++y) {
        raw.push_back(0); // filter None
        const uint8_t* row = indices.data() + static_cast<size_t>(y) * w;
        raw.insert(raw.end(), row, row + w);
    }
    mz_ulong dstLen = compressBound(raw.size());
    std::vector<uint8_t> comp(dstLen);
    if (compress2(comp.data(), &dstLen, raw.data(), raw.size(), 9) != Z_OK) return {};
    comp.resize(dstLen);
    addPngChunk(png, "IDAT", comp);
    addPngChunk(png, "IEND", {});
    return png;
}

// Median-cut RGBA quantizer -> indexed PNG bytes (kept only if smaller than original).
std::vector<uint8_t> quantizeToIndexedPng(const std::vector<uint8_t>& srcPng, int maxColors) {
    if (maxColors < 1) return {};
    maxColors = std::min(maxColors, 256);
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    std::string err;
    if (!pngio::decode(srcPng, w, h, rgba, err) || w <= 0 || h <= 0) return {};

    size_t totalPx = static_cast<size_t>(w) * h;
    std::vector<uint32_t> samples;
    size_t stride = totalPx > 32768 ? (totalPx + 32767) / 32768 : 1;
    for (size_t i = 0; i < totalPx; i += stride) {
        const uint8_t* p = rgba.data() + i * 4;
        samples.push_back((static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                          (static_cast<uint32_t>(p[2]) << 8) | p[3]);
    }
    if (samples.empty()) return {};

    struct Box { std::vector<uint32_t> px; };
    std::vector<Box> boxes(1);
    boxes[0].px = samples;

    auto channelRange = [](const Box& b, int ch) -> int {
        uint8_t lo = 255, hi = 0;
        int shift = 24 - ch * 8;
        for (uint32_t v : b.px) {
            uint8_t c = static_cast<uint8_t>((v >> shift) & 0xFF);
            lo = std::min(lo, c); hi = std::max(hi, c);
        }
        return static_cast<int>(hi) - static_cast<int>(lo);
    };

    while (static_cast<int>(boxes.size()) < maxColors) {
        int bestIdx = -1, bestCh = 0, bestRange = 0;
        for (size_t i = 0; i < boxes.size(); ++i) {
            if (boxes[i].px.size() < 2) continue;
            for (int ch = 0; ch < 4; ++ch) {
                int r = channelRange(boxes[i], ch);
                if (r > bestRange) { bestRange = r; bestIdx = static_cast<int>(i); bestCh = ch; }
            }
        }
        if (bestIdx < 0 || bestRange <= 0) break;
        Box& b = boxes[bestIdx];
        int shift = 24 - bestCh * 8;
        size_t mid = b.px.size() / 2;
        std::nth_element(b.px.begin(), b.px.begin() + mid, b.px.end(),
                         [shift](uint32_t a, uint32_t c) { return ((a >> shift) & 0xFF) < ((c >> shift) & 0xFF); });
        Box right;
        right.px.assign(b.px.begin() + mid, b.px.end());
        b.px.resize(mid);
        boxes.push_back(std::move(right));
    }

    std::vector<uint8_t> palette;
    for (const auto& b : boxes) {
        uint64_t r = 0, g = 0, bl = 0, a = 0;
        for (uint32_t v : b.px) {
            r += (v >> 24) & 0xFF; g += (v >> 16) & 0xFF; bl += (v >> 8) & 0xFF; a += v & 0xFF;
        }
        uint64_t n = std::max<uint64_t>(1, b.px.size());
        palette.push_back(static_cast<uint8_t>((r + n / 2) / n));
        palette.push_back(static_cast<uint8_t>((g + n / 2) / n));
        palette.push_back(static_cast<uint8_t>((bl + n / 2) / n));
        palette.push_back(static_cast<uint8_t>((a + n / 2) / n));
    }

    std::vector<uint8_t> indices(totalPx);
    for (size_t i = 0; i < totalPx; ++i) {
        const uint8_t* p = rgba.data() + i * 4;
        int best = 0;
        long bestD = -1;
        for (int k = 0; k < static_cast<int>(palette.size() / 4); ++k) {
            long dr = static_cast<long>(p[0]) - palette[k * 4];
            long dg = static_cast<long>(p[1]) - palette[k * 4 + 1];
            long db = static_cast<long>(p[2]) - palette[k * 4 + 2];
            long da = static_cast<long>(p[3]) - palette[k * 4 + 3];
            long d = dr * dr + dg * dg + db * db + da * da * 2;
            if (bestD < 0 || d < bestD) { bestD = d; best = k; }
        }
        indices[i] = static_cast<uint8_t>(best);
    }
    return encodeIndexedPng(w, h, palette, indices);
}

// ---------------- numeric helpers / RDP ----------------

bool extractXyz(const json& dp, double& x, double& y, double& z) {
    auto readOne = [](const json& v, double& out) -> bool {
        if (v.is_number()) { out = v.get<double>(); return std::isfinite(out); }
        if (v.is_string()) {
            std::string s = v.get<std::string>();
            if (s.empty()) return false;
            char* end = nullptr;
            out = std::strtod(s.c_str(), &end);
            return end && *end == '\0' && std::isfinite(out);
        }
        return false;
    };
    if (!dp.is_object() || !dp.contains("x") || !dp.contains("y") || !dp.contains("z")) return false;
    return readOne(dp["x"], x) && readOne(dp["y"], y) && readOne(dp["z"], z);
}

std::string cleanStepFloat(double v) {
    if (std::abs(v) < 1e-9) v = 0.0;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    std::string s(buf);
    while (s.size() > 1 && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    if (s == "-0") s = "0";
    return s;
}

std::vector<bool> rdpKeep(const std::vector<std::array<double, 4>>& pts, double eps) {
    size_t n = pts.size();
    std::vector<bool> keep(n, false);
    if (n <= 2) { keep.assign(n, true); return keep; }
    keep[0] = keep[n - 1] = true;
    std::vector<std::pair<size_t, size_t>> st{{0, n - 1}};
    while (!st.empty()) {
        auto [a, b] = st.back(); st.pop_back();
        if (b <= a + 1) continue;
        double t0 = pts[a][0], t1 = pts[b][0], dt = t1 - t0;
        double bestD = -1.0;
        size_t bestI = a;
        for (size_t i = a + 1; i < b; ++i) {
            double f = dt > 1e-9 ? (pts[i][0] - t0) / dt : 0.0;
            double d = 0;
            for (int c = 1; c <= 3; ++c) {
                double interp = pts[a][c] + (pts[b][c] - pts[a][c]) * f;
                d = std::max(d, std::abs(pts[i][c] - interp));
            }
            if (d > bestD) { bestD = d; bestI = i; }
        }
        if (bestD > eps) { keep[bestI] = true; st.emplace_back(a, bestI); st.emplace_back(bestI, b); }
    }
    return keep;
}

std::vector<double> snapArr3(const std::vector<double>& xyz, double step) {
    std::vector<double> r(3);
    for (int i = 0; i < 3; ++i) r[i] = std::round(xyz[i] / step) * step;
    return r;
}

bool readNumVal(const json& v, double& out) {
    if (v.is_number()) { out = v.get<double>(); return std::isfinite(out); }
    if (v.is_string()) {
        std::string s = v.get<std::string>();
        if (s.empty()) return false;
        char* end = nullptr;
        out = std::strtod(s.c_str(), &end);
        return end && end != s.c_str() && *end == '\0' && std::isfinite(out);
    }
    return false;
}

bool arr3Nums(const json& v, double& x, double& y, double& z) {
    if (!v.is_array() || v.size() < 3) return false;
    return readNumVal(v[0], x) && readNumVal(v[1], y) && readNumVal(v[2], z);
}

double cleanNumVal(double v) {
    return std::strtod(cleanStepFloat(v).c_str(), nullptr);
}

bool kfXyz(const json& k, double& x, double& y, double& z) {
    if (!k.is_object()) return false;
    if (!k.contains("data_points") || !k["data_points"].is_array()) return false;
    if (k["data_points"].empty()) return false;
    return extractXyz(k["data_points"][0], x, y, z);
}

void simplifyBbChannel(const std::vector<int>& idxsIn, json& kfs, double rdpEps, double snapStep, bool foldConst,
                       std::set<int>& dropIdx, int& droppedN, int& snappedN) {
    std::vector<int> idxs = idxsIn;
    std::sort(idxs.begin(), idxs.end(), [&](int a, int b) {
        return kfs[a].value("time", 0.0) < kfs[b].value("time", 0.0);
    });

    if (foldConst) {
        size_t i = 0;
        while (i < idxs.size()) {
            double x0 = 0, y0 = 0, z0 = 0;
            bool ok = kfXyz(kfs[idxs[i]], x0, y0, z0);
            size_t j = i + 1;
            if (ok) {
                while (j < idxs.size()) {
                    double x = 0, y = 0, z = 0;
                    if (!kfXyz(kfs[idxs[j]], x, y, z)) break;
                    if (std::abs(x - x0) > 1e-6 || std::abs(y - y0) > 1e-6 || std::abs(z - z0) > 1e-6) break;
                    ++j;
                }
                if (j - i >= 4) {
                    for (size_t k = i + 1; k + 1 < j; ++k) {
                        if (dropIdx.insert(idxs[k]).second) droppedN++;
                    }
                }
            }
            if (j <= i) j = i + 1;
            i = j;
        }
    }

    if (rdpEps > 0.0) {
        std::vector<std::array<double, 4>> pts;
        std::vector<int> owners;
        auto flush = [&]() {
            if (pts.size() > 2) {
                std::vector<bool> keep = rdpKeep(pts, rdpEps);
                for (size_t k = 0; k < keep.size(); ++k) {
                    if (!keep[k] && dropIdx.insert(owners[k]).second) droppedN++;
                }
            }
            pts.clear();
            owners.clear();
        };
        for (int id : idxs) {
            double x = 0, y = 0, z = 0;
            if (dropIdx.count(id) || !kfXyz(kfs[id], x, y, z)) {
                flush();
                continue;
            }
            pts.push_back({kfs[id].value("time", 0.0), x, y, z});
            owners.push_back(id);
        }
        flush();
    }

    if (snapStep > 0.0) {
        for (int id : idxs) {
            if (dropIdx.count(id)) continue;
            double x = 0, y = 0, z = 0;
            if (!kfXyz(kfs[id], x, y, z)) continue;
            double nx = cleanNumVal(std::round(x / snapStep) * snapStep);
            double ny = cleanNumVal(std::round(y / snapStep) * snapStep);
            double nz = cleanNumVal(std::round(z / snapStep) * snapStep);
            auto& dp = kfs[id]["data_points"][0];
            dp["x"] = cleanStepFloat(nx);
            dp["y"] = cleanStepFloat(ny);
            dp["z"] = cleanStepFloat(nz);
            snappedN++;
        }
    }
}

void processBbAnimations(json& bb, const OptimizeOptions& opt, OptimizeResult& res) {
    if (!bb.contains("animations") || !bb["animations"].is_array()) return;
    std::string pat = opt.protectAnimRegex.empty() ? "^(use|swing)" : opt.protectAnimRegex;
    std::regex protectRe(pat, std::regex::icase);
    for (auto& a : bb["animations"]) {
        if (!a.is_object()) continue;
        std::string name = a.value("name", std::string());
        if (std::regex_search(name, protectRe)) continue;
        if (!a.contains("animators") || !a["animators"].is_object()) continue;
        bool touched = false;
        for (auto it = a["animators"].begin(); it != a["animators"].end(); ++it) {
            json& an = it.value();
            if (!an.is_object() || !an.contains("keyframes") || !an["keyframes"].is_array()) continue;
            json& kfs = an["keyframes"];
            std::map<std::string, std::vector<int>> byChannel;
            for (size_t i = 0; i < kfs.size(); ++i) {
                std::string ch = kfs[i].value("channel", std::string());
                byChannel[ch].push_back(static_cast<int>(i));
            }
            std::set<int> dropIdx;
            int dropped = 0, snapped = 0;
            for (const auto& pair : byChannel) {
                const std::string& ch = pair.first;
                double rdpEps = 0.0, snapStep = 0.0;
                if (ch == "rotation") { rdpEps = opt.rotRdp; snapStep = opt.rotSnap; }
                else if (ch == "position") { rdpEps = opt.posRdp; snapStep = opt.posSnap; }
                simplifyBbChannel(pair.second, kfs, rdpEps, snapStep, opt.foldConst, dropIdx, dropped, snapped);
            }
            if (!dropIdx.empty()) {
                json kept = json::array();
                for (size_t i = 0; i < kfs.size(); ++i) {
                    if (!dropIdx.count(static_cast<int>(i))) kept.push_back(kfs[i]);
                }
                kfs = std::move(kept);
            }
            res.keyframesDropped += dropped;
            res.keyframesSnapped += snapped;
            if (dropped > 0 || snapped > 0) touched = true;
        }
        if (touched) res.animationsSimplified++;
    }
}

struct Rule {
    std::regex re;
    std::string fmt;
};

struct NameMapper {
    std::map<std::string, std::string> explicitMap;
    std::vector<Rule> rules;

    std::string apply(const std::string& s) const {
        std::string cur = s;
        auto it = explicitMap.find(cur);
        if (it != explicitMap.end()) cur = it->second;
        for (const auto& r : rules) cur = std::regex_replace(cur, r.re, r.fmt);
        return cur;
    }
};

NameMapper makeMapper(const std::map<std::string, std::string>& explicitMap,
                      const std::vector<std::pair<std::string, std::string>>& regexPairs) {
    NameMapper m;
    m.explicitMap = explicitMap;
    for (const auto& p : regexPairs) {
        try {
            m.rules.push_back({std::regex(p.first), p.second});
        } catch (const std::regex_error& e) {
            throw std::runtime_error("Invalid rename regex '" + p.first + "': " + e.what());
        }
    }
    return m;
}

size_t replaceAllCount(std::string& text, const std::string& needle, const std::string& repl) {
    if (needle.empty() || needle == repl) return 0;
    size_t pos = 0, count = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        text.replace(pos, needle.size(), repl);
        pos += repl.size();
        ++count;
    }
    return count;
}

std::string luaSingleQuoted(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\\' || c == '\'') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

void applyNameMapToLua(const fs::path& luaPath, const std::map<std::string, std::string>& changed) {
    if (changed.empty() || !fs::exists(luaPath)) return;
    std::string text = readTextFile(luaPath);
    std::string orig = text;
    for (const auto& kv : changed) {
        if (kv.first == kv.second) continue;
        std::string oldJ = json(kv.first).dump();
        std::string newJ = json(kv.second).dump();
        replaceAllCount(text, oldJ, newJ);
        replaceAllCount(text, luaSingleQuoted(kv.first), luaSingleQuoted(kv.second));
    }
    if (text != orig) out::writeText(luaPath, text);
}

void walkBbOutlinerNames(json& node, const NameMapper& boneMapper,
                         std::map<std::string, std::string>& changed) {
    if (node.is_array()) {
        for (auto& child : node) walkBbOutlinerNames(child, boneMapper, changed);
        return;
    }
    if (!node.is_object()) return;
    if (node.contains("name") && node["name"].is_string()) {
        std::string oldName = node["name"].get<std::string>();
        std::string newName = boneMapper.apply(oldName);
        if (newName != oldName) {
            node["name"] = newName;
            changed[oldName] = newName;
        }
    }
    if (node.contains("children") && node["children"].is_array()) {
        for (auto& child : node["children"]) walkBbOutlinerNames(child, boneMapper, changed);
    }
}

void pruneOutlinerUuids(json& node, const std::set<std::string>& removed) {
    if (!node.is_array()) return;
    json kept = json::array();
    for (auto& item : node) {
        if (item.is_string()) {
            if (!removed.count(item.get<std::string>())) kept.push_back(item);
        } else {
            if (item.is_object() && item.contains("children") && item["children"].is_array()) {
                pruneOutlinerUuids(item["children"], removed);
            }
            kept.push_back(item);
        }
    }
    node = std::move(kept);
}

void processBbCubes(json& bb, OptimizeResult& res) {
    if (!bb.contains("elements") || !bb["elements"].is_array()) return;
    std::set<std::string> removed;
    json kept = json::array();
    for (auto& e : bb["elements"]) {
        bool zeroSize = false;
        if (e.is_object() && e.contains("from") && e.contains("to") &&
            e["from"].is_array() && e["to"].is_array() && e["from"].size() == 3 && e["to"].size() == 3) {
            bool allEq = true;
            for (int i = 0; i < 3; ++i) {
                if (!e["from"][i].is_number() || !e["to"][i].is_number() ||
                    std::abs(e["from"][i].get<double>() - e["to"][i].get<double>()) > 1e-9) {
                    allEq = false;
                }
            }
            zeroSize = allEq;
        }
        if (zeroSize) {
            if (e.contains("uuid") && e["uuid"].is_string()) removed.insert(e["uuid"].get<std::string>());
            res.cubesRemoved++;
        } else {
            kept.push_back(e);
        }
    }
    if (!removed.empty()) {
        bb["elements"] = std::move(kept);
        if (bb.contains("outliner")) pruneOutlinerUuids(bb["outliner"], removed);
    }
}

void processBbRenames(json& bb, const NameMapper& boneMapper, const NameMapper& cubeMapper,
                      std::map<std::string, std::string>& changed, OptimizeResult& res) {
    if (bb.contains("outliner")) walkBbOutlinerNames(bb["outliner"], boneMapper, changed);
    if (bb.contains("elements") && bb["elements"].is_array()) {
        for (auto& e : bb["elements"]) {
            if (!e.is_object() || !e.contains("name") || !e["name"].is_string()) continue;
            std::string oldN = e["name"].get<std::string>();
            std::string newN = cubeMapper.apply(oldN);
            if (newN != oldN) { e["name"] = newN; res.namesRenamed++; }
        }
    }
    for (const auto& kv : changed) {
        if (kv.first != kv.second) res.namesRenamed++;
    }
}

bool ysmEntryXyz(const json& v, double& x, double& y, double& z) {
    if (v.is_array()) return arr3Nums(v, x, y, z);
    if (v.is_object() && v.contains("post")) return arr3Nums(v["post"], x, y, z);
    return false;
}

void setYsmEntryXyz(json& v, double x, double y, double z) {
    json* target = &v;
    if (v.is_object() && v.contains("post")) target = &v["post"];
    if (target->is_array() && target->size() >= 3) {
        (*target)[0] = cleanNumVal(x);
        (*target)[1] = cleanNumVal(y);
        (*target)[2] = cleanNumVal(z);
    }
}

void processYsmChannel(json& ch, bool isRot, const OptimizeOptions& opt, int& droppedN, int& snappedN) {
    if (!ch.is_object()) return;
    struct Row { std::string key; double t; bool num; double x; double y; double z; };
    std::vector<Row> rows;
    for (auto it = ch.begin(); it != ch.end(); ++it) {
        Row r;
        r.key = it.key();
        r.x = r.y = r.z = 0.0;
        char* end = nullptr;
        r.t = std::strtod(r.key.c_str(), &end);
        r.num = (end != nullptr && end != r.key.c_str() && *end == '\0') &&
                ysmEntryXyz(it.value(), r.x, r.y, r.z);
        rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.t < b.t; });

    std::vector<std::string> dropKeys;
    if (opt.foldConst) {
        for (size_t i = 0; i < rows.size();) {
            size_t j = i + 1;
            if (rows[i].num) {
                while (j < rows.size() && rows[j].num &&
                       std::abs(rows[j].x - rows[i].x) < 1e-6 &&
                       std::abs(rows[j].y - rows[i].y) < 1e-6 &&
                       std::abs(rows[j].z - rows[i].z) < 1e-6) {
                    ++j;
                }
                if (j - i >= 4) {
                    for (size_t k = i + 1; k + 1 < j; ++k) dropKeys.push_back(rows[k].key);
                }
            }
            i = (j > i) ? j : i + 1;
        }
    }

    double rdpEps = isRot ? opt.rotRdp : opt.posRdp;
    if (rdpEps > 0.0) {
        std::vector<std::array<double, 4>> pts;
        std::vector<std::string> owners;
        auto flush = [&]() {
            if (pts.size() > 2) {
                std::vector<bool> keep = rdpKeep(pts, rdpEps);
                for (size_t k = 0; k < owners.size(); ++k) {
                    if (!keep[k]) dropKeys.push_back(owners[k]);
                }
            }
            pts.clear();
            owners.clear();
        };
        for (const auto& r : rows) {
            if (!r.num || std::find(dropKeys.begin(), dropKeys.end(), r.key) != dropKeys.end()) {
                flush();
                continue;
            }
            pts.push_back({r.t, r.x, r.y, r.z});
            owners.push_back(r.key);
        }
        flush();
    }

    for (const auto& k : dropKeys) {
        ch.erase(k);
        droppedN++;
    }

    double snapStep = isRot ? opt.rotSnap : opt.posSnap;
    if (snapStep > 0.0) {
        for (const auto& r : rows) {
            if (!r.num) continue;
            if (std::find(dropKeys.begin(), dropKeys.end(), r.key) != dropKeys.end()) continue;
            double nx = std::round(r.x / snapStep) * snapStep;
            double ny = std::round(r.y / snapStep) * snapStep;
            double nz = std::round(r.z / snapStep) * snapStep;
            setYsmEntryXyz(ch[r.key], nx, ny, nz);
            snappedN++;
        }
    }
}

std::vector<json*> collectBonesArrays(json& geo) {
    std::vector<json*> out;
    if (!geo.is_object()) return out;
    auto addBones = [&](json& obj) {
        if (obj.is_object() && obj.contains("bones") && obj["bones"].is_array()) out.push_back(&obj["bones"]);
    };
    if (geo.contains("minecraft:geometry") && geo["minecraft:geometry"].is_array()) {
        for (auto& g : geo["minecraft:geometry"]) addBones(g);
    }
    addBones(geo);
    for (auto it = geo.begin(); it != geo.end(); ++it) {
        if (it.value().is_object()) addBones(it.value());
    }
    return out;
}

void processYsmModelJson(json& geo, const NameMapper& boneMapper, const NameMapper& cubeMapper,
                         bool optCubes, std::map<std::string, std::string>& changed, OptimizeResult& res) {
    for (json* arr : collectBonesArrays(geo)) {
        for (auto& b : *arr) {
            if (!b.is_object()) continue;
            if (optCubes && b.contains("cubes") && b["cubes"].is_array()) {
                json kept = json::array();
                for (auto& c : b["cubes"]) {
                    bool zero = false;
                    if (c.is_object() && c.contains("size") && c["size"].is_array() && c["size"].size() == 3) {
                        double sx = 0, sy = 0, sz = 0;
                        if (readNumVal(c["size"][0], sx) && readNumVal(c["size"][1], sy) && readNumVal(c["size"][2], sz) &&
                            std::abs(sx) < 1e-9 && std::abs(sy) < 1e-9 && std::abs(sz) < 1e-9) {
                            zero = true;
                        }
                    }
                    if (zero) res.cubesRemoved++;
                    else kept.push_back(c);
                }
                b["cubes"] = std::move(kept);
            }
            if (b.contains("name") && b["name"].is_string()) {
                std::string oldN = b["name"].get<std::string>();
                std::string newN = boneMapper.apply(oldN);
                if (newN != oldN) { b["name"] = newN; changed[oldN] = newN; res.namesRenamed++; }
            }
            if (b.contains("parent") && b["parent"].is_string()) {
                std::string op = b["parent"].get<std::string>();
                std::string np = boneMapper.apply(op);
                if (np != op) b["parent"] = np;
            }
            if (b.contains("cubes") && b["cubes"].is_array()) {
                for (auto& c : b["cubes"]) {
                    if (!c.is_object() || !c.contains("name") || !c["name"].is_string()) continue;
                    std::string oc = c["name"].get<std::string>();
                    std::string nc = cubeMapper.apply(oc);
                    if (nc != oc) { c["name"] = nc; res.namesRenamed++; }
                }
            }
        }
    }
}

void processYsmAnimJson(json& animJson, const NameMapper& boneMapper, const OptimizeOptions& opt,
                        std::map<std::string, std::string>& changed, OptimizeResult& res) {
    if (!animJson.is_object() || !animJson.contains("animations") || !animJson["animations"].is_object()) return;
    std::string pat = opt.protectAnimRegex.empty() ? "^(use|swing)" : opt.protectAnimRegex;
    std::regex protectRe(pat, std::regex::icase);
    for (auto aIt = animJson["animations"].begin(); aIt != animJson["animations"].end(); ++aIt) {
        json& av = aIt.value();
        if (!av.is_object() || !av.contains("bones") || !av["bones"].is_object()) continue;
        json nb = json::object();
        for (auto bIt = av["bones"].begin(); bIt != av["bones"].end(); ++bIt) {
            std::string ok = bIt.key();
            std::string nk = boneMapper.apply(ok);
            if (nk != ok) changed[ok] = nk;
            nb[nk] = bIt.value();
        }
        av["bones"] = std::move(nb);
        if (std::regex_search(aIt.key(), protectRe)) continue;
        int aDrop = 0, aSnap = 0;
        for (auto bIt = av["bones"].begin(); bIt != av["bones"].end(); ++bIt) {
            json& chs = bIt.value();
            if (!chs.is_object()) continue;
            if (chs.contains("rotation")) processYsmChannel(chs["rotation"], true, opt, aDrop, aSnap);
            if (chs.contains("position")) processYsmChannel(chs["position"], false, opt, aDrop, aSnap);
        }
        res.keyframesDropped += aDrop;
        res.keyframesSnapped += aSnap;
        if (aDrop > 0 || aSnap > 0) res.animationsSimplified++;
    }
}

void renameJsonExactStrings(json& node, const std::map<std::string, std::string>& changed) {
    if (changed.empty()) return;
    if (node.is_string()) {
        std::string s = node.get<std::string>();
        auto it = changed.find(s);
        if (it != changed.end()) node = it->second;
    } else if (node.is_array()) {
        for (auto& x : node) renameJsonExactStrings(x, changed);
    } else if (node.is_object()) {
        for (auto it = node.begin(); it != node.end(); ++it) renameJsonExactStrings(it.value(), changed);
    }
}

void compressEmbeddedTextures(json& bb, int colors, OptimizeResult& res) {
    if (colors <= 0 || !bb.contains("textures") || !bb["textures"].is_array()) return;
    for (auto& t : bb["textures"]) {
        if (!t.is_object() || !t.contains("source") || !t["source"].is_string()) continue;
        std::string src = t["source"].get<std::string>();
        size_t pos = src.find("base64,");
        if (pos == std::string::npos) continue;
        std::string head = src.substr(0, pos + 7);
        std::vector<uint8_t> raw = b64Decode(src.substr(pos + 7));
        if (raw.empty()) continue;
        std::vector<uint8_t> out = quantizeToIndexedPng(raw, colors);
        if (!out.empty() && out.size() < raw.size()) {
            t["source"] = head + b64Encode(out);
            res.textureBytesSaved += static_cast<long long>(raw.size() - out.size());
            res.texturesOptimized++;
        }
    }
}

void compressPngDir(const fs::path& dir, int colors, OptimizeResult& res) {
    if (colors <= 0 || !fs::is_directory(dir)) return;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".png") continue;
        std::vector<uint8_t> raw = readBinaryFile(entry.path());
        if (raw.empty()) continue;
        std::vector<uint8_t> out = quantizeToIndexedPng(raw, colors);
        if (!out.empty() && out.size() < raw.size()) {
            if (out::writeBytes(entry.path(), out)) {
                res.textureBytesSaved += static_cast<long long>(raw.size() - out.size());
                res.texturesOptimized++;
            }
        }
    }
}

std::string lowerNormPath(const fs::path& p) {
    std::string s = p.generic_string();
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

OptimizeResult optimizeSourceToSource(const std::filesystem::path& input,
                                      const std::filesystem::path& output,
                                      const OptimizeOptions& options) {
    namespace fs = std::filesystem;
    if (!fs::exists(input)) throw std::runtime_error("Input path does not exist: " + pathToUtf8(input));


    fs::path inCanon = fs::weakly_canonical(input);
    fs::path outCanon = fs::exists(output) ? fs::weakly_canonical(output) : fs::absolute(output).lexically_normal();
    std::string inStr = lowerNormPath(inCanon);
    std::string outStr = lowerNormPath(outCanon);
    if (inStr == outStr) throw std::runtime_error("Input and output paths must be different");
    if (fs::is_directory(input)) {
        if (outStr.rfind(inStr + "/", 0) == 0 || inStr.rfind(outStr + "/", 0) == 0) {
            throw std::runtime_error("Output directory must not overlap input directory");
        }
    }

    std::map<std::string, std::string> explicitMap;
    if (!options.nameMapPath.empty()) {
        fs::path mp = utf8Path(options.nameMapPath);
        json j = loadJsonFile(mp);
        if (!j.is_object()) throw std::runtime_error("name-map JSON must be an object of {oldName: newName}");
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (!it.value().is_string()) continue;
            std::string a = it.key(), b = it.value().get<std::string>();
            if (options.invertNameMap) std::swap(a, b);
            explicitMap[a] = b;
        }
    }

    NameMapper boneMapper = makeMapper(explicitMap, options.renameGroups);
    NameMapper cubeMapper = makeMapper({}, options.renameCubes);
    OptimizeOptions opt = options;
    if (opt.texColors > 256) opt.texColors = 256;
    if (opt.texColors < 0) opt.texColors = 0;

    OptimizeResult res;
    std::map<std::string, std::string> changed;

    if (fs::is_regular_file(input)) {
        std::string ext = lowerNormPath(input.extension());
        fs::path outFile = fs::is_directory(output) ? (output / input.filename()) : output;
        if (ext == ".bbmodel" && fs::is_directory(output)) outFile = output / input.filename();
        if (!outFile.parent_path().empty()) fs::create_directories(outFile.parent_path());
        json root = loadJsonFile(input);
        if (ext == ".bbmodel") {
            res.format = "bbmodel";
            processBbRenames(root, boneMapper, cubeMapper, changed, res);
            processBbAnimations(root, opt, res);
            if (opt.optCubes) processBbCubes(root, res);
            compressEmbeddedTextures(root, opt.texColors, res);
        } else if (root.is_object() && root.contains("animations")) {
            res.format = "ysm-anim-json";
            processYsmAnimJson(root, boneMapper, opt, changed, res);
        } else {
            res.format = "ysm-model-json";
            processYsmModelJson(root, boneMapper, cubeMapper, opt.optCubes, changed, res);
        }
        if (!out::writeJson(outFile, root, res.format == "bbmodel" ? -1 : 2)) {
            throw std::runtime_error("Failed to write output file: " + pathToUtf8(outFile));
        }
        if (options.writeNameMap && !changed.empty()) {
            fs::path mapOut = (fs::is_directory(outFile.parent_path()) ? outFile.parent_path() : fs::current_path()) / "name_map.json";
            json mapJson = json::object();
            for (const auto& kv : changed) mapJson[kv.first] = kv.second;
            out::writeJson(mapOut, mapJson, 2);
        }
        return res;
    }

    fs::create_directories(output);
    for (const auto& entry : fs::directory_iterator(input)) {
        fs::copy(entry.path(), output / entry.path().filename(),
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    }

    std::string fmt = options.format;
    if (fmt == "auto") {
        bool hasBb = false;
        for (const auto& entry : fs::directory_iterator(output)) {
            if (entry.is_regular_file() && entry.path().extension() == ".bbmodel") { hasBb = true; break; }
        }
        fmt = hasBb ? "figura" : "ysm";
    }
    res.format = fmt;

    if (fmt == "figura" || fmt == "bbmodel") {
        for (const auto& entry : fs::directory_iterator(output)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".bbmodel") continue;
            json bb = loadJsonFile(entry.path());
            processBbRenames(bb, boneMapper, cubeMapper, changed, res);
            processBbAnimations(bb, opt, res);
            if (opt.optCubes) processBbCubes(bb, res);
            compressEmbeddedTextures(bb, opt.texColors, res);
            if (!out::writeJson(entry.path(), bb, -1)) {
                throw std::runtime_error("Failed to write " + pathToUtf8(entry.path()));
            }
        }
        for (const auto& entry : fs::directory_iterator(output)) {
            if (entry.is_regular_file() && entry.path().extension() == ".lua") applyNameMapToLua(entry.path(), changed);
        }
        compressPngDir(output / "textures", opt.texColors, res);
    } else {
        fs::path modelsDir = output / "models";
        if (fs::is_directory(modelsDir)) {
            for (const auto& entry : fs::directory_iterator(modelsDir)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
                json m = loadJsonFile(entry.path());
                processYsmModelJson(m, boneMapper, cubeMapper, opt.optCubes, changed, res);
                out::writeJson(entry.path(), m, 2);
            }
        }
        for (const auto& entry : fs::directory_iterator(output)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
            if (entry.path().filename() == "ysm.json" || entry.path().filename() == "name_map.json") continue;
            json m = loadJsonFile(entry.path());
            if (collectBonesArrays(m).empty()) continue;
            processYsmModelJson(m, boneMapper, cubeMapper, opt.optCubes, changed, res);
            out::writeJson(entry.path(), m, 2);
        }
        fs::path animDir = output / "animations";
        if (fs::is_directory(animDir)) {
            for (const auto& entry : fs::directory_iterator(animDir)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
                json a = loadJsonFile(entry.path());
                processYsmAnimJson(a, boneMapper, opt, changed, res);
                out::writeJson(entry.path(), a, 2);
            }
        }
        fs::path ctrlDir = output / "animation_controllers";
        if (fs::is_directory(ctrlDir) && !changed.empty()) {
            for (const auto& entry : fs::directory_iterator(ctrlDir)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
                json c = loadJsonFile(entry.path());
                renameJsonExactStrings(c, changed);
                out::writeJson(entry.path(), c, 2);
            }
        }
        compressPngDir(output / "textures", opt.texColors, res);
    }

    if (options.writeNameMap && !changed.empty()) {
        json mapJson = json::object();
        for (const auto& kv : changed) mapJson[kv.first] = kv.second;
        out::writeJson(output / "name_map.json", mapJson, 2);
    }
    return res;
}
} // namespace ysm2f
