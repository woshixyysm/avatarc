// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/skinpack.hpp"
#include "ysm2figura/to_bedrock.hpp"
#include "ysm2figura/poly_mesh.hpp"
#include "ysm2figura/output.hpp"
#include "ysm2figura/project.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <numeric>
#include <set>
#include <tuple>

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#include <objbase.h>
#endif

namespace ysm2f {

namespace {

double pyRound(double v) { return std::nearbyint(v); } // ties-to-even like Python round()
constexpr int kMaxAxisSpan = 2048;                  // max box-UV net axis span derived from model UV/size
constexpr int kMaxPatchDim = 8192;                  // max single face patch width/height in px
constexpr long long kMaxPatchPixels = 16ll * 1024 * 1024; // max single patch/net pixels (64 MiB RGBA ceiling)
constexpr int kMaxAtlasDim = 8192;                  // hard cap on logical square atlas side

double cleanDouble(double v) {
    if (!std::isfinite(v)) return 0.0;
    double r = std::round(v * 1000000.0) / 1000000.0;
    if (std::abs(r - std::round(r)) < 1e-9) return std::round(r);
    return r;
}

double snapToStep(double v, double step, double tol) {
    double s = pyRound(v / step) * step;
    return std::abs(v - s) <= tol ? s : v;
}

double normalizeCoordinate(double v) {
    v = snapToStep(v, 1.0, 0.02);
    v = snapToStep(v, 0.5, 0.02);
    return std::abs(v) <= 0.0001 ? 0.0 : v;
}

json normalizeVec(const json& arr) {
    if (!arr.is_array()) return arr;
    json out = json::array();
    for (const auto& x : arr) if (x.is_number()) out.push_back(cleanDouble(normalizeCoordinate(x.get<double>())));
    return out;
}

double normalizeSizeComponent(double v) {
    if (std::abs(v) <= 0.02) return 0.0;
    double ri = pyRound(v);
    if (std::abs(v - ri) <= 0.02) v = ri;
    else {
        double rt = pyRound(v * 10.0) / 10.0;
        if (std::abs(v - rt) <= 0.02) v = rt;
    }
    return cleanDouble(v);
}

json normalizeCubeGeom(const json& cube) {
    json out = cube.is_object() ? cube : json::object();
    if (out.contains("origin")) out["origin"] = normalizeVec(out["origin"]);
    if (out.contains("size") && out["size"].is_array()) {
        json sz = json::array();
        for (const auto& x : out["size"]) if (x.is_number()) sz.push_back(normalizeSizeComponent(x.get<double>()));
        out["size"] = sz;
    }
    if (out.contains("pivot")) out["pivot"] = normalizeVec(out["pivot"]);
    if (out.contains("rotation")) out["rotation"] = normalizeVec(out["rotation"]);
    return out;
}

json normalizeBoneGeom(const json& bone) {
    json out = bone.is_object() ? bone : json::object();
    if (out.contains("pivot")) out["pivot"] = normalizeVec(out["pivot"]);
    if (out.contains("rotation")) out["rotation"] = normalizeVec(out["rotation"]);
    if (out.contains("cubes") && out["cubes"].is_array()) for (auto& c : out["cubes"]) c = normalizeCubeGeom(c);
    return out;
}

std::array<double, 3> vec3Of(const json& arr, double fallback = 0.0) {
    std::array<double, 3> v{fallback, fallback, fallback};
    if (arr.is_array()) for (size_t i = 0; i < 3 && i < arr.size(); ++i) if (arr[i].is_number()) v[i] = arr[i].get<double>();
    return v;
}

struct RgbaImage {
    int w = 0, h = 0;
    std::vector<unsigned char> px; // straight RGBA bytes
    RgbaImage() = default;
    RgbaImage(int width, int height) : w(std::max(0, width)), h(std::max(0, height)),
        px(static_cast<size_t>(std::max(0, width)) * std::max(0, height) * 4, 0) {}
};

void blendPixel(unsigned char* d, const unsigned char* s) {
    const double sa = s[3] / 255.0, da = d[3] / 255.0, oa = sa + da * (1.0 - sa);
    if (oa <= 1e-9) { d[0] = d[1] = d[2] = d[3] = 0; return; }
    for (int c = 0; c < 3; ++c) {
        double v = (s[c] * sa + d[c] * da * (1.0 - sa)) / oa;
        d[c] = static_cast<unsigned char>(std::clamp(std::lround(v), 0L, 255L));
    }
    d[3] = static_cast<unsigned char>(std::clamp(std::lround(oa * 255.0), 0L, 255L));
}

void compositeOnto(RgbaImage& dst, const RgbaImage& src, int ox, int oy) {
    for (int y = 0; y < src.h; ++y) {
        int dy = oy + y;
        if (dy < 0 || dy >= dst.h) continue;
        for (int x = 0; x < src.w; ++x) {
            int dx = ox + x;
            if (dx < 0 || dx >= dst.w) continue;
            blendPixel(&dst.px[(static_cast<size_t>(dy) * dst.w + dx) * 4], &src.px[(static_cast<size_t>(y) * src.w + x) * 4]);
        }
    }
}

bool cropFace(const RgbaImage& tex, const json& faceUv, RgbaImage& outPatch, double scaleX = 1.0, double scaleY = 1.0) {
    if (!faceUv.is_object() || !faceUv.contains("uv")) return false;
    auto uv = vec3Of(faceUv.value("uv", json::array()));
    auto sz = vec3Of(faceUv.value("uv_size", json::array({1, 1})), 1.0);
    // Reject non-finite or extreme UV/size/scale BEFORE double->int casts (cast overflow on huge doubles is UB).
    for (double v : {uv[0], uv[1], sz[0], sz[1], scaleX, scaleY}) if (!std::isfinite(v)) return false;
    if (scaleX <= 0.0 || scaleY <= 0.0 || scaleX > 64.0 || scaleY > 64.0) return false;
    if (std::abs(sz[0]) > 1e6 || std::abs(sz[1]) > 1e6) return false;
    const double widthD = pyRound(sz[0]), heightD = pyRound(sz[1]);
    if (widthD == 0.0 || heightD == 0.0) return false;
    const double leftD = pyRound((uv[0] + std::min<double>(widthD, 0.0)) * scaleX);
    const double topD = pyRound((uv[1] + std::min<double>(heightD, 0.0)) * scaleY);
    const double pwD = pyRound(std::abs(widthD) * scaleX), phD = pyRound(std::abs(heightD) * scaleY);
    if (pwD < 1.0 || phD < 1.0 || pwD > kMaxPatchDim || phD > kMaxPatchDim || pwD * phD > static_cast<double>(kMaxPatchPixels))
        return false;
    if (leftD < -1e7 || leftD > 1e7 || topD < -1e7 || topD > 1e7) return false;
    const int width = static_cast<int>(widthD), height = static_cast<int>(heightD);
    const int left = static_cast<int>(leftD), top = static_cast<int>(topD);
    const int pw = static_cast<int>(pwD), ph = static_cast<int>(phD);
    try { outPatch = RgbaImage(pw, ph); }
    catch (const std::exception&) { return false; }
    for (int y = 0; y < outPatch.h; ++y) {
        for (int x = 0; x < outPatch.w; ++x) {
            int sx = left + x, sy = top + y;
            unsigned char* d = &outPatch.px[(static_cast<size_t>(y) * outPatch.w + x) * 4];
            if (sx >= 0 && sy >= 0 && sx < tex.w && sy < tex.h) std::memcpy(d, &tex.px[(static_cast<size_t>(sy) * tex.w + sx) * 4], 4);
            else std::memset(d, 0, 4);
        }
    }
    if (width < 0) for (int y = 0; y < outPatch.h; ++y)
        for (int x = 0; x < outPatch.w / 2; ++x) {
            int a = (y * outPatch.w + x) * 4, b = (y * outPatch.w + outPatch.w - 1 - x) * 4;
            for (int c = 0; c < 4; ++c) std::swap(outPatch.px[a + c], outPatch.px[b + c]);
        }
    if (height < 0) for (int y = 0; y < outPatch.h / 2; ++y)
        for (int x = 0; x < outPatch.w; ++x) {
            int a = (y * outPatch.w + x) * 4, b = ((outPatch.h - 1 - y) * outPatch.w + x) * 4;
            for (int c = 0; c < 4; ++c) std::swap(outPatch.px[a + c], outPatch.px[b + c]);
        }
    return true;
}

void resizeNearest(const RgbaImage& src, int tw, int th, RgbaImage& dst) {
    dst = RgbaImage(tw, th);
    if (tw <= 0 || th <= 0 || src.w <= 0 || src.h <= 0) return;
    for (int y = 0; y < th; ++y) {
        int sy = std::min(src.h - 1, std::max(0, static_cast<int>(std::floor((y + 0.5) * src.h / th))));
        for (int x = 0; x < tw; ++x) {
            int sx = std::min(src.w - 1, std::max(0, static_cast<int>(std::floor((x + 0.5) * src.w / tw))));
            std::memcpy(&dst.px[(static_cast<size_t>(y) * tw + x) * 4], &src.px[(static_cast<size_t>(sy) * src.w + sx) * 4], 4);
        }
    }
}

void flipLeftRight(RgbaImage& im) {
    for (int y = 0; y < im.h; ++y)
        for (int x = 0; x < im.w / 2; ++x) {
            int a = (y * im.w + x) * 4, b = (y * im.w + im.w - 1 - x) * 4;
            for (int c = 0; c < 4; ++c) std::swap(im.px[a + c], im.px[b + c]);
        }
}

bool needsRuntimeProxy(const std::array<double, 3>& size) {
    for (double c : size) if (c < 1.0) return true;
    return false;
}

json buildRuntimeProxyCube(const json& cube, bool& usedProxy) {
    auto size = vec3Of(cube.value("size", json::array({0, 0, 0})));
    usedProxy = needsRuntimeProxy(size);
    json proxy = cube;
    if (!usedProxy) return proxy;
    auto origin = vec3Of(cube.value("origin", json::array({0, 0, 0})));
    json po = json::array(), ps = json::array();
    // Reference used round(x, 6) (round to 6 decimal places, NOT round to integer). cleanDouble rounds to 6 decimals.
    for (int i = 0; i < 3; ++i) { po.push_back(cleanDouble(origin[i] - 1.0)); ps.push_back(cleanDouble(size[i] + 2.0)); }
    proxy["origin"] = po; proxy["size"] = ps;
    proxy["inflate"] = cleanDouble(cube.value("inflate", 0.0) - 1.0);
    return proxy;
}

int quantizeAxis(double v) { double m = std::abs(v); if (!std::isfinite(m) || m < 0.2) return 0; return m >= kMaxAxisSpan ? kMaxAxisSpan : static_cast<int>(std::floor(m + 1e-6)); }

int quantizeProxyAxis(double proxyValue, double originalValue) {
    double m = std::abs(originalValue);
    if (m < 0.2) return 2;
    if (m < 1.0) return m >= 0.98 ? 3 : 2;
    return quantizeAxis(proxyValue);
}

int uvSpanVal(const json& cubeUv, const std::string& fn, int comp) {
    if (!cubeUv.is_object() || !cubeUv.contains(fn) || !cubeUv[fn].is_object()) return 0;
    auto sz = vec3Of(cubeUv[fn].value("uv_size", json::array({1, 1})), 1.0);
    double v = std::abs(sz[comp]);
    if (!std::isfinite(v)) return 0;
    double r = pyRound(v);
    return r >= kMaxAxisSpan ? kMaxAxisSpan : static_cast<int>(r);
}

int chooseFaceSpan(const json& proxyCube, const json& cubeUv, char axis, bool usedProxy, const std::array<double,3>& origSize) {
    auto size = vec3Of(proxyCube.value("size", json::array({0, 0, 0})));
    int idx = axis == 'x' ? 0 : (axis == 'y' ? 1 : 2);
    int srcAxis = usedProxy ? quantizeProxyAxis(size[idx], origSize[idx]) : quantizeAxis(size[idx]);
    if (srcAxis > 0) return srcAxis;
    std::vector<std::string> pf, ff;
    int compP = 0, compF = 0;
    if (axis == 'x') { pf = {"north","south"}; ff = {"up","down"}; compP = 0; compF = 0; }
    else if (axis == 'y') { pf = {"north","south"}; ff = {"east","west"}; compP = 1; compF = 1; }
    else { pf = {"east","west"}; ff = {"up","down"}; compP = 0; compF = 1; }
    int m1 = 0, m2 = 0;
    for (const auto& f : pf) m1 = std::max(m1, uvSpanVal(cubeUv, f, compP));
    if (m1 > 0) return m1;
    for (const auto& f : ff) m2 = std::max(m2, uvSpanVal(cubeUv, f, compF));
    return m2 > 0 ? m2 : srcAxis;
}

using UvMap = std::vector<std::pair<std::string, std::array<int,4>>>;

void buildBoxFaces(const json& proxyCube, bool usedProxy, const json& origCube, int& xs, int& ys, int& zs, UvMap& uvMap) {
    const json cubeUv = proxyCube.value("uv", json::object());
    const auto origSize = vec3Of(origCube.value("size", json::array({0,0,0})));
    xs = chooseFaceSpan(proxyCube, cubeUv, 'x', usedProxy, origSize);
    ys = chooseFaceSpan(proxyCube, cubeUv, 'y', usedProxy, origSize);
    zs = chooseFaceSpan(proxyCube, cubeUv, 'z', usedProxy, origSize);
    uvMap = {
        {"east",  {0, zs, zs, ys}},
        {"north", {zs, zs, xs, ys}},
        {"west",  {zs + xs, zs, zs, ys}},
        {"south", {zs + xs + zs, zs, xs, ys}},
        {"up",    {zs, 0, xs, zs}},
        {"down",  {zs + xs, 0, xs, zs}},
    };
}

std::set<std::string> suppressedFaces(const json& cube) {
    auto sz = vec3Of(cube.value("size", json::array({0, 0, 0})));
    std::set<std::string> s;
    const json uv = cube.value("uv", json::object());
    if (!uv.is_object()) return s;
    if (std::abs(sz[0]) <= 0.02 && uv.contains("east") && uv.contains("west")) s.insert("west");
    if (std::abs(sz[1]) <= 0.02 && uv.contains("up") && uv.contains("down")) s.insert("down");
    if (std::abs(sz[2]) <= 0.02 && uv.contains("north") && uv.contains("south")) s.insert("south");
    return s;
}

RgbaImage buildCubeNet(const RgbaImage& tex, const json& srcCube, const UvMap& uvMap, int cw, int ch, double scaleX = 1.0, double scaleY = 1.0) {
    RgbaImage net(std::max(1, cw), std::max(1, ch));
    auto sup = suppressedFaces(srcCube);
    const json uv = srcCube.value("uv", json::object());
    for (const auto& [face, r] : uvMap) {
        int ox = r[0], oy = r[1], w = r[2], h = r[3];
        if (w == 0 || h == 0 || !uv.contains(face) || sup.count(face)) continue;
        RgbaImage patch;
        if (!cropFace(tex, uv[face], patch, scaleX, scaleY)) continue;
        if (patch.w != w || patch.h != h) { RgbaImage rs; resizeNearest(patch, w, h, rs); patch = std::move(rs); }
        if (face == "down") flipLeftRight(patch);
        compositeOnto(net, patch, ox, oy);
    }
    return net;
}

struct UniqueItem {
    int cw = 0, ch = 0;
    std::vector<std::pair<int,int>> reserved;
    long long reservedCount = 0;
};

int nextPowerOfTwo(int v) { int s = 1; while (s < v) s <<= 1; return s; }

bool tryPackAtlas(const std::vector<int>& sortedIdx, const std::vector<UniqueItem>& items, int aw, int ah,
                  std::vector<std::pair<int,int>>& positions, bool padGap = false) {
    positions.assign(items.size(), {-1, -1});
    std::vector<unsigned char> occ(static_cast<size_t>(aw) * ah, 0);
    std::vector<std::vector<std::pair<int,int>>> pads;
    if (padGap) {
        pads.resize(items.size());
        for (size_t i = 0; i < items.size(); ++i) {
            auto& v = pads[i];
            for (const auto& [dx, dy] : items[i].reserved)
                for (int oy = -1; oy <= 1; ++oy) for (int ox = -1; ox <= 1; ++ox) v.push_back({dx + ox, dy + oy});
            std::sort(v.begin(), v.end());
            v.erase(std::unique(v.begin(), v.end()), v.end());
        }
    }
    for (int idx : sortedIdx) {
        const auto& it = items[idx];
        if (it.cw > aw || it.ch > ah) return false;
        bool found = false;
        long bestBottom = 0, bestY = 0, bestX = 0;
        for (int y = 0; y <= ah - it.ch; ++y) {
            for (int x = 0; x <= aw - it.cw; ++x) {
                bool ok = true;
                for (const auto& [dx, dy] : it.reserved) {
                    if (occ[static_cast<size_t>(y + dy) * aw + (x + dx)]) { ok = false; break; }
                }
                if (!ok) continue;
                long b = y + it.ch;
                if (!found || std::make_tuple(b, static_cast<long>(y), static_cast<long>(x)) <
                              std::make_tuple(bestBottom, bestY, bestX)) {
                    found = true; bestBottom = b; bestY = y; bestX = x;
                }
            }
            if (found && bestY == y) break;
        }
        if (!found) return false;
        if (padGap) {
            for (const auto& [dx, dy] : pads[idx]) {
                int px = static_cast<int>(bestX) + dx, py = static_cast<int>(bestY) + dy;
                if (px >= 0 && py >= 0 && px < aw && py < ah) occ[static_cast<size_t>(py) * aw + px] = 1;
            }
        } else {
            for (const auto& [dx, dy] : it.reserved) occ[static_cast<size_t>(bestY + dy) * aw + (bestX + dx)] = 1;
        }
        positions[idx] = {static_cast<int>(bestX), static_cast<int>(bestY)};
    }
    return true;
}

bool packIntoSquareAtlas(const std::vector<UniqueItem>& items, int& outW, int& outH, std::vector<std::pair<int,int>>& posOut, bool padGap = false) {
    long long totalReserved = 0;
    int maxW = 32, maxH = 32;
    for (const auto& it : items) {
        totalReserved += it.reservedCount;
        maxW = std::max(maxW, it.cw); maxH = std::max(maxH, it.ch);
    }
    std::vector<int> order(items.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const auto& x = items[a]; const auto& y = items[b];
        return std::make_tuple(x.reservedCount, x.cw * x.ch, std::max(x.cw, x.ch)) >
               std::make_tuple(y.reservedCount, y.cw * y.ch, std::max(y.cw, y.ch));
    });
    int texSize = nextPowerOfTwo(std::max({maxW, maxH, 32}));
    while (texSize <= kMaxAtlasDim) {
        if (static_cast<long long>(texSize) * texSize >= totalReserved) {
            if (tryPackAtlas(order, items, texSize, texSize, posOut, padGap)) { outW = texSize; outH = texSize; return true; }
        }
        texSize <<= 1;
    }
    return false;
}

#ifdef _WIN32
struct ComGuard {
    bool uninit = false;
    ComGuard() { HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); uninit = SUCCEEDED(hr); if (hr == RPC_E_CHANGED_MODE) uninit = false; }
    ~ComGuard() { if (uninit) CoUninitialize(); }
};

