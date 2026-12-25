#include <winsock2.h>
#include "InternetGate.h"
#include "DnsProvider.h"
#include "KeyVault.h"
#include <algorithm>
#include <ctime>

namespace tv::internet {
using host_detail::Req;
using host_detail::Res;
namespace {
constexpr const char* kAnyAddress = "internet";   // A phone changes its address often, so sign-ins hang on the token alone.
constexpr size_t kSignInBody = 4096;
constexpr DWORD kStrangerAnswerMs = 30000;
constexpr const char* kDeviceCookie = "tr_device";
constexpr int64_t kDeviceSeconds = 180 * 24 * 60 * 60;
constexpr size_t kDevices = 32, kChecksAtOnce = 12, kHeard = 64;
constexpr uint64_t kHeardMs = 7ull * 24 * 60 * 60 * 1000;
constexpr const char* kCookieFlags = "; HttpOnly; Secure; SameSite=Strict; Path=/";

std::string callerId(std::string_view token) { return "internet:" + toHex(sha256(token)).substr(0, 32); }

std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 32;
    return s;
}

std::string cookie(const Req& r, std::string_view name) {
    const std::string header = r.get_header_value("Cookie");
    for (size_t at = 0; at < header.size();) {
        size_t end = header.find(';', at);
        if (end == header.npos) end = header.size();
        std::string_view part = std::string_view(header).substr(at, end - at);
        while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
        if (part.size() > name.size() && part.starts_with(name) && part[name.size()] == '=')
            return std::string(part.substr(name.size() + 1));
        at = end + 1;
    }
    return {};
}

// What the sign-in screen is made of. The page itself carries nothing about this PC until someone has signed in.
bool isSignInPage(const std::string& path) {
    if (path == "/" || path == "/index.html" || path == "/viewer.webmanifest") return true;
    const std::string_view p(path);
    if (p.starts_with("/display/")) return true;
    const bool translation = p.starts_with("/i18n/") && p.ends_with(".json");
    const std::string_view name = p.substr(translation ? 6 : 1);
    if (name.empty() || name.find('/') != name.npos) return false;
    return translation || name.ends_with(".js") || name.ends_with(".css") || name.ends_with(".svg") || name.ends_with(".png");
}

// Settings of this PC. They answer only to the PC itself, never to anyone out there, signed in or not.
bool isForThisPcOnly(const std::string& path) {
    for (std::string_view own : {"/api/password", "/api/direct", "/api/settings", "/api/peers", "/api/internet",
                                 "/api/auth", "/api/wake", "/api/update/check"})
        if (path == own) return true;
    return path.starts_with("/t/") || path.starts_with("/T/");
}
} // namespace

std::string maskAddress(const std::string& address) {
    const auto cut = address.find_last_of(".:");
    return cut == address.npos ? std::string("?") : address.substr(0, cut + 1) + "*";
}

int LoginLimit::retryAfter(const Who& who, uint64_t now) const {
    size_t brief = 0, own = 0, total = 0;
    uint64_t wait = 0, ownClear = 0, totalClear = 0, stretchClear = 0;
    // Newest first: the n-th newest failure is the one that has to grow old enough.
    for (auto it = failures_.rbegin(); it != failures_.rend(); ++it) {
        const uint64_t age = now - it->at;
        if (age >= kLongMs) break;
        if (it->who == who) {
            if (age < kShortMs && ++brief == kPerShort) wait = std::max(wait, kShortMs - age);
            if (++own == 1) ownClear = kLongMs - age;
            if (own == kPerLong) wait = std::max(wait, kLongMs - age);
        }
        if (it->who.device) continue;
        ++total;
        if (total == kTotal) totalClear = kLongMs - age;
        if (total == kTotal + kFirstTries) stretchClear = kLongMs - age;
    }
    // Over the total, either the total has to come down or this address must have no failure left.
    if (!who.device) wait = std::max(wait, std::min(totalClear, std::max(ownClear, stretchClear)));
    return int((wait + 999) / 1000);
}
void LoginLimit::failed(const Who& who, uint64_t now) {
    failures_.push_back({who, now});
    while (!failures_.empty() && (now - failures_.front().at >= kLongMs || failures_.size() > 1024)) failures_.pop_front();
}
void LoginLimit::succeeded(const Who& who) {
    std::erase_if(failures_, [&](const Failure& f) { return f.who == who; });
}
bool LoginLimit::allHeldUp(uint64_t now) const {
    return size_t(std::count_if(failures_.begin(), failures_.end(),
                                [&](const Failure& f) { return !f.who.device && now - f.at < kLongMs; })) >= kTotal;
}

