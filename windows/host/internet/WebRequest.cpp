#include "WebRequest.h"
#include "I18n.h"
#include <windows.h>
#include <winhttp.h>
#include <algorithm>

namespace tv::internet {
namespace {
constexpr size_t kMaxAnswer = 512 * 1024;

struct Handle {
    HINTERNET h = nullptr;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
    operator HINTERNET() const { return h; }
};
std::string failed(const char* step) { return std::string(step) + " (" + std::to_string(GetLastError()) + ")"; }

void readHeaders(HINTERNET request, WebReply& reply) {
    DWORD size = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, nullptr, &size, nullptr);
    if (!size || size > 128 * 1024) return;
    std::wstring raw(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, raw.data(), &size, nullptr)) return;
    raw.resize(size / sizeof(wchar_t));
    const std::string text = i18n::toUtf8(raw);
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find("\r\n", at);
        if (end == text.npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 2;
        const size_t colon = line.find(':');
        if (colon == line.npos) continue;
        std::string name = line.substr(0, colon);
        for (auto& c : name) if (c >= 'A' && c <= 'Z') c += 32;
        const size_t value = line.find_first_not_of(" \t", colon + 1);
        reply.headers[name] = value == line.npos ? std::string{} : line.substr(value);
    }
}
} // namespace

WebReply fetchWeb(const WebCall& call, const std::function<bool()>& cancelled) {
    WebReply reply;
    const auto stop = [&] { return cancelled && cancelled(); };
    const std::wstring url = i18n::toWide(call.url);
    URL_COMPONENTS parts{sizeof(parts)};
    wchar_t host[256]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = ARRAYSIZE(host);
    parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) {
        reply.failure = "Only https addresses are allowed";
        return reply;
    }
    const std::wstring target = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) +
                                std::wstring(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    // No proxy: one of these answers has to see the address this connection really comes from.
    Handle session{WinHttpOpen(L"OptiRemote", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0)};
    if (!session) { reply.failure = failed("Could not start a request"); return reply; }
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
    }
    WinHttpSetTimeouts(session, 10000, 10000, 10000, 20000);
    Handle connection{WinHttpConnect(session, host, parts.nPort, 0)};
    Handle request{connection ? WinHttpOpenRequest(connection, i18n::toWide(call.method).c_str(), target.c_str(), nullptr,
                                                   nullptr, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                              : nullptr};
    if (!request) { reply.failure = failed("Could not start a request"); return reply; }
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));
    std::wstring headers;
    for (const auto& [name, value] : call.headers) headers += i18n::toWide(name) + L": " + i18n::toWide(value) + L"\r\n";
    if (!headers.empty()) WinHttpAddRequestHeaders(request, headers.c_str(), DWORD(-1), WINHTTP_ADDREQ_FLAG_ADD);
    if (stop()) { reply.failure = "Cancelled"; return reply; }
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            call.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(call.body.data()),
                            DWORD(call.body.size()), DWORD(call.body.size()), 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        reply.failure = failed("The server could not be reached");
        return reply;
    }
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
    readHeaders(request, reply);
    char buffer[8192];
    for (DWORD got = 0;;) {
        if (stop()) { reply.failure = "Cancelled"; return reply; }
        if (!WinHttpReadData(request, buffer, sizeof(buffer), &got)) { reply.failure = failed("The answer was cut off"); return reply; }
        if (!got) break;
        if (reply.body.size() + got > kMaxAnswer) { reply.failure = "The answer is too long"; return reply; }
        reply.body.append(buffer, got);
    }
    reply.status = int(status);
    return reply;
}
} // namespace tv::internet
