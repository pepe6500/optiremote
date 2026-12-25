#include "HostClient.h"
#include "../core/Wake.h"
#include "Json.h"
#include <cstdio>

namespace viewer {
namespace {

constexpr size_t kMaxReply = 4 * 1024 * 1024, kMaxRequest = kMaxReply;
constexpr char kKeyCookie[] = "tr_direct", kMarkCookie[] = "tr_device";

std::string systemMessage(DWORD code) {
    if (code == ERROR_WINHTTP_SECURE_FAILURE) return "TLS certificate is not trusted";
    wchar_t text[256]{};
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             GetModuleHandleW(L"winhttp.dll"), code, 0, text, 256, nullptr);
    while (n && (text[n - 1] == L'\n' || text[n - 1] == L'\r')) --n;
    return n ? narrow({text, n}) : "error " + std::to_string(code);
}

void wipe(std::string& s) { SecureZeroMemory(s.data(), s.size()); s.clear(); }
void wipe(std::wstring& s) { SecureZeroMemory(s.data(), s.size() * sizeof(wchar_t)); s.clear(); }

// The host's list of devices shows this name.
std::string computerName() {
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = ARRAYSIZE(name);
    return GetComputerNameW(name, &n) ? narrow({name, n}) : std::string();
}

} // namespace

std::string narrow(std::wstring_view s) {
    if (s.empty()) return {};
    std::string out(size_t(WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()), nullptr, nullptr);
    return out;
}

std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    std::wstring out(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()));
    return out;
}

std::string jsonString(std::string_view text) {
    std::string out;
    out.reserve(text.size() * 6 + 2); // never reallocates, so a secret leaves no copy behind
    out += '"';
    for (char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (uint8_t(c) < 0x20) { char u[8]; snprintf(u, sizeof(u), "\\u%04x", c); out += u; }
        else out += c;
    }
    return out += '"';
}

HostClient::HostClient(Address address) : address_(std::move(address)) {
    // No proxy: a code for the local network must not pass through one, and MagicDNS names mean nothing to it.
    session_.reset(WinHttpOpen(L"OptiRemoteViewer", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0));
    if (!session_) return;
    WinHttpSetTimeouts(session_.get(), 5000, 5000, 10000, 20000);
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(session_.get(), WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof(never));
    connection_.reset(WinHttpConnect(session_.get(), widen(address_.host).c_str(), INTERNET_PORT(address_.port), 0));
}

const std::string& HostClient::cookie(const char* name) const {
    static const std::string none;
    const auto at = cookies_.find(name);
    return at == cookies_.end() ? none : at->second;
}
const std::string& HostClient::key() const { return cookie(kKeyCookie); }
const std::string& HostClient::deviceMark() const { return cookie(kMarkCookie); }

void HostClient::setKey(std::string key) {
    if (key.empty()) cookies_.erase(kKeyCookie);
    else cookies_[kKeyCookie] = std::move(key);
}

void HostClient::showDeviceMark(std::string mark) {
    const bool ours = mark.size() == 64 && mark.find_first_not_of("0123456789abcdef") == mark.npos;
    if (ours && deviceMark().empty()) cookies_[kMarkCookie] = std::move(mark);
}

// Every request goes to one host, so a name and a value are all there is to know about a cookie.
void HostClient::keepCookies(HINTERNET request) {
    for (DWORD index = 0;;) {
        wchar_t text[2048];
        DWORD size = sizeof(text);
        if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX, text, &size, &index)) {
            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER) { ++index; continue; } // no cookie of a host is that long
            return;
        }
        const std::string line = narrow({text, size / sizeof(wchar_t)});
        const std::string pair = line.substr(0, line.find(';'));
        const size_t equals = pair.find('=');
        if (equals == std::string::npos || !equals) continue;
        const std::string name = pair.substr(0, equals), value = pair.substr(equals + 1);
        if (value.empty() || line.find("Max-Age=0") != std::string::npos) cookies_.erase(name);
        else cookies_[name] = value;
    }
}

