// The door of the internet listener: who gets in, what a stranger can see, and how much abuse it takes.
#include "InternetFixture.h"
#include "I18n.h"
#include "Service.h"
#include "SettingsStore.h"
#include <random>

using namespace fixture;
using namespace tv::host_detail;

namespace {
constexpr const char* kHost = "myhome.duckdns.org";
constexpr const char* kPassword = "correct horse battery";
const std::string kOrigin = std::string("https://") + kHost;

int gPort = 0;

// Sends bytes as they are and reads until the server closes or stops talking.
std::string exchange(const std::string& bytes, const char* from = "127.0.0.1", int waitMs = 5000) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in local{}, to{};
    local.sin_family = to.sin_family = AF_INET;
    inet_pton(AF_INET, from, &local.sin_addr);
    CHECK(bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0);
    to.sin_port = htons(u_short(gPort));
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) != 0) { closesocket(s); return {}; }
    DWORD ms = DWORD(waitMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
    send(s, bytes.data(), int(bytes.size()), 0);
    std::string out;
    char buffer[8192];
    for (int n; (n = recv(s, buffer, sizeof(buffer), 0)) > 0;) {
        out.append(buffer, size_t(n));
        std::string copy = out;
        Reply done;
        if (takeReply(copy, done)) break;
    }
    closesocket(s);
    return out;
}
Reply ask(Ask what, const char* from = "127.0.0.1") {
    std::string text = exchange(what.text(), from);
    Reply out;
    takeReply(text, out);
    return out;
}
Ask get(const std::string& path, const std::string& cookie = {}, const std::string& host = kHost) {
    Ask a{"GET", path, {}, {{"Host", host}}};
    if (!cookie.empty()) a.headers.push_back({"Cookie", cookie});
    return a;
}
Ask post(const std::string& path, const std::string& body, const std::string& cookie = {}, const std::string& origin = kOrigin) {
    Ask a{"POST", path, body, {{"Host", kHost}, {"Content-Type", "application/json"}}};
    if (!origin.empty()) a.headers.push_back({"Origin", origin});
    if (!cookie.empty()) a.headers.push_back({"Cookie", cookie});
    return a;
}
std::string passwordBody(const std::string& password) { return R"({"password":")" + password + "\"}"; }

