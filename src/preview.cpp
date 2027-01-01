// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/preview.hpp"
#include "ysm2figura/output.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#include <objbase.h>
#endif

namespace ysm2f {
namespace {

struct Img { int w = 0, h = 0; std::vector<unsigned char> px; };

constexpr uint64_t kMaxPngFileBytes = 64ull * 1024ull * 1024ull; // 64 MiB encoded PNG ceiling
constexpr unsigned int kMaxWicDim = 8192;                        // max decoded width or height
constexpr uint64_t kMaxWicPixels = 32ull * 1024ull * 1024ull;    // max decoded pixels (128 MiB RGBA ceiling)

bool loadPng(const std::filesystem::path& path, Img& out, std::string& err) {
#ifdef _WIN32
    std::error_code fec;
    const auto fsz = std::filesystem::file_size(path, fec);
    if (fec || fsz == 0 || fsz > kMaxPngFileBytes) { err = "PNG missing, empty or exceeds 64 MiB input budget: " + pathToUtf8(path); return false; }
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "cannot open PNG: " + pathToUtf8(path); return false; }
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.size() != fsz) { err = "cannot fully read PNG bytes: " + pathToUtf8(path); return false; }
    // Only S_OK / S_FALSE increment the caller thread's COM init count and may be balanced by CoUninitialize;
    // RPC_E_CHANGED_MODE must NOT be unbalanced (library callers may already own an STA apartment).
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comBalanced = (hrCom == S_OK || hrCom == S_FALSE);
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* conv = nullptr;
    IStream* stream = nullptr;
    bool ok = false;
    do {
        if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)) != S_OK || !factory) break;
        if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK || !stream) break;
        ULONG cb = static_cast<ULONG>(bytes.size()), written = 0;
        if (stream->Write(bytes.data(), cb, &written) != S_OK || written != cb) break;
        LARGE_INTEGER zero{}; stream->Seek(zero, STREAM_SEEK_SET, nullptr);
        if (factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &dec) != S_OK || !dec) break;
        if (dec->GetFrame(0, &frame) != S_OK || !frame) break;
        if (WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, frame, &conv) != S_OK || !conv) break;
        UINT w = 0, h = 0;
        if (conv->GetSize(&w, &h) != S_OK || w == 0 || h == 0) break;
        if (w > kMaxWicDim || h > kMaxWicDim || static_cast<uint64_t>(w) * h > kMaxWicPixels) break; // pixel budget before alloc
        out.w = static_cast<int>(w); out.h = static_cast<int>(h);
        out.px.assign(static_cast<size_t>(w) * h * 4, 0);
        if (conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.px.size()), out.px.data()) != S_OK) break;
        ok = true;
    } while (false);
    if (stream) stream->Release();
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    if (factory) factory->Release();
    if (comBalanced) CoUninitialize();
    if (!ok) { out = Img{}; err = "WIC decode failed or exceeds image budget: " + pathToUtf8(path); }
    return ok;
#else
    (void)path; (void)out; err = "WIC unavailable"; return false;
#endif
}

