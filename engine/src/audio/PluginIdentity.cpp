#include "audio/PluginIdentity.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <array>
#include <string_view>
#include <vector>

#pragma comment(lib, "Normaliz.lib")

namespace xleth::plugin_identity
{
namespace
{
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

    bool isCombiningMark(wchar_t c)
    {
        return (c >= 0x0300 && c <= 0x036F) || (c >= 0x1AB0 && c <= 0x1AFF)
            || (c >= 0x1DC0 && c <= 0x1DFF) || (c >= 0x20D0 && c <= 0x20FF)
            || (c >= 0xFE20 && c <= 0xFE2F);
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

        std::vector<WORD> types(s.size() + 1, 0);
        if (!s.empty())
            GetStringTypeW(CT_CTYPE1, s.data(), (int)s.size(), types.data());

        std::vector<std::wstring> out;
        std::wstring cur;
        for (size_t i = 0; i < s.size(); ++i)
        {
            const bool alnum = (types[i] & (C1_ALPHA | C1_DIGIT)) != 0;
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
