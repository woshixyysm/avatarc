// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/geometry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iomanip>
#include <set>
#include <sstream>

#include "ysm2figura/molang.hpp"
#include "ysm2figura/query.hpp"

#include <chrono>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifndef _WIN32
extern char** environ;
#endif

namespace ysm2f {

namespace {

std::string makeUuid(const std::string& seed) {
    uint64_t a = 1469598103934665603ull;
    for (unsigned char c : seed) { a ^= c; a *= 1099511628211ull; }
    uint64_t b = a ^ 0x9e3779b97f4a7c15ull;
    auto next = [&]() {
        a ^= a << 13; a ^= a >> 7; a ^= a << 17; return a;
    };
    for (int i = 0; i < 4; ++i) next();
    std::ostringstream os;
    os << std::hex << std::setfill('0');
    auto word = [&](uint64_t v, int n) { os << std::setw(n) << (v & ((1ull << (n * 4)) - 1)); };
    word(next(), 8); os << '-';
    word(next(), 4); os << '-';
    word(0x4000ull | (next() & 0xfffull), 4); os << '-';
    word(0x8000ull | (next() & 0x3fffull), 4); os << '-';
    uint64_t x = next(), y = next();
    word(x >> 16, 8); word(y, 4);
    std::string s = os.str();
    if (s.size() < 36) s.append(36 - s.size(), '0');
    return s.substr(0, 36);
}

// Evaluate pure constant Molang numeric expressions (no variables, queries, randomness or custom calls)
// at compile time. Baked position tracks exported as `math.pow(13, 2) + 14` must become numeric literals,
// otherwise Figura executes thousands of constant Lua scripts per frame and overruns ANIMATION_INST.
bool tryFoldConstExpr(const ExprPtr& e, double& out) {
    if (!e) return false;
    constexpr double PI = 3.14159265358979323846;
    auto childNum = [&](std::size_t i, double& v) { return i < e->children.size() && tryFoldConstExpr(e->children[i], v); };
    if (e->kind == ExprKind::Number) { out = e->number; return std::isfinite(out); }
    if (e->kind == ExprKind::Unary) {
        double v = 0; if (!childNum(0, v)) return false;
        if (e->text == "-") out = -v; else if (e->text == "!") out = (v == 0.0 ? 1.0 : 0.0); else return false;
        return std::isfinite(out);
    }
    if (e->kind == ExprKind::Binary) {
        double a = 0, b = 0; if (!childNum(0, a) || !childNum(1, b)) return false;
        const std::string& op = e->text;
        if (op == "+") out = a + b; else if (op == "-") out = a - b;
        else if (op == "*") out = a * b;
        else if (op == "/" && b != 0.0) out = a / b;
        else if (op == "%" && b != 0.0) out = std::fmod(a, b);
        else if (op == "**") out = std::pow(a, b);
        else return false;
        return std::isfinite(out);
    }
    if (e->kind == ExprKind::Ternary && e->children.size() == 3) {
        double c = 0; if (!tryFoldConstExpr(e->children[0], c)) return false;
        return tryFoldConstExpr(e->children[c != 0.0 ? 1 : 2], out);
    }
    if (e->kind == ExprKind::Call && !e->children.empty() && e->children[0] && e->children[0]->kind == ExprKind::Identifier) {
        std::string name = e->children[0]->text;
        for (char& ch : name) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        if (name.rfind("math.", 0) != 0) return false;
        std::string fn = name.substr(5);
        if (fn == "pi" && e->children.size() == 1) { out = PI; return true; }
        std::vector<double> a(e->children.size() - 1);
        for (std::size_t i = 1; i < e->children.size(); ++i) if (!tryFoldConstExpr(e->children[i], a[i - 1])) return false;
        if (fn == "pow" && a.size() == 2) out = std::pow(a[0], a[1]);
        else if (fn == "sin" && a.size() == 1) out = std::sin(a[0] * PI / 180.0);
        else if (fn == "cos" && a.size() == 1) out = std::cos(a[0] * PI / 180.0);
        else if (fn == "tan" && a.size() == 1) out = std::tan(a[0] * PI / 180.0);
        else if (fn == "asin" && a.size() == 1) out = std::asin(a[0]) * 180.0 / PI;
        else if (fn == "acos" && a.size() == 1) out = std::acos(a[0]) * 180.0 / PI;
        else if (fn == "atan" && a.size() == 1) out = std::atan(a[0]) * 180.0 / PI;
        else if (fn == "atan2" && a.size() == 2) out = std::atan2(a[0], a[1]) * 180.0 / PI;
        else if (fn == "sqrt" && a.size() == 1) out = std::sqrt(a[0]);
        else if (fn == "abs" && a.size() == 1) out = std::fabs(a[0]);
        else if (fn == "floor" && a.size() == 1) out = std::floor(a[0]);
        else if (fn == "ceil" && a.size() == 1) out = std::ceil(a[0]);
        else if (fn == "exp" && a.size() == 1) out = std::exp(a[0]);
        else if (fn == "ln" && a.size() == 1 && a[0] > 0) out = std::log(a[0]);
        else if (fn == "min" && !a.empty()) out = *std::min_element(a.begin(), a.end());
        else if (fn == "max" && !a.empty()) out = *std::max_element(a.begin(), a.end());
        else if (fn == "clamp" && a.size() == 3) out = std::min(std::max(a[0], a[1]), a[2]);
        else if (fn == "lerp" && a.size() == 3) out = a[0] + (a[1] - a[0]) * a[2];
        else return false;
        return std::isfinite(out);
    }
    return false;
}

json vec3(const json& j, double fallback = 0.0) {
    if (!j.is_array()) return {fallback, fallback, fallback};
    json out = json::array();
    for (int i = 0; i < 3; ++i) out.push_back(i < static_cast<int>(j.size()) && j[i].is_number() ? j[i].get<double>() : fallback);
    return out;
}

std::string base64Encode(const std::vector<unsigned char>& data) {
    static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < data.size(); i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < data.size()) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < data.size()) v |= data[i + 2];
        out += tbl[(v >> 18) & 63]; out += tbl[(v >> 12) & 63];
        out += (i + 1 < data.size()) ? tbl[(v >> 6) & 63] : '=';
        out += (i + 2 < data.size()) ? tbl[v & 63] : '=';
    }
    return out;
}

bool isPngBytes(const std::vector<unsigned char>& b) {
    static const unsigned char sig[8] = {0x89,'P','N','G',0x0d,0x0a,0x1a,0x0a};
    return b.size() >= 24 && std::equal(sig, sig + 8, b.begin());
}

bool pngBytesSize(const std::vector<unsigned char>& b, uint32_t& w, uint32_t& h) {
    if (!isPngBytes(b)) return false;
    w = (uint32_t(b[16]) << 24) | (uint32_t(b[17]) << 16) | (uint32_t(b[18]) << 8) | b[19];
    h = (uint32_t(b[20]) << 24) | (uint32_t(b[21]) << 16) | (uint32_t(b[22]) << 8) | b[23];
    return w > 0 && h > 0;
}

#ifdef _WIN32
std::wstring winQuoteArg(const std::wstring& s) {
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (wchar_t ch : s) {
        if (ch == L'\\') { ++slashes; continue; }
        if (ch == L'"') { out.append(slashes * 2 + 1, L'\\'); out += L'"'; slashes = 0; continue; }
        if (slashes) { out.append(slashes, L'\\'); slashes = 0; }
        out += ch;
    }
    if (slashes) out.append(slashes * 2, L'\\');
    return out + L"\"";
}
#endif

