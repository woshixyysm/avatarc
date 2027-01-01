// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

// Unified output layer for all on-disk artifacts (text, JSON, binary).
// Every write performs:
//   1) parent directory creation (with error check);
//   2) temporary file open in the SAME directory;
//   3) full data write check;
//   4) explicit flush() with stream-state check;
//   5) close() with final stream-state check;
// then commits via rename to the destination (backing up an existing destination
// and rolling back if replacement fails), removing temp files on any failure.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>
#include "common.hpp"

namespace ysm2f {
namespace out {

inline bool fail(const std::filesystem::path& path, const std::string& stage,
                 const std::string& msg, std::vector<Diagnostic>* diags) {
    if (diags) {
        Diagnostic d;
        d.severity = Severity::Error;
        d.stage = stage.empty() ? "output" : stage;
        d.message = msg;
        d.file = pathToUtf8(path);
        diags->push_back(std::move(d));
    }
    return false;
}

inline std::filesystem::path siblingTempPath(const std::filesystem::path& path, const char* tag) {
    static std::atomic<unsigned long long> seq{0};
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    std::filesystem::path tmp = path;
    tmp += tag;
    tmp += std::to_string(static_cast<unsigned long long>(ticks)).c_str();
    tmp += "_";
    tmp += std::to_string(seq.fetch_add(1)).c_str();
    return tmp;
}

inline bool prepareParent(const std::filesystem::path& path, std::string& why) {
    if (path.empty() || path.filename().empty()) { why = "invalid or empty output path"; return false; }
    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) { why = "cannot create output directory: " + ec.message(); return false; }
        if (!std::filesystem::is_directory(parent, ec) || ec) { why = "output parent is not a directory"; return false; }
    }
    return true;
}

// Atomically commits a fully-written temp file onto path. Falls back to a
// backup-and-rename dance on platforms where rename cannot overwrite in place.
inline bool commitTemp(const std::filesystem::path& tmp, const std::filesystem::path& path, std::string& why) {
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (!ec) return true;

    // Destination may already exist on platforms without replace-rename.
    if (!std::filesystem::exists(path, ec)) {
        why = "cannot rename temporary file into place: " + ec.message();
        return false;
    }
    const auto bak = siblingTempPath(path, ".bak.");
    std::error_code bec;
    std::filesystem::rename(path, bak, bec);
    if (bec) {
        why = "cannot back up existing destination for replacement: " + bec.message();
        return false;
    }
    std::error_code ec2;
    std::filesystem::rename(tmp, path, ec2);
    if (ec2) {
        std::error_code rec;
        std::filesystem::rename(bak, path, rec); // roll back old destination
        why = "cannot commit temporary file into place (rolled back): " + ec2.message();
        return false;
    }
    std::error_code delEc;
    std::filesystem::remove(bak, delEc);
    return true;
}

inline bool writeBytes(const std::filesystem::path& path, const void* data, std::size_t size,
                       std::vector<Diagnostic>* diags = nullptr, const std::string& stage = "output") {
    std::string why;
    if (!prepareParent(path, why)) return fail(path, stage, why, diags);
    if (size > 0 && !data) return fail(path, stage, "null data buffer for non-empty output", diags);

    const auto tmp = siblingTempPath(path, ".tmp.");
    auto failClean = [&](const std::string& msg) {
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        return fail(path, stage, msg, diags);
    };

    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return failClean("cannot open temporary output file");
        if (size > 0) f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!f) { f.close(); return failClean("cannot write output data (short write)"); }
        f.flush();
        if (!f) { f.close(); return failClean("cannot flush temporary output stream"); }
        f.close();
        if (!f || f.fail()) return failClean("final stream state failed after closing output file");
    }

    if (!commitTemp(tmp, path, why)) return failClean(why);
    return true;
}

inline bool writeBytes(const std::filesystem::path& path, const std::vector<unsigned char>& bytes,
                       std::vector<Diagnostic>* diags = nullptr, const std::string& stage = "output") {
    return writeBytes(path, bytes.data(), bytes.size(), diags, stage);
}

inline bool writeText(const std::filesystem::path& path, std::string_view content,
                      std::vector<Diagnostic>* diags = nullptr, const std::string& stage = "output") {
    return writeBytes(path, content.data(), content.size(), diags, stage);
}

inline bool writeJson(const std::filesystem::path& path, const json& j, int indent = -1,
                      std::vector<Diagnostic>* diags = nullptr, const std::string& stage = "output") {
    return writeText(path, j.dump(indent), diags, stage);
}

} // namespace out
} // namespace ysm2f
