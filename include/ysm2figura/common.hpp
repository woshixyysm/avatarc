// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>
#include "json.hpp"

namespace ysm2f {

using json = nlohmann::json;

inline std::string pathToUtf8(const std::filesystem::path& p) {
#if defined(__cpp_char8_t)
    auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
#else
    return p.u8string();
#endif
}

inline std::filesystem::path utf8Path(const std::string& s) {
#if defined(__cpp_char8_t)
    auto u = std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return std::filesystem::path(u);
#else
    return std::filesystem::u8path(s.begin(), s.end());
#endif
}

struct SourcePos {
    std::size_t line = 1;
    std::size_t column = 1;
    std::size_t offset = 0;
};

enum class Severity { Warning, Error };

// Structured conversion fidelity tiers:
//  Exact: fully expressible in target semantics; Preserved: restored/retained via sidecar;
//  Approximate: semantically approximated by a target construct; Lossy: behavior/data explicitly dropped.
enum class ConversionFidelity { Exact, Preserved, Approximate, Lossy };

inline const char* conversionFidelityName(ConversionFidelity f) {
    switch (f) {
        case ConversionFidelity::Exact: return "exact";
        case ConversionFidelity::Preserved: return "preserved";
        case ConversionFidelity::Approximate: return "approximate";
        case ConversionFidelity::Lossy: return "lossy";
    }
    return "exact";
}

struct Diagnostic {
    Severity severity = Severity::Error;
    std::string stage;
    std::string message;
    SourcePos pos{};
    std::string context;
    std::string file;     // optional source file path for file-scoped diagnostics
    std::string resource; // optional logical resource (controller.state, animation, function name)
    ConversionFidelity fidelity = ConversionFidelity::Exact;

    std::string format() const {
        std::ostringstream os;
        os << (severity == Severity::Error ? "error" : "warning") << " [" << stage << "] ";
        const std::string loc = !file.empty() ? file : context;
        if (!loc.empty()) os << loc << ":";
        os << pos.line << ":" << pos.column << ": ";
        if (!resource.empty() && resource != context && resource != file) os << resource << ": ";
        os << message;
        if (fidelity != ConversionFidelity::Exact) os << " [fidelity=" << conversionFidelityName(fidelity) << "]";
        return os.str();
    }
};

// Idempotently classifies known translation diagnostics into Exact / Preserved / Approximate / Lossy.
inline void applyConversionFidelityTags(std::vector<Diagnostic>& diags) {
    for (auto& d : diags) {
        if (d.fidelity != ConversionFidelity::Exact) continue;
        const std::string& st = d.stage;
        const std::string& m = d.message;
        if (st == "figura2ysm.keyframe" || st == "figura2ysm.lua") d.fidelity = ConversionFidelity::Lossy;
        else if (st == "figura2ysm.timeline") d.fidelity = ConversionFidelity::Approximate;
        else if (st == "figura2ysm" && m.find("synthesized ") != std::string::npos) d.fidelity = ConversionFidelity::Approximate;
        else if (st == "figura2ysm" && m.find("preserve") != std::string::npos) d.fidelity = ConversionFidelity::Preserved;
        else if (st == "animation.timeline" && (m.find("skipped") != std::string::npos || m.find("omitted") != std::string::npos)) d.fidelity = ConversionFidelity::Lossy;
        else if (st == "to_bedrock" && (m.find("missing or not embedded") != std::string::npos || m.find("not extracted") != std::string::npos)) d.fidelity = ConversionFidelity::Lossy;
        else if (st == "molang.semantic" && m.find("Actor Reference '") != std::string::npos && m.find("->") != std::string::npos) d.fidelity = ConversionFidelity::Approximate;
    }
}

inline std::string luaQuote(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    // Three-digit decimal escape \ddd: unambiguous even when next byte is a digit.
                    const char* dec = "0123456789";
                    out += "\\";
                    out += dec[(c / 100) % 10];
                    out += dec[(c / 10) % 10];
                    out += dec[c % 10];
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += "\"";
    return out;
}

inline std::string luaIdentifier(const std::string& raw) {
    std::string s;
    for (char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') s += c;
        else {
            s += '_';
            const char* hex = "0123456789abcdef";
            s += hex[(static_cast<unsigned char>(c) >> 4) & 15];
            s += hex[static_cast<unsigned char>(c) & 15];
        }
    }
    if (s.empty() || (s[0] >= '0' && s[0] <= '9')) s = "_" + s;
    return s;
}

inline void tagDiagnostics(std::vector<Diagnostic>& diags, const std::string& file, const std::string& resource = "") {
    for (auto& d : diags) {
        if (!file.empty() && d.file.empty()) d.file = file;
        if (!resource.empty() && d.resource.empty()) d.resource = resource;
    }
}

inline bool hasErrors(const std::vector<Diagnostic>& diags) {
    for (const auto& d : diags) if (d.severity == Severity::Error) return true;
    return false;
}

} // namespace ysm2f