bool decodePngWic(const std::vector<unsigned char>& bytes, RgbaImage& out, std::string& err) {
    if (bytes.empty()) { err = "empty PNG bytes"; return false; }
    ComGuard cg;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (!hMem) { err = "GlobalAlloc failed"; return false; }
    void* p = GlobalLock(hMem); std::memcpy(p, bytes.data(), bytes.size()); GlobalUnlock(hMem);
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(hMem, TRUE, &stream))) { GlobalFree(hMem); err = "stream create failed"; return false; }
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* converted = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) break;
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &dec))) break;
        if (FAILED(dec->GetFrame(0, &frame))) break;
        if (FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, frame, &converted))) break;
        UINT w = 0, h = 0;
        if (FAILED(converted->GetSize(&w, &h)) || w == 0 || h == 0) break;
        out.w = static_cast<int>(w); out.h = static_cast<int>(h);
        out.px.assign(static_cast<size_t>(w) * h * 4, 0);
        if (FAILED(converted->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.px.size()), out.px.data()))) break;
        ok = true;
    } while (false);
    if (converted) converted->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    if (factory) factory->Release();
    stream->Release();
    if (!ok) err = "WIC decode failed";
    return ok;
}

bool encodePngWic(const RgbaImage& img, std::vector<unsigned char>& out, std::string& err) {
    if (img.w <= 0 || img.h <= 0) { err = "invalid size"; return false; }
    ComGuard cg;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, 0);
    if (!hMem) { err = "GlobalAlloc failed"; return false; }
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(hMem, FALSE, &stream))) { GlobalFree(hMem); err = "stream create failed"; return false; }
    IWICImagingFactory* factory = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) break;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) break;
        if (FAILED(enc->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(enc->CreateNewFrame(&frame, nullptr))) break;
        if (FAILED(frame->Initialize(nullptr))) break;
        if (FAILED(frame->SetSize(img.w, img.h))) break;
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppRGBA;
        if (FAILED(frame->SetPixelFormat(&fmt))) break;
        std::vector<unsigned char> data = img.px;
        if (IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA)) for (size_t i = 0; i + 3 < data.size(); i += 4) std::swap(data[i], data[i + 2]);
        else if (!IsEqualGUID(fmt, GUID_WICPixelFormat32bppRGBA)) break;
        if (FAILED(frame->WritePixels(img.h, static_cast<UINT>(img.w * 4), static_cast<UINT>(data.size()), data.data()))) break;
        if (FAILED(frame->Commit())) break;
        if (FAILED(enc->Commit())) break;
        STATSTG stg{};
        if (FAILED(stream->Stat(&stg, STATFLAG_NONAME))) break;
        ULARGE_INTEGER sz = stg.cbSize;
        LARGE_INTEGER z{}; stream->Seek(z, STREAM_SEEK_SET, nullptr);
        out.assign(static_cast<size_t>(sz.LowPart), 0);
        ULONG rd = 0;
        if (!out.empty()) stream->Read(out.data(), static_cast<ULONG>(out.size()), &rd);
        out.resize(rd);
        ok = rd > 0;
    } while (false);
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (factory) factory->Release();
    stream->Release();
    GlobalFree(hMem);
    if (!ok) err = "WIC encode failed";
    return ok;
}
#endif