bool savePng(const std::filesystem::path& path, const Img& img, std::string& err) {
#ifdef _WIN32
    if (img.w <= 0 || img.h <= 0 || img.w > static_cast<int>(kMaxWicDim) || img.h > static_cast<int>(kMaxWicDim) ||
        static_cast<uint64_t>(img.w) * img.h > kMaxWicPixels || img.px.size() != static_cast<size_t>(img.w) * img.h * 4) {
        err = "source image exceeds WIC encode budget or pixel buffer size mismatch";
        return false;
    }
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comBalanced = (hrCom == S_OK || hrCom == S_FALSE);
    IWICImagingFactory* factory = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* bag = nullptr;
    IStream* stream = nullptr;
    bool ok = false;
    std::vector<unsigned char> encoded;
    do {
        if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)) != S_OK || !factory) break;
        if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK || !stream) break;
        if (factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc) != S_OK || !enc) break;
        if (enc->Initialize(stream, WICBitmapEncoderNoCache) != S_OK) break;
        if (enc->CreateNewFrame(&frame, &bag) != S_OK || !frame || !bag) break;
        if (frame->Initialize(bag) != S_OK) break;
        if (frame->SetSize(static_cast<UINT>(img.w), static_cast<UINT>(img.h)) != S_OK) break;
        WICPixelFormatGUID pf = GUID_WICPixelFormat32bppRGBA;
        if (frame->SetPixelFormat(&pf) != S_OK) break;
        std::vector<unsigned char> bgraPx;
        const unsigned char* writePx = img.px.data();
        if (IsEqualGUID(pf, GUID_WICPixelFormat32bppBGRA)) {
            bgraPx = img.px;
            for (size_t i = 0; i + 3 < bgraPx.size(); i += 4) std::swap(bgraPx[i], bgraPx[i + 2]);
            writePx = bgraPx.data();
        }
        if (frame->WritePixels(static_cast<UINT>(img.h), static_cast<UINT>(img.w) * 4, static_cast<UINT>(img.px.size()), const_cast<BYTE*>(writePx)) != S_OK) break;
        if (frame->Commit() != S_OK || enc->Commit() != S_OK) break;
        STATSTG stg{}; if (stream->Stat(&stg, STATFLAG_NONAME) != S_OK) break;
        if (stg.cbSize.QuadPart <= 0 || static_cast<uint64_t>(stg.cbSize.QuadPart) > kMaxPngFileBytes) break;
        LARGE_INTEGER zero{}; stream->Seek(zero, STREAM_SEEK_SET, nullptr);
        encoded.resize(static_cast<size_t>(stg.cbSize.QuadPart));
        ULONG rd = 0;
        if (stream->Read(encoded.data(), static_cast<ULONG>(encoded.size()), &rd) != S_OK || rd != encoded.size()) break;
        ok = true;
    } while (false);
    if (bag) bag->Release();
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    if (comBalanced) CoUninitialize();
    if (!ok) { err = "WIC encode failed"; return false; }
    if (!out::writeBytes(path, encoded.data(), encoded.size())) { err = "cannot write output PNG"; return false; }
    return true;
#else
    (void)path; (void)img; err = "WIC unavailable"; return false;
#endif
}

json loadJsonLenient(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t e = s.find_last_not_of(" \r\n\t");
    if (e != std::string::npos && s[e] == '}' && e > 0) {
        size_t c = s.find_last_not_of(" \r\n\t", e - 1);
        if (c != std::string::npos && s[c] == ',') s.erase(c, 1);
    }
    return json::parse(s);
}

struct M3 { double m[12]{}; };
M3 ident() { M3 r{}; r.m[0] = r.m[5] = r.m[10] = 1.0; return r; }
M3 mul(const M3& A, const M3& B) {
    M3 r{};
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 4; ++j) {
        double s = (j == 3 ? A.m[i * 4 + 3] : 0.0);
        for (int k = 0; k < 3; ++k) s += A.m[i * 4 + k] * B.m[k * 4 + j];
        r.m[i * 4 + j] = s;
    }
    return r;
}
M3 trans(double x, double y, double z) { M3 r = ident(); r.m[3] = x; r.m[7] = y; r.m[11] = z; return r; }
M3 rotAxis(int axis, double deg) {
    M3 r = ident();
    double a = deg * 3.14159265358979323846 / 180.0, c = std::cos(a), s = std::sin(a);
    if (axis == 0) { r.m[5] = c; r.m[6] = -s; r.m[9] = s; r.m[10] = c; }
    else if (axis == 1) { r.m[0] = c; r.m[2] = s; r.m[8] = -s; r.m[10] = c; }
    else { r.m[0] = c; r.m[1] = -s; r.m[4] = s; r.m[5] = c; }
    return r;
}
M3 rotXYZ(const json& rj) {
    double x = 0, y = 0, z = 0;
    if (rj.is_array() && rj.size() >= 3 && rj[0].is_number()) { x = rj[0].get<double>(); y = rj[1].get<double>(); z = rj[2].get<double>(); }
    return mul(mul(rotAxis(2, z), rotAxis(1, y)), rotAxis(0, x));
}
M3 pivotRot(const json& pivJ, const json& rotJ) {
    double px = 0, py = 0, pz = 0;
    if (pivJ.is_array() && pivJ.size() >= 3 && pivJ[0].is_number()) { px = pivJ[0].get<double>(); py = pivJ[1].get<double>(); pz = pivJ[2].get<double>(); }
    M3 r = rotXYZ(rotJ);
    return mul(mul(trans(px, py, pz), r), trans(-px, -py, -pz));
}
std::array<double, 3> applyM(const M3& A, double x, double y, double z) {
    return {A.m[0] * x + A.m[1] * y + A.m[2] * z + A.m[3],
            A.m[4] * x + A.m[5] * y + A.m[6] * z + A.m[7],
            A.m[8] * x + A.m[9] * y + A.m[10] * z + A.m[11]};
}

