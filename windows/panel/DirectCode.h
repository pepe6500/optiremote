#pragma once
#include <string>
#include <string_view>

namespace panel {
// Returns the 6-character access code at the end of a ".../t/<code>" share link, or empty.
inline std::wstring directCodeFromShareUrl(std::wstring_view url) {
    size_t pos = url.rfind(L"/t/");
    if (pos == std::wstring_view::npos)
        pos = url.rfind(L"/T/");
    if (pos == std::wstring_view::npos)
        return {};
    auto code = url.substr(pos + 3);
    code = code.substr(0, code.find_first_of(L"/?#"));
    if (code.size() != 6)
        return {};
    for (wchar_t ch : code) {
        if (!((ch >= L'0' && ch <= L'9') || (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z')))
            return {};
    }
    return std::wstring(code);
}
} // namespace panel
