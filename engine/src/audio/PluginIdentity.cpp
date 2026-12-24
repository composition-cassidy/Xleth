#include "audio/PluginIdentity.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <utf8proc.h>
#endif

#include <array>
#include <cstdlib>
#include <string_view>
#include <vector>

#ifdef _WIN32
#pragma comment(lib, "Normaliz.lib")
#endif

namespace xleth::plugin_identity
{
namespace
{
#ifdef _WIN32
    std::wstring utf8ToWide(const std::string& s)
    {
        if (s.empty())
            return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
        if (n <= 0)
            return {};
        std::wstring out((size_t)n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
        return out;
    }

    std::string wideToUtf8(const std::wstring& w)
    {
        if (w.empty())
            return {};
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(),
                                          nullptr, 0, nullptr, nullptr);
        if (n <= 0)
            return {};
        std::string out((size_t)n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n, nullptr, nullptr);
        return out;
    }

    std::wstring nfkd(const std::wstring& in)
    {
        if (in.empty())
            return {};
        // NormalizeString's size estimate can be too small; retry with the
        // size it reports (documented pattern).
        int size = NormalizeString(NormalizationKD, in.data(), (int)in.size(), nullptr, 0);
        for (int attempt = 0; attempt < 4 && size > 0; ++attempt)
        {
            std::wstring out((size_t)size, L'\0');
            const int got = NormalizeString(NormalizationKD, in.data(), (int)in.size(),
                                            out.data(), size);
            if (got > 0)
            {
                out.resize((size_t)got);
                return out;
            }
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
                break;
            size = -got;
        }
        return in; // invalid input: keep it un-normalised rather than lose it
    }

    std::wstring lower(const std::wstring& in)
    {
        if (in.empty())
            return {};
        const int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, in.data(),
                                    (int)in.size(), nullptr, 0, nullptr, nullptr, 0);
        if (n <= 0)
            return in;
        std::wstring out((size_t)n, L'\0');
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, in.data(), (int)in.size(),
                      out.data(), n, nullptr, nullptr, 0);
        return out;
    }
#else
    // wchar_t is a whole code point here, so each step works per character.
    std::wstring utf8ToWide(const std::string& s)
    {
        std::wstring out;
        const auto* p = reinterpret_cast<const utf8proc_uint8_t*>(s.data());
        for (utf8proc_ssize_t left = (utf8proc_ssize_t)s.size(); left > 0;)
        {
            utf8proc_int32_t cp = 0;
            utf8proc_ssize_t n = utf8proc_iterate(p, left, &cp);
            if (n <= 0) { cp = 0xFFFD; n = 1; }   // malformed byte, as MultiByteToWideChar does
            out.push_back((wchar_t)cp);
            p += n;
            left -= n;
        }
        return out;
    }

    std::string wideToUtf8(const std::wstring& w)
    {
        std::string out;
        for (const wchar_t c : w)
        {
            utf8proc_uint8_t buf[4];
            const auto n = utf8proc_encode_char((utf8proc_int32_t)c, buf);
            out.append(reinterpret_cast<const char*>(buf), (size_t)n);
        }
        return out;
    }

    std::wstring nfkd(const std::wstring& in)
    {
        const std::string utf8 = wideToUtf8(in);
        utf8proc_uint8_t* mapped = nullptr;
        const auto n = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(utf8.data()),
                                    (utf8proc_ssize_t)utf8.size(), &mapped,
                                    (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_DECOMPOSE | UTF8PROC_COMPAT));
        if (n < 0)
            return in;
        const std::string out(reinterpret_cast<const char*>(mapped), (size_t)n);
        std::free(mapped);
        return utf8ToWide(out);
    }

    std::wstring lower(const std::wstring& in)
    {
        std::wstring out = in;
        for (auto& c : out)
            c = (wchar_t)utf8proc_tolower((utf8proc_int32_t)c);
        return out;
    }

    // \p{L} or \p{N}, as in familyKey.js.
    bool isAlnum(wchar_t c)
    {
        const auto cat = utf8proc_category((utf8proc_int32_t)c);
        return cat >= UTF8PROC_CATEGORY_LU && cat <= UTF8PROC_CATEGORY_NO
            && cat != UTF8PROC_CATEGORY_MN && cat != UTF8PROC_CATEGORY_MC && cat != UTF8PROC_CATEGORY_ME;
    }