struct Tri3 {
    std::array<std::array<double, 3>, 3> p;
    std::array<std::array<double, 2>, 3> uv;
    float shade;
};

void renderGeometryCell(const json& geoEntry, const Img& tex, int outW, int outH, double yawDeg, double pitchDeg, Img& out) {
    out.w = outW; out.h = outH;
    out.px.assign(static_cast<size_t>(outW) * outH * 4, 255);
    for (int y = 0; y < outH; ++y) for (int x = 0; x < outW; ++x) {
        size_t o = (static_cast<size_t>(y) * outW + x) * 4;
        out.px[o] = 42; out.px[o + 1] = 45; out.px[o + 2] = 52; out.px[o + 3] = 255;
    }
    const double tw = std::max(1.0, static_cast<double>(geoEntry.value("texturewidth", tex.w)));
    const double th = std::max(1.0, static_cast<double>(geoEntry.value("textureheight", tex.h)));

    json bonesJ = geoEntry.value("bones", json::array());
    std::map<std::string, int> idxOf;
    for (int i = 0; i < static_cast<int>(bonesJ.size()); ++i) idxOf[bonesJ[i].value("name", std::string())] = i;
    std::vector<int> parentOf(bonesJ.size(), -1);
    for (int i = 0; i < static_cast<int>(bonesJ.size()); ++i) {
        std::string par = bonesJ[i].value("parent", std::string());
        auto it = idxOf.find(par);
        if (!par.empty() && it != idxOf.end()) parentOf[i] = it->second;
    }
    std::vector<M3> worldM(bonesJ.size(), ident());
    std::vector<bool> done(bonesJ.size(), false);
    for (size_t pass = 0; pass <= bonesJ.size(); ++pass) {
        bool allDone = true;
        for (size_t i = 0; i < bonesJ.size(); ++i) {
            if (done[i]) continue;
            if (parentOf[i] >= 0 && !done[parentOf[i]]) { allDone = false; continue; }
            M3 local = pivotRot(bonesJ[i].value("pivot", json()), bonesJ[i].value("rotation", json()));
            if (parentOf[i] >= 0) local = mul(worldM[parentOf[i]], local);
            worldM[i] = local; done[i] = true;
        }
        if (allDone) break;
    }
    const M3 viewM = mul(rotAxis(0, -pitchDeg), rotAxis(1, yawDeg));

    struct FaceDef { std::string name; std::array<double,3> n, up, eU; double shade; int ox, oy; };
    std::vector<Tri3> tris;
    double minX = 1e30, minY = 1e30, maxX = -1e30, maxY = -1e30;

    auto pushQuad = [&](const std::array<std::array<double,3>,4>& pts, const std::array<std::array<double,2>,4>& uvs, float shade) {
        const int order[2][3] = {{0,1,2},{0,2,3}};
        for (int t = 0; t < 2; ++t) {
            Tri3 tr{};
            for (int k = 0; k < 3; ++k) {
                auto q = applyM(viewM, pts[order[t][k]][0], pts[order[t][k]][1], pts[order[t][k]][2]);
                tr.p[k] = q; tr.uv[k] = uvs[order[t][k]];
                double sx = q[0], sy = -q[1];
                minX = std::min(minX, sx); maxX = std::max(maxX, sx);
                minY = std::min(minY, sy); maxY = std::max(maxY, sy);
            }
            tr.shade = shade;
            tris.push_back(tr);
        }
    };

    struct FDef { std::string name; double nx,ny,nz, ux,uy,uz; float shade; };
    const std::vector<FDef> faces = {
        {"north", 0,0,-1, 0,1,0, 0.80f}, {"south", 0,0,1, 0,1,0, 0.80f},
        {"east", 1,0,0, 0,1,0, 0.62f},   {"west", -1,0,0, 0,1,0, 0.62f},
        {"up", 0,1,0, 0,0,1, 1.0f},      {"down", 0,-1,0, 0,0,-1, 0.5f}
    };
    for (size_t bi = 0; bi < bonesJ.size(); ++bi) {
        bool underGui = false;
        for (int p = static_cast<int>(bi); p >= 0; p = parentOf[p]) {
            const std::string nm = bonesJ[p].value("name", std::string());
            if (nm == "Gui" || nm == "gui") { underGui = true; break; }
        }
        if (underGui) continue;
        const json cjs = bonesJ[bi].value("cubes", json::array());
        if (!cjs.is_array()) continue;
        for (const auto& cj : cjs) {
            if (!cj.is_object() || !cj.contains("origin") || !cj.contains("size") || cj["origin"].size() < 3 || cj["size"].size() < 3) continue;
            double ox = cj["origin"][0].get<double>(), oy = cj["origin"][1].get<double>(), oz = cj["origin"][2].get<double>();
            double sx = cj["size"][0].get<double>(), sy = cj["size"][1].get<double>(), sz = cj["size"][2].get<double>();
            double xlo = std::min(ox, ox + sx), xhi = std::max(ox, ox + sx);
            double ylo = std::min(oy, oy + sy), yhi = std::max(oy, oy + sy);
            double zlo = std::min(oz, oz + sz), zhi = std::max(oz, oz + sz);
            double cx = (xlo + xhi) * 0.5, cy = (ylo + yhi) * 0.5, cz = (zlo + zhi) * 0.5;
            M3 total = mul(worldM[bi], pivotRot(cj.value("pivot", json()), cj.value("rotation", json())));
            const json cuv = cj.value("uv", json());
            for (const auto& f : faces) {
                double eUx = f.uy*f.nz - f.uz*f.ny, eUy = f.uz*f.nx - f.ux*f.nz, eUz = f.ux*f.ny - f.uy*f.nx;
                double wDim = std::abs(eUx)*std::abs(sx) + std::abs(eUy)*std::abs(sy) + std::abs(eUz)*std::abs(sz);
                double hDim = std::abs(f.ux)*std::abs(sx) + std::abs(f.uy)*std::abs(sy) + std::abs(f.uz)*std::abs(sz);
                double fcx = cx + f.nx*(xhi-xlo)*0.5, fcy = cy + f.ny*(yhi-ylo)*0.5, fcz = cz + f.nz*(zhi-zlo)*0.5;
                std::array<std::array<double,3>,4> lp = {{
                    {fcx - eUx*wDim*0.5 + f.ux*hDim*0.5, fcy - eUy*wDim*0.5 + f.uy*hDim*0.5, fcz - eUz*wDim*0.5 + f.uz*hDim*0.5},
                    {fcx + eUx*wDim*0.5 + f.ux*hDim*0.5, fcy + eUy*wDim*0.5 + f.uy*hDim*0.5, fcz + eUz*wDim*0.5 + f.uz*hDim*0.5},
                    {fcx + eUx*wDim*0.5 - f.ux*hDim*0.5, fcy + eUy*wDim*0.5 - f.uy*hDim*0.5, fcz + eUz*wDim*0.5 - f.uz*hDim*0.5},
                    {fcx - eUx*wDim*0.5 - f.ux*hDim*0.5, fcy - eUy*wDim*0.5 - f.uy*hDim*0.5, fcz - eUz*wDim*0.5 - f.uz*hDim*0.5}
                }};
                std::array<std::array<double,3>,4> wp;
                for (int k = 0; k < 4; ++k) wp[k] = applyM(total, lp[k][0], lp[k][1], lp[k][2]);
                std::array<std::array<double,2>,4> uvs{};
                if (cuv.is_object()) {
                    if (!cuv.contains(f.name) || !cuv[f.name].is_object() || !cuv[f.name].contains("uv")) continue;
                    const json& fj = cuv[f.name];
                    const json uj = fj.value("uv", json::array({0,0}));
                    const json sj = fj.value("uv_size", json::array({1,1}));
                    if (uj.size() < 2 || sj.size() < 2) continue;
                    double u0 = uj[0].get<double>(), v0 = uj[1].get<double>(), du = sj[0].get<double>(), dv = sj[1].get<double>();
                    uvs = std::array<std::array<double,2>,4>{{ {u0,v0}, {u0+du,v0}, {u0+du,v0+dv}, {u0,v0+dv} }};
                } else {
                    const json uj = cuv.is_array() ? cuv : json::array({0,0});
                    double u0 = uj.size() > 0 ? uj[0].get<double>() : 0.0, v0 = uj.size() > 1 ? uj[1].get<double>() : 0.0;
                    int bx = std::abs(static_cast<int>(std::lround(sx))), by = std::abs(static_cast<int>(std::lround(sy))), bz = std::abs(static_cast<int>(std::lround(sz)));
                    int offx = 0, offy = 0, rw = bx, rh = by;
                    if (f.name == "east") { offx = 0; offy = bz; rw = bz; rh = by; }
                    else if (f.name == "north") { offx = bz; offy = bz; rw = bx; rh = by; }
                    else if (f.name == "west") { offx = bz + bx; offy = bz; rw = bz; rh = by; }
                    else if (f.name == "south") { offx = 2*bz + bx; offy = bz; rw = bx; rh = by; }
                    else if (f.name == "up") { offx = bz; offy = 0; rw = bx; rh = bz; }
                    else { offx = bz + bx; offy = 0; rw = bx; rh = bz; }
                    uvs = std::array<std::array<double,2>,4>{{ {u0+offx,v0+offy}, {u0+offx+rw,v0+offy}, {u0+offx+rw,v0+offy+rh}, {u0+offx,v0+offy+rh} }};
                }
                pushQuad(wp, uvs, f.shade);
            }
        }
    }
    if (tris.empty() || maxX < minX) return;
    double spanX = std::max(1.0, maxX - minX), spanY = std::max(1.0, maxY - minY);
    double scale = std::min((outW - 32.0) / spanX, (outH - 32.0) / spanY);
    double cxS = (minX + maxX) * 0.5, cyS = (minY + maxY) * 0.5;
    std::vector<double> zbuf(static_cast<size_t>(outW) * outH, 1e30);
    for (const auto& tr : tris) {
        double px[3], py[3], pz[3];
        for (int k = 0; k < 3; ++k) {
            px[k] = (tr.p[k][0] - cxS) * scale + outW * 0.5;
            py[k] = (-tr.p[k][1] - cyS) * scale + outH * 0.5;
            pz[k] = tr.p[k][2];
        }
        int xmin = std::max(0, static_cast<int>(std::floor(std::min({px[0],px[1],px[2]}))));
        int xmax = std::min(outW - 1, static_cast<int>(std::ceil(std::max({px[0],px[1],px[2]}))));
        int ymin = std::max(0, static_cast<int>(std::floor(std::min({py[0],py[1],py[2]}))));
        int ymax = std::min(outH - 1, static_cast<int>(std::ceil(std::max({py[0],py[1],py[2]}))));
        double den = (py[1]-py[2])*(px[0]-px[2]) + (px[2]-px[1])*(py[0]-py[2]);
        if (std::abs(den) < 1e-9) continue;
        for (int yy = ymin; yy <= ymax; ++yy) for (int xx = xmin; xx <= xmax; ++xx) {
            double qx = xx + 0.5, qy = yy + 0.5;
            double b0 = ((py[1]-py[2])*(qx-px[2]) + (px[2]-px[1])*(qy-py[2])) / den;
            double b1 = ((py[2]-py[0])*(qx-px[2]) + (px[0]-px[2])*(qy-py[2])) / den;
            double b2 = 1.0 - b0 - b1;
            if (b0 < -1e-6 || b1 < -1e-6 || b2 < -1e-6) continue;
            size_t pi = static_cast<size_t>(yy) * outW + xx;
            double zz = b0*pz[0] + b1*pz[1] + b2*pz[2];
            if (zz >= zbuf[pi]) continue;
            double u = b0*tr.uv[0][0] + b1*tr.uv[1][0] + b2*tr.uv[2][0];
            double v = b0*tr.uv[0][1] + b1*tr.uv[1][1] + b2*tr.uv[2][1];
            int ix = static_cast<int>(std::floor(u / tw * tex.w)) % tex.w; if (ix < 0) ix += tex.w;
            int iy = static_cast<int>(std::floor(v / th * tex.h)) % tex.h; if (iy < 0) iy += tex.h;
            size_t ti = (static_cast<size_t>(iy) * tex.w + ix) * 4;
            if (tex.px[ti + 3] < 128) continue;
            zbuf[pi] = zz;
            size_t di = pi * 4;
            out.px[di] = static_cast<unsigned char>(std::min(255.0, static_cast<double>(tex.px[ti]) * tr.shade));
            out.px[di+1] = static_cast<unsigned char>(std::min(255.0, static_cast<double>(tex.px[ti+1]) * tr.shade));
            out.px[di+2] = static_cast<unsigned char>(std::min(255.0, static_cast<double>(tex.px[ti+2]) * tr.shade));
            out.px[di+3] = 255;
        }
    }
}

} // namespace