std::string sanitizeIdent(const std::string& raw, const std::string& fallback) {
    std::string out;
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-') out.push_back(static_cast<char>(c));
        else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (c == ' ') out.push_back('_');
    }
    while (!out.empty() && (out.front() == '.' || out.front() == '-')) out.erase(out.begin());
    return out.empty() ? fallback : out;
}

std::string makeUuidDeterministic(const std::string& seed) {
    auto fnv = [](const std::string& s, uint64_t h0) { uint64_t h = h0; for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; } return h; };
    uint64_t a = fnv(seed, 1469598103934665603ull), b = fnv(seed, 1099511628211ull ^ 0x9e3779b97f4a7c15ull);
    b ^= (b << 13); b ^= (b >> 7); b ^= (b << 17);
    unsigned char raw[16];
    for (int i = 0; i < 8; ++i) { raw[i] = static_cast<unsigned char>((a >> (i * 8)) & 0xff); raw[i + 8] = static_cast<unsigned char>((b >> (i * 8)) & 0xff); }
    raw[6] = static_cast<unsigned char>((raw[6] & 0x0f) | 0x40);
    raw[8] = static_cast<unsigned char>((raw[8] & 0x3f) | 0x80);
    const char* hex = "0123456789abcdef"; std::string s;
    for (int i = 0; i < 16; ++i) { if (i == 4 || i == 6 || i == 8 || i == 10) s.push_back('-'); s.push_back(hex[raw[i] >> 4]); s.push_back(hex[raw[i] & 15]); }
    return s;
}

std::string lowerStr(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); return s; }

void writeJsonFile(const std::filesystem::path& p, const json& j) {
    (void)out::writeJson(p, j, -1);
}

// UV-Optimizer style helpers: pixel-level similarity, flip/180-rotation matching, lossless-ish texture downsize.
double pixelMatchRatio(const RgbaImage& a, const RgbaImage& b) {
    if (a.w != b.w || a.h != b.h || a.w <= 0 || a.h <= 0) return 0.0;
    int total = a.w * a.h, match = 0;
    for (int i = 0; i < total; ++i) {
        const unsigned char* p = &a.px[static_cast<size_t>(i) * 4];
        const unsigned char* q = &b.px[static_cast<size_t>(i) * 4];
        bool ok = true;
        for (int c = 0; c < 4; ++c) if (std::abs(int(p[c]) - int(q[c])) > 1) { ok = false; break; }
        if (ok) ++match;
    }
    return static_cast<double>(match) / total;
}

