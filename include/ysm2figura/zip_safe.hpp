// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

// Resource-bounded, fail-fast ZIP extraction shared by avatar/.cpmproject/MPM importers.
// - Wide-character FILE* open on Windows (Unicode/Chinese archive paths work regardless of ANSI CP).
// - Limits: max file count, max entries, max single uncompressed size, max total uncompressed size,
//   compression-ratio anomaly ceiling (above a size floor), filename & path component length limits.
// - Rejects embedded NUL, absolute/drive paths and ".." traversal components in entry names.
// - Stops IMMEDIATELY on any stat/extraction/limit failure and returns an EMPTY map (no partial results).

#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include "common.hpp"

#include "miniz.h"

namespace ysm2f {

struct ZipLimits {
    std::size_t maxFiles = 4096;                     // maximum non-directory entries extracted
    std::size_t maxEntries = 8192;                   // maximum central-directory entries scanned
    std::uint64_t maxSingleFileBytes = 256ull << 20;  // 256 MiB max uncompressed size per file
    std::uint64_t maxTotalUncompBytes = 512ull << 20; // 512 MiB max total uncompressed payload
    std::size_t maxPathBytes = 1024;                 // maximum UTF-8 entry path byte length
    std::size_t maxComponentBytes = 255;             // maximum UTF-8 path segment byte length
    double maxCompressionRatio = 200.0;              // uncompressed/compressed ceiling above floor
    std::uint64_t ratioMinUncompBytes = 4ull << 20;   // ratio check applies from 4 MiB uncompressed up
};

namespace detail {

inline bool validateZipEntryName(std::string& name, const ZipLimits& lim, std::string& err) {
    if (name.find('\0') != std::string::npos) { err = "zip entry name contains embedded NUL byte"; return false; }
    std::replace(name.begin(), name.end(), '\\', '/');
    if (name.empty()) { err = "zip entry has empty name"; return false; }
    if (name.size() > lim.maxPathBytes) {
        err = "zip entry path length exceeds limit (" + std::to_string(lim.maxPathBytes) + "): '" + name.substr(0, 64) + "...'";
        return false;
    }
    if (name.front() == '/' || (name.size() >= 2 && std::isalpha(static_cast<unsigned char>(name[0])) && name[1] == ':')) {
        err = "zip entry uses absolute or drive-letter path: '" + name + "'";
        return false;
    }
    if (name.back() == '/') return true; // directory marker validated below by segment loop
    std::size_t start = 0;
    while (start <= name.size()) {
        std::size_t slash = name.find('/', start);
        std::string comp = name.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (comp.empty() && slash == std::string::npos) break;
        if (comp.empty() || comp == "..") {
            err = "zip entry path has empty or '..' traversal segment: '" + name + "'";
            return false;
        }
        if (comp.size() > lim.maxComponentBytes) {
            err = "zip entry filename segment exceeds length limit (" + std::to_string(lim.maxComponentBytes) + "): '" + comp.substr(0, 40) + "...'";
            return false;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

struct ZipWriteCtx {
    unsigned char* data = nullptr;
    std::uint64_t expected = 0;
    std::uint64_t maxEnd = 0;
    bool overflow = false;
};

inline size_t zipWriteCb(void* opaque, mz_uint64 file_ofs, const void* pBuf, size_t n) {
    auto* c = static_cast<ZipWriteCtx*>(opaque);
    if (c->overflow) return 0;
    if (file_ofs > c->expected || static_cast<std::uint64_t>(n) > c->expected - file_ofs) {
        c->overflow = true;
        return 0;
    }
    if (n > 0) {
        if (!c->data || !pBuf) { c->overflow = true; return 0; }
        std::memcpy(c->data + static_cast<std::size_t>(file_ofs), pBuf, n);
    }
    const std::uint64_t end = file_ofs + static_cast<std::uint64_t>(n);
    if (end > c->maxEnd) c->maxEnd = end;
    return n;
}

} // namespace detail

inline std::map<std::string, std::vector<unsigned char>> readZipAllFilesSafe(
        const std::filesystem::path& zipPath, std::string& err, const ZipLimits& lim = ZipLimits{}) {
    std::map<std::string, std::vector<unsigned char>> files;
    err.clear();

    std::FILE* fp = nullptr;
#ifdef _WIN32
    // Use wide-character open so non-ANSI (e.g. Chinese) archive paths work on Windows.
    fp = _wfopen(zipPath.c_str(), L"rb");
#else
    const std::string narrow = pathToUtf8(zipPath);
    fp = std::fopen(narrow.c_str(), "rb");
#endif
    if (!fp) {
        err = "failed to open zip archive: " + pathToUtf8(zipPath);
        return files;
    }

    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_cfile(&zip, fp, 0, 0)) {
        err = "failed to initialize zip reader (corrupt or unsupported archive): " + pathToUtf8(zipPath);
        mz_zip_reader_end(&zip);
        std::fclose(fp);
        return files;
    }

    auto abort = [&](const std::string& msg) -> std::map<std::string, std::vector<unsigned char>> {
        err = msg;
        mz_zip_reader_end(&zip);
        std::fclose(fp);
        return {};
    };

    const mz_uint n = mz_zip_reader_get_num_files(&zip);
    if (static_cast<std::uint64_t>(n) > lim.maxEntries)
        return abort("zip entry count exceeds limit (" + std::to_string(n) + " > " + std::to_string(lim.maxEntries) + ")");

    std::size_t fileCount = 0;
    std::uint64_t totalUncomp = 0;
    for (mz_uint i = 0; i < n; ++i) {
        mz_uint fsz = mz_zip_reader_get_filename(&zip, i, nullptr, 0);
        if (fsz == 0) return abort("zip entry has no readable filename at index " + std::to_string(i));
        if (static_cast<std::uint64_t>(fsz) > static_cast<std::uint64_t>(lim.maxPathBytes) + 1ull)
            return abort("zip entry path length exceeds limit (" + std::to_string(lim.maxPathBytes) + ") at index " + std::to_string(i));
        std::string name(fsz, '\0');
        mz_zip_reader_get_filename(&zip, i, name.data(), fsz);
        if (!name.empty() && name.back() == '\0') name.pop_back();
        if (!detail::validateZipEntryName(name, lim, err)) {
            std::string msg = "unsafe zip entry name: " + err;
            return abort(msg);
        }
        const bool isDir = !name.empty() && name.back() == '/';
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) return abort("failed to read zip entry stat at index " + std::to_string(i));
        if (isDir || st.m_is_directory) continue;

        ++fileCount;
        if (fileCount > lim.maxFiles)
            return abort("zip file count exceeds maximum (" + std::to_string(lim.maxFiles) + ")");

        const std::uint64_t usz = st.m_uncomp_size;
        const std::uint64_t csz = st.m_comp_size;
        if (usz > lim.maxSingleFileBytes)
            return abort("zip single file exceeds uncompressed size limit: '" + name + "' (" + std::to_string(usz) + " > " + std::to_string(lim.maxSingleFileBytes) + " bytes)");
        if (usz > lim.maxTotalUncompBytes - totalUncomp)
            return abort("zip total uncompressed size exceeds limit (" + std::to_string(lim.maxTotalUncompBytes) + " bytes) at entry '" + name + "'");

        if (usz >= lim.ratioMinUncompBytes) {
            if (csz == 0 || static_cast<double>(usz) / static_cast<double>(csz) > lim.maxCompressionRatio)
                return abort("zip compression ratio anomaly detected on '" + name + "' (uncompressed=" + std::to_string(usz) +
                             ", compressed=" + std::to_string(csz) + ", max ratio=" + std::to_string(lim.maxCompressionRatio) + ")");
        }

        // Stream directly into ONE preallocated vector sized usz (already charged to total budget):
        // no miniz heap buffer + vector copy duplication, and move-emplace into map without copying.
        std::vector<unsigned char> buf;
        try { buf.resize(static_cast<std::size_t>(usz)); }
        catch (const std::exception&) { return abort("out of memory allocating buffer for zip entry: '" + name + "'"); }
        detail::ZipWriteCtx wctx{buf.empty() ? nullptr : buf.data(), usz, 0, false};
        const mz_bool okExtract = mz_zip_reader_extract_to_callback(&zip, i, detail::zipWriteCb, &wctx, 0);
        if (!okExtract || wctx.overflow || wctx.maxEnd != usz)
            return abort("zip entry decompression failed (encrypted, unsupported or corrupt): '" + name + "'");
        totalUncomp += usz;
        try {
            files.insert_or_assign(std::move(name), std::move(buf));
        } catch (const std::exception&) {
            return abort("out of memory storing zip entry into map");
        }
    }

    mz_zip_reader_end(&zip);
    std::fclose(fp);
    return files;
}

} // namespace ysm2f