#endif

    bool isCombiningMark(wchar_t c)
    {
        return (c >= 0x0300 && c <= 0x036F) || (c >= 0x1AB0 && c <= 0x1AFF)
            || (c >= 0x1DC0 && c <= 0x1DFF) || (c >= 0x20D0 && c <= 0x20FF)
            || (c >= 0xFE20 && c <= 0xFE2F);
    }

    // Steps 1-2: NFKD, drop marks, lower-case, (vendor: drop '.'), split on
    // non-alphanumerics.
    std::vector<std::wstring> words(const std::string& utf8, bool dropDots)
    {
        std::wstring s = nfkd(utf8ToWide(utf8));
        std::wstring kept;
        kept.reserve(s.size());
        for (wchar_t c : s)
            if (!isCombiningMark(c) && !(dropDots && c == L'.'))
                kept.push_back(c);
        s = lower(kept);

#ifdef _WIN32
        std::vector<WORD> types(s.size() + 1, 0);
        if (!s.empty())
            GetStringTypeW(CT_CTYPE1, s.data(), (int)s.size(), types.data());
        const auto alnumAt = [&](size_t i) { return (types[i] & (C1_ALPHA | C1_DIGIT)) != 0; };
#else
        const auto alnumAt = [&](size_t i) { return isAlnum(s[i]); };
#endif

        std::vector<std::wstring> out;
        std::wstring cur;
        for (size_t i = 0; i < s.size(); ++i)
        {
            const bool alnum = alnumAt(i);
            if (alnum)
                cur.push_back(s[i]);
            else if (!cur.empty())
            {
                out.push_back(cur);
                cur.clear();
            }
        }
        if (!cur.empty())
            out.push_back(cur);
        return out;
    }

    template <size_t N>
    bool contains(const std::array<std::wstring_view, N>& set, const std::wstring& w)
    {
        for (const auto& s : set)
            if (s == w)
                return true;
        return false;
    }

    constexpr std::array<std::wstring_view, 6> kFormatWords{
        L"vst3", L"vst2", L"vst", L"clap", L"x64", L"64bit" };
    constexpr std::array<std::wstring_view, 12> kCorporateWords{
        L"llc", L"inc", L"ltd", L"gmbh", L"co", L"corp", L"sa", L"ab", L"oy", L"bv", L"srl", L"pty" };

    // Step 3 (+4 for vendors): drop trailing tokens, never the last word.
    void stripTrailing(std::vector<std::wstring>& w, bool vendor)
    {
        for (bool changed = true; changed && w.size() > 1;)
        {
            changed = false;
            if (contains(kFormatWords, w.back())
                || (vendor && contains(kCorporateWords, w.back())))
            {
                w.pop_back();
                changed = true;
            }
            else if (w.size() > 2 && w.back() == L"bit" && w[w.size() - 2] == L"64")
            {
                w.pop_back();
                w.pop_back();
                changed = true;
            }
        }
    }

    std::string join(const std::vector<std::wstring>& w)
    {
        std::wstring out;
        for (const auto& s : w)
            out += s;
        return wideToUtf8(out);
    }
}

std::string normaliseName(const std::string& utf8)
{
    auto w = words(utf8, /*dropDots=*/false);
    stripTrailing(w, /*vendor=*/false);
    return join(w);
}

std::string normaliseVendor(const std::string& utf8)
{
    auto w = words(utf8, /*dropDots=*/true);
    stripTrailing(w, /*vendor=*/true);
    return join(w);
}

std::string familyKey(const std::string& vendorUtf8, const std::string& nameUtf8)
{
    return normaliseVendor(vendorUtf8) + "::" + normaliseName(nameUtf8);
}
}