HostClient::Reply HostClient::request(const wchar_t* method, const std::string& path, const std::string* body) {
    Reply reply;
    auto failed = [&] { reply.status = 0; reply.error = systemMessage(GetLastError()); return reply; };
    if (!connection_) return failed();
    Handle r(WinHttpOpenRequest(connection_.get(), method, widen(path).c_str(), nullptr, WINHTTP_NO_REFERER,
                                WINHTTP_DEFAULT_ACCEPT_TYPES, address_.https ? WINHTTP_FLAG_SECURE : 0));
    if (!r) return failed();
    DWORD byHand = WINHTTP_DISABLE_COOKIES; // so that a kept key can be sent and a new one read
    if (!WinHttpSetOption(r.get(), WINHTTP_OPTION_DISABLE_FEATURE, &byHand, sizeof(byHand))) return failed();
    std::wstring headers = L"Cache-Control: no-store\r\nOrigin: " + widen(address_.origin()) + L"\r\n";
    if (!cookies_.empty()) {
        headers += L"Cookie: ";
        const wchar_t* between = L"";
        for (const auto& [name, value] : cookies_) { headers += between + widen(name) + L'=' + widen(value); between = L"; "; }
        headers += L"\r\n";
    }
    if (body) headers += L"Content-Type: application/json\r\n";
    const DWORD size = body ? DWORD(body->size()) : 0;
    if (!WinHttpSendRequest(r.get(), headers.c_str(), DWORD(headers.size()), body ? const_cast<char*>(body->data()) : nullptr, size, size, 0) ||
        !WinHttpReceiveResponse(r.get(), nullptr))
        return failed();
    DWORD value = 0, length = sizeof(value);
    WinHttpQueryHeaders(r.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &value, &length, nullptr);
    reply.status = int(value);
    keepCookies(r.get());
    length = sizeof(value);
    if (WinHttpQueryHeaders(r.get(), WINHTTP_QUERY_RETRY_AFTER | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &value, &length, nullptr)) reply.retryAfter = int(value);
    for (;;) {
        DWORD n = 0;
        char chunk[8192];
        if (!WinHttpReadData(r.get(), chunk, sizeof(chunk), &n)) return failed();
        if (!n) break;
        if (reply.body.size() + n > kMaxReply) { SetLastError(ERROR_INVALID_DATA); return failed(); }
        reply.body.append(chunk, n);
    }
    return reply;
}

HostClient::Result HostClient::failure(const Reply& reply, std::string& detail) const {
    if (!reply.status) { detail = reply.error; return Result::Unreachable; }
    const auto doc = tv::JsonDoc::parse(reply.body);
    const auto root = doc.root();
    detail = root.isObject() ? root.str("error") : std::string();
    if (detail.empty()) detail = "HTTP " + std::to_string(reply.status);
    const std::string code = root.isObject() ? root.str("code") : std::string();
    if (code == "code-paused") return Result::Paused;
    if (reply.status == 429) {
        if (reply.retryAfter) detail += " (" + std::to_string(reply.retryAfter) + " s)";
        return Result::Limited;
    }
    if (reply.status != 401) return Result::Refused;
    return code == "password-required" ? Result::NeedPassword : code == "password-not-set" ? Result::PasswordNotSet : Result::NeedCode;
}

namespace {

RemoteDisplay readDisplay(tv::JsonVal v) {
    RemoteDisplay d;
    d.id = v.str("id");
    d.name = v.str("name", d.id);
    d.width = v.i32("pixelWidth");
    d.height = v.i32("pixelHeight");
    d.refreshRate = v.num("refreshRate");
    d.primary = v.boolean("primary");
    d.isVirtual = v.boolean("isVirtual");
    d.canRestore = v.boolean("canRestore");
    return d;
}

std::string displayPath(const std::string& id) {
    std::string path = "/api/displays/";
    for (const char c : id) {
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) { path += c; continue; }
        char hex[4];
        std::snprintf(hex, sizeof(hex), "%%%02X", static_cast<unsigned char>(c));
        path += hex;
    }
    return path;
}

} // namespace

HostClient::Result HostClient::status(RemoteStatus& out, std::string& detail) {
    const Reply reply = request(L"GET", "/api/status", nullptr);
    if (reply.status != 200) return failure(reply, detail);
    const auto doc = tv::JsonDoc::parse(reply.body);
    if (!doc.isObject() || !doc["displays"].isArray()) { detail = "Unexpected response"; return Result::Refused; }
    out = {};
    out.name = doc.root().str("name");
    out.speaker = doc.root().boolean("speaker");
    out.displayModes = doc.root().boolean("displayModes");
    out.virtualDisplays = doc.root().boolean("virtualDisplays");
    out.virtualDriver = doc.root().boolean("virtualDisplayDriverInstalled");
    doc["codecs"].forEachArray([&](tv::JsonVal v) { out.h265 |= v.str() == "H265"; });
    doc["displays"].forEachArray([&](tv::JsonVal v) {
        RemoteDisplay d = readDisplay(v);
        if (!d.id.empty()) out.displays.push_back(std::move(d));
    });
    out.lan = readLan(doc["lan"]);
    return Result::Ok;
}

HostClient::Result HostClient::login(Result needed, std::wstring& secret, std::string& detail) {
    const bool password = needed == Result::NeedPassword;
    if (password && !address_.https && !address_.loopback()) {
        wipe(secret);
        detail = "A password is only sent over HTTPS";
        return Result::Refused;
    }
    std::wstring normal = secret;
    if (password) { // the page sends composed characters, and the host stored a password typed that way
        const int n = NormalizeString(NormalizationC, secret.data(), int(secret.size()), nullptr, 0);
        if (n > 0) {
            std::wstring composed(size_t(n), L'\0');
            const int used = NormalizeString(NormalizationC, secret.data(), int(secret.size()), composed.data(), n);
            if (used > 0) { composed.resize(size_t(used)); wipe(normal); normal = std::move(composed); }
        }
    }
    wipe(secret);
    std::string text = narrow(normal);
    wipe(normal);
    std::string quoted = jsonString(text);
    wipe(text);
    std::string body;
    const std::string device = password ? std::string() : ",\"device\":" + jsonString(computerName());
    body.reserve(quoted.size() + device.size() + 16); // as above: no copies
    body = password ? "{\"password\":" : "{\"token\":";
    body += quoted;
    body += device;
    body += '}';
    wipe(quoted);
    const Reply reply = request(L"POST", password ? "/api/auth/password" : "/api/auth", &body);
    wipe(body);
    if (reply.status >= 200 && reply.status < 300) return Result::Ok;
    const Result result = failure(reply, detail);
    return reply.status == 401 || reply.status == 403 ? Result::Wrong : result;
}