#ifdef _WIN32
struct FfmpegReadCtx {
    HANDLE hRead = nullptr;
    std::vector<unsigned char>* out = nullptr;
    bool tooBig = false;
    std::size_t maxBytes = 0;
};
DWORD WINAPI ffmpegPipeReaderProc(LPVOID param) {
    auto* ctx = static_cast<FfmpegReadCtx*>(param);
    unsigned char buf[262144];
    for (;;) {
        DWORD got = 0;
        const BOOL ok = ReadFile(ctx->hRead, buf, sizeof(buf), &got, nullptr);
        if (!ok || got == 0) break; // EOF or broken pipe after child termination
        if (static_cast<std::size_t>(got) > ctx->maxBytes - ctx->out->size()) { ctx->tooBig = true; break; }
        ctx->out->insert(ctx->out->end(), buf, buf + got);
    }
    return 0;
}
#endif

// Compile-time asset conversion only: the generated Figura avatar never invokes ffmpeg.
std::vector<unsigned char> transcodeToPng(const std::filesystem::path& input, const std::string& ffmpegExe) {
    // Hard resource bounds for the FFmpeg child: 64 MiB PNG stdout and 20 s wall-clock runtime.
    constexpr std::size_t kMaxTranscodePngBytes = 64ull * 1024ull * 1024ull;
    constexpr auto kTranscodeTimeout = std::chrono::seconds(20);
    std::vector<unsigned char> out;
    if (ffmpegExe.empty() || ffmpegExe.find('\0') != std::string::npos) return out;
#ifdef _WIN32
    // Direct CreateProcessW with UTF-16 arguments and a pipe: bypasses cmd.exe quote mangling.
    std::wstring cmdLine = winQuoteArg(utf8Path(ffmpegExe).wstring()) + L" -v error -i " +
                           winQuoteArg(input.wstring()) + L" -f image2pipe -vcodec png -pix_fmt rgba -";
    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return out;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hWrite; si.hStdError = GetStdHandle(STD_ERROR_HANDLE); si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                             nullptr, nullptr, &si, &pi);
    CloseHandle(hWrite);
    if (!ok) { CloseHandle(hRead); return out; }
    // Dedicated reader thread drains the pipe at full speed (blocking ReadFile inside the worker only).
    // Main thread never touches the pipe with blocking reads and never touches out/ctx before the worker
    // thread handle is signaled. On timeout/cap we TerminateProcess first (which breaks the child's pipe
    // and unblocks ReadFile), then boundedly join the worker before closing pipe handles and returning.
    FfmpegReadCtx rctx;
    rctx.hRead = hRead; rctx.out = &out; rctx.maxBytes = kMaxTranscodePngBytes;
    HANDLE hThread = CreateThread(nullptr, 0, ffmpegPipeReaderProc, &rctx, 0, nullptr);
    if (!hThread) { CloseHandle(hRead); TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); return {}; }
    const bool joinedInitially = (WaitForSingleObject(hThread, 20000) == WAIT_OBJECT_0);
    if (!joinedInitially) {
        // Timeout: kill child to unblock ReadFile in the pipe worker, then boundedly reap the thread.
        TerminateProcess(pi.hProcess, 1);
        if (WaitForSingleObject(hThread, 5000) != WAIT_OBJECT_0) { TerminateThread(hThread, 1); WaitForSingleObject(hThread, 2000); }
    }
    // If worker exited early because of the byte cap, terminate the child promptly (instead of waiting 20 s).
    if (joinedInitially && rctx.tooBig) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    DWORD wr = WaitForSingleObject(pi.hProcess, 3000);
    if (wr == WAIT_TIMEOUT) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); }
    DWORD exitCode = 1; GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    CloseHandle(hRead);
    CloseHandle(hThread);
    const bool timedOut = !joinedInitially;
    const bool tooBig = rctx.tooBig;
    if (timedOut || tooBig || wr == WAIT_TIMEOUT || exitCode != 0 || !isPngBytes(out)) return {};
    return out;
#else
    // POSIX: spawn argv directly via posix_spawnp — NO shell and NO manual quoting.
    // File names containing single quotes, spaces, $, backticks etc. are passed verbatim as one argv element.
    int pipefd[2] = {-1, -1};
    if (pipe(pipefd) != 0) return out;
    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) { close(pipefd[0]); close(pipefd[1]); return out; }
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    posix_spawn_file_actions_addclose(&fa, pipefd[1]);

    std::vector<std::string> storage = {
        ffmpegExe, "-v", "error", "-i", pathToUtf8(input),
        "-f", "image2pipe", "-vcodec", "png", "-pix_fmt", "rgba", "-"
    };
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (auto& s : storage) argv.push_back(const_cast<char*>(s.c_str()));
    argv.push_back(nullptr);

    pid_t pid = -1;
    int spRc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[1]);
    if (spRc != 0 || pid <= 0) { close(pipefd[0]); return out; }

    // Non-blocking stdout reads driven by poll() with bounded slices and an overall deadline.
    (void)fcntl(pipefd[0], F_SETFL, fcntl(pipefd[0], F_GETFL, 0) | O_NONBLOCK);
    const auto deadline = std::chrono::steady_clock::now() + kTranscodeTimeout;
    bool okRead = true, sawEof = false;
    unsigned char buf[65536];
    while (!sawEof) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) { okRead = false; break; }
        const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int sliceMs = static_cast<int>(remMs > 200 ? 200 : (remMs > 0 ? remMs : 1));
        struct pollfd pfd{};
        pfd.fd = pipefd[0];
        pfd.events = POLLIN;
        int pr = poll(&pfd, 1, sliceMs);
        if (pr < 0) {
            if (errno == EINTR) continue;
            okRead = false; break;
        }
        if (pr == 0) continue;
        ssize_t n = read(pipefd[0], buf, sizeof(buf));
        if (n > 0) {
            const std::size_t cnt = static_cast<std::size_t>(n);
            if (cnt > kMaxTranscodePngBytes - out.size()) { okRead = false; break; } // hard cap before append
            out.insert(out.end(), buf, buf + cnt);
        } else if (n == 0) {
            sawEof = true;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            okRead = false; break;
        }
    }
    close(pipefd[0]);

    auto reapKill = [&]() {
        kill(pid, SIGKILL);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    };
    if (!okRead) { reapKill(); return {}; }

    // Drain finished: child should exit immediately; still bound post-EOF wait (5 s grace).
    const auto exitDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    int status = 0;
    bool exited = false;
    while (std::chrono::steady_clock::now() < exitDeadline) {
        pid_t wr = waitpid(pid, &status, WNOHANG);
        if (wr == pid) { exited = true; break; }
        if (wr < 0) { if (errno == EINTR) continue; break; }
        struct timespec ts{}; ts.tv_sec = 0; ts.tv_nsec = 5 * 1000 * 1000;
        nanosleep(&ts, nullptr);
    }
    if (!exited) { reapKill(); return {}; }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || !isPngBytes(out)) return {};
    return out;
#endif
}

bool pngSize(const std::filesystem::path& path, uint32_t& w, uint32_t& h) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    unsigned char head[24]{};
    f.read(reinterpret_cast<char*>(head), 24);
    if (f.gcount() < 24) return false;
    w = (uint32_t(head[16]) << 24) | (uint32_t(head[17]) << 16) | (uint32_t(head[18]) << 8) | head[19];
    h = (uint32_t(head[20]) << 24) | (uint32_t(head[21]) << 16) | (uint32_t(head[22]) << 8) | head[23];
    return w > 0 && h > 0;
}