http::Limits Gate::limits() const {
    http::Limits limits;
    limits.headerBytes = 16 * 1024;
    limits.bodyBytes = 4 * 1024 * 1024;
    limits.handshakeMs = 10000;
    limits.headerMs = 10000;
    limits.idleMs = 15000;
    limits.connections = 96;
    limits.perAddress = 24;
    // A browser opens six connections and asks for some fifty files to show the sign-in page.
    limits.strangers = 64;
    limits.strangersPerAddress = 12;
    limits.strangerMs = 30000;
    limits.strangerRequests = 100;
    limits.arrivals = 200;
    limits.arrivalsPerAddress = 40;
    limits.known = [this](const std::string& address) { return heardLately(address); };
    return limits;
}

void Gate::open(std::string host, uint16_t firstUdpPort, uint16_t lastUdpPort) {
    std::lock_guard lock(mutex_);
    host_ = lower(std::move(host));
    firstPort_ = firstUdpPort;
    lastPort_ = lastUdpPort;
}
void Gate::setOutsideAddress(std::string address) {
    std::lock_guard lock(mutex_);
    outside_ = std::move(address);
}

Gate::Verdict Gate::judge(const Req& r) const {
    Verdict v;
    auto refuse = [&](int status, const char* code, const char* message) {
        v.status = status;
        v.code = code;
        v.message = message;
        return v;
    };
    std::string host;
    {
        std::lock_guard lock(mutex_);
        host = host_;
        const std::string token = cookie(r, PWA_COOKIE_NAME);
        if (!token.empty() && pwa_session_check(&signIns_, kAnyAddress, token.c_str(), GetTickCount64()))
            v.caller = {Caller::Kind::Owner, callerId(token)};
    }
    if (host.empty() || lower(r.get_header_value("Host")) != host)
        return refuse(403, "wrong-address", "Use the address set on the PC.");
    const bool reading = r.method == "GET" || r.method == "HEAD";
    if (!reading && lower(r.get_header_value("Origin")) != "https://" + host)
        return refuse(403, "wrong-origin", "Private same-origin connection required");
    if (isForThisPcOnly(r.path)) return refuse(403, "local-only", "Local access required.");
    if (!reading && r.path != "/api/files/upload") {
        if (r.has_header("Transfer-Encoding"))
            return refuse(411, "length-required", "Chunked transfer encoding is not supported on this endpoint");
        const uint64_t limit = v.caller.kind == Caller::Kind::Stranger ? kSignInBody
                             : r.path == "/api/clipboard" ? 4 * 1024 * 1024 : 512 * 1024;
        if (r.contentLength > limit) return refuse(413, "too-large", "Request body too large");
    }
    const bool signingIn = r.method == "POST" && r.path == "/api/auth/password";
    if (v.caller.kind == Caller::Kind::Stranger && !signingIn && !(reading && isSignInPage(r.path)))
        return refuse(401, "password-required", "Password required.");
    v.allowed = true;
    return v;
}

void Gate::guard(http::Server& server) {
    server.set_pre_routing_handler([this](const Req& r, Res& res) {
        const Verdict v = judge(r);
        if (v.caller.kind == Caller::Kind::Stranger) res.sendBudgetMs = kStrangerAnswerMs;
        // A marked device may keep its connection. What it may ask for is up to the verdict alone.
        res.vouched = v.caller.kind == Caller::Kind::Owner || !deviceOf(r).empty();
        if (res.vouched) heardFrom(r.remote_addr);
        if (v.allowed) return http::Server::HandlerResponse::Unhandled;
        auto doc = MutJsonDoc::object();
        doc.root().set("error", v.message).set("code", v.code).set("authRequired", v.status == 401);
        host_detail::reply(res, doc, v.status);
        return http::Server::HandlerResponse::Handled;
    });
    server.Post("/api/auth/password", [this](const Req& r, Res& res) { signIn(r, res); });
}