HostClient::Result HostClient::offer(const std::string& json, std::string& sessionId, std::string& sdp, std::string& detail) {
    const Reply reply = request(L"POST", "/api/offer", &json);
    if (reply.status != 200) return failure(reply, detail);
    const auto doc = tv::JsonDoc::parse(reply.body);
    if (doc.isObject()) { sessionId = doc.root().str("sessionID"); sdp = doc.root().str("sdp"); }
    if (!sessionId.empty() && !sdp.empty()) return Result::Ok;
    detail = "Unexpected response";
    return Result::Refused;
}

void HostClient::end(const std::string& sessionId) {
    if (!sessionId.empty()) request(L"DELETE", "/api/sessions/" + sessionId, nullptr);
}

std::unique_ptr<HostClient> HostClient::another(int milliseconds) const {
    auto other = std::make_unique<HostClient>(address_);
    other->cookies_ = cookies_;
    if (other->session_) WinHttpSetTimeouts(other->session_.get(), 5000, 5000, 5000, milliseconds);
    return other;
}

int HostClient::offerSound(const std::string& sessionId, const std::string& sdp, std::string& answer) {
    const std::string body = "{\"sdp\":" + jsonString(sdp) + "}";
    const Reply reply = request(L"POST", "/api/sessions/" + sessionId + "/audio", &body);
    const auto doc = tv::JsonDoc::parse(reply.body);
    if (doc.isObject()) answer = doc.root().str("sdp");
    return reply.status;
}

int HostClient::changeStream(const std::string& sessionId, const std::string& json) {
    return request(L"POST", "/api/sessions/" + sessionId + "/stream", &json).status;
}

int HostClient::setSpeaker(const std::string& sessionId, bool on) {
    const std::string body = on ? "{\"on\":true}" : "{\"on\":false}";
    return request(L"POST", "/api/sessions/" + sessionId + "/speaker", &body).status;
}

int HostClient::displaySizes(const std::string& displayId, std::vector<Size>& sizes) {
    const Reply reply = request(L"GET", displayPath(displayId) + "/modes", nullptr);
    sizes.clear();
    if (reply.status != 200) return reply.status;
    const auto doc = tv::JsonDoc::parse(reply.body);
    if (doc.isArray()) doc.root().forEachArray([&](tv::JsonVal v) {
        const Size size{v.i32("width"), v.i32("height")};
        if (size.width > 0 && size.height > 0) sizes.push_back(size);
    });
    return reply.status;
}

int HostClient::resizeDisplay(const std::string& displayId, const std::string& sessionId, Size size, RemoteDisplay& now, bool& reconnect) {
    const std::string body = (size == Size{} ? std::string("{\"restore\":true") : "{\"width\":" + std::to_string(size.width) + ",\"height\":" + std::to_string(size.height)) +
                             ",\"sessionID\":" + jsonString(sessionId) + "}";
    const Reply reply = request(L"POST", displayPath(displayId) + "/mode", &body);
    if (reply.status != 200) return reply.status;
    const auto doc = tv::JsonDoc::parse(reply.body);
    if (!doc.isObject()) return 0;
    now = readDisplay(doc.root());
    reconnect = doc.root().boolean("reconnectRequired");
    return now.id.empty() ? 0 : reply.status;
}

int HostClient::addVirtualDisplay(Size size, RemoteDisplay& added) {
    const std::string body = "{\"width\":" + std::to_string(size.width) + ",\"height\":" + std::to_string(size.height) + "}";
    const Reply reply = request(L"POST", "/api/displays", &body);
    if (reply.status != 200) return reply.status;
    const auto doc = tv::JsonDoc::parse(reply.body);
    if (doc.isObject()) added = readDisplay(doc.root());
    return added.id.empty() ? 0 : reply.status;
}

int HostClient::removeVirtualDisplay(const std::string& displayId) {
    return request(L"DELETE", displayPath(displayId), nullptr).status;
}

int HostClient::clipboard(std::string& text) {
    const Reply reply = request(L"GET", "/api/clipboard", nullptr);
    if (reply.status != 200) return reply.status;
    const auto doc = tv::JsonDoc::parse(reply.body);
    text = doc.isObject() ? doc.root().str("text") : std::string();
    return reply.status;
}

int HostClient::setClipboard(const std::string& text) {
    std::string body;
    body.reserve(text.size() * 6 + 16);
    body = "{\"text\":";
    body += jsonString(text);
    body += '}';
    return text.size() > kMaxClipboard || body.size() > kMaxRequest ? 413 : request(L"POST", "/api/clipboard", &body).status;
}

} // namespace viewer
