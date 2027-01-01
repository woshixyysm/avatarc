// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

// Shared component-wise path containment helpers (symlink-aware via weakly_canonical).

#include <filesystem>
#include <cwctype>
#include <cctype>
#include "common.hpp"

namespace ysm2f {

inline bool pathComponentEqual(const std::filesystem::path& a, const std::filesystem::path& b) {
#ifdef _WIN32
    const auto sa = a.native(), sb = b.native();
    if (sa.size() != sb.size()) return false;
    for (std::size_t i = 0; i < sa.size(); ++i) if (std::towlower(sa[i]) != std::towlower(sb[i])) return false;
    return true;
#else
    return a.native() == b.native();
#endif
}

// Component-by-component containment (never string prefix). Resolves symlinks in all
// existing path prefixes through weakly_canonical, catching symlink escapes outside root.
// Fail-closed weak canonicalization: any filesystem error (permissions, IO, invalid prefix)
// rejects the path instead of falling back to a lexical path that may traverse unresolved symlinks.
inline bool canonicalPathStrict(const std::filesystem::path& p, std::filesystem::path& out) {
    if (p.empty()) return false;
    std::error_code ec;
    auto c = std::filesystem::weakly_canonical(p, ec);
    if (ec || c.empty()) return false;
    out = c;
    return true;
}

inline bool componentsWithin(const std::filesystem::path& r, const std::filesystem::path& c) {
    auto rit = r.begin(), rend = r.end();
    auto cit = c.begin(), cend = c.end();
    for (; rit != rend; ++rit, ++cit) {
        if (cit == cend || !pathComponentEqual(*rit, *cit)) return false;
    }
    return true;
}

inline bool isPathWithin(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    std::filesystem::path r, c;
    if (!canonicalPathStrict(root, r) || !canonicalPathStrict(candidate, c)) return false;
    return componentsWithin(r, c);
}

// Resolves candidate to its canonical path and verifies containment under canonical root.
// Callers should open outCanonical (not the unresolved lexical path) to narrow TOCTOU windows.
inline bool containedCanonicalPath(const std::filesystem::path& root, const std::filesystem::path& candidate,
                                   std::filesystem::path& outCanonical) {
    std::filesystem::path r, c;
    if (!canonicalPathStrict(root, r) || !canonicalPathStrict(candidate, c)) return false;
    if (!componentsWithin(r, c)) return false;
    outCanonical = c;
    return true;
}

// Shared relative-resource lexical policy: non-empty, no NUL, bounded length, not absolute/drive,
// no '..' segments, no segment >255 bytes. Does NOT by itself prove symlink containment.
inline bool isSafeRelativeResourcePath(const std::string& rel) {
    if (rel.empty() || rel.size() > 1024 || rel.find('\0') != std::string::npos) return false;
    std::string norm = rel;
    for (char& ch : norm) if (ch == '\\') ch = '/';
    if (norm.front() == '/' || (norm.size() >= 2 && std::isalpha(static_cast<unsigned char>(norm[0])) && norm[1] == ':'))
        return false;
    for (std::size_t s = 0; s <= norm.size();) {
        std::size_t e = norm.find('/', s);
        if (e == std::string::npos) e = norm.size();
        const std::string seg = norm.substr(s, e - s);
        if (seg == "..") return false;
        if (seg.size() > 255) return false;
        if (e == norm.size()) break;
        s = e + 1;
    }
    return true;
}

} // namespace ysm2f