bool renderPreviewImage(const PreviewOptions& options, std::vector<Diagnostic>& diagnostics) {
    std::string err;
    auto fail = [&](const std::string& msg) {
        diagnostics.push_back({Severity::Error, "preview", msg, {}, {}});
        return false;
    };
    if (options.output.empty()) return fail("output path is required");
    const int cw = std::max(64, options.cellW), ch = std::max(64, options.cellH);

    if (!options.packDir.empty()) {
        json skj = loadJsonLenient(options.packDir / "skins.json");
        json gj = loadJsonLenient(options.packDir / "geometry.json");
        const json skins = skj.value("skins", json::array());
        std::vector<int> sel;
        if (options.skinIndex >= 0) sel.push_back(options.skinIndex);
        else for (int i = 0; i < static_cast<int>(skins.size()) && i < 16; ++i) sel.push_back(i);
        if (sel.empty()) return fail("no skins to render in " + pathToUtf8(options.packDir));

        std::vector<Img> cells;
        for (int idx : sel) {
            if (idx < 0 || idx >= static_cast<int>(skins.size())) return fail("skin index out of range");
            const json& s = skins[idx];
            std::string texRel = s.value("texture", std::string()), gkey = s.value("geometry", std::string());
            if (!gj.contains(gkey)) return fail("geometry key not found: " + gkey);
            Img tex;
            if (!loadPng(options.packDir / utf8Path(texRel), tex, err)) return fail(err);
            Img cell;
            renderGeometryCell(gj[gkey], tex, cw, ch, options.yaw, options.pitch, cell);
            cells.push_back(std::move(cell));
        }
        int n = static_cast<int>(cells.size()), gap = 8;
        Img sheet; sheet.w = n * cw + (n - 1) * gap; sheet.h = ch;
        sheet.px.assign(static_cast<size_t>(sheet.w) * sheet.h * 4, 255);
        for (size_t i = 0; i < sheet.px.size(); i += 4) { sheet.px[i]=26; sheet.px[i+1]=28; sheet.px[i+2]=32; sheet.px[i+3]=255; }
        for (int i = 0; i < n; ++i) {
            int ox = i * (cw + gap);
            for (int y = 0; y < ch; ++y)
                std::memcpy(&sheet.px[(static_cast<size_t>(y) * sheet.w + ox) * 4],
                            &cells[i].px[static_cast<size_t>(y) * cw * 4], static_cast<size_t>(cw) * 4);
        }
        if (!savePng(options.output, sheet, err)) return fail(err);
        return true;
    }

    if (options.geometryFile.empty() || options.textureFile.empty()) return fail("either --pack or (--geometry with --texture) is required");
    json gj = loadJsonLenient(options.geometryFile);
    std::string gkey = options.geometryKey;
    if (gj.contains("minecraft:geometry") && gj["minecraft:geometry"].is_array() && !gj["minecraft:geometry"].empty()) {
        Img tex;
        if (!loadPng(options.textureFile, tex, err)) return fail(err);
        Img cell; renderGeometryCell(gj["minecraft:geometry"][0], tex, cw, ch, options.yaw, options.pitch, cell);
        if (!savePng(options.output, cell, err)) return fail(err);
        return true;
    }
    if (gkey.empty()) for (auto it = gj.begin(); it != gj.end(); ++it) if (it.key() != "format_version") { gkey = it.key(); break; }
    if (false) {
        // Standard Bedrock wrapper: render minecraft:geometry[0] directly.
        Img tex;
        if (!loadPng(options.textureFile, tex, err)) return fail(err);
        Img cell; renderGeometryCell(gj["minecraft:geometry"][0], tex, cw, ch, options.yaw, options.pitch, cell);
        if (!savePng(options.output, cell, err)) return fail(err);
        return true;
    }
    if (!gj.contains(gkey)) return fail("geometry key not found: " + gkey);
    Img tex;
    if (!loadPng(options.textureFile, tex, err)) return fail(err);
    Img cell; renderGeometryCell(gj[gkey], tex, cw, ch, options.yaw, options.pitch, cell);
    if (!savePng(options.output, cell, err)) return fail(err);
    return true;
}

} // namespace ysm2f