void Gate::signIn(const Req& r, Res& res) {
    auto refuse = [&](int status, const char* message, int retryAfter = 0) {
        if (retryAfter) res.set_header("Retry-After", std::to_string(retryAfter));
        auto doc = MutJsonDoc::object();
        doc.root().set("error", message).set("authRequired", true);
        host_detail::reply(res, doc, status);
    };
    const std::string address = r.remote_addr;
    const std::string device = deviceOf(r);
    const LoginLimit::Who who{device.empty() ? address : device, !device.empty()};
    std::string password;
    if (auto body = host_detail::parseBody(r.body); body && body.root()["password"].isString())
        password = body.root().str("password");
    if (address.empty() || password.empty() || password.size() > PWA_MAX_BYTES)
        return refuse(400, "Enter the password to connect.");

    // One check at a time, with the limit looked at inside, so guesses sent side by side gain nothing.
    // Strangers do not get to form a long queue in front of it. This lock is not the one Tailscale sign-ins wait for.
    struct Turn {
        Gate& gate;
        const std::string* address;
        ~Turn() {
            if (!address) return;
            std::lock_guard lock(gate.mutex_);
            std::erase(gate.checking_, *address);
        }
    } turn{*this, nullptr};
    if (!who.device) {
        std::lock_guard lock(mutex_);
        if (checking_.size() < kChecksAtOnce && std::find(checking_.begin(), checking_.end(), address) == checking_.end()) {
            checking_.push_back(address);
            turn.address = &address;
        }
    }
    if (!who.device && !turn.address) {
        pwa_wipe(password.data(), password.size());
        return refuse(429, "Another sign-in is being checked. Try again in a moment.", 2);
    }
    std::lock_guard kdf(kdf_);
    int wait = 0;
    {
        std::lock_guard lock(mutex_);
        wait = limit_.retryAfter(who, GetTickCount64());
    }
    if (wait) {
        pwa_wipe(password.data(), password.size());
        return refuse(429, "Too many failed attempts. Try again later.", wait);
    }
    std::string verifier;
    {
        std::lock_guard lock(state_.mutex);
        verifier = state_.passwordVerifier;
    }
    const bool right = !verifier.empty() && pwa_verify(verifier.c_str(), password.data(), password.size());
    pwa_wipe(password.data(), password.size());
    char token[PWA_TOKEN_CAP]{};
    std::string mark = cookie(r, kDeviceCookie);
    {
        std::lock_guard current(state_.mutex);
        const bool stillValid = right && state_.passwordVerifier == verifier;
        std::lock_guard lock(mutex_);
        const uint64_t now = GetTickCount64();
        if (stillValid && pwa_session_issue(&signIns_, kAnyAddress, now, token)) {
            limit_.succeeded(who);
            // The same mark again, or a first one. It may have been forgotten since the request came in.
            const int64_t today = int64_t(std::time(nullptr));
            const auto known = std::find_if(devices_.begin(), devices_.end(), [&](const KnownDevice& d) { return d.hash == device; });
            if (!device.empty() && known != devices_.end()) known->used = today;
            else if (mark = randomHex(); !mark.empty()) {
                // Marks that were never brought back go first: a private window leaves one behind each time.
                if (devices_.size() >= kDevices)
                    devices_.erase(std::min_element(devices_.begin(), devices_.end(), [](const KnownDevice& a, const KnownDevice& b) {
                        return std::pair{a.used != a.since, a.used} < std::pair{b.used != b.since, b.used};
                    }));
                devices_.push_back({toHex(sha256(mark)), today, today});
            }
        } else if (!right) {
            limit_.failed(who, now);
        }
    }
    note(token[0] != 0, address);
    if (!token[0]) return refuse(401, "Incorrect password.");
    if (devicesChanged) devicesChanged();
    heardFrom(address);
    res.vouched = true;
    res.cookies.push_back(std::string(PWA_COOKIE_NAME) + "=" + token + kCookieFlags);
    if (!mark.empty())
        res.cookies.push_back(std::string(kDeviceCookie) + "=" + mark + kCookieFlags + "; Max-Age=" + std::to_string(kDeviceSeconds));
    auto doc = MutJsonDoc::object();
    doc.root().set("ok", true);
    host_detail::reply(res, doc);
}