std::vector<unsigned char> readBytes(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<unsigned char>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

std::string lowerAscii(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

json vec3Value(const json& j, double fallback) {
    if (j.is_number() || j.is_string()) return {j, j, j}; // Bedrock scalar shorthand -> all components
    if (!j.is_array()) return {fallback, fallback, fallback};
    json out = json::array();
    for (int i = 0; i < 3; ++i) {
        if (i < static_cast<int>(j.size()) && (j[i].is_number() || j[i].is_string())) out.push_back(j[i]);
        else out.push_back(fallback);
    }
    return out;
}

// Figura's CubeFace.uv is two corner endpoints [x1, y1, x2, y2], not [u, v, width, height]
// (FiguraModelPartReader uses lerp(norm, uv.x, uv.z) and lerp(norm, uv.y, uv.w)).
// Exact orientation/mirroring from Figura's official BlockBenchModel.generateBoxFaces.
json boxFaceUv(const std::string& face, double u, double v, double w, double h, double d) {
    if (face == "up" || face == "top") return {u + d + w, v + d, u + d, v};          // mirrorW + mirrorH
    if (face == "down" || face == "bottom") return {u + 2 * d + w, v, u + d + w, v + d}; // mirrorW
    if (face == "east" || face == "right") return {u, v + d, u + d, v + d + h};
    if (face == "north" || face == "front") return {u + d, v + d, u + d + w, v + d + h};
    if (face == "west" || face == "left") return {u + d + w, v + d, u + 2 * d + w, v + d + h};
    return {u + 2 * d + w, v + d, u + 2 * d + 2 * w, v + d + h}; // south / back
}

json findLegacyGeometryObj(const json& geo) {
    if (!geo.is_object()) return json();
    for (auto it = geo.begin(); it != geo.end(); ++it) {
        std::string k = it.key();
        if (k.size() > 9 && k.compare(0, 9, "geometry.") == 0 && it.value().is_object()) return it.value();
    }
    return json();
}

std::vector<json> bonesOf(const json& geo) {
    if (geo.is_array()) {
        if (geo.empty()) return {};
        return bonesOf(geo[0]);
    }
    if (!geo.is_object()) return {};
    if (geo.contains("minecraft:geometry") && geo["minecraft:geometry"].is_array() && !geo["minecraft:geometry"].empty())
        return bonesOf(geo["minecraft:geometry"][0]);
    if (geo.contains("geometry") && geo["geometry"].is_object()) return bonesOf(geo["geometry"]);
    if (geo.contains("bones") && geo["bones"].is_array()) return geo["bones"];
    json leg = findLegacyGeometryObj(geo);
    if (leg.is_object()) return bonesOf(leg);
    return {};
}

json descriptionOf(const json& geo) {
    if (geo.is_array()) {
        if (geo.empty()) return json::object();
        return descriptionOf(geo[0]);
    }
    if (!geo.is_object()) return json::object();
    if (geo.contains("minecraft:geometry") && geo["minecraft:geometry"].is_array() && !geo["minecraft:geometry"].empty())
        return descriptionOf(geo["minecraft:geometry"][0]);
    if (geo.contains("description") && geo["description"].is_object()) return geo["description"];
    if (geo.contains("geometry") && geo["geometry"].is_object()) {
        json d = descriptionOf(geo["geometry"]);
        if (d.is_object() && !d.empty()) return d;
    }
    json leg = findLegacyGeometryObj(geo);
    if (leg.is_object()) {
        if (leg.contains("description") && leg["description"].is_object()) return leg["description"];
        return leg;
    }
    return geo.value("description", json::object());
}

std::string axisAngle(const json& rot) {
    if (!rot.is_array() || rot.size() < 3) return "y";
    double ax = std::abs(rot[0].get<double>()), ay = std::abs(rot[1].get<double>()), az = std::abs(rot[2].get<double>());
    if (ax >= ay && ax >= az && ax > 0) return "x";
    if (az >= ay && az > 0) return "z";
    return "y";
}

json makeCubeFaces(const json& cubeUv, double w, double h, double d, double boneU, double boneV, bool hasTexture, bool mirrorBoxUv = false) {
    json faces = json::object();
    const char* names[6] = {"north", "east", "south", "west", "up", "down"};
    const bool isBoxUv = cubeUv.is_array() && cubeUv.size() >= 2;
    for (const char* fn : names) {
        std::string key = fn;
        // Figura keeps vertex order fixed and only offsets by (to - from); a face whose two
        // spanning dimensions contain a zero-size axis collapses into a degenerate quad.
        // Omitting those faces avoids degenerate mesh faces for flat (zero-thickness) cubes.
        if (key == "north" || key == "south") { if (std::abs(w) < 1e-6 || std::abs(h) < 1e-6) continue; }
        else if (key == "east" || key == "west") { if (std::abs(d) < 1e-6 || std::abs(h) < 1e-6) continue; }
        else { if (std::abs(w) < 1e-6 || std::abs(d) < 1e-6) continue; }
        json uv;
        int uvRot = 0;
        if (cubeUv.is_array() && cubeUv.size() >= 2) uv = boxFaceUv(key, cubeUv[0].get<double>(), cubeUv[1].get<double>(), w, h, d);
        else if (cubeUv.is_object()) {
            std::string lookup = key;
            if (!cubeUv.contains(lookup)) {
                if (key == "up" && cubeUv.contains("top")) lookup = "top";
                else if (key == "down" && cubeUv.contains("bottom")) lookup = "bottom";
                else if (key == "west" && cubeUv.contains("left")) lookup = "left";
                else if (key == "east" && cubeUv.contains("right")) lookup = "right";
            }
            if (!cubeUv.contains(lookup)) continue;
            const json& fv = cubeUv[lookup];
            double defW = (key == "north" || key == "south") ? w : (key == "up" || key == "down" ? w : d);
            double defH = key == "up" || key == "down" ? d : h;
            if (fv.is_object() && fv.contains("uv") && fv["uv"].is_array() && fv["uv"].size() >= 2) {
                double u0 = fv["uv"][0].get<double>(), v0 = fv["uv"][1].get<double>();
                double du = defW, dv = defH;
                if (fv.contains("uv_size") && fv["uv_size"].is_array() && fv["uv_size"].size() >= 2) {
                    du = fv["uv_size"][0].get<double>(); dv = fv["uv_size"][1].get<double>();
                }
                uv = {u0, v0, u0 + du, v0 + dv};
                if (key == "up" || key == "down") uv = {u0 + du, v0 + dv, u0, v0}; // Blockbench bedrock parseCube
                if (fv.contains("uv_rotation") && fv["uv_rotation"].is_number()) uvRot = fv["uv_rotation"].get<int>();
            } else if (fv.is_array() && fv.size() >= 2) {
                double u0 = fv[0].get<double>(), v0 = fv[1].get<double>();
                uv = {u0, v0, u0 + defW, v0 + defH};
            }
        } else {
            uv = boxFaceUv(key, boneU, boneV, w, h, d);
        }
        if (uv.is_array() && uv.size() >= 4) {
            json f = {{"uv", uv}, {"rotation", uvRot}};
            f["texture"] = hasTexture ? json(0) : json(nullptr);
            faces[key] = f;
        }
    }
    // For flat (zero-thickness) planes, both opposing faces lie in the exact same plane after the 4
    // zero-width sides are omitted. Keep only one canonical face (east / up / north) to avoid
    // z-fighting and translucent double-blending (matches Bedrock 4D skin conversion behavior).
    if (std::abs(w) < 1e-6 && faces.contains("east") && faces.contains("west")) faces.erase("west");
    if (std::abs(h) < 1e-6 && faces.contains("up") && faces.contains("down")) faces.erase("down");
    if (std::abs(d) < 1e-6 && faces.contains("north") && faces.contains("south")) faces.erase("south");
    if (mirrorBoxUv && isBoxUv) {
        // Bedrock box UV mirror flips horizontal UV direction and swaps east/west rects
        // (Blockbench Cube.preview_controller.updateUV). Figura ignores mirror_uv, so bake it.
        const json src = faces;
        auto mirrored = [](const json& f) {
            if (!f.contains("uv") || !f["uv"].is_array() || f["uv"].size() < 4) return f;
            json c = f;
            c["uv"] = {f["uv"][2], f["uv"][1], f["uv"][0], f["uv"][3]};
            return c;
        };
        for (const char* fn : names) {
            std::string key = fn;
            if (key == "east" && src.contains("west")) faces["east"] = mirrored(src["west"]);
            else if (key == "west" && src.contains("east")) faces["west"] = mirrored(src["east"]);
            else if (src.contains(key)) faces[key] = mirrored(src[key]);
        }
    }
    return faces;
}

} // namespace

GeometryResult GeometryConverter::convert(const json& bedrockGeometry, const GeometryOptions& options) const {
    GeometryResult result;
    auto desc = descriptionOf(bedrockGeometry);
    auto bones = bonesOf(bedrockGeometry);
    int texW = desc.value("texture_width", 64);
    int texH = desc.value("texture_height", 64);

    result.bbmodel = {
        {"meta", {{"format_version", "4.9"}, {"creation_time", 0}, {"model_format", "free"}, {"box_uv", false}}},
        {"name", options.modelName},
        {"model_identifier", desc.value("identifier", std::string("geometry.") + options.modelName)},
        {"resolution", {{"width", texW}, {"height", texH}}},
        {"elements", json::array()},
        {"outliner", json::array()},
        {"textures", json::array()},
        {"animations", json::array()},
        {"collections", json::array()}
    };

    for (std::size_t i = 0; i < options.textures.size(); ++i) {
        const auto& p = options.textures[i];
        auto bytes = readBytes(p);
        if (bytes.empty()) {
            result.diagnostics.push_back({Severity::Warning, "geometry.texture", "texture file not found or empty: " + pathToUtf8(p), {}, {}});
            continue;
        }
        uint32_t pw = texW, ph = texH;
        if (!isPngBytes(bytes)) {
            std::vector<unsigned char> png = transcodeToPng(p, options.ffmpegExecutable);
            if (png.empty()) {
                result.diagnostics.push_back({Severity::Error, "geometry.texture",
                    "texture is not a valid PNG (possibly WebP/AVIF) and ffmpeg conversion failed: " + pathToUtf8(p) +
                    " (specify --ffmpeg <path> if needed)", {}, {}});
                continue;
            }
            bytes = std::move(png);
            pngBytesSize(bytes, pw, ph);
        } else {
            pngBytesSize(bytes, pw, ph);
        }
        result.bbmodel["textures"].push_back({
            {"name", pathToUtf8(p.stem())}, {"source", "data:image/png;base64," + base64Encode(bytes)},
            {"width", pw}, {"height", ph}, {"uv_width", texW}, {"uv_height", texH},
            {"id", std::to_string(i)}, {"uuid", makeUuid("tex:" + options.modelName + ":" + std::to_string(i))}
        });
    }
    bool hasTex = !result.bbmodel["textures"].empty();

    std::map<std::string, json> cubeElements;
    std::map<std::string, json> boneGroups;
    std::map<std::string, std::string> parentOf;
    std::vector<std::string> order;

    for (const auto& b : bones) {
        if (!b.is_object() || !b.contains("name")) continue;
        std::string name = b["name"].get<std::string>();
        json piv = vec3(b.value("pivot", json::array({0,0,0})));
        piv[0] = -piv[0].get<double>(); // Bedrock -> Blockbench internal: mirror X
        json rot = vec3(b.value("rotation", json::array({0,0,0})));
        rot[0] = -rot[0].get<double>(); rot[1] = -rot[1].get<double>(); // negate X and Y
        double bu = 0, bv = 0;
        if (b.contains("uv") && b["uv"].is_array() && b["uv"].size() >= 2) { bu = b["uv"][0].get<double>(); bv = b["uv"][1].get<double>(); }
        std::vector<std::string> cubeIds;
        if (b.contains("cubes") && b["cubes"].is_array()) {
            for (std::size_t ci = 0; ci < b["cubes"].size(); ++ci) {
                const auto& c = b["cubes"][ci];
                if (!c.is_object()) continue;
                json rawOrigin = vec3(c.value("origin", json::array({0,0,0})));
                json size = vec3(c.value("size", json::array({1,1,1})), 1.0);
                double ox = rawOrigin[0].get<double>(), oy = rawOrigin[1].get<double>(), oz = rawOrigin[2].get<double>();
                double sx = size[0].get<double>(), sy = size[1].get<double>(), sz = size[2].get<double>();
                // Exact Blockbench bedrock.js parseCube transform, then keep from <= to per axis
                // (Figura's cuboid reader assumes ordered bounds; to < from inverts face winding).
                double fx = -(ox + sx), fy = oy, fz = oz;
                double tx = fx + sx, ty = fy + sy, tz = fz + sz;
                json origin = {std::min(fx, tx), std::min(fy, ty), std::min(fz, tz)};
                json to = {std::max(fx, tx), std::max(fy, ty), std::max(fz, tz)};
                double inf = 0.0;
                if (c.contains("inflate") && c["inflate"].is_number()) inf = c["inflate"].get<double>();
                else if (b.contains("inflate") && b["inflate"].is_number()) inf = b["inflate"].get<double>();
                bool mirrorUv = false;
                if (c.contains("mirror") && c["mirror"].is_boolean()) mirrorUv = c["mirror"].get<bool>();
                else if (b.contains("mirror") && b["mirror"].is_boolean()) mirrorUv = b["mirror"].get<bool>();
                json rawCpiv = c.contains("pivot") ? vec3(c["pivot"]) : vec3(b.value("pivot", json::array({0,0,0})));
                rawCpiv[0] = -rawCpiv[0].get<double>();
                json cpiv = rawCpiv;
                std::string id = makeUuid(options.modelName + ":" + name + ":cube:" + std::to_string(ci));
                json cube = {
                    {"name", name + "_cube_" + std::to_string(ci)}, {"type", "cube"}, {"uuid", id},
                    {"box_uv", false}, {"rescale", false}, {"locked", false}, {"render_order", "default"},
                    {"from", origin}, {"to", to}, {"autouv", 0}, {"color", 0}, {"origin", cpiv},
                    {"rotation", [&] { json r = vec3(c.value("rotation", json::array({0,0,0}))); r[0] = -r[0].get<double>(); r[1] = -r[1].get<double>(); return r; }()},
                    {"inflate", inf},
                    {"mirror_uv", mirrorUv},
                    {"faces", makeCubeFaces(c.value("uv", json()), size[0].get<double>(), size[1].get<double>(), size[2].get<double>(), bu, bv, hasTex, mirrorUv)}
                };
                if (c.contains("rotation")) cube["axis"] = axisAngle(c["rotation"]);
                result.bbmodel["elements"].push_back(cube);
                cubeIds.push_back(id);
            }
        }
        boneGroups[name] = {
            {"name", name}, {"origin", piv}, {"rotation", rot}, {"uuid", makeUuid(options.modelName + ":bone:" + name)},
            {"visibility", true}, {"export", true}, {"children", cubeIds}
        };
        result.boneUuids[name] = boneGroups[name]["uuid"].get<std::string>();
        order.push_back(name);
        if (b.contains("parent") && b["parent"].is_string()) parentOf[name] = b["parent"].get<std::string>();
    }

    std::set<std::string> attached;
    std::function<json(const std::string&)> buildGroup = [&](const std::string& name) -> json {
        json g = boneGroups[name];
        attached.insert(name);
        for (const auto& child : order) {
            if (parentOf.count(child) && parentOf[child] == name && !attached.count(child))
                g["children"].push_back(buildGroup(child));
        }
        return g;
    };
    for (const auto& name : order) {
        if (parentOf.count(name) && !boneGroups.count(parentOf[name])) {
            result.diagnostics.push_back({Severity::Warning, "geometry", "bone '" + name + "' has unknown parent '" + parentOf[name] + "'; attached to root", {}, {}});
            parentOf.erase(name);
        }
    }
    for (const auto& name : order) {
        if (parentOf.count(name) == 0 && !attached.count(name)) result.bbmodel["outliner"].push_back(buildGroup(name));
    }
    // Cycle fallback: emit remaining unattached groups at root.
    for (const auto& name : order) if (!attached.count(name)) result.bbmodel["outliner"].push_back(buildGroup(name));

    // YSM renders held items on the RightHandLocator / LeftHandLocator locator groups with a local
    // translate(0, -0.0625, -0.1) block offset (-Y by 1px, -Z by 1.6px in 16px/block model units).
    // Figura's ItemInHandLayerMixin renders held items under parts whose ParentType resolves to
    // RightItemPivot / LeftItemPivot (prefix match on group name; isPivot=true, isSeparate=false).
    auto findGroupNode = [](auto& self, json& arr, const std::string& name) -> json* {
        for (auto& el : arr) {
            if (!el.is_object()) continue;
            if (el.value("name", std::string()) == name) return &el;
            if (el.contains("children") && el["children"].is_array()) {
                if (auto* r = self(self, el["children"], name)) return r;
            }
        }
        return nullptr;
    };
    auto addItemPivot = [&](const std::string& pivotName, const std::vector<std::string>& parentNames, const std::string& tag) {
        if (findGroupNode(findGroupNode, result.bbmodel["outliner"], pivotName)) return;
        json* parentNode = nullptr;
        for (const auto& pn : parentNames) {
            parentNode = findGroupNode(findGroupNode, result.bbmodel["outliner"], pn);
            if (parentNode) break;
        }
        if (!parentNode) return;
        json o = parentNode->value("origin", json::array({0, 0, 0}));
        if (!o.is_array() || o.size() < 3) o = {0, 0, 0};
        json origin = {o[0].get<double>(), o[1].get<double>() - 1.0, o[2].get<double>() - 1.6};
        parentNode->operator[]("children").push_back({
            {"name", pivotName}, {"origin", origin}, {"rotation", {0, 0, 0}},
            {"uuid", makeUuid(options.modelName + ":itempivot:" + tag)},
            {"visibility", true}, {"export", true}, {"children", json::array()}
        });
    };
    addItemPivot("RightItemPivot", {"RightHandLocator", "RightHand", "RightArm"}, "right");
    addItemPivot("LeftItemPivot", {"LeftHandLocator", "LeftHand", "LeftArm"}, "left");
    applyConversionFidelityTags(result.diagnostics);
    return result;
}

static bool isBinaryScaleExpr(const ExprPtr& e) {
    if (!e) return false;
    switch (e->kind) {
        case ExprKind::Number: return e->number == 0.0 || e->number == 1.0;
        case ExprKind::Identifier: return e->text == "true" || e->text == "false";
        case ExprKind::Unary:
            return e->text == "!" && !e->children.empty() &&
                   e->children[0]->kind != ExprKind::Assign && e->children[0]->kind != ExprKind::Block;
        case ExprKind::Binary:
            return e->text == "==" || e->text == "!=" || e->text == "<" || e->text == ">" ||
                   e->text == "<=" || e->text == ">=" || e->text == "&&" || e->text == "||";
        case ExprKind::Ternary:
            return e->children.size() == 3 && e->children[1]->kind != ExprKind::Block &&
                   e->children[2]->kind != ExprKind::Block &&
                   isBinaryScaleExpr(e->children[1]) && isBinaryScaleExpr(e->children[2]);
        default:
            return false;
    }
}

// Pure numeric/boolean constant trees (e.g. a literal "scale": 0.0 pose track in a sleep or
// blink animation) are animation-driven poses, NOT persistent visibility conditions: they only
// apply while that animation plays. Converting a constant 0 into a permanent setVisible(false)
// rule would hide the part unconditionally and clobber the original scale track, so only
// variable/query-dependent binary expressions qualify for static visibility bindings.
static bool isConstantScaleExpr(const ExprPtr& e) {
    if (!e) return false;
    switch (e->kind) {
        case ExprKind::Number: return true;
        case ExprKind::Identifier: return e->text == "true" || e->text == "false";
        case ExprKind::Unary:
            return e->children.size() == 1 && isConstantScaleExpr(e->children[0]);
        case ExprKind::Binary:
            if (e->children.size() != 2) return false;
            for (const auto& c : e->children) if (!isConstantScaleExpr(c)) return false;
            return true;
        case ExprKind::Ternary:
            if (e->children.size() != 3) return false;
            for (const auto& c : e->children) if (!isConstantScaleExpr(c)) return false;
            return true;
        default:
            return false;
    }
}

AnimationConversionResult GeometryConverter::convertAnimations(
    const std::vector<json>& animationRoots,
    const std::map<std::string, std::string>& boneUuids,
    bool strictMolang, int optLevel, std::vector<ScaleVisibilityBinding>* visOut, const json* outlinerForLocators) const {
    struct PendingVisScale { std::string boneUuid; std::string animUuid; std::string luaExpr; };
    std::vector<PendingVisScale> pendingVis;
    AnimationConversionResult result;
    // Pure locator groups (0 cubes in their whole subtree, e.g. hand item locators) have no geometry whose
    // size depends on bone scale. Their scale tracks are used for item visibility (0 hides, non-zero shows)
    // or pose blending (e.g. 1->1.5->2); letting non-unit scale reach the held-item pivot enlarges the item.
    // Quantize their scale keyframes to 0 / 1 so non-zero scale never magnifies held items while 0 still hides.
    std::set<std::string> pureLocatorBones;
    {
        std::function<bool(const json&, bool)> hasCubes = [&](const json& node, bool) -> bool {
            bool cubes = false;
            if (node.contains("children") && node["children"].is_array()) {
                for (const auto& ch : node["children"]) {
                    if (ch.is_string()) cubes = true;
                    else if (ch.is_object() && hasCubes(ch, false)) cubes = true;
                }
            }
            if (!cubes && node.value("name", std::string()).find("ItemPivot") == std::string::npos)
                pureLocatorBones.insert(node.value("name", std::string()));
            return cubes;
        };
        if (outlinerForLocators && outlinerForLocators->is_array())
            for (const auto& n : *outlinerForLocators) if (n.is_object()) hasCubes(n, false);
    }
    auto quantizeLocatorScale = [&](json& dp) {
        for (const char* axis : {"x", "y", "z"}) {
            if (!dp.contains(axis) || !dp[axis].is_string()) continue;
            std::string expr = dp[axis].get<std::string>();
            bool isNum = false; double num = 1.0;
            try {
                size_t pos = 0; num = std::stod(expr, &pos);
                while (pos < expr.size() && std::isspace(static_cast<unsigned char>(expr[pos]))) ++pos;
                isNum = (pos == expr.size());
            } catch (...) {}
            if (isNum) dp[axis] = std::string(std::abs(num) < 1e-4 ? "0" : "1");
            else dp[axis] = std::string("(math.abs((") + expr + ") or 1) < 0.0001 and 0 or 1)";
        }
    };
    QueryLayer queries(!strictMolang);
    SemanticOptions sem = queries.semanticOptions();
    sem.strictQueries = strictMolang;
    sem.strictMolang = strictMolang;
    LuaGenOptions lopts = queries.luaOptions();
    lopts.optLevel = optLevel;

    auto scalarLua = [&](const json& v, double fallback, const std::string& ctx) -> std::string {
        if (v.is_number()) {
            std::ostringstream os; os << v.get<double>(); return os.str();
        }
        if (v.is_string()) {
            std::string text = v.get<std::string>();
            // Recover from author typos like "0.0.05" in keyframe data without weakening
            // the Molang grammar itself: keep the valid numeric prefix and emit a warning.
            bool digitsOnly = !text.empty();
            int dots = 0; std::size_t secondDot = std::string::npos;
            for (std::size_t i = 0; i < text.size(); ++i) {
                char ch = text[i];
                if (ch == '.') { ++dots; if (dots == 2) secondDot = i; }
                else if (!(ch >= '0' && ch <= '9') && !(i == 0 && (ch == '-' || ch == '+'))) digitsOnly = false;
            }
            if (digitsOnly && dots == 2 && secondDot != std::string::npos) {
                std::string prefix = text.substr(0, secondDot);
                result.diagnostics.push_back({Severity::Warning, "animation.keyframe",
                    "repaired malformed numeric keyframe literal '" + text + "' to '" + prefix + "'", {}, {}});
                return prefix;
            }
            std::size_t plusEq = text.find("+=");
            if (plusEq != std::string::npos && text.find("+=", plusEq + 2) == std::string::npos) {
                std::string l = text.substr(0, plusEq), rr = text.substr(plusEq + 2);
                try {
                    std::size_t i1 = 0, i2 = 0;
                    double a = std::stod(l, &i1), b = std::stod(rr, &i2);
                    while (i1 < l.size() && std::isspace(static_cast<unsigned char>(l[i1]))) ++i1;
                    while (i2 < rr.size() && std::isspace(static_cast<unsigned char>(rr[i2]))) ++i2;
                    if (i1 == l.size() && i2 == rr.size()) {
                        std::ostringstream os; os << (a + b);
                        result.diagnostics.push_back({Severity::Warning, "animation.keyframe",
                            "repaired constant compound typo '" + text + "' as numeric addition", {}, {}});
                        return os.str();
                    }
                } catch (...) {}
            }
            bool isScale = ctx.size() >= 6 && ctx.compare(ctx.size() - 6, 6, ".scale") == 0;
            std::string trimmed = text;
            while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) trimmed.erase(trimmed.begin());
            while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) trimmed.pop_back();
            if (isScale && trimmed == "-") {
                result.diagnostics.push_back({Severity::Warning, "animation.keyframe",
                    "repaired placeholder '-' scale literal to 0 in " + ctx, {}, {}});
                return "0";
            }
            auto r = compileMolang(text, sem, lopts, MolangOutputMode::Expression);
            if (!r.ok()) {
                // Dirty keyframe literals must not abort the entire model conversion.
                for (auto d : r.diagnostics) {
                    d.severity = Severity::Warning; d.context = ctx;
                    result.diagnostics.push_back(d);
                }
                return std::to_string(fallback);
            }
            for (auto d : r.diagnostics) { d.context = ctx; result.diagnostics.push_back(d); }
            if (r.program.statements.size() == 1 && r.program.statements[0] &&
                r.program.statements[0]->kind == StmtKind::Expr) {
                double folded = 0.0;
                if (tryFoldConstExpr(r.program.statements[0]->rhs, folded)) {
                    std::ostringstream os; os << std::setprecision(15) << folded;
                    return os.str();
                }
            }
            // Figura kills the avatar's entire Lua runtime (owner.luaRuntime = null) on ANY unhandled keyframe
            // LuaError in Keyframe.evalCompile. Guard non-constant expressions with an internal pcall so a single
            // bad expression/value type falls back to its default instead of killing all controllers/render hooks.
            std::ostringstream fb; fb << std::setprecision(15) << fallback;
            return "(function() local __ok, __r = pcall(function() return (" + r.lua + ") end); if __ok and type(__r) == \"number\" then return __r end; return " + fb.str() + " end)()";
        }
        return std::to_string(fallback);
    };

    std::set<std::string> usedNames;
    for (const auto& root : animationRoots) {
        if (!root.is_object() || !root.contains("animations") || !root["animations"].is_object()) continue;
        for (auto ait = root["animations"].begin(); ait != root["animations"].end(); ++ait) {
            std::string fullName = ait.key();
            if (usedNames.count(fullName)) continue;
            usedNames.insert(fullName);
            const json& src = ait.value();
            std::string loop = "once"; // Bedrock default when loop is omitted is non-looping
            if (src.contains("loop")) {
                if (src["loop"].is_string()) {
                    std::string ls = src["loop"].get<std::string>();
                    loop = (ls == "hold_on_last_frame" || ls == "hold") ? "hold" : (ls == "play_once" || ls == "once" ? "once" : "loop");
                } else if (src["loop"].is_boolean() && src["loop"].get<bool>()) loop = "loop";
            }
            double maxTime = 0.0;
            double length = (src.contains("animation_length") && src["animation_length"].is_number()) ? src["animation_length"].get<double>() : 0.0;
            bool overridePrev = src.value("override_previous_animation", false);
            json anim = {{"uuid", makeUuid("anim:" + fullName)}, {"name", fullName}, {"loop", loop},
                         {"override", overridePrev}, {"length", length}, {"snapping", 24}, {"selected", false},
                         {"saved", true}, {"path", ""}, {"scope", 0}, {"animators", json::object()}};
            if (src.contains("blend_weight") && src["blend_weight"].is_string()) {
                anim["blend_weight"] = compileMolang(src["blend_weight"].get<std::string>(), sem, lopts).lua;
            }

            if (src.contains("bones") && src["bones"].is_object()) {
                for (auto bit = src["bones"].begin(); bit != src["bones"].end(); ++bit) {
                    std::string reqBone = bit.key();
                    std::string bone = reqBone;
                    if (!boneUuids.count(bone)) {
                        bone.clear();
                        std::string wantLower = lowerAscii(reqBone);
                        for (const auto& kv : boneUuids) if (lowerAscii(kv.first) == wantLower) { bone = kv.first; break; }
                    }
                    if (bone.empty() || !boneUuids.count(bone)) {
                        result.diagnostics.push_back({Severity::Warning, "animation", "animation '" + fullName + "' references unknown bone '" + reqBone + "'", {}, {}});
                        continue;
                    }
                    json keyframes = json::array();
                    const json& channels = bit.value();
                    bool scaleUniCand = false;
                    std::string scaleRawExpr;
                    for (const std::string channel : {std::string("rotation"), std::string("position"), std::string("scale")}) {
                        if (!channels.contains(channel)) continue;
                        const json& ch = channels[channel];
                        double def = channel == "scale" ? 1.0 : 0.0;
                        std::vector<std::pair<double, json>> points;
                        if (ch.is_array()) points.push_back({0.0, ch});
                        else if (ch.is_number() || ch.is_string()) points.push_back({0.0, ch}); // direct scalar/string channel (common for visibility scale)
                        else if (ch.is_object()) {
                            for (auto pit = ch.begin(); pit != ch.end(); ++pit) {
                                try { points.push_back({std::stod(pit.key()), pit.value()}); } catch (...) {}
                            }
                            std::sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                        }
                        if (ch.is_object() && ch.contains("vector")) { points.clear(); points.push_back({0.0, ch}); }
                        for (const auto& pt : points) {
                            if (pt.first > maxTime) maxTime = pt.first;
                            const json& val = pt.second;
                            json vec = val;
                            if (val.is_object() && val.contains("vector")) vec = val["vector"];
                            if (val.is_object() && val.contains("pre")) vec = val["pre"];
                            else if (val.is_object() && val.contains("post")) vec = val["post"];
                            // Figura V4 keyframes are consumed via animPosition(-x,y,z)/animRotation(-x,-y,z),
                            // which already maps raw Bedrock offsets into the mirrored static model space.
                            vec = vec3Value(vec, def);
                            if (channel == "scale" && optLevel >= 2 && points.size() == 1 &&
                                vec.is_array() && vec.size() == 3 && vec[0] == vec[1] && vec[1] == vec[2] &&
                                (!val.is_object() || (!val.contains("pre") && !val.contains("post")))) {
                                scaleUniCand = true;
                                scaleRawExpr = vec[0].is_string() ? vec[0].get<std::string>() : vec[0].dump();
                            }
                            json data = {
                                {"x", scalarLua(vec[0], def, fullName + "." + bone + "." + channel)},
                                {"y", scalarLua(vec[1], def, fullName + "." + bone + "." + channel)},
                                {"z", scalarLua(vec[2], def, fullName + "." + bone + "." + channel)}
                            };
                            std::string interp = (val.is_object() && val.value("lerp_mode", std::string("linear")) == "catmullrom") ? "catmullrom" : "linear";
                            json dataPoints = json::array({data});
                            if (val.is_object() && val.contains("pre") && val.contains("post")) {
                                json pv = vec3Value(val["post"], def);
                                dataPoints.push_back({{"x", scalarLua(pv[0], def, fullName + "." + bone + "." + channel)}, {"y", scalarLua(pv[1], def, fullName + "." + bone + "." + channel)}, {"z", scalarLua(pv[2], def, fullName + "." + bone + "." + channel)}});
                            }
                            if (channel == "scale" && pureLocatorBones.count(bone))
                                for (auto& dp : dataPoints) quantizeLocatorScale(dp);
                            keyframes.push_back({{"name", ""}, {"uuid", makeUuid(fullName + bone + channel + std::to_string(pt.first))},
                                                {"color", -1}, {"interpolation", interp}, {"catmullrom_interpolation", json::array()},
                                                {"time", pt.first}, {"data_points", dataPoints}, {"channel", channel}});
                        }
                    }
                    if (scaleUniCand) {
                        int scaleCount = 0;
                        json singleScaleKf;
                        for (const auto& k : keyframes) if (k.value("channel", std::string()) == "scale") { ++scaleCount; singleScaleKf = k; }
                        if (scaleCount == 1 && singleScaleKf.value("data_points", json::array()).size() == 1) {
                            auto sr = compileMolang(scaleRawExpr, sem, lopts, MolangOutputMode::Expression);
                            if (sr.ok() && sr.program.statements.size() == 1 && sr.program.statements[0] &&
                                sr.program.statements[0]->kind == StmtKind::Expr && isBinaryScaleExpr(sr.program.statements[0]->rhs) &&
                                !isConstantScaleExpr(sr.program.statements[0]->rhs)) {
                                pendingVis.push_back({boneUuids.at(bone), anim["uuid"].get<std::string>(), sr.lua});
                            }
                        }
                    }
                    if (!keyframes.empty())
                        anim["animators"][boneUuids.at(bone)] = {{"name", bone}, {"type", "bone"}, {"keyframes", keyframes}};
                }
            }
            // Bedrock `timeline` scripts -> Figura instruction keyframes under the "effects" animator.
            // Figura converts them to Animation:newCode(time, src) and executes them as Lua chunks.
            // Figura stores codeFrames in a Map<Float, LuaValue>, so multiple scripts at the same timestamp
            // MUST be combined into a single chunk (otherwise earlier scripts at that time get overwritten).
            std::map<double, std::string> chunksByTime;
            if (src.contains("timeline") && src["timeline"].is_object()) {
                std::map<double, std::vector<std::string>> rawByTime;
                for (auto tit = src["timeline"].begin(); tit != src["timeline"].end(); ++tit) {
                    double t = 0.0;
                    try {
                        std::size_t pos = 0;
                        t = std::stod(tit.key(), &pos);
                        if (pos != tit.key().size()) continue;
                    } catch (...) { continue; }
                    if (t < 0) continue;
                    if (t > maxTime) maxTime = t;
                    auto& bucket = rawByTime[t];
                    if (tit.value().is_array()) {
                        for (const auto& x : tit.value()) if (x.is_string()) bucket.push_back(x.get<std::string>());
                    } else if (tit.value().is_string()) {
                        bucket.push_back(tit.value().get<std::string>());
                    }
                }
                for (const auto& entry : rawByTime) {
                    double t = entry.first;
                    const auto& items = entry.second;
                    std::size_t totalChars = 0, maxOne = 0;
                    for (const auto& s : items) { totalChars += s.size(); maxOne = std::max(maxOne, s.size()); }
                    // Auto-generated physics solvers (e.g. ribbonphy) pack tens of thousands of statements
                    // into one tick. Emitting them as a single Lua chunk blows Figura's 4096-instruction budget
                    // (killing luaRuntime for every non-literal keyframe) and exceeds NBT's 32767-byte string cap.
                    // Skip the WHOLE timestamp (never half a physics step) when oversized.
                    if (items.size() > 150 || totalChars > 6000 || maxOne > 5000) {
                        result.diagnostics.push_back({Severity::Warning, "animation.timeline",
                            "skipped oversized timeline step (model runtime protection): " + fullName + "@" + std::to_string(t) +
                            " scripts=" + std::to_string(items.size()) + " chars=" + std::to_string(totalChars), {}, {}});
                        continue;
                    }
                    std::string combined;
                    std::size_t lineCount = 0;
                    bool anyUserLoop = false;
                    std::function<bool(const StmtPtr&)> stLoop;
                    std::function<bool(const ExprPtr&)> exLoop;
                    exLoop = [&](const ExprPtr& e) -> bool {
                        if (!e) return false;
                        if (e->kind == ExprKind::Call && !e->children.empty() && e->children[0]->kind == ExprKind::Identifier &&
                            (e->children[0]->text == "loop" || e->children[0]->text == "for_each")) return true;
                        for (const auto& ch : e->children) if (exLoop(ch)) return true;
                        for (const auto& st : e->body) if (stLoop(st)) return true;
                        return false;
                    };
                    stLoop = [&](const StmtPtr& st) -> bool { return st && (exLoop(st->lhs) || exLoop(st->rhs)); };
                    for (const auto& raw : items) {
                        std::string trimmed = raw;
                        while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) trimmed.erase(trimmed.begin());
                        while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) trimmed.pop_back();
                        if (trimmed.empty()) continue;
                        std::string ctx = fullName + ".timeline@" + std::to_string(t);
                        if (trimmed[0] == '/') {
                            result.diagnostics.push_back({Severity::Warning, "animation.timeline",
                                "skipped slash command timeline script: " + trimmed.substr(0, 80), {}, {}});
                            continue;
                        }
                        auto sr = compileMolang(trimmed, sem, lopts, MolangOutputMode::StatementBlock);
                        if (!sr.ok()) {
                            for (auto d : sr.diagnostics) { d.severity = Severity::Warning; d.context = ctx; result.diagnostics.push_back(d); }
                            result.diagnostics.push_back({Severity::Warning, "animation.timeline",
                                "omitted unsupported timeline script: " + trimmed.substr(0, 80), {}, {}});
                            continue;
                        }
                        for (auto d : sr.diagnostics) { d.severity = Severity::Warning; d.context = ctx; result.diagnostics.push_back(d); }
                        for (const auto& pst : sr.program.statements) if (stLoop(pst)) anyUserLoop = true;
                        LuaGenerator gen(lopts);
                        if (!combined.empty()) { combined += "\n"; ++lineCount; }
                        std::string chunk = gen.generateChunk(sr.program);
                        for (char ch : chunk) if (ch == '\n') ++lineCount;
                        combined += chunk;
                    }
                    std::string body = "local v = _G.v or {}; local t = {}; local __fn = _G.__fn or {}\nlocal __tl_ok = pcall(function()\n" + combined + "\nend)\n";
                    bool hasLoop = anyUserLoop || body.find("while ") != std::string::npos || body.find("repeat") != std::string::npos;
                    if (!combined.empty() && (body.size() > 8000 || lineCount > 200 || hasLoop)) {
                        result.diagnostics.push_back({Severity::Warning, "animation.timeline",
                            "skipped oversized/looping timeline chunk (model runtime protection): " + fullName + "@" +
                            std::to_string(t) + " bytes=" + std::to_string(body.size()), {}, {}});
                        continue;
                    }
                    if (!combined.empty()) chunksByTime[t] = body;
                }
            }
            if (src.contains("sound_effects") && src["sound_effects"].is_object()) {
                    for (auto sit = src["sound_effects"].begin(); sit != src["sound_effects"].end(); ++sit) {
                        double st = 0.0;
                        try { std::size_t pos = 0; st = std::stod(sit.key(), &pos); if (pos != sit.key().size()) continue; } catch (...) { continue; }
                        if (st < 0) continue;
                        std::vector<std::string> sndNames;
                        auto collectSnd = [&](const json& sv) {
                            if (!sv.is_object()) return;
                            if (sv.contains("effect") && sv["effect"].is_string()) sndNames.push_back(sv["effect"].get<std::string>());
                            else if (sv.contains("name") && sv["name"].is_string()) sndNames.push_back(sv["name"].get<std::string>());
                        };
                        if (sit.value().is_array()) { for (const auto& sv : sit.value()) collectSnd(sv); }
                        else { collectSnd(sit.value()); }
                        for (const auto& sn : sndNames) {
                            std::string cleanSnd;
                            for (unsigned char ch : sn) if (std::isalnum(ch) || ch == ':' || ch == '_' || ch == '.' || ch == '/' || ch == '-') cleanSnd.push_back(static_cast<char>(ch));
                            if (cleanSnd.empty()) continue;
                            std::string sl = "pcall(function() sounds:playSound(\"" + cleanSnd + "\", player:getPos(), 1, 1) end)\n";
                            auto itB = chunksByTime.find(st);
                            if (itB != chunksByTime.end()) itB->second += sl;
                            else chunksByTime[st] = "local v = _G.v or {}; local t = {}; local __fn = _G.__fn or {}\n" + sl;
                            if (st > maxTime) maxTime = st;
                        }
                    }
                }
                if (!chunksByTime.empty()) {
                    json fxKeyframes = json::array();
                    int fi = 0;
                    for (const auto& kv : chunksByTime) {
                        // Bind locals inside the chunk: v writes go to the shared _G.v table; t and __fn
                        // have safe per-script defaults just like controller on_entry/on_exit blocks.
                        fxKeyframes.push_back({
                            {"name", ""}, {"uuid", makeUuid(fullName + ":timeline:" + std::to_string(fi++))},
                            {"channel", "timeline"}, {"interpolation", "step"}, {"time", kv.first},
                            {"data_points", json::array({json{{"script", kv.second}}})}
                        });
                    }
                    anim["animators"]["effects"] = {{"name", "effects"}, {"type", "effect"}, {"keyframes", fxKeyframes}};
                }
            if (!src.contains("animation_length") || !src["animation_length"].is_number() || length <= 0.0) {
                anim["length"] = maxTime > 0.0 ? maxTime : 1.0; // avoid 0-length loop/NaN on static scale override tracks
            }
            result.animations.push_back(anim);
            std::string shortName = fullName.substr(fullName.find_last_of('.') == std::string::npos ? 0 : fullName.find_last_of('.') + 1);
            result.shortToFull.emplace(shortName, fullName);
            result.shortToFull.emplace(fullName, fullName);
        }
    }
    if (visOut != nullptr && !pendingVis.empty()) {
        std::map<std::string, int> countByBone;
        for (const auto& p : pendingVis) countByBone[p.boneUuid]++;
        std::map<std::string, size_t> animIdxByUuid;
        for (size_t i = 0; i < result.animations.size(); ++i) animIdxByUuid[result.animations[i].value("uuid", std::string())] = i;
        std::set<std::string> seen;
        for (const auto& p : pendingVis) {
            if (countByBone[p.boneUuid] != 1 || !seen.insert(p.boneUuid).second) continue;
            auto ait = animIdxByUuid.find(p.animUuid);
            if (ait == animIdxByUuid.end()) continue;
            json& anims = result.animations[ait->second]["animators"][p.boneUuid]["keyframes"];
            bool replaced = false;
            for (auto& k : anims) {
                if (k.value("channel", std::string()) == "scale" && k.value("data_points", json::array()).size() == 1) {
                    k["data_points"] = json::array({json{{"x", 1}, {"y", 1}, {"z", 1}}});
                    replaced = true;
                    break;
                }
            }
            if (replaced) visOut->push_back({p.boneUuid, p.luaExpr});
        }
    }
    applyConversionFidelityTags(result.diagnostics);
    return result;
}

