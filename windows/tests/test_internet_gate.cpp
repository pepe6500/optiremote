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

// Every address in 127.0.0.0/8 is this PC, so one PC can play many visitors.
SOCKET connectFrom(const char* from) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in local{}, to{};
    local.sin_family = to.sin_family = AF_INET;
    inet_pton(AF_INET, from, &local.sin_addr);
    CHECK(bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0);
    to.sin_port = htons(u_short(gPort));
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) != 0) { closesocket(s); return INVALID_SOCKET; }
    return s;
}
// Sends bytes as they are and reads until the server closes or stops talking.
std::string exchange(const std::string& bytes, const char* from = "127.0.0.1", int waitMs = 5000) {
    SOCKET s = connectFrom(from);
    if (s == INVALID_SOCKET) return {};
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

// One more request on a connection that stays open. Status 0: the server has closed it.
Reply askOn(SOCKET s, const Ask& what) {
    DWORD ms = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
    const std::string text = what.text();
    std::string got;
    Reply out;
    if (send(s, text.data(), int(text.size()), 0) != int(text.size())) return out;
    char buffer[8192];
    for (int n; !takeReply(got, out) && (n = recv(s, buffer, sizeof(buffer), 0)) > 0;) got.append(buffer, size_t(n));
    return out;
}
bool stillOpen(SOCKET s) {
    WSAPOLLFD p{s, POLLRDNORM, 0};
    char c;
    return WSAPoll(&p, 1, 0) <= 0 || recv(s, &c, 1, MSG_PEEK) > 0;
}

// The listener with the limits it has in the program.
struct Door {
    HostState state;
    Gate gate{state};
    http::Server server;
    std::thread serving;
    explicit Door(DWORD strangerMs = 0) {
        state.web = i18n::toWide(TV_WEB_DIR);
        state.available = [] { return std::vector<Display>{}; };
        state.local = [](const Req&) { return false; };
        char verifier[PWA_VERIFIER_CAP];
        CHECK(pwa_make_verifier(kPassword, strlen(kPassword), verifier));
        state.passwordVerifier = verifier;
        auto limits = gate.limits();
        if (strangerMs) limits.strangerMs = strangerMs;
        server.restrict(limits);
        gate.guard(server);
        gate.open(kHost, 7446, 7449);
        registerCommonRoutes(server, true, state, &gate);
        gPort = server.bind_to_any_port("127.0.0.1");
        CHECK(gPort > 0);
        serving = std::thread([this] { server.listen_after_bind(); });
    }
    ~Door() {
        server.stop();
        serving.join();
    }
};

// People who only want to take up all the room.
void crowds() {
    const Ask icon = get("/icon.svg");
    {
        Door door;
        const auto in = ask(post("/api/auth/password", passwordBody(kPassword)), "127.0.5.100");
        CHECK(in.status == 200);
        SOCKET owner = connectFrom("127.0.5.100"), marked = connectFrom("127.0.5.101");
        CHECK(askOn(owner, get("/api/status", in.cookie())).status == 200 && askOn(marked, get("/", in.mark())).status == 200);

        // Three addresses, 24 connections each, all of them busy.
        std::vector<SOCKET> hogs;
        auto grab = [&](const std::string& from, int n) {
            for (int i = 0; i < n; ++i) {
                const SOCKET s = connectFrom(from.c_str());
                if (s == INVALID_SOCKET) continue;
                hogs.push_back(s);
                askOn(s, icon);
            }
        };
        auto open = [&] { return std::count_if(hogs.begin(), hogs.end(), stillOpen); };
        for (int a = 1; a <= 3; ++a) grab("127.0.5." + std::to_string(a), 24);
        for (SOCKET s : hogs) if (stillOpen(s)) askOn(s, icon);
        for (int i = 0; i < 12; ++i) CHECK(ask(get("/"), "127.0.5.50").status == 200);
        CHECK(open() <= 36);
        // Enough addresses to fill all 64 places. The next visitor gets the place of whoever has been there longest.
        for (int a = 4; a <= 11; ++a) grab("127.0.5." + std::to_string(a), 12);
        CHECK(open() <= 64 && ask(get("/"), "127.0.5.51").status == 200 && open() <= 63);
        CHECK(askOn(owner, get("/api/status", in.cookie())).status == 200 && askOn(marked, get("/", in.mark())).status == 200);

        // One address that connects without end is turned away. Two spans of ten seconds can touch this loop.
        int refused = 0;
        for (int i = 0; i < 130; ++i) refused += ask(icon, "127.0.5.60").status == 0;
        CHECK(refused >= 130 - 80);
        CHECK(ask(get("/"), "127.0.5.61").status == 200);
        CHECK(askOn(owner, get("/api/status", in.cookie())).status == 200);
        for (SOCKET s : hogs) closesocket(s);
        closesocket(owner);
        closesocket(marked);
    }
    {
        Door door(1500);
        const auto in = ask(post("/api/auth/password", passwordBody(kPassword)), "127.0.5.100");
        CHECK(in.status == 200);
        // Small requests all the time do not keep a stranger in. They do for someone who has signed in.
        auto asked = [&](const std::string& cookie) {
            const SOCKET s = connectFrom("127.0.5.1");
            int n = 0;
            while (n < 40 && askOn(s, get("/icon.svg", cookie)).status == 200) { ++n; Sleep(100); }
            closesocket(s);
            return n;
        };
        CHECK(asked({}) < 40 && asked(in.cookie()) == 40);
        // Nor does asking for a lot at once.
        auto answered = [&](const std::string& cookie) {
            std::string all, got;
            for (int i = 0; i < 150; ++i) all += get("/icon.svg", cookie).text();
            const SOCKET s = connectFrom("127.0.5.2");
            DWORD ms = 5000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
            send(s, all.data(), int(all.size()), 0);
            Reply one;
            int n = 0;
            char buffer[8192];
            for (int size; n < 150 && (size = recv(s, buffer, sizeof(buffer), 0)) > 0;)
                for (got.append(buffer, size_t(size)); takeReply(got, one);) ++n;
            closesocket(s);
            return std::pair{n, one.header("connection")};
        };
        CHECK((answered({}) == std::pair{100, std::string("close")}));
        CHECK((answered(in.cookie()) == std::pair{150, std::string()}));
    }
}

using Who = LoginLimit::Who;

void limitCounts() {
    LoginLimit l;
    uint64_t t = 10'000'000;
    const Who one{"192.0.2.1"}, two{"192.0.2.2"}, fresh{"203.0.113.9"};
    for (int i = 0; i < 4; ++i) l.failed(one, t);
    CHECK(l.retryAfter(one, t) == 0);
    l.failed(one, t);
    CHECK(l.retryAfter(one, t) == 60 && l.retryAfter(two, t) == 0);
    CHECK(l.retryAfter(one, t + 60'000) == 0);
    for (int i = 0; i < 5; ++i) l.failed(one, t + 60'000);
    CHECK(l.retryAfter(one, t + 120'000) > 400);   // Ten in ten minutes
    CHECK(l.retryAfter(one, t + 600'000) == 0);

    // Guesses spread over many addresses, each well under its own limit.
    LoginLimit spread;
    for (int i = 0; i < 29; ++i) spread.failed({"192.0.2." + std::to_string(i + 1)}, t + uint64_t(i));
    CHECK(spread.retryAfter(one, t + 100) == 0 && !spread.allHeldUp(t + 100));
    spread.failed({"192.0.2.200"}, t + 100);
    CHECK(spread.allHeldUp(t + 100) && spread.retryAfter(one, t + 100) > 500);   // Has failed before
    CHECK(spread.retryAfter(fresh, t + 100) == 0);                               // Has not: one try
    spread.failed(fresh, t + 100);
    CHECK(spread.retryAfter(fresh, t + 100) > 500 && spread.retryAfter(fresh, t + 700'000) == 0);
    // That ends too when really many addresses take part.
    for (int i = 0; i < 119; ++i) spread.failed({"198.51.100." + std::to_string(i)}, t + 100);
    CHECK(spread.retryAfter({"203.0.113.10"}, t + 100) > 500);

    // A device that has signed in before counts for itself, whatever its address and everyone else do.
    const Who phone{std::string(64, 'a'), true}, laptop{std::string(64, 'b'), true};
    CHECK(spread.retryAfter(phone, t + 100) == 0);
    for (int i = 0; i < 5; ++i) spread.failed(phone, t + 100);
    CHECK(spread.retryAfter(phone, t + 100) == 60 && spread.retryAfter(laptop, t + 100) == 0);
    LoginLimit home;
    for (int i = 0; i < 40; ++i) home.failed(phone, t + 1);
    CHECK(home.retryAfter(phone, t + 2) > 0 && home.retryAfter(fresh, t + 2) == 0 && !home.allHeldUp(t + 2));

    CHECK(maskAddress("203.0.113.77") == "203.0.113.*");
}

// A day of guessing as fast as the limits allow, while a phone that never signed in tries once every ten minutes.
void siege(int attackers, bool phoneGetsIn, int hours) {
    LoginLimit l;
    int guesses = 0, turnedAway = 0, tries = 0;
    for (uint64_t now = 1'000'000'000, end = now + uint64_t(hours) * 3'600'000; now < end; now += 20'000) {
        for (int a = 0; a < attackers; ++a) {
            const Who who{"attacker " + std::to_string(a)};
            if (l.retryAfter(who, now)) continue;
            l.failed(who, now);
            ++guesses;
        }
        if (now % 600'000 == 0) {
            ++tries;
            turnedAway += l.retryAfter({"phone " + std::to_string(tries)}, now) > 0;
        }
    }
    std::printf("%d addresses: %d guesses in %d hours, a new phone was turned away %d of %d times\n", attackers, guesses, hours, turnedAway, tries);
    const int spans = hours * 6 + 1;   // Of ten minutes
    CHECK(tries == hours * 6 && guesses <= spans * 150);
    CHECK(!phoneGetsIn || (turnedAway == 0 && guesses <= spans * (30 + attackers)));
}

void weakPasswords() {
    struct { const char *password, *why; } known[] = {
        {"123456789012", "password-sequence"}, {"passwordpassword", "password-common"}, {"P@ssw0rd1234", "password-common"},
        {"qwertyuiop12", "password-sequence"}, {"aaaaaaaaaaaaaaaa", "password-repeats"}, {"xkxkxkxkxkxkxk", "password-repeats"},
        {"1q2w3e4r5t6y", "password-sequence"}, {"abcdefghijklmnop", "password-sequence"}, {"ponmlkjihgfedcba", "password-sequence"},
        {"password483920", "password-common"}, {"Summer2024!!", "password-common"}, {"hello world 2024", "password-common"},
        {"qlalfqjsgh1234", "password-common"}, {"비밀번호비밀번호비밀번호", "password-repeats"}, {"가나다라마바사아자차카타", "password-sequence"},
        {"myhome is my castle 77", "password-domain"}, {"I like MYH0ME very much", "password-domain"}, {"duckdns forever yours", "password-domain"},
        {"short one", "password-short"}, {"", "password-short"},
        {kPassword, ""}, {"another good password", ""}, {"a password for tests", ""}, {"kR7#vq2Lm9$x", ""}, {"839201746552", ""},
        {"고래가 달을 물고 가는 밤", ""}, {"tangerine umbrella 7", ""},
    };
    for (const auto& k : known) {
        const std::string why = passwordWeakness(k.password, kHost);
        if (why != k.why) std::fprintf(stderr, "%s -> '%s'\n", k.password, why.c_str());
        CHECK(why == k.why);
    }
    CHECK(passwordWeakness("the pc in my room at night", "pc.example.com").empty());   // Two letters turn up by accident
    CHECK(passwordWeakness("example of a long one", "pc.example.com") == "password-domain");
    CHECK(passwordChars("가나다라마바사아자차카타") == 12 && passwordChars("12345678901") == 11);
}

void arrivals() {
    http::Limits limits;
    limits.arrivals = 200;
    limits.arrivalsPerAddress = 40;
    http::Arrivals a;
    uint64_t t = 50'000;
    auto of = [&](const std::string& address, int n, bool known = false) {
        int in = 0;
        for (int i = 0; i < n; ++i) in += a.admit(address, known, limits, t);
        return in;
    };
    CHECK(of("192.0.2.1", 100) == 40 && of("192.0.2.1", 1) == 0);
    for (int i = 2; i < 6; ++i) CHECK(of("192.0.2." + std::to_string(i), 100) == 40);
    // The total is used up. An address that was quiet still gets enough connections for the sign-in page.
    CHECK(of("192.0.2.9", 100) == 8);
    CHECK(of("198.51.100.7", 150, true) == 150);   // Someone signed in from there: a count of its own
    int crowd = 0;
    for (int i = 0; i < 1000; ++i) crowd += of("203.0.113." + std::to_string(i), 8);
    CHECK(crowd == 600 - 208);                     // Never more than three times the total
    CHECK(of("198.51.100.7", 100, true) == 50);
    t += 10'000;
    CHECK(of("192.0.2.1", 1) == 1);
}
} // namespace

int main() {
    limitCounts();
    siege(3, true, 24);
    siege(12, true, 24);
    siege(300, false, 3);
    weakPasswords();
    arrivals();
    crowds();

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
    http::Limits limits = gate.limits();
    limits.headerMs = 1000;
    limits.idleMs = 1000;
    limits.arrivals = 0;   // This test connects more often than any person. See arrivals() and crowds()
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
    const auto held = ask(post("/api/auth/password", passwordBody(kPassword)), "127.0.1.1");
    CHECK(held.status == 429 && std::atoi(held.header("retry-after").c_str()) > 0);
    CHECK(ask(get("/api/status", cookie), "127.0.1.1").status == 200);                 // Signed in already: not affected
    // A phone that has never been here gets one try, and this one is right.
    CHECK(ask(post("/api/auth/password", passwordBody(kPassword)), "127.0.2.1").status == 200);
    CHECK(ask(post("/api/auth/password", passwordBody("a wrong guess")), "127.0.2.2").status == 401);
    CHECK(ask(post("/api/auth/password", passwordBody(kPassword)), "127.0.2.2").status == 429);

    // --- A device that has signed in before ----------------------------------------------------------------------
    const std::string mark = in.mark();
    CHECK(mark.starts_with("tr_device=") && mark.size() == 10 + 64);
    for (const char* flag : {"; HttpOnly", "; Secure", "; SameSite=Strict", "; Path=/", "; Max-Age="}) CHECK(in.mark(true).find(flag) != std::string::npos);
    for (const auto& d : gate.devices()) CHECK(mark.find(d.hash) == mark.npos);         // Only the hash is kept
    CHECK(ask(get("/api/status", mark)).status == 401 && ask(post("/api/offer", "{}", mark)).status == 401);   // It opens nothing
    CHECK(ask(get("/", mark)).body.find("window.__trInitialStatus=") == std::string::npos);
    pcOnly(mark);
    // Behind a router that shows every visitor under its own address, the guesses of others come from here too.
    CHECK(ask(post("/api/auth/password", passwordBody(kPassword)), "127.0.1.1").status == 429);
    CHECK(ask(post("/api/auth/password", passwordBody(kPassword), "tr_device=" + std::string(64, 'a')), "127.0.1.1").status == 429);
    const auto back = ask(post("/api/auth/password", passwordBody(kPassword), mark), "127.0.1.1");
    CHECK(back.status == 200 && back.mark() == mark);                                   // The same mark, good for longer again
    // Its own guesses are limited as well, and nobody else pays for them.
    const size_t marks = gate.devices().size();
    for (int i = 0; i < 5; ++i) CHECK(ask(post("/api/auth/password", passwordBody("a wrong guess"), mark), "127.0.7.1").status == 401);
    CHECK(ask(post("/api/auth/password", passwordBody(kPassword), mark), "127.0.7.2").status == 429);
    CHECK(ask(post("/api/auth/password", passwordBody(kPassword)), "127.0.7.1").status == 200);
    CHECK(gate.devices().size() == marks + 1);
    {
        // Room for 32. The ones that were never brought back make way first, then the one not used for the longest time.
        const int64_t now = std::time(nullptr);
        std::vector<KnownDevice> full;
        for (int i = 0; i < 32; ++i) full.push_back({toHex(sha256("mark " + std::to_string(i))), now - 9000 + i, now - (i == 5 ? 80 : i == 6 ? 8000 : 90)});
        full[20].used = full[20].since;
        full[21].used = full[21].since = now - 10;
        gate.setDevices(full);
        auto has = [&](int i) {
            const auto now_ = gate.devices();
            return std::any_of(now_.begin(), now_.end(), [&](const KnownDevice& d) { return d.hash == full[size_t(i)].hash; });
        };
        int next = 1;
        auto signIn = [&] { CHECK(ask(post("/api/auth/password", passwordBody(kPassword)), ("127.0.8." + std::to_string(next++)).c_str()).status == 200); };
        signIn();
        CHECK(gate.devices().size() == 32 && !has(20) && has(21) && has(6));
        signIn();
        CHECK(!has(21) && has(6));
        // Not used for half a year: a stranger again.
        const std::string old(64, 'c');
        gate.setDevices({{toHex(sha256(old)), now - 200 * 86400, now - 181 * 86400}});
        CHECK(ask(post("/api/auth/password", passwordBody(kPassword), "tr_device=" + old), "127.0.1.1").status == 429);
        gate.setDevices({{toHex(sha256(old)), now - 200 * 86400, now - 179 * 86400}});
        CHECK(ask(post("/api/auth/password", passwordBody(kPassword), "tr_device=" + old), "127.0.1.1").status == 200);
    }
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
    // Looking names up takes longer the more there are, so their number is limited before anything else is decided.
    auto many = [](const char* before, const char* between, int n) {
        std::string out;
        for (int i = 0; i < n; ++i) out += (i ? between : before) + ("n" + std::to_string(i));
        return out;
    };
    CHECK(statusOf(exchange("GET /" + many("?", "&", 64) + " HTTP/1.1\r\nHost: " + kHost + "\r\n\r\n")) == 200);
    for (int n : {65, 2700}) CHECK(statusOf(exchange("GET /" + many("?", "&", n) + " HTTP/1.1\r\nHost: " + kHost + "\r\n\r\n")) == 400);
    CHECK(statusOf(exchange(line + many("", ": 1\r\n", 63) + ": 1\r\n\r\n")) == 200);   // 64 with Host
    for (int n : {64, 1500}) CHECK(statusOf(exchange(line + many("", ": 1\r\n", n) + ": 1\r\n\r\n")) == 431);
    {
        // What Chrome on Android sends, and everything Tailscale adds on its way: 31 lines, half of the room.
        std::string busy = line;
        for (const char* name : {"Connection", "Cache-Control", "Pragma", "DNT", "sec-ch-ua", "sec-ch-ua-mobile", "sec-ch-ua-platform",
                                 "Upgrade-Insecure-Requests", "User-Agent", "Accept", "Sec-Fetch-Site", "Sec-Fetch-Mode", "Sec-Fetch-User",
                                 "Sec-Fetch-Dest", "Referer", "Accept-Encoding", "Accept-Language", "If-None-Match", "If-Modified-Since",
                                 "Priority", "Save-Data", "X-Requested-With", "X-Forwarded-For", "X-Forwarded-Host", "X-Forwarded-Proto",
                                 "Tailscale-User-Login", "Tailscale-User-Name", "Tailscale-User-Profile-Pic", "Tailscale-Headers-Info",
                                 "Tailscale-App-Capabilities"})
            busy += std::string(name) + ": x\r\n";
        CHECK(statusOf(exchange(busy + "\r\n")) == 200);
        // Cookies may come in several lines.
        CHECK(statusOf(exchange("GET /api/status HTTP/1.1\r\nHost: " + std::string(kHost) + "\r\nCookie: a=1\r\nCookie: " + cookie + "\r\n\r\n")) == 200);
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

        // The latest twelve from one address stay; whoever comes next takes the place of the oldest.
        std::vector<SOCKET> idle;
        for (int i = 0; i < 24; ++i) idle.push_back(connectLocal(gPort));
        CHECK(ask(get("/")).status == 200);
        CHECK(statusOf(exchange(get("/").text(), "127.0.4.1")) == 200);
        int left = 0;
        for (size_t i = 0; i < idle.size(); ++i) if (stillOpen(idle[i])) { ++left; CHECK(i > 11); }
        CHECK(left <= 11);
        for (SOCKET s : idle) closesocket(s);
        CHECK(ask(get("/")).status == 200);
    }

    // --- Signing everyone out --------------------------------------------------------------------------------------
    Req owner;
    owner.headers = {{"host", kHost}, {"cookie", cookie}};
    const std::string id = gate.callerOf(owner).id;
    CHECK(id.starts_with("internet:") && gate.keepsSignIn(id) && !gate.keepsSignIn("internet:" + std::string(32, '0')) && !gate.keepsSignIn({}));
    {
        std::lock_guard lock(state.mutex);
        state.sessions.emplace("mine", Active{id, {}, {}, false, nullptr, {}, {}, true});
        state.sessions.emplace("gone", Active{"internet:" + std::string(32, '0'), {}, {}, false, nullptr, {}, {}, true});
        state.sessions.emplace("tailnet", Active{"100.64.0.9", {}, {}, false, nullptr});
        state.sessions.emplace("lan", Active{"192.0.2.4", {}, {}, true, nullptr});
        auto keeps = [&](const std::string& caller) { return gate.keepsSignIn(caller); };
        takeEndedSessionsLocked(state, keeps);
        CHECK(state.sessions.size() == 3 && !state.sessions.contains("gone"));
        gate.signOutEveryone();
        takeEndedSessionsLocked(state, keeps);
        CHECK(state.sessions.size() == 2 && !state.sessions.contains("mine"));
        takeEndedSessionsLocked(state, {});
        CHECK(state.sessions.size() == 2);
        state.sessions.clear();
    }
    CHECK(ask(get("/api/status", cookie)).status == 401);

    server.stop();
    serving.join();
    std::puts("internet gate: ok");
    return 0;
}