// mode: 0 normal, 1 horizontal flip, 2 vertical flip, 3 both (180 deg).
// Checks whether sampling `g` transformed by `mode` equals `target` pixel-for-pixel.
double groupFlippedMatchRatio(const RgbaImage& g, const RgbaImage& target, int mode) {
    if (g.w != target.w || g.h != target.h || g.w <= 0 || g.h <= 0) return 0.0;
    int total = g.w * g.h, match = 0;
    bool fx = (mode == 1 || mode == 3), fy = (mode >= 2);
    for (int y = 0; y < target.h; ++y) {
        int sy = fy ? (g.h - 1 - y) : y;
        for (int x = 0; x < target.w; ++x) {
            int sx = fx ? (g.w - 1 - x) : x;
            const unsigned char* p = &g.px[(static_cast<size_t>(sy) * g.w + sx) * 4];
            const unsigned char* q = &target.px[(static_cast<size_t>(y) * target.w + x) * 4];
            bool ok = true;
            for (int c = 0; c < 4; ++c) if (std::abs(int(p[c]) - int(q[c])) > 1) { ok = false; break; }
            if (ok) ++match;
        }
    }
    return static_cast<double>(match) / total;
}

RgbaImage optimizeFaceSize(const RgbaImage& orig, double simThreshold) {
    RgbaImage best = orig;
    int w = orig.w, h = orig.h;
    while (w > 1 || h > 1) {
        int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
        RgbaImage small, up;
        resizeNearest(orig, nw, nh, small);
        resizeNearest(small, orig.w, orig.h, up);
        if (pixelMatchRatio(orig, up) < simThreshold) break;
        best = std::move(small); w = nw; h = nh;
    }
    return best;
}

// Bottom-left rectangle packer with maximal-rectangle splitting (adapted from UV-Optimizer RectanglePacker idea).
struct RectBinPacker {
    struct R { int x, y, w, h; };
    int bw, bh;
    std::vector<R> freeR;
    explicit RectBinPacker(int w, int h) : bw(w), bh(h), freeR({R{0, 0, w, h}}) {}
    static bool overlaps(const R& a, const R& b) {
        return !(a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y);
    }
    bool insert(int rw, int rh, int& outX, int& outY) {
        if (rw > bw || rh > bh) return false;
        long long bestScore = (1LL << 60); int bi = -1; R place{0, 0, rw, rh};
        for (size_t i = 0; i < freeR.size(); ++i) {
            const R& f = freeR[i];
            if (f.w >= rw && f.h >= rh) {
                long long sc = static_cast<long long>(f.y) * (bw + 10) + f.x; // bottom-left
                if (sc < bestScore) { bestScore = sc; bi = static_cast<int>(i); place = R{f.x, f.y, rw, rh}; }
            }
        }
        if (bi < 0) return false;
        std::vector<R> nf;
        for (const R& f : freeR) {
            if (!overlaps(f, place)) { nf.push_back(f); continue; }
            int ox1 = std::max(f.x, place.x), oy1 = std::max(f.y, place.y);
            int ox2 = std::min(f.x + f.w, place.x + place.w), oy2 = std::min(f.y + f.h, place.y + place.h);
            if (f.y < oy1) nf.push_back(R{f.x, f.y, f.w, oy1 - f.y});
            if (oy2 < f.y + f.h) nf.push_back(R{f.x, oy2, f.w, f.y + f.h - oy2});
            if (f.x < ox1) nf.push_back(R{f.x, oy1, ox1 - f.x, oy2 - oy1});
            if (ox2 < f.x + f.w) nf.push_back(R{ox2, oy1, f.x + f.w - ox2, oy2 - oy1});
        }
        std::vector<R> clean;
        for (size_t i = 0; i < nf.size(); ++i) {
            if (nf[i].w <= 0 || nf[i].h <= 0) continue;
            bool drop = false;
            for (size_t j = 0; j < nf.size(); ++j) {
                if (i == j || nf[j].w <= 0 || nf[j].h <= 0) continue;
                const R &a = nf[i], &b = nf[j];
                bool contained = (a.x >= b.x && a.y >= b.y && a.x + a.w <= b.x + b.w && a.y + a.h <= b.y + b.h);
                if (contained && (a.w != b.w || a.h != b.h || i > j)) { drop = true; break; }
            }
            if (!drop) clean.push_back(nf[i]);
        }
        freeR.swap(clean);
        outX = place.x; outY = place.y;
        return true;
    }
};

void fixGroupBonePivots(json& finalBones) {
    const int nb = static_cast<int>(finalBones.size());
    std::map<std::string, int> idxOf;
    std::vector<int> parentOf(nb, -1);
    for (int i = 0; i < nb; ++i) {
        std::string nm = finalBones[i].value("name", std::string());
        idxOf[nm] = i;
    }
    for (int i = 0; i < nb; ++i) {
        std::string par = finalBones[i].value("parent", std::string());
        auto it = idxOf.find(par);
        if (!par.empty() && it != idxOf.end()) parentOf[i] = it->second;
    }
    std::vector<int> state(nb, 0);
    std::vector<std::array<double, 3>> resPiv(nb, {0, 0, 0});
    std::function<std::array<double, 3>(int)> solve = [&](int i) -> std::array<double, 3> {
        if (state[i] == 2) return resPiv[i];
        if (state[i] == 1) return {0, 0, 0};
        state[i] = 1;
        std::array<double, 3> pa{0, 0, 0};
        const auto& pj = finalBones[i].value("pivot", json::array());
        if (pj.is_array() && pj.size() >= 3) pa = {pj[0].get<double>(), pj[1].get<double>(), pj[2].get<double>()};
        std::array<double, 3> pb = pa;
        if (parentOf[i] >= 0) {
            auto pp = solve(parentOf[i]);
            pb = {pa[0] + pp[0], pa[1] + pp[1], pa[2] + pp[2]};
        }
        double cx = 0, cy = 0, cz = 0; int cnt = 0;
        std::vector<int> st = {i};
        while (!st.empty()) {
            int u = st.back(); st.pop_back();
            const json cs = finalBones[u].value("cubes", json::array());
            if (cs.is_array()) for (const auto& c : cs) {
                if (c.contains("origin") && c.contains("size") && c["origin"].size() >= 3 && c["size"].size() >= 3) {
                    for (int k = 0; k < 3; ++k) {
                        double ctr = c["origin"][k].get<double>() + c["size"][k].get<double>() * 0.5;
                        if (k == 0) cx += ctr; else if (k == 1) cy += ctr; else cz += ctr;
                    }
                    ++cnt;
                }
            }
            for (int ch = 0; ch < nb; ++ch) if (parentOf[ch] == u) st.push_back(ch);
        }
        auto dOf = [&](const std::array<double, 3>& p, double tx, double ty, double tz) {
            return std::abs(p[0] - tx) + std::abs(p[1] - ty) + std::abs(p[2] - tz);
        };
        if (cnt > 0) { cx /= cnt; cy /= cnt; cz /= cnt; } else { cx = pa[0]; cy = pa[1]; cz = pa[2]; }
        resPiv[i] = (parentOf[i] >= 0 && dOf(pb, cx, cy, cz) + 2.0 < dOf(pa, cx, cy, cz)) ? pb : pa;
        state[i] = 2;
        return resPiv[i];
    };
    for (int i = 0; i < nb; ++i) {
        std::string nm = finalBones[i].value("name", std::string());
        if (nm.find("__cube_") != std::string::npos) continue;
        auto rp = solve(i);
        finalBones[i]["pivot"] = json::array({cleanDouble(rp[0]), cleanDouble(rp[1]), cleanDouble(rp[2])});
    }
}

} // namespace