// Exported wrapper around the internal bounded FFmpeg transcode helper for optional metadata icons.
std::vector<unsigned char> transcodeAssetToPng(const std::filesystem::path& input, const std::string& ffmpegExe) {
    return transcodeToPng(input, ffmpegExe);
}


void scaleFiguraBbmodel(json& bbmodel, double factor) {
    scaleFiguraBbmodelAxes(bbmodel, factor, factor, factor);
}

void scaleFiguraBbmodelAxes(json& bbmodel, double sx, double sy, double sz) {
    if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz) || sx <= 0.0 || sy <= 0.0 || sz <= 0.0) return;
    if (sx == 1.0 && sy == 1.0 && sz == 1.0) return;
    auto scaleCoords = [sx, sy, sz](json& arr) {
        if (!arr.is_array()) return;
        const double fs[3] = {sx, sy, sz};
        for (size_t i = 0; i < arr.size() && i < 3; ++i) if (arr[i].is_number()) arr[i] = arr[i].get<double>() * fs[i];
    };
    auto scaleScalar = [](json& slot, double factor) {
        if (factor == 1.0) return;
        if (slot.is_number()) { slot = slot.get<double>() * factor; return; }
        if (!slot.is_string()) return;
        const std::string s = slot.get<std::string>();
        char* end = nullptr;
        const double d = std::strtod(s.c_str(), &end);
        if (end && end != s.c_str() && *end == '\0' && std::isfinite(d)) {
            slot = d * factor;
            return;
        }
        std::ostringstream os;
        os << std::setprecision(15) << factor;
        slot = "(" + s + ")*" + os.str();
    };

    if (bbmodel.contains("elements") && bbmodel["elements"].is_array()) {
        for (auto& e : bbmodel["elements"]) {
            if (!e.is_object()) continue;
            for (const char* k : {"from", "to", "origin"}) {
                if (e.contains(k)) scaleCoords(e[k]);
            }
            if (e.contains("inflate") && e["inflate"].is_number()) e["inflate"] = e["inflate"].get<double>() * sx;
        }
    }
    std::function<void(json&)> walkGroup = [&](json& node) {
        if (!node.is_object()) return;
        if (node.contains("origin")) scaleCoords(node["origin"]);
        if (node.contains("children") && node["children"].is_array())
            for (auto& ch : node["children"]) walkGroup(ch);
    };
    if (bbmodel.contains("outliner") && bbmodel["outliner"].is_array())
        for (auto& g : bbmodel["outliner"]) walkGroup(g);

    if (bbmodel.contains("animations") && bbmodel["animations"].is_array()) {
        for (auto& a : bbmodel["animations"]) {
            if (!a.is_object() || !a.contains("animators") || !a["animators"].is_object()) continue;
            for (auto& anim : a["animators"]) {
                if (!anim.is_object() || !anim.contains("keyframes") || !anim["keyframes"].is_array()) continue;
                for (auto& kf : anim["keyframes"]) {
                    if (!kf.is_object() || kf.value("channel", std::string()) != "position") continue;
                    if (!kf.contains("data_points") || !kf["data_points"].is_array()) continue;
                    for (auto& dp : kf["data_points"]) {
                        if (!dp.is_object()) continue;
                        const std::pair<const char*, double> axes[3] = {{"x", sx}, {"y", sy}, {"z", sz}};
                        for (const auto& pa : axes) if (dp.contains(pa.first)) scaleScalar(dp[pa.first], pa.second);
                    }
                }
            }
        }
    }
}

} // namespace ysm2f
