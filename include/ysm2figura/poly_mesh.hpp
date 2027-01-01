// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

// Header-only helpers to build Bedrock format_version "1.8.0" bone `poly_mesh`
// payloads ({ normalized_uvs, positions, normals, uvs, polys }) from faces whose
// corners pair a model-space 3D position with a texture-space 2D UV. `polys` entries
// are arrays of [positionIndex, normalIndex, uvIndex] triples.

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>
#include <vector>
#include "common.hpp"

namespace ysm2f {

struct PmCorner {
    double x = 0, y = 0, z = 0;
    double u = 0, v = 0;
};
using PmFace = std::vector<PmCorner>;

inline double pmClean(double v, double scale = 100000.0) {
    if (!std::isfinite(v)) return 0.0;
    double r = std::round(v * scale) / scale;
    return r == 0.0 ? 0.0 : r;
}

inline void pmRotateEuler(double& x, double& y, double& z,
                          const std::array<double, 3>& rotDeg,
                          const std::array<double, 3>& piv) {
    // Apply intrinsic X, then Y, then Z rotations (matrix R = Rz * Ry * Rx) about pivot.
    constexpr double pi = 3.14159265358979323846;
    auto rad = [&](double d) { return d * pi / 180.0; };
    x -= piv[0]; y -= piv[1]; z -= piv[2];
    const double rx = rad(rotDeg[0]), ry = rad(rotDeg[1]), rz = rad(rotDeg[2]);
    {
        double c = std::cos(rx), s = std::sin(rx);
        double ny = y * c - z * s, nz = y * s + z * c;
        y = ny; z = nz;
    }
    {
        double c = std::cos(ry), s = std::sin(ry);
        double nx = x * c + z * s, nz = -x * s + z * c;
        x = nx; z = nz;
    }
    {
        double c = std::cos(rz), s = std::sin(rz);
        double nx = x * c - y * s, ny = x * s + y * c;
        x = nx; y = ny;
    }
    x += piv[0]; y += piv[1]; z += piv[2];
}

// Appends cube faces (quads) with outward winding. rects maps face name
// ("north","south","east","west","up","down") -> {u0, v0, du, dv} in UV units.
// Omitting a face from rects skips it. Zero-thickness axis suppression skips the
// secondary coplanar face (west/down/south) to avoid z-fighting.
inline void pmAppendCubePolys(std::vector<PmFace>& out,
                              double ox, double oy, double oz,
                              double sx, double sy, double sz,
                              const std::map<std::string, std::array<double, 4>>& rects,
                              bool flipDownU = false) {
    const double x0 = std::min(ox, ox + sx), x1 = std::max(ox, ox + sx);
    const double y0 = std::min(oy, oy + sy), y1 = std::max(oy, oy + sy);
    const double z0 = std::min(oz, oz + sz), z1 = std::max(oz, oz + sz);

    struct Spec { const char* name; std::array<double, 3> out; std::array<std::array<double, 3>, 4> p; };
    const std::vector<Spec> specs = {
        {"north", {0, 0, -1}, {{{x1, y1, z0}, {x0, y1, z0}, {x0, y0, z0}, {x1, y0, z0}}}},
        {"south", {0, 0,  1}, {{{x0, y1, z1}, {x1, y1, z1}, {x1, y0, z1}, {x0, y0, z1}}}},
        {"east",  {1, 0,  0}, {{{x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}, {x1, y0, z0}}}},
        {"west",  {-1, 0, 0}, {{{x0, y1, z1}, {x0, y1, z0}, {x0, y0, z0}, {x0, y0, z1}}}},
        {"up",    {0, 1,  0}, {{{x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}}}},
        {"down",  {0, -1, 0}, {{{x0, y0, z1}, {x1, y0, z1}, {x1, y0, z0}, {x0, y0, z0}}}},
    };
    for (const auto& sp : specs) {
        const std::string fn = sp.name;
        if (std::abs(sx) < 1e-4 && fn == "west") continue;
        if (std::abs(sy) < 1e-4 && fn == "down") continue;
        if (std::abs(sz) < 1e-4 && fn == "south") continue;
        auto it = rects.find(fn);
        if (it == rects.end()) continue;
        double u0 = it->second[0], v0 = it->second[1], du = it->second[2], dv = it->second[3];
        double ua = u0, ub = u0 + du;
        if (flipDownU && fn == "down") { ua = u0 + du; ub = u0; }
        const double uvs4[4][2] = {{ua, v0}, {ub, v0}, {ub, v0 + dv}, {ua, v0 + dv}};
        PmFace f;
        for (int i = 0; i < 4; ++i)
            f.push_back({sp.p[i][0], sp.p[i][1], sp.p[i][2], uvs4[i][0], uvs4[i][1]});
        // Verify winding against expected outward normal; reverse (keeping UV pairs) if flipped.
        const double ax = f[1].x - f[0].x, ay = f[1].y - f[0].y, az = f[1].z - f[0].z;
        const double bx = f[2].x - f[0].x, by = f[2].y - f[0].y, bz = f[2].z - f[0].z;
        const double cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
        const double dot = cx * sp.out[0] + cy * sp.out[1] + cz * sp.out[2];
        if (dot < 0) std::reverse(f.begin(), f.end());
        out.push_back(std::move(f));
    }
}

inline json buildPolyMeshJson(const std::vector<PmFace>& faces, double uvW, double uvH, bool normalizedUvs = true) {
    json positions = json::array();
    json normals = json::array();
    json uvs = json::array();
    json polys = json::array();
    std::map<std::string, int> posIndex;
    const double w = uvW > 0 ? uvW : 1.0;
    const double h = uvH > 0 ? uvH : 1.0;

    for (const auto& f : faces) {
        if (f.size() < 3) continue;
        // Newell's method for robust polygon normal.
        double nx = 0, ny = 0, nz = 0;
        for (size_t i = 0; i < f.size(); ++i) {
            const auto& a = f[i];
            const auto& b = f[(i + 1) % f.size()];
            nx += (a.y - b.y) * (a.z + b.z);
            ny += (a.z - b.z) * (a.x + b.x);
            nz += (a.x - b.x) * (a.y + b.y);
        }
        const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len < 1e-8) continue;
        nx = pmClean(nx / len); ny = pmClean(ny / len); nz = pmClean(nz / len);

        const int normalIdx = static_cast<int>(normals.size());
        normals.push_back(json::array({nx, ny, nz}));

        json poly = json::array();
        for (const auto& c : f) {
            const long long qx = static_cast<long long>(std::llround(c.x * 10000.0));
            const long long qy = static_cast<long long>(std::llround(c.y * 10000.0));
            const long long qz = static_cast<long long>(std::llround(c.z * 10000.0));
            const std::string key = std::to_string(qx) + "," + std::to_string(qy) + "," + std::to_string(qz);
            auto it = posIndex.find(key);
            int pIdx;
            if (it != posIndex.end()) {
                pIdx = it->second;
            } else {
                pIdx = static_cast<int>(positions.size());
                posIndex[key] = pIdx;
                positions.push_back(json::array({pmClean(c.x), pmClean(c.y), pmClean(c.z)}));
            }
            double tu = normalizedUvs ? (c.u / w) : c.u;
            double tv = normalizedUvs ? (c.v / h) : c.v;
            tu = pmClean(tu, 10000000.0);
            tv = pmClean(tv, 10000000.0);
            const int uvIdx = static_cast<int>(uvs.size());
            uvs.push_back(json::array({tu, tv}));
            poly.push_back(json::array({pIdx, normalIdx, uvIdx}));
        }
        polys.push_back(std::move(poly));
    }
    return json{{"normalized_uvs", normalizedUvs}, {"normals", std::move(normals)},
                {"positions", std::move(positions)}, {"uvs", std::move(uvs)}, {"polys", std::move(polys)}};
}

} // namespace ysm2f