std::vector<SkinPackItem> parseSkinPackArray(const json& j) {
    json arr = (j.is_object() && j.contains("models")) ? j["models"] : j;
    std::vector<SkinPackItem> out;
    if (!arr.is_array()) return out;
    for (const auto& e : arr) {
        SkinPackItem it;
        if (e.is_string()) it.input = e.get<std::string>();
        else if (e.is_object()) {
            it.input = e.value("input", e.value("path", std::string()));
            it.name = e.value("name", e.value("skin_name", std::string()));
            if (e.contains("strip_bones") && e["strip_bones"].is_array())
                for (const auto& b : e["strip_bones"]) if (b.is_string()) it.stripBones.push_back(b.get<std::string>());
            it.personaBind = lowerStr(e.value("persona_bind", std::string("none")));
        }
        if (!it.input.empty()) out.push_back(it);
    }
    return out;
}

SkinPackResult BedrockSkinPackBuilder::build(const std::vector<SkinPackItem>& items, const SkinPackOptions& options) const {
    SkinPackResult res;
    if (items.empty()) { res.diagnostics.push_back({Severity::Error, "skinpack", "model array is empty", {}, {}}); return res; }
    if (options.outputDir.empty()) { res.diagnostics.push_back({Severity::Error, "skinpack", "output dir empty", {}, {}}); return res; }
    std::error_code ec;
    std::filesystem::create_directories(options.outputDir, ec);

    json mergedGeometry = json::object();
    // Legacy top-level keyed geometry pack format: Bedrock 1.11 loaders handle multiple flat geometry.<id>
    // entries poorly compared to the proven 1.8.0 multi-skin packs (which use only bones/texturewidth/textureheight).
    const bool pm18 = options.polyMesh || options.formatVersion == "1.8.0";
    mergedGeometry["format_version"] = pm18 ? "1.8.0" : "1.11.0"; // 1.8.0 proven multi-skin packs use poly_mesh + bones/texturewidth/textureheight
    json skinEntries = json::array();
    std::string packName = sanitizeIdent(options.packName, "custom_multi");
    std::string packDisplay = options.packDisplayName.empty() ? options.packName : options.packDisplayName;

    for (size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        std::filesystem::path inPath = utf8Path(item.input);
        if (std::filesystem::is_directory(inPath, ec)) {
            auto cand = inPath / "main.bbmodel";
            if (std::filesystem::exists(cand, ec)) inPath = cand;
            else {
                std::vector<std::filesystem::path> bbs;
                for (const auto& e : std::filesystem::directory_iterator(inPath, ec)) if (e.path().extension() == ".bbmodel") bbs.push_back(e.path());
                std::sort(bbs.begin(), bbs.end());
                if (!bbs.empty()) inPath = bbs.front();
            }
        }
        if (!std::filesystem::exists(inPath, ec)) { res.diagnostics.push_back({Severity::Error, "skinpack", "input not found: " + item.input, {}, {}}); return res; }

        BedrockExportOptions bopts;
        bopts.formatVersion = "1.12.0";
        bopts.liftRotatedCubes = false;
        bopts.extractTextures = true;
        bopts.sourceDir = inPath.parent_path();
        json bbmodel = ProjectCompiler::loadJsonFile(inPath);
        auto br = BedrockExporter().convert(bbmodel, bopts);
        res.diagnostics.insert(res.diagnostics.end(), br.diagnostics.begin(), br.diagnostics.end());
        if (!br.ok() || br.textures.empty() || !br.geometry.contains("minecraft:geometry")) {
            res.diagnostics.push_back({Severity::Error, "skinpack", "to-bedrock conversion failed for " + item.input, {}, {}}); return res;
        }
        json geo = br.geometry["minecraft:geometry"][0];
        json bones = geo.value("bones", json::array());

        // Strip Gui / custom root subtrees case-insensitively.
        std::set<std::string> dropLower;
        std::vector<std::string> roots = item.stripBones;
        if (options.stripDefaultGui) {
            roots.push_back("Gui");
            // Also strip other default-hidden groups whose pre_parallel scale is a constant [0,0,0]
            // (hidden props, weapon blades, variant-only blocks that should not appear in a static skin).
            auto toNum = [](const json& v) -> double {
                if (v.is_number()) return v.get<double>();
                if (v.is_string()) { try { size_t p = 0; double d = std::stod(v.get<std::string>(), &p); return p == v.get<std::string>().size() ? d : 1e9; } catch (...) { return 1e9; } }
                return 1e9;
            };
            if (bbmodel.contains("animations") && bbmodel["animations"].is_array()) {
                for (const auto& a : bbmodel["animations"]) {
                    std::string an = a.value("name", std::string());
                    if (an.rfind("pre_parallel", 0) != 0 || !a.contains("animators")) continue;
                    for (const auto& itemA : a["animators"].items()) {
                        std::string boneName = itemA.value().value("name", std::string());
                        if (boneName.empty() || !itemA.value().contains("keyframes")) continue;
                        for (const auto& kf : itemA.value()["keyframes"]) {
                            if (kf.value("channel", std::string()) != "scale") continue;
                            const json dps = kf.value("data_points", json::array());
                            if (!dps.is_array() || dps.empty()) continue;
                            const auto& dp = dps[0];
                            double x = toNum(dp.value("x", json(1))), y = toNum(dp.value("y", json(1))), z = toNum(dp.value("z", json(1)));
                            if (std::abs(x) < 1e-4 && std::abs(y) < 1e-4 && std::abs(z) < 1e-4) roots.push_back(boneName);
                        }
                    }
                }
            }
        }
        for (const auto& r : roots) dropLower.insert(lowerStr(r));
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& b : bones) {
                std::string nl = lowerStr(b.value("name", std::string())), pl = lowerStr(b.value("parent", std::string()));
                if (!dropLower.count(nl) && !pl.empty() && dropLower.count(pl)) { dropLower.insert(nl); changed = true; }
            }
        }
        json filtered = json::array();
        for (const auto& b : bones) if (!dropLower.count(lowerStr(b.value("name", std::string())))) filtered.push_back(b);
        // Unrotated cubes do not need `pivot` in Bedrock. Dropping redundant cube pivots prevents the
        // reference box-UV converter from lifting every cube into its own __cube_ child bone (which
        // otherwise blows 165 bones up to 2000+ bones and exceeds Persona's per-geometry bone capacity).
        for (auto& b : filtered) {
            if (!b.is_object() || !b.contains("cubes") || !b["cubes"].is_array()) continue;
            for (auto& c : b["cubes"]) {
                if (!c.is_object()) continue;
                bool hasRot = false;
                if (c.contains("rotation") && c["rotation"].is_array()) {
                    for (const auto& rv : c["rotation"]) if (rv.is_number() && std::abs(rv.get<double>()) > 1e-6) hasRot = true;
                }
                if (!hasRot) { c.erase("pivot"); c.erase("rotation"); }
            }
        }
        geo["bones"] = filtered;

        RgbaImage srcTex;
        std::string err;
#ifdef _WIN32
        if (!decodePngWic(br.textures.front().second, srcTex, err)) { res.diagnostics.push_back({Severity::Error, "skinpack", "PNG decode: " + err, {}, {}}); return res; }
#else
        res.diagnostics.push_back({Severity::Error, "skinpack", "WIC unavailable on this platform", {}, {}}); return res;