void limitCounts() {
    LoginLimit l;
    uint64_t t = 10'000'000;
    for (int i = 0; i < 4; ++i) l.failed("192.0.2.1", t);
    CHECK(l.retryAfter("192.0.2.1", t) == 0);
    l.failed("192.0.2.1", t);
    CHECK(l.retryAfter("192.0.2.1", t) == 60 && l.retryAfter("192.0.2.2", t) == 0);
    CHECK(l.retryAfter("192.0.2.1", t + 60'000) == 0);
    for (int i = 0; i < 5; ++i) l.failed("192.0.2.1", t + 60'000);
    CHECK(l.retryAfter("192.0.2.1", t + 120'000) > 400);   // Ten in ten minutes
    CHECK(l.retryAfter("192.0.2.1", t + 600'000) == 0);

    // Guesses spread over many addresses, each well under its own limit.
    LoginLimit spread;
    spread.succeeded("198.51.100.7", t);
    for (int i = 0; i < 29; ++i) spread.failed("192.0.2." + std::to_string(i + 1), t + uint64_t(i));
    CHECK(spread.retryAfter("203.0.113.9", t + 100) == 0 && !spread.allHeldUp(t + 100));
    spread.failed("192.0.2.200", t + 100);
    CHECK(spread.retryAfter("203.0.113.9", t + 100) > 500 && spread.allHeldUp(t + 100));
    CHECK(spread.retryAfter("198.51.100.7", t + 100) == 0);   // Signed in from there before
    CHECK(spread.retryAfter("203.0.113.9", t + 700'000) == 0);
    // Mistakes made at an address we know do not use up what is left for everyone.
    LoginLimit home;
    home.succeeded("198.51.100.7", t);
    for (int i = 0; i < 40; ++i) home.failed("198.51.100.7", t + 1);
    CHECK(home.retryAfter("198.51.100.7", t + 2) > 0 && home.retryAfter("203.0.113.9", t + 2) == 0);

    CHECK(maskAddress("203.0.113.77") == "203.0.113.*");
    CHECK(passwordChars("가나다라마바사아자차카타") == 12 && passwordChars("12345678901") == 11);
}
} // namespace

int main() {
    limitCounts();

    HostState state;
    state.localKey = settings::generateLocalKey();
    state.localHost = "127.0.0.1:17999";
    state.directCfg.enabled = true;
    state.directCfg.token = "A3K9M7";
    state.web = i18n::toWide(TV_WEB_DIR);
    state.available = [] { return std::vector<Display>{}; };
    // The same test the program uses for "this request comes from the PC itself".
    state.local = [&](const Req& r) {
        return r.get_header_value("Host") == state.localHost && !r.has_header("X-Forwarded-For") &&
               constantTimeEqual(r.get_header_value(settings::kLocalKeyHeader), state.localKey);
    };
    char verifier[PWA_VERIFIER_CAP];
    CHECK(pwa_make_verifier(kPassword, strlen(kPassword), verifier));
    state.passwordVerifier = verifier;
    char tailnetToken[PWA_TOKEN_CAP];
    CHECK(pwa_session_issue(&state.passwordSessions, "127.0.0.1", GetTickCount64(), tailnetToken));

    Gate gate(state);
    http::Server server;
    http::Limits limits;
    limits.headerBytes = 16 * 1024;
    limits.bodyBytes = 1024 * 1024;
    limits.headerMs = 1000;
    limits.idleMs = 1000;
    limits.connections = 40;
    limits.perAddress = 24;
    limits.strangers = 30;
    limits.known = [&](const std::string& address) { return gate.knows(address); };
    server.restrict(limits);
    gate.guard(server);
    registerCommonRoutes(server, true, state, &gate);
    gPort = server.bind_to_any_port("127.0.0.1");
    CHECK(gPort > 0);
    std::thread serving([&] { server.listen_after_bind(); });

    CHECK(ask(get("/")).status == 403);   // Nothing answers before an address is set
    gate.open(kHost, 7446, 7449);

    // --- What a stranger sees -------------------------------------------------------------------------------
    const std::string pcName = deviceName();
    auto silent = [&](const Reply& r) {
        CHECK(r.body.find(TV_VERSION_TEXT) == std::string::npos);
        CHECK(pcName.size() < 4 || (r.body + r.head).find(pcName) == std::string::npos);
        CHECK(r.header("server").empty());
    };
    for (const char* path : {"/", "/index.html", "/display/1", "/app.js", "/style.css", "/icon.svg", "/icon-180.png",
                             "/viewer.webmanifest", "/i18n/ko.json"}) {
        const auto r = ask(get(path));
        if (r.status != 200) std::fprintf(stderr, "%s -> %d\n", path, r.status);
        CHECK(r.status == 200);
        silent(r);
        CHECK(r.body.find("<script>window.__trInitialStatus") == std::string::npos);
    }
    for (const char* path : {"/api/status", "/api/device", "/api/control-state", "/api/clipboard", "/api/displays",
                             "/api/files/download", "/api/drop-target", "/api/sessions/1234/stats", "/%61pi/status",
                             "/api/", "/api/nothing", "/nothing", "/web/app.js", "/i18n/../app.js", "/app.js/x"}) {
        const auto r = ask(get(path));
        if (r.status != 401) std::fprintf(stderr, "%s -> %d\n", path, r.status);
        CHECK(r.status == 401 && r.code() == "password-required");
        silent(r);
    }
    for (const char* path : {"/api/offer", "/api/displays", "/api/control-state", "/api/files/upload", "/api/clipboard",
                             "/api/update/install", "/api/drop-target"}) {
        const auto r = ask(post(path, "{}"));
        CHECK(r.status == 401);
        silent(r);
    }
    auto pcOnly = [&](const std::string& cookie) {
        for (const char* path : {"/api/password", "/api/direct", "/api/settings", "/api/internet", "/api/peers",
                                 "/api/auth", "/api/wake", "/api/update/check"}) {
            CHECK(ask(post(path, R"({"enabled":true,"clear":true,"token":"A3K9M7"})", cookie)).status == 403);
            CHECK(ask(get(path, cookie)).status == 403);
        }
    };
    pcOnly({});

    // --- Ways in that must not work here ---------------------------------------------------------------------
    CHECK(ask(get("/t/A3K9M7")).status == 403 && ask(get("/T/A3K9M7")).status == 403);
    CHECK(ask(get("/api/status", "tr_direct=A3K9M7")).status == 401);
    CHECK(ask(get("/?token=A3K9M7")).header("set-cookie").empty());
    CHECK(ask(get("/?token=A3K9M7", "tr_direct=A3K9M7")).body.find("__trInitialStatus=") == std::string::npos);
    CHECK(ask(post("/api/auth/password", passwordBody("A3K9M7"))).status == 401);
    CHECK(ask(get("/api/status", std::string("tr_pw=") + tailnetToken)).status == 401);   // Signed in over Tailscale, not here
    {
        // Pretending to be the PC itself, or a device on the tailnet.
        Ask local = get("/api/status", {}, state.localHost);
        local.headers.push_back({settings::kLocalKeyHeader, state.localKey});
        CHECK(ask(local).status == 403);
        Ask named = get("/api/status");
        named.headers.push_back({settings::kLocalKeyHeader, state.localKey});
        for (const char* h : {"X-Forwarded-For", "X-Real-IP", "Forwarded", "Tailscale-User-Login"}) named.headers.push_back({h, "127.0.0.1"});
        CHECK(ask(named).status == 401);
        Ask password = post("/api/password", passwordBody("another long password"));
        password.headers.push_back({settings::kLocalKeyHeader, state.localKey});
        CHECK(ask(password).status == 403);
    }
    for (const char* host : {"other.duckdns.org", "127.0.0.1", "myhome.duckdns.org.", "myhome.duckdns.org:443", "xmyhome.duckdns.org",
                             "myhome.duckdns.org.example.com"})
        CHECK(ask(get("/", {}, host)).status == 403);
    CHECK(ask(Ask{"GET", "/", {}, {}}).status == 403);
    CHECK(ask(get("/", {}, "MyHome.DuckDNS.org")).status == 200);
    for (const char* origin : {"", "null", "http://myhome.duckdns.org", "https://evil.example.com", "https://myhome.duckdns.org.evil.example.com"})
        CHECK(ask(post("/api/auth/password", passwordBody(kPassword), {}, origin)).status == 403);
    {
        Ask twice = post("/api/auth/password", passwordBody(kPassword));
        twice.headers.push_back({"Origin", "https://evil.example.com"});
        CHECK(ask(twice).status == 403);
    }

    // --- Signing in ------------------------------------------------------------------------------------------
    CHECK(ask(post("/api/auth/password", "{}")).status == 400 && ask(post("/api/auth/password", "[1")).status == 400);
    CHECK(ask(post("/api/auth/password", passwordBody(std::string(5000, 'a')))).status == 413);
    const auto in = ask(post("/api/auth/password", passwordBody(kPassword)));
    CHECK(in.status == 200);
    const std::string setCookie = in.header("set-cookie");
    for (const char* flag : {"; HttpOnly", "; Secure", "; SameSite=Strict", "; Path=/"}) CHECK(setCookie.find(flag) != setCookie.npos);
    const std::string cookie = in.cookie();
    CHECK(cookie.starts_with("tr_pw=") && cookie.size() > 40);
    const auto status = ask(get("/api/status", cookie));
    CHECK(status.status == 200);
    CHECK(status.body.find("A3K9M7") == std::string::npos && status.body.find("passwordSet") == std::string::npos);
    CHECK(!JsonDoc::parse(status.body).root().boolean("localSettings", true));
    CHECK(ask(get("/", cookie)).body.find("window.__trInitialStatus=") != std::string::npos);
    CHECK(ask(get("/api/status", cookie), "127.0.0.9").status == 200);   // A phone keeps its sign-in when its address changes
    CHECK(ask(get("/api/status", cookie.substr(0, cookie.size() - 1) + "0")).status == 401 || cookie.back() == '0');
    pcOnly(cookie);
    CHECK(ask(post("/api/control-state", "{}", cookie, "https://evil.example.com")).status == 403);
    CHECK(ask(post("/api/control-state", "{}", cookie)).status == 200);
    {
        Ask chunked = post("/api/clipboard", {}, cookie);
        chunked.headers.push_back({"Transfer-Encoding", "chunked"});
        CHECK(ask(chunked).status == 411);
        Ask big = post("/api/offer", {}, cookie);
        big.headers.push_back({"Content-Length", "99999999"});
        CHECK(ask(big).status == 413);
    }
    auto recent = gate.recentLogins();
    CHECK(recent.size() == 2 && recent[0].ok && !recent[1].ok && recent[0].from == "127.0.0.*");

    // --- Guessing from many addresses at once ----------------------------------------------------------------
    std::vector<std::thread> guessers;
    std::atomic<int> tried{0}, blocked{0};
    for (int g = 0; g < 8; ++g) guessers.emplace_back([&, g] {
        const std::string from = "127.0.1." + std::to_string(g + 1);
        for (int i = 0; i < 6; ++i) {
            const int s = ask(post("/api/auth/password", passwordBody("wrong guess " + std::to_string(i))), from.c_str()).status;
            (s == 429 ? blocked : tried)++;
            CHECK(s == 401 || s == 429);
        }
    });
    for (auto& g : guessers) g.join();
    // Six tries at each of eight addresses, five allowed by the limit per address, thirty by the one for all.
    CHECK(tried == 30 && blocked == 18);
    CHECK(gate.allHeldUp());
    const auto held = ask(post("/api/auth/password", passwordBody(kPassword)), "127.0.2.1");
    CHECK(held.status == 429 && std::atoi(held.header("retry-after").c_str()) > 60);
    CHECK(ask(get("/api/status", cookie), "127.0.2.1").status == 200);                 // Signed in already: not affected
    CHECK(ask(post("/api/auth/password", passwordBody(kPassword))).status == 200);     // Address that signed in before
    CHECK(state.passwordFailures.byPeer.empty() && state.authFailures.byPeer.empty()); // Tailscale and LAN count for themselves
    {
        std::unique_lock free(state.passwordKdfMutex, std::try_to_lock);
        CHECK(free.owns_lock());
    }

    // --- Video addresses -------------------------------------------------------------------------------------
    gate.setOutsideAddress("203.0.113.50");
    Req away;
    away.remote_addr = "198.51.100.20";
    auto media = gate.mediaFor(away);
    CHECK(media.addresses == std::vector<std::string>{"203.0.113.50"} && media.firstPort == 7446 && media.lastPort == 7449);
    away.remote_addr = "127.0.0.1";
    media = gate.mediaFor(away);
    CHECK(media.addresses.size() == 2 && media.addresses[0] == "127.0.0.1" && media.addresses[1] == "203.0.113.50");

    // --- Broken and hostile requests ---------------------------------------------------------------------------
    const std::string line = "GET / HTTP/1.1\r\nHost: " + std::string(kHost) + "\r\n";
    auto statusOf = [](const std::string& text) { return text.size() > 12 ? std::atoi(text.c_str() + 9) : 0; };
    CHECK(statusOf(exchange(line + "X: " + std::string(20000, 'a') + "\r\n\r\n")) == 431);
    CHECK(statusOf(exchange("GET /" + std::string(20000, 'a') + " HTTP/1.1\r\n\r\n")) == 431);
    for (const std::string& bad : {std::string("GET / HTTP/1.0\r\n\r\n"), std::string("GET http://x/ HTTP/1.1\r\n\r\n"), std::string("\r\n\r\n"),
                                   std::string("GET / HTTP/1.1\nHost: x\n\n"), line + "Host: " + kHost + "\r\n\r\n", line + "bad header\r\n\r\n",
                                   line + std::string("X\0Y: 1\r\n\r\n", 10), line + "Content-Length: 5, 6\r\n\r\n", line + "Content-Length: -1\r\n\r\n",
                                   line + "Content-Length: 5\r\nTransfer-Encoding: chunked\r\n\r\n", line + "Transfer-Encoding: gzip\r\n\r\n",
                                   std::string("GET /%00 HTTP/1.1\r\n\r\n"), std::string("GET /%zz HTTP/1.1\r\n\r\n"), std::string("G\x01T / HTTP/1.1\r\n\r\n"),
                                   std::string(300, '\0') + "\r\n", std::string("\x16\x03\x01\x02\x00\x01\x00\x01\xfc\x03\x03", 11) + "\r\n"})
    {
        const int s = statusOf(exchange(bad));
        if (s != 400) std::fprintf(stderr, "got %d for: %s\n", s, bad.substr(0, 90).c_str());
        CHECK(s == 400);
    }
    for (const char* path : {"/..%2f..%2fwindows%2fwin.ini", "/%2e%2e/x.js", "/..\\x.js", "/i18n/..%5c..%5cx.json", "/C:/x.js", "/con.js", "//x.js"}) {
        const int s = ask(get(path)).status;
        CHECK(s == 401 || s == 404);
    }
    std::mt19937 dice(20251225);
    const std::string seeds[] = {get("/api/status").text(), post("/api/auth/password", "{\"password\":\"x\"}", {}, "https://evil.example.com").text(),
                                 get("/i18n/ko.json").text(), post("/api/offer", "{\"sdp\":\"v=0\"}").text(),
                                 line + "Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n"};
    for (int i = 0; i < 1500; ++i) {
        std::string text = seeds[dice() % std::size(seeds)];
        for (int edits = 1 + int(dice() % 4); edits > 0 && !text.empty(); --edits) {
            const size_t at = dice() % text.size();
            switch (dice() % 5) {
            case 0: text[at] = char(dice()); break;
            case 1: text.erase(at, 1 + dice() % 12); break;
            case 2: text.insert(at, 1 + dice() % 40, char(dice())); break;
            case 3: text.insert(at, text.substr(at, dice() % 60)); break;
            case 4: text.resize(at); break;
            }
        }
        // End the headers, so that most of these get an answer instead of a wait.
        const std::string answer = exchange(text + "\r\n\r\n", "127.0.3.1", 1500);
        CHECK(answer.empty() || answer.starts_with("HTTP/1.1 "));
        CHECK(answer.find("\"displays\"") == std::string::npos && answer.find("__trInitialStatus=") == std::string::npos);
        CHECK(answer.find("Set-Cookie") == std::string::npos);
    }
    CHECK(ask(get("/")).status == 200);

    // --- Slow and greedy connections ---------------------------------------------------------------------------
    {
        SOCKET slow = connectLocal(gPort);
        const uint64_t begun = GetTickCount64();
        int sent = 0;
        for (char c : line + std::string(400, 'x')) {
            if (send(slow, &c, 1, 0) != 1) break;
            ++sent;
            Sleep(20);
            u_long waiting = 0;
            char probe;
            WSAPOLLFD p{slow, POLLRDNORM, 0};
            if (WSAPoll(&p, 1, 0) > 0 && recv(slow, &probe, 1, MSG_PEEK) <= 0) break;
            (void)waiting;
        }
        CHECK(GetTickCount64() - begun < 4000 && sent < 400);   // One second for the headers, however they drip in
        closesocket(slow);

        std::vector<SOCKET> many;
        for (int i = 0; i < 24; ++i) many.push_back(connectLocal(gPort));
        Sleep(100);
        CHECK(exchange(get("/").text()).empty());                                // The 25th from the same address
        CHECK(statusOf(exchange(get("/").text(), "127.0.4.1")) == 200);          // Another address still gets in
        for (SOCKET s : many) closesocket(s);
        Sleep(300);
        CHECK(ask(get("/")).status == 200);
    }

    // --- A new password ends every sign-in -----------------------------------------------------------------------
    gate.signOutEveryone();
    CHECK(ask(get("/api/status", cookie)).status == 401);

    server.stop();
    serving.join();
    std::puts("internet gate: ok");
    return 0;
}
