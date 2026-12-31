#pragma once
// The short key in every whole-source proxy, poster and thumbnail name (issue #26):
//   <stem>.<key>.preview.720p.h264.mov   <stem>.<key>.xlposter.jpg   <stem>.<key>.t5.xlposter.jpg
// Before it, two sources named clip.mp4 in different folders shared one proxy and
// showed each other's pictures. The key is FNV-1a over the file NAME, size and
// modified time, not the full path: moving a project to another drive must not
// rebuild every proxy. Header-only so the model-only build (RegenerableFiles and
// its test) can use it without the decoder.
//
// kGeneratedVersion is part of the key and of the region proxy names. Raise it when
// existing generated pictures are wrong and must be rebuilt: the old files stop
// matching, so they are rebuilt from their source, and cleanup treats them like any
// stale-key file. Version 2: colours (files before it do not say BT.601 or BT.709).

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

namespace xleth::project {

inline constexpr unsigned char kGeneratedVersion  = 2;
inline constexpr const char*   kRegionProxyTag    = ".v2";   // <regionId>.v2.h264.mov | <regionId>.v2.mxf

// Six lowercase hex digits, or "" when the source cannot be read (offline).
inline std::string sourceProxyKey(const std::string& utf8Path)
{
    namespace fs = std::filesystem;
    std::uintmax_t size = 0;
    long long mtime = 0;
    try {
        const fs::path p(std::u8string(utf8Path.begin(), utf8Path.end()));
        std::error_code ec;
        size = fs::file_size(p, ec);
        if (ec) return {};
        const auto t = fs::last_write_time(p, ec);
        if (ec) return {};
        mtime = static_cast<long long>(t.time_since_epoch().count());
    } catch (const std::exception&) {
        return {};   // a path that is not valid UTF-8
    }
    std::uint32_t h = 2166136261u;
    auto mix = [&](const void* data, std::size_t n) {
        const auto* b = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 16777619u; }
    };
    const auto slash = utf8Path.find_last_of("/\\");
    const std::string name = slash == std::string::npos ? utf8Path : utf8Path.substr(slash + 1);
    const std::uint64_t sz = size;
    mix(name.data(), name.size());
    mix(&sz, sizeof sz);
    mix(&mtime, sizeof mtime);
    mix(&kGeneratedVersion, sizeof kGeneratedVersion);
    char buf[8];
    std::snprintf(buf, sizeof buf, "%06x", static_cast<unsigned>(h & 0xFFFFFFu));
    return buf;
}

inline bool isSourceProxyKey(const std::string& s, std::size_t at)
{
    if (s.size() < at + 6) return false;
    for (std::size_t i = at; i < at + 6; ++i) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

} // namespace xleth::project