#endif

        const json descJ = geo.value("description", json::object());
        const int declTexW = descJ.value("texture_width", srcTex.w);
        const int declTexH = descJ.value("texture_height", srcTex.h);
        const double srcScaleX = declTexW > 0 ? static_cast<double>(srcTex.w) / declTexW : 1.0;
        const double srcScaleY = declTexH > 0 ? static_cast<double>(srcTex.h) / declTexH : 1.0;

        json convertedBones = json::array();
        std::vector<RgbaImage> netStorage;
        std::map<std::string, int> netIdxByKey;
        struct Pending { int netIdx; std::string boneName; int cubeIdx; UvMap uvMap; int cw, ch; };
        std::vector<Pending> pending;

        for (const auto& bone : geo["bones"]) {
            json newBone = bone; newBone.erase("cubes");
            json newCubes = json::array();
            std::vector<json> genBones;
            const json cubes = bone.value("cubes", json::array());
            int cubeIndex = 0;
            for (const auto& cube : cubes) {
                int ci = cubeIndex++;
                if (!cube.value("uv", json()).is_object()) { newCubes.push_back(normalizeCubeGeom(cube)); continue; }
                bool usedProxy = false;
                json proxyCube = buildRuntimeProxyCube(cube, usedProxy);
                int xs, ys, zs; UvMap uvMap;
                buildBoxFaces(proxyCube, usedProxy, cube, xs, ys, zs, uvMap);
                int cw = uvMap[3].second[0] + uvMap[3].second[2]; // south (index 3) offsetX + width
                int ch = zs + ys;
                if (cw <= 0 || ch <= 0 || cw > kMaxPatchDim || ch > kMaxPatchDim || static_cast<long long>(cw) * ch > kMaxPatchPixels) {
                    res.diagnostics.push_back({Severity::Error, "skinpack.size",
                        "cube box-UV net dimensions exceed safe pixel budget (extreme UV size in input model)", {}, item.input});
                    return res;
                }
                RgbaImage net = buildCubeNet(srcTex, cube, uvMap, cw, ch, srcScaleX, srcScaleY);
                std::string binKey = std::to_string(net.w) + "x" + std::to_string(net.h) + ":";
                binKey.append(reinterpret_cast<const char*>(net.px.data()), net.px.size());
                int netIdx;
                auto itN = netIdxByKey.find(binKey);
                if (itN == netIdxByKey.end()) { netIdx = static_cast<int>(netStorage.size()); netStorage.push_back(std::move(net)); netIdxByKey[binKey] = netIdx; }
                else netIdx = itN->second;

                json newCube = json::object();
                for (auto it = proxyCube.begin(); it != proxyCube.end(); ++it) {
                    if (it.key() == "pivot" || it.key() == "rotation" || it.key() == "uv") continue;
                    newCube[it.key()] = it.value();
                }
                newCube = normalizeCubeGeom(newCube);
                newCube["uv"] = json::array({0, 0});

                if (cube.contains("pivot") || cube.contains("rotation")) {
                    std::string helperName = bone.value("name", std::string("bone")) + "__cube_" + std::to_string(ci);
                    json hb = json::object();
                    hb["name"] = helperName; hb["parent"] = bone.value("name", std::string());
                    hb["pivot"] = normalizeVec(cube.contains("pivot") ? cube["pivot"] : bone.value("pivot", json::array({0,0,0})));
                    hb["cubes"] = json::array({newCube});
                    if (cube.contains("rotation")) hb["rotation"] = normalizeVec(cube["rotation"]);
                    genBones.push_back(normalizeBoneGeom(hb));
                    pending.push_back({netIdx, helperName, 0, uvMap, cw, ch});
                } else {
                    int targetIdx = static_cast<int>(newCubes.size());
                    newCubes.push_back(newCube);
                    pending.push_back({netIdx, bone.value("name", std::string()), targetIdx, uvMap, cw, ch});
                }
            }
            if (!newCubes.empty()) newBone["cubes"] = newCubes;
            convertedBones.push_back(normalizeBoneGeom(newBone));
            for (const auto& gb : genBones) convertedBones.push_back(gb);
        }

        std::vector<UniqueItem> uniques;
        std::vector<int> netIdxByUnique;
        std::map<int, size_t> uniqueIdxByNet;
        for (const auto& p : pending) {
            if (uniqueIdxByNet.count(p.netIdx)) continue;
            size_t ui = uniques.size(); uniqueIdxByNet[p.netIdx] = ui;
            netIdxByUnique.push_back(p.netIdx);
            UniqueItem u; u.cw = p.cw; u.ch = p.ch;
            std::vector<unsigned char> grid(static_cast<size_t>(std::max(1, u.cw)) * std::max(1, u.ch), 0);
            for (const auto& [fn, r] : p.uvMap) {
                for (int y = r[1]; y < r[1] + r[3]; ++y) for (int x = r[0]; x < r[0] + r[2]; ++x)
                    if (x >= 0 && y >= 0 && x < u.cw && y < u.ch) grid[static_cast<size_t>(y) * u.cw + x] = 1;
            }
            for (int y = 0; y < u.ch; ++y) for (int x = 0; x < u.cw; ++x)
                if (grid[static_cast<size_t>(y) * u.cw + x]) u.reserved.push_back({x, y});
            u.reservedCount = static_cast<long long>(u.reserved.size());
            uniques.push_back(std::move(u));
        }
        int atlasW = 0, atlasH = 0; std::vector<std::pair<int,int>> posByUnique;
        bool packedOk = packIntoSquareAtlas(uniques, atlasW, atlasH, posByUnique, false);
        // If atlas exceeds the PNG cap (so PNG will be downscaled), repack with a 1px empty gap between nets to
        // prevent half-texel UV sampling from bleeding neighbor colors into adjacent faces.
        if (packedOk && options.maxAtlasSize > 0 && (atlasW > options.maxAtlasSize || atlasH > options.maxAtlasSize)) {
            int gw = atlasW, gh = atlasH;
            std::vector<std::pair<int,int>> gpos;
            if (packIntoSquareAtlas(uniques, gw, gh, gpos, true)) {
                atlasW = gw; atlasH = gh; posByUnique = std::move(gpos);
            }
        }
        if (!packedOk) {
            res.diagnostics.push_back({Severity::Error, "skinpack", "failed to pack box UV atlas for " + item.input, {}, {}}); return res;
        }
        RgbaImage rebuiltFull(atlasW, atlasH);
        for (size_t ui = 0; ui < uniques.size(); ++ui) compositeOnto(rebuiltFull, netStorage[netIdxByUnique[ui]], posByUnique[ui].first, posByUnique[ui].second);
        int finalW = atlasW, finalH = atlasH;
        RgbaImage resizedOut;
        if (options.maxAtlasSize > 0 && (atlasW > options.maxAtlasSize || atlasH > options.maxAtlasSize)) {
            finalW = std::min({atlasW, options.maxAtlasSize, kMaxAtlasDim});
            finalH = std::min({atlasH, options.maxAtlasSize, kMaxAtlasDim});
            resizeNearest(rebuiltFull, finalW, finalH, resizedOut);
        } else {
            resizedOut = rebuiltFull;
        }
        const RgbaImage& rebuilt = resizedOut;
        // Box UV units are resolved against geometry texturewidth/textureheight and scaled by Bedrock to the
        // actual PNG pixel size. So when downscaling only the PNG pixels, KEEP uv offsets and texturewidth/height
        // in the original atlas coordinate space (otherwise box UV spans mismatch downscaled net pixels).
        std::map<std::string, size_t> boneIdxByName;
        for (size_t bi = 0; bi < convertedBones.size(); ++bi) boneIdxByName[convertedBones[bi].value("name", std::string())] = bi;
        std::map<std::string, std::vector<std::pair<std::string, std::array<double, 4>>>> netRectsByBoneCube;
        for (const auto& p : pending) {
            auto bIt = boneIdxByName.find(p.boneName);
            if (bIt == boneIdxByName.end()) continue;
            size_t ui = uniqueIdxByNet[p.netIdx];
            auto& cArr = convertedBones[bIt->second]["cubes"];
            if (p.cubeIdx >= 0 && static_cast<size_t>(p.cubeIdx) < cArr.size()) {
                cArr[p.cubeIdx]["uv"] = json::array({cleanDouble(posByUnique[ui].first), cleanDouble(posByUnique[ui].second)});
                std::vector<std::pair<std::string, std::array<double, 4>>> relRects;
                for (const auto& kv : p.uvMap)
                    relRects.push_back({kv.first, {double(kv.second[0]), double(kv.second[1]), double(kv.second[2]), double(kv.second[3])}});
                netRectsByBoneCube[p.boneName + "\n" + std::to_string(p.cubeIdx)] = std::move(relRects);
            }
        }
        json entry = json::object();
        entry["texturewidth"] = atlasW; entry["textureheight"] = atlasH;
        entry["visible_bounds_width"] = 2; entry["visible_bounds_height"] = 2;
        entry["visible_bounds_offset"] = json::array({0, 1, 0});

        json finalBones = convertedBones;
        // YSM bbmodel group origins mix absolute model-space pivots and parent-relative offsets. Bedrock bone
        // pivots must be absolute in model space. Resolve per bone by picking (absolute vs parentPivot+origin)
        // whichever lies closer to the bone's subtree cube centers.
        {
            const size_t nb = finalBones.size();
            std::vector<std::vector<int>> children(nb);
            std::map<std::string, int> idxOf;
            for (size_t i = 0; i < nb; ++i) idxOf[finalBones[i].value("name", std::string())] = static_cast<int>(i);
            std::vector<int> parentOf(nb, -1);
            for (size_t i = 0; i < nb; ++i) {
                std::string par = finalBones[i].value("parent", std::string());
                if (!par.empty() && idxOf.count(par)) { parentOf[i] = idxOf[par]; children[parentOf[i]].push_back(static_cast<int>(i)); }
            }
            auto subtreeCenter = [&](int rootIdx) {
                double cx = 0, cy = 0, cz = 0; int cnt = 0;
                std::vector<int> st = {rootIdx};
                while (!st.empty()) {
                    int u = st.back(); st.pop_back();
                    if (finalBones[u].contains("cubes") && finalBones[u]["cubes"].is_array()) {
                        for (const auto& c : finalBones[u]["cubes"]) {
                            if (!c.contains("origin") || !c.contains("size") || !c["origin"].is_array() || !c["size"].is_array() || c["origin"].size() < 3 || c["size"].size() < 3) continue;
                            cx += c["origin"][0].get<double>() + c["size"][0].get<double>() * 0.5;
                            cy += c["origin"][1].get<double>() + c["size"][1].get<double>() * 0.5;
                            cz += c["origin"][2].get<double>() + c["size"][2].get<double>() * 0.5;
                            ++cnt;
                        }
                    }
                    for (int ch : children[u]) st.push_back(ch);
                }
                if (!cnt) return std::array<double, 3>{0, 0, 0};
                return std::array<double, 3>{cx / cnt, cy / cnt, cz / cnt};
            };
            std::vector<int> state(nb, 0);
            std::vector<std::array<double, 3>> resolvedPiv(nb, {0, 0, 0});
            std::function<std::array<double, 3>(int)> resolvePivot = [&](int i) -> std::array<double, 3> {
                if (state[i] == 2) return resolvedPiv[i];
                if (state[i] == 1) return {0, 0, 0}; // cycle guard
                state[i] = 1;
                double px = 0, py = 0, pz = 0;
                if (finalBones[i].contains("pivot") && finalBones[i]["pivot"].is_array() && finalBones[i]["pivot"].size() >= 3) {
                    px = finalBones[i]["pivot"][0].get<double>();
                    py = finalBones[i]["pivot"][1].get<double>();
                    pz = finalBones[i]["pivot"][2].get<double>();
                }
                std::array<double, 3> candA{px, py, pz};
                std::array<double, 3> candB{px, py, pz};
                if (parentOf[i] >= 0) {
                    auto pp = resolvePivot(parentOf[i]);
                    candB = {px + pp[0], py + pp[1], pz + pp[2]};
                }
                auto ctr = subtreeCenter(i);
                auto dist = [&](const std::array<double, 3>& p) { return std::abs(p[0] - ctr[0]) + std::abs(p[1] - ctr[1]) + std::abs(p[2] - ctr[2]); };
                resolvedPiv[i] = (parentOf[i] >= 0 && dist(candB) + 2.0 < dist(candA)) ? candB : candA;
                state[i] = 2;
                return resolvedPiv[i];
            };
            for (size_t i = 0; i < nb; ++i) {
                std::string bn = finalBones[i].value("name", std::string());
                if (bn.find("__cube_") != std::string::npos) continue;
                auto rp = resolvePivot(static_cast<int>(i));
                finalBones[i]["pivot"] = json::array({cleanDouble(rp[0]), cleanDouble(rp[1]), cleanDouble(rp[2])});
            }
        }
        if (options.canonicalVanillaBones) {
            const std::map<std::string, std::string> canon = {
                {"leftarm","leftArm"},{"rightarm","rightArm"},{"leftleg","leftLeg"},{"rightleg","rightLeg"},{"head","head"},{"root","root"}
            };
            std::map<std::string, std::string> rename;
            for (const auto& b : finalBones) {
                std::string nm = b.value("name", std::string()), nl = lowerStr(nm);
                auto ci = canon.find(nl);
                if (ci != canon.end()) rename[nm] = ci->second;
            }
            for (auto& b : finalBones) {
                std::string nm = b.value("name", std::string());
                if (rename.count(nm)) b["name"] = rename[nm];
                std::string par = b.value("parent", std::string());
                if (rename.count(par)) b["parent"] = rename[par];
            }
        }
        if (item.personaBind == "wrap" || item.personaBind == "rename") {
            auto findBone = [&](const std::string& nm) -> int {
                for (size_t i = 0; i < finalBones.size(); ++i)
                    if (finalBones[i].value("name", std::string()) == nm) return static_cast<int>(i);
                return -1;
            };
            auto pivotOf = [&](const std::string& nm, json def) {
                int i = findBone(nm);
                return (i >= 0 && finalBones[i].contains("pivot")) ? finalBones[i]["pivot"] : def;
            };
            auto setParent = [&](const std::string& child, const std::string& par) {
                int i = findBone(child);
                if (i >= 0) finalBones[i]["parent"] = par;
            };
            auto makeBone = [&](const std::string& nm, const std::string& par, const json& piv) {
                json b = json::object();
                b["name"] = nm; b["pivot"] = piv;
                if (!par.empty()) b["parent"] = par;
                finalBones.push_back(b);
            };
            int rootIdx = findBone("root");
            if (rootIdx < 0) makeBone("root", "", json::array({0, 0, 0}));
            // Hang parentless roots (e.g. Root, molang) under standard root so vanilla root motion reaches them.
            for (size_t i = 0; i < finalBones.size(); ++i) {
                std::string nm = finalBones[i].value("name", std::string());
                if (nm != "root" && !finalBones[i].contains("parent")) finalBones[i]["parent"] = "root";
            }
            if (item.personaBind == "wrap") {
                // Torso chain node directly above UpperBody chain up to AllBody/MAllBody.
                std::string torsoTop = findBone("UpperBody") >= 0 ? "UpperBody" : std::string();
                while (!torsoTop.empty()) {
                    int ti = findBone(torsoTop);
                    std::string par = ti >= 0 ? finalBones[ti].value("parent", std::string()) : std::string();
                    if (par.empty() || par == "AllBody" || par == "MAllBody") break;
                    torsoTop = par;
                }
                json waistPiv = pivotOf("Leg", json::array({0, 18, 0}));
                json bodyPiv = pivotOf("UpperBody", json::array({0, 24, 0}));
                json headPiv = pivotOf("Head", json::array({0, 28, 0}));
                std::string bodyPar = waistPiv.is_array() && !torsoTop.empty() ? "waist" : "root";
                makeBone("waist", "root", waistPiv);
                makeBone("body", bodyPar, bodyPiv);
                if (!torsoTop.empty()) setParent(torsoTop, "body");
                std::string headHost = !torsoTop.empty() ? torsoTop : std::string("body");
                makeBone("head", headHost, headPiv);
                if (findBone("AllHead") >= 0) setParent("AllHead", "head");
                else if (findBone("Head") >= 0) setParent("Head", "head");
                auto addLimbWrap = [&](const std::string& oldNm, const std::string& newNm, const std::string& par) {
                    if (findBone(oldNm) < 0) return;
                    makeBone(newNm, par, pivotOf(oldNm, json::array({0, 20, 0})));
                    setParent(oldNm, newNm);
                };
                addLimbWrap("LeftArm", "leftArm", torsoTop.empty() ? "body" : torsoTop);
                addLimbWrap("RightArm", "rightArm", torsoTop.empty() ? "body" : torsoTop);
                addLimbWrap("LeftLeg", "leftLeg", "root");
                addLimbWrap("RightLeg", "rightLeg", "root");
            } else {
                // Rename existing bones directly to exact vanilla Persona bone names (and update child parent refs).
                const std::vector<std::pair<std::string, std::string>> ren = {
                    {"Head", "head"}, {"LeftArm", "leftArm"}, {"RightArm", "rightArm"},
                    {"LeftLeg", "leftLeg"}, {"RightLeg", "rightLeg"}
                };
                for (const auto& [from, to] : ren) {
                    if (findBone(from) < 0 || findBone(to) >= 0) continue;
                    int i = findBone(from);
                    finalBones[i]["name"] = to;
                    for (auto& b : finalBones) if (b.value("parent", std::string()) == from) b["parent"] = to;
                }
                std::string torsoTop = findBone("UpperBody") >= 0 ? "UpperBody" : std::string();
                while (!torsoTop.empty()) {
                    int ti = findBone(torsoTop);
                    std::string par = ti >= 0 ? finalBones[ti].value("parent", std::string()) : std::string();
                    if (par.empty() || par == "AllBody" || par == "MAllBody") break;
                    torsoTop = par;
                }
                makeBone("waist", "root", pivotOf("Leg", json::array({0, 18, 0})));
                makeBone("body", "waist", pivotOf("UpperBody", json::array({0, 24, 0})));
                if (!torsoTop.empty()) setParent(torsoTop, "body");
            }
        }
        if (!pm18) {
            entry["bones"] = finalBones;
        } else {
            // Convert packed box-UV cubes into 1.8.0 poly_mesh faces. UVs are normalized against the
            // logical atlas space (atlasW/atlasH), which equals entry.texturewidth/textureheight and is
            // invariant under PNG pixel downscaling.
            json pmBones = json::array();
            for (const auto& b : finalBones) {
                json nb = b;
                nb.erase("cubes");
                std::vector<PmFace> faces;
                const json cArr = b.value("cubes", json::array());
                for (size_t ci = 0; ci < cArr.size(); ++ci) {
                    const auto& cj = cArr[ci];
                    if (!cj.is_object() || !cj.contains("origin") || !cj.contains("size")) continue;
                    const auto o = vec3Of(cj["origin"]), sv = vec3Of(cj["size"]);
                    const double ox = o[0], oy = o[1], oz = o[2], sx = sv[0], sy = sv[1], sz = sv[2];
                    const double inf = cj.value("inflate", 0.0);
                    const double uOff = (cj.contains("uv") && cj["uv"].is_array() && cj["uv"].size() >= 2 && cj["uv"][0].is_number()) ? cj["uv"][0].get<double>() : 0.0;
                    const double vOff = (cj.contains("uv") && cj["uv"].is_array() && cj["uv"].size() >= 2 && cj["uv"][1].is_number()) ? cj["uv"][1].get<double>() : 0.0;
                    std::map<std::string, std::array<double, 4>> rects;
                    auto rit = netRectsByBoneCube.find(b.value("name", std::string()) + "\n" + std::to_string(ci));
                    if (rit != netRectsByBoneCube.end()) {
                        for (const auto& kv : rit->second)
                            rects[kv.first] = {kv.second[0] + uOff, kv.second[1] + vOff, kv.second[2], kv.second[3]};
                    } else {
                        const double xs = std::max(1.0, std::round(std::abs(sx)));
                        const double ys = std::max(1.0, std::round(std::abs(sy)));
                        const double zs = std::max(1.0, std::round(std::abs(sz)));
                        rects["east"] = {uOff, vOff + zs, zs, ys};
                        rects["north"] = {uOff + zs, vOff + zs, xs, ys};
                        rects["west"] = {uOff + zs + xs, vOff + zs, zs, ys};
                        rects["south"] = {uOff + 2 * zs + xs, vOff + zs, xs, ys};
                        rects["up"] = {uOff + zs, vOff, xs, zs};
                        rects["down"] = {uOff + zs + xs, vOff, xs, zs};
                    }
                    std::vector<PmFace> cf;
                    pmAppendCubePolys(cf, ox - inf, oy - inf, oz - inf, sx + 2 * inf, sy + 2 * inf, sz + 2 * inf, rects, true);
                    if (cj.contains("rotation") && cj["rotation"].is_array() && cj["rotation"].size() >= 3) {
                        std::array<double, 3> rot{cj["rotation"][0].get<double>(), cj["rotation"][1].get<double>(), cj["rotation"][2].get<double>()};
                        std::array<double, 3> piv{ox, oy, oz};
                        if (cj.contains("pivot") && cj["pivot"].is_array() && cj["pivot"].size() >= 3)
                            piv = {cj["pivot"][0].get<double>(), cj["pivot"][1].get<double>(), cj["pivot"][2].get<double>()};
                        if (std::abs(rot[0]) > 1e-6 || std::abs(rot[1]) > 1e-6 || std::abs(rot[2]) > 1e-6)
                            for (auto& f : cf) for (auto& cr : f) pmRotateEuler(cr.x, cr.y, cr.z, rot, piv);
                    }
                    for (auto& f : cf) faces.push_back(std::move(f));
                }
                if (!faces.empty()) nb["poly_mesh"] = buildPolyMeshJson(faces, atlasW, atlasH, true);
                pmBones.push_back(nb);
            }
            entry.erase("visible_bounds_width"); entry.erase("visible_bounds_height"); entry.erase("visible_bounds_offset");
            entry["bones"] = pmBones;
        }

        // Match proven multi-skin Persona packs: geometry.n<i> + skin_<i>.png + literal localization label.
        std::string geomKey = "geometry.n" + std::to_string(i);
        mergedGeometry[geomKey] = entry;

        std::string texFile = "skin_" + std::to_string(i) + ".png";