void Gate::note(bool ok, const std::string& address) {
    std::lock_guard lock(mutex_);
    logins_.push_front({int64_t(std::time(nullptr)), ok, maskAddress(address)});
    if (logins_.size() > 20) logins_.pop_back();
}

Gate::Media Gate::mediaFor(const Req& r) const {
    Media out;
    std::string outside;
    {
        std::lock_guard lock(mutex_);
        out.firstPort = firstPort_;
        out.lastPort = lastPort_;
        outside = outside_;
    }
    // Someone at home who used the public name still gets the short way first. Their router may show us
    // its own outside address instead of theirs.
    if (r.remote_addr.starts_with("127.")) out.addresses.push_back("127.0.0.1");
    else if (isPrivateIPv4(r.remote_addr) || r.remote_addr == outside)
        if (auto inside = resolveDirectHostIP({}, r.remote_addr); !inside.empty()) out.addresses.push_back(inside);
    if (!outside.empty()) out.addresses.push_back(outside);
    return out;
}

std::string Gate::deviceOf(const Req& r) const {
    const std::string mark = cookie(r, kDeviceCookie);
    if (mark.size() != 64) return {};
    std::string hash = toHex(sha256(mark));
    const int64_t now = int64_t(std::time(nullptr));
    std::lock_guard lock(mutex_);
    const bool ours = std::any_of(devices_.begin(), devices_.end(),
                                  [&](const KnownDevice& d) { return d.hash == hash && now - d.used < kDeviceSeconds; });
    return ours ? hash : std::string{};
}
std::vector<KnownDevice> Gate::devices() const {
    std::lock_guard lock(mutex_);
    return devices_;
}
void Gate::setDevices(std::vector<KnownDevice> devices) {
    std::lock_guard lock(mutex_);
    devices_ = std::move(devices);
    if (devices_.size() > kDevices) devices_.resize(kDevices);
}

void Gate::heardFrom(const std::string& address) {
    const uint64_t now = GetTickCount64();
    std::lock_guard lock(mutex_);
    const auto it = std::find_if(heard_.begin(), heard_.end(), [&](const auto& h) { return h.first == address; });
    if (it != heard_.end()) heard_.erase(it);
    else if (heard_.size() >= kHeard) heard_.erase(heard_.begin());
    heard_.emplace_back(address, now);
}
bool Gate::heardLately(const std::string& address) const {
    const uint64_t now = GetTickCount64();
    std::lock_guard lock(mutex_);
    return std::any_of(heard_.begin(), heard_.end(), [&](const auto& h) { return h.first == address && now - h.second < kHeardMs; });
}

bool Gate::keepsSignIn(const std::string& id) {
    const uint64_t now = GetTickCount64();
    std::lock_guard lock(mutex_);
    for (const auto& slot : signIns_.slots)
        if (slot.token[0] && callerId(slot.token) == id) return pwa_session_check(&signIns_, kAnyAddress, slot.token, now);
    return false;
}
void Gate::signOutEveryone() {
    std::lock_guard lock(mutex_);
    pwa_session_clear(&signIns_);
    heard_.clear();
}
void Gate::forgetFailures() {
    std::lock_guard lock(mutex_);
    limit_.forget();
}
std::vector<LoginRecord> Gate::recentLogins() const {
    std::lock_guard lock(mutex_);
    return {logins_.begin(), logins_.end()};
}
bool Gate::allHeldUp() const {
    std::lock_guard lock(mutex_);
    return limit_.allHeldUp(GetTickCount64());
}
} // namespace tv::internet