#ifdef _WIN32
        std::vector<unsigned char> pngBytes;
        if (!encodePngWic(rebuilt, pngBytes, err)) { res.diagnostics.push_back({Severity::Error, "skinpack", "PNG encode: " + err, {}, {}}); return res; }
#else
        std::vector<unsigned char> pngBytes;
#endif
        std::filesystem::path texPath = options.outputDir / utf8Path(texFile);
        if (!out::writeBytes(texPath, pngBytes, &res.diagnostics, "skinpack")) return res;

        // Match official build_stable_persona_pack.build_skin_entry animations: these bindings tell Bedrock which
        // humanoid movement animations to drive on custom-geometry bones (without them only head-look runs).
        std::string label = item.name.empty() ? ("Model " + std::to_string(i + 1)) : item.name;
        json anims = {{"humanoid_base_pose", "animation.rabbit.move"},
                      {"move.arms", "animation.piglin.move"},
                      {"move.legs", "animation.phantom.move"}};
        json se = {{"localization_name", label}, {"geometry", geomKey}, {"texture", texFile}, {"animations", anims}, {"type", "free"}};
        se["hide_armor"] = true; // match original multi-skin skin entries
        skinEntries.push_back(se);
        res.writtenFiles.push_back(texPath);
    }

    json manifest = {
        {"format_version", 1},
        {"header", {{"name", packName}, {"description", "pack.description"}, {"uuid", makeUuidDeterministic(packName + "|header")}, {"version", json::array({1,0,0})}}},
        {"modules", json::array({json{{"type", "skin_pack"}, {"uuid", makeUuidDeterministic(packName + "|module")}, {"version", json::array({1,0,0})}}})}
    };
    // Top localization_name uses pack display text directly (original multi-skin packs do not rely on lang files).
    json skinsJson = {{"serialize_name", packName}, {"localization_name", packDisplay}, {"skins", skinEntries}};
    std::filesystem::path manifestPath = options.outputDir / "manifest.json";
    std::filesystem::path skinsPath = options.outputDir / "skins.json";
    std::filesystem::path geomPath = options.outputDir / "geometry.json";
    writeJsonFile(manifestPath, manifest);
    writeJsonFile(skinsPath, skinsJson);
    // Official stable-persona write_geometry: compact json, then compact[:-1] + ",}" (trailing ",}" signature).
    {
        std::string gs = mergedGeometry.dump(-1, ' ', false);
        if (!gs.empty() && gs.back() == '}') gs.pop_back();
        gs += ",}";
        if (!out::writeText(geomPath, gs, &res.diagnostics, "skinpack")) return res;
    }
    // Match official texts/en_US.lang bindings for skin localization labels.
    std::filesystem::path textsDir = options.outputDir / "texts";
    std::filesystem::create_directories(textsDir, ec);
    std::filesystem::path langPath = textsDir / "en_US.lang";
    {
        std::string lang = "skinpack." + packName + "=" + (packDisplay.empty() ? packName : packDisplay) + "\n";
        for (const auto& s : skinEntries) {
            std::string loc = s.value("localization_name", std::string());
            lang += "skin." + packName + "." + loc + "=" + loc + "\n";
        }
        if (!out::writeText(langPath, lang, &res.diagnostics, "skinpack")) return res;
    }
    for (const auto& p : {manifestPath, skinsPath, geomPath, langPath}) res.writtenFiles.push_back(p);
    return res;
}

} // namespace ysm2f
