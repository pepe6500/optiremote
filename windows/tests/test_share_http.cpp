// The temporary share over HTTP, with the same route registration the program uses: who gets in,
// what a guest may call, what this PC's own API refuses meanwhile, and that the end really cuts.
#include "RawHttp.h"
#include "HostInternal.h"
#include "SettingsStore.h"
#include "share/GuestPolicy.h"
#include "share/ShareRoutes.h"
#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

using namespace tv;
using namespace tv::host_detail;

namespace {
using namespace rawhttp;

const std::string kOwnerKey(64, 'c');
const std::string kOwnerCookie = "tr_direct=" + kOwnerKey;

struct Fixture {
    HostState state;
    std::atomic<uint64_t> now{5000000};
    ProgressiveDiscovery discovery;
    std::atomic<bool> quitting{false};
    http::Server localSrv, directSrv;
    int localPort = 0, directPort = 0;
    std::string directHost;
    std::thread localThread, directThread;
    std::string window;
    int newRouteCalls = 0;

    Fixture() {
        state.test = true;
        state.localKey = "local-test-key";
        state.net.ip = "127.0.0.1";
        state.directCfg.enabled = true;
        state.directCfg.token = "A3K9M7";
        const auto today = int64_t(std::time(nullptr));
        state.pairing.book.devices.push_back({"owner-phone", pairing::hashKey(kOwnerKey), "Owner phone", today, today, today});
        state.web = L".";
        state.available = [] {
            Display d{};
            d.id = "screen-1";
            d.name = L"screen-1";
            d.primary = true;
            d.bounds = RECT{0, 0, 1280, 720};
            return std::vector<Display>{d};
        };
        state.guestGuard = std::make_shared<DesktopGuard>(
            DesktopGuard::Probe{[] { return true; }, [] { return false; }, [] { return GetTickCount64(); }});
        state.share.useClock([this] { return now.load(); });
        localPort = localSrv.bind_to_any_port("127.0.0.1");
        directPort = directSrv.bind_to_any_port("127.0.0.1");
        CHECK(localPort > 0 && directPort > 0);
        state.port = localPort;
        state.localHost = "127.0.0.1:" + std::to_string(localPort);
        directHost = "127.0.0.1:" + std::to_string(directPort);
        state.local = [this](const Req& r) {
            return r.get_header_value("Host") == state.localHost &&
                   r.get_header_value("X-TailRemote-Local") == state.localKey;
        };
        registerTailnetAuth(localSrv, state);
        registerCommonRoutes(localSrv, false, state);
        registerPasswordRoutes(localSrv, state, false);
        registerShareRoutes(localSrv, state);
        registerPairingRoutes(localSrv, state);
        for (const char* path : {"/api/settings", "/api/direct"}) {
            localSrv.Post(path, [](const Req&, Res& res) { replyEmpty(res); });
        }
        // Everything any listener has, plus one nobody thought about.
        registerDirectAuth(directSrv, state);
        registerCommonRoutes(directSrv, true, state);
        registerPeersRoute(directSrv, state, discovery, quitting);
        registerPasswordRoutes(directSrv, state, false);
        registerShareRoutes(directSrv, state);
        directSrv.Get("/api/added-later", [this](const Req&, Res& res) { ++newRouteCalls; replyEmpty(res); });
        directSrv.Post("/api/sessions/{session}/added-later",
                       [this](const Req&, Res& res) { ++newRouteCalls; replyEmpty(res); });
        localThread = std::thread([this] { localSrv.listen_after_bind(); });
        directThread = std::thread([this] { directSrv.listen_after_bind(); });
    }
    ~Fixture() {
        quitting = true;
        localSrv.stop();
        directSrv.stop();
        localThread.join();
        directThread.join();
        if (discovery.worker.joinable()) discovery.worker.join();
    }

    Reply local(const std::string& method, const std::string& path, const std::string& body = {}, bool key = true) {
        Headers h{{"Origin", "http://" + state.localHost}};
        if (key) h.push_back({"X-TailRemote-Local", state.localKey});
        return send(localPort, method, path, state.localHost, h, body);
    }
    Reply visitor(const std::string& method, const std::string& path, const std::string& cookies = {},
                  const std::string& body = {}, std::string origin = "same") {
        Headers h;
        if (origin == "same") origin = "http://" + directHost;
        if (!origin.empty()) h.push_back({"Origin", origin});
        if (!cookies.empty()) h.push_back({"Cookie", cookies});
        return send(directPort, method, path, directHost, h, body);
    }
    std::string create(int minutes = 30) {
        auto r = local("POST", "/api/share", "{\"minutes\":" + std::to_string(minutes) + "}");
        CHECK(r.status == 200);
        window = r.str("window");
        return r.str("code");
    }
    Reply ask(const std::string& code, const std::string& cookies = {}) {
        return visitor("POST", "/api/share/request", cookies, "{\"code\":\"" + code + "\",\"name\":\"Ann\"}");
    }
    Reply decide(bool allow, const std::string& by) {
        const auto request = local("GET", "/api/share?window=" + window).str("request");
        return local("POST", "/api/share/decision",
                     "{\"window\":\"" + by + "\",\"request\":\"" + request + "\",\"allow\":" + (allow ? "true" : "false") + "}");
    }
    std::string approve(int minutes = 30) {
        const auto r = ask(create(minutes));
        CHECK(r.status == 200);
        CHECK(decide(true, window).status == 200);
        return "tr_guest=" + r.cookie("tr_guest");
    }
    void end() {
        CHECK(local("POST", "/api/share/end", "{}").status == 200);
        CHECK(!state.share.locked());
    }
    std::string code() {
        std::lock_guard lock(state.mutex);
        return state.directCfg.token;
    }
    std::string phase() { return local("GET", "/api/share").str("phase"); }

    std::weak_ptr<Session> addSession(const std::string& id, const std::string& owner, const std::string& guest) {
        auto s = std::make_shared<Session>(state.rtc, state.available().front(), 30, 5000000, false, nullptr, nullptr,
                                           guest.empty() ? nullptr : state.guestGuard);
        std::lock_guard lock(state.mutex);
        state.sessions.emplace(id, Active{owner, "127.0.0.1", "client-" + id, true, s, guest, guest.empty() ? "owner-phone" : ""});
        return s;
    }
    std::string guestId(const std::string& cookie) { return state.share.guestFor(cookie.substr(9)); }
};

void makingACode(Fixture& f) {
    CHECK(f.local("POST", "/api/share", "{\"minutes\":30}", false).status == 403);
    CHECK(f.visitor("POST", "/api/share", kOwnerCookie, "{\"minutes\":30}").status == 403);
    CHECK(f.local("POST", "/api/share", "{\"minutes\":31}").status == 400);
    f.state.directCfg.enabled = false;
    auto off = f.local("POST", "/api/share", "{\"minutes\":30}");
    CHECK(off.status == 409 && off.code() == "direct-off" && !off.has("A3K9M7"));
    f.state.directCfg.enabled = true;

    auto made = f.local("POST", "/api/share", "{\"minutes\":30}");
    CHECK(made.status == 200 && !made.has("A3K9M7"));
    CHECK(made.str("code").size() == 14);
    JsonDoc::parse(made.body).root()["links"].forEachArray([&](JsonVal link) {
        const auto url = link.str("url");
        // Only what comes after '#' carries the code, and that never reaches a server.
        CHECK(url.find("/#share=") != std::string::npos);
        CHECK(url.find("/#share=") + 8 + 12 == url.size());
    });
    CHECK(f.local("POST", "/api/share", "{\"minutes\":30}").code() == "share-busy");
    CHECK(!f.local("GET", "/api/share").has(made.str("code")));
    f.end();
    CHECK(f.local("GET", "/api/share").str("lastEnd") == "cancelled");
}

void openingTheLinkDoesNothing(Fixture& f) {
    const auto code = f.create();
    for (const char* path : {"/", "/index.html", "/?utm=1", "/icon-180.png"}) {
        f.visitor("GET", path, {}, {}, "");
        f.visitor("HEAD", path, {}, {}, "");
    }
    CHECK(f.visitor("GET", "/api/share/guest").str("state") == "none");
    CHECK(f.visitor("GET", "/api/share/request?code=" + code).status == 403);
    CHECK(f.phase() == "waiting");
    // A page on another site cannot ask on the visitor's behalf.
    CHECK(f.visitor("POST", "/api/share/request", {}, "{\"code\":\"" + code + "\",\"name\":\"x\"}",
                    "http://example.com").status == 403);
    CHECK(f.visitor("POST", "/api/share/request", {}, "{\"code\":\"" + code + "\",\"name\":\"x\"}", "").status == 403);
    CHECK(f.phase() == "waiting");
    CHECK(f.visitor("POST", "/api/share/request", {}, "{\"code\":\"" + code + "\",\"name\":\" \"}").code() == "share-name");
    CHECK(f.visitor("POST", "/api/share/request", {}, std::string(5000, ' ')).status == 413);
    CHECK(f.phase() == "waiting");
    CHECK(f.ask(code).status == 200);
    CHECK(f.phase() == "requested");
    f.end();
}

void approvalAndCookie(Fixture& f) {
    const auto code = f.create(15);
    const auto r = f.ask(code);
    const auto line = r.cookieLine("tr_guest");
    CHECK(r.cookie("tr_guest").size() == 64 && !r.has(r.cookie("tr_guest")));
    CHECK(line.find("; HttpOnly; SameSite=Strict; Path=/; Max-Age=960") != std::string::npos);
    CHECK(line.find("Secure") == std::string::npos);
    CHECK(f.ask(code).code() == "share-code");
    const std::string cookie = "tr_guest=" + r.cookie("tr_guest");

    // Waiting gives no rights at all.
    CHECK(f.visitor("GET", "/api/status", cookie).status == 401);
    CHECK(f.visitor("POST", "/api/offer", cookie, "{}").status == 401);
    CHECK(f.visitor("GET", "/api/share/guest", cookie).str("state") == "requested");
    const auto seen = f.local("GET", "/api/share?window=" + f.window);
    CHECK(seen.str("guestName") == "Ann" && seen.str("via") == "lan");
    CHECK(!seen.has(r.cookie("tr_guest")) && !seen.has("127.0.0.1"));

    CHECK(f.decide(true, "").status == 409);
    CHECK(f.decide(true, r.cookie("tr_guest")).status == 409);
    CHECK(f.visitor("POST", "/api/share/decision", cookie, "{}").status == 401);
    CHECK(f.decide(true, f.window).status == 200);
    const auto active = f.visitor("GET", "/api/share/guest", cookie);
    CHECK(active.str("state") == "active" && active.cookieLine("tr_guest").find("Max-Age=900") != std::string::npos);

    const auto status = f.visitor("GET", "/api/status", cookie);
    CHECK(status.status == 200 && status.has("screen-1") && status.has("\"guest\""));
    for (const char* secret : {"A3K9M7", "\"direct\"", "\"lan\"", "\"sessions\"", "wakeablePeers", "\"update\"", "passwordSet"}) {
        CHECK(!status.has(secret));
    }
    f.end();
    const auto ended = f.visitor("GET", "/api/share/guest", cookie);
    CHECK(ended.str("state") == "ended" && ended.str("end") == "owner-ended");
    CHECK(f.visitor("GET", "/api/status", cookie).status == 401);

    // Refused.
    const auto again = f.ask(f.create());
    CHECK(f.decide(false, f.window).status == 200);
    CHECK(f.visitor("GET", "/api/share/guest", "tr_guest=" + again.cookie("tr_guest")).str("end") == "denied");
    CHECK(f.phase() == "idle");
}

void secureListener() {
    // The same door as an internet listener would use it.
    Fixture f;
    http::Server srv;
    const int port = srv.bind_to_any_port("127.0.0.1");
    const GuestDoor door{true, true, directPeerIP};
    registerGuestRoutes(srv, f.state, door);
    srv.set_pre_routing_handler([&](const Req& r, Res& res) {
        if (admitGuest(f.state, r, res, door) == GuestGate::Allowed) return http::Server::HandlerResponse::Unhandled;
        if (!res.body.empty()) return http::Server::HandlerResponse::Handled;
        replyError(res, "own rules", 418);
        return http::Server::HandlerResponse::Handled;
    });
    std::thread thread([&] { srv.listen_after_bind(); });
    const auto code = f.create();
    const std::string body = "{\"code\":\"" + code + "\",\"name\":\"Ann\"}";
    CHECK(send(port, "POST", "/api/share/request", "example.com", {{"Origin", "http://example.com"}}, body).status == 403);
    const auto r = send(port, "POST", "/api/share/request", "example.com", {{"Origin", "https://example.com"}}, body);
    CHECK(r.status == 200 && r.cookieLine("tr_guest").ends_with("; Secure"));
    CHECK(f.local("GET", "/api/share").str("via") == "internet");
    CHECK(send(port, "GET", "/anything", "example.com").status == 418);
    f.end();
    srv.stop();
    thread.join();
}

void everyRouteIsClosedUnlessListed(Fixture& f) {
    const auto cookie = f.approve();
    std::vector<std::string> open;
    int closed = 0;
    f.directSrv.eachRoute([&](const std::string& method, std::string path) {
        const std::string name = method + " " + path;
        if (const auto at = path.find('{'); at != std::string::npos) path.replace(at, path.find('}') - at + 1, "ab12");
        if (path.starts_with("/api/share/leave")) { open.push_back(name); return; }  // would end the share
        const auto r = f.visitor(method, path, cookie, "{}");
        if (r.status == 403 && r.code() == "guest-not-allowed") ++closed;
        else open.push_back(name);
    });
    std::sort(open.begin(), open.end());
    const std::vector<std::string> expected = {
        "DELETE /api/sessions/{session}", "GET /", "GET /api/sessions/{session}/stats", "GET /api/share/guest",
        "GET /api/status", "GET /display/{id}", "GET /icon-180.png", "GET /index.html", "POST /api/offer",
        "POST /api/sessions/{session}/audio", "POST /api/sessions/{session}/display",
        "POST /api/sessions/{session}/stream", "POST /api/share/leave", "POST /api/share/request",
    };
    if (open != expected) for (const auto& o : open) std::fprintf(stderr, "open to guests: %s\n", o.c_str());
    CHECK(open == expected);
    CHECK(closed >= 25);
    CHECK(f.newRouteCalls == 0);
    // Also through other spellings of the same address.
    for (const char* path : {"/%61pi/clipboard", "/api/clipboard/", "//api/clipboard", "/api/./clipboard", "/t/A3K9M7", "/T/A3K9M7"}) {
        const auto r = f.visitor("GET", path, cookie);
        CHECK(r.status == 403 || r.status == 400 || r.status == 404);
        CHECK(r.headers.find("tr_direct") == std::string::npos);
    }
    CHECK(f.visitor("GET", "/?token=A3K9M7", cookie).headers.find("tr_direct") == std::string::npos);
    CHECK(f.visitor("POST", "/api/sessions/ab12/stream", cookie, "{}", "http://example.com").status == 403);
    f.end();
}

void cookiesDoNotMix(Fixture& f) {
    const auto cookie = f.approve();
    // The lesser right wins while the share lasts, in either order.
    for (const auto& both : {cookie + "; " + kOwnerCookie, kOwnerCookie + "; " + cookie}) {
        const auto status = f.visitor("GET", "/api/status", both);
        CHECK(status.status == 200 && status.has("\"guest\"") && !status.has("\"direct\""));
        CHECK(f.visitor("GET", "/api/clipboard", both).code() == "guest-not-allowed");
        CHECK(!f.visitor("GET", "/", both).has("__trInitialStatus="));
    }
    CHECK(f.visitor("POST", "/api/auth", cookie, "{\"token\":\"A3K9M7\"}").code() == "guest-not-allowed");
    CHECK(f.visitor("POST", "/api/auth/password", cookie, "{\"password\":\"whatever1\"}").code() == "guest-not-allowed");
    // The ticket is not the passcode, nor the other way round.
    CHECK(f.visitor("GET", "/api/status", "tr_direct=" + cookie.substr(9)).status == 401);
    CHECK(f.visitor("GET", "/api/status", "tr_guest=" + kOwnerKey).status == 401);
    CHECK(f.visitor("GET", "/api/status", "tr_guest=").status == 401);
    // The owner on another device is not affected.
    const auto owner = f.visitor("GET", "/api/status", kOwnerCookie);
    CHECK(owner.status == 200 && owner.has("\"direct\"") && !owner.has("\"guest\":"));
    f.end();
    // Once it is over, the same browser is the owner's again.
    CHECK(f.visitor("GET", "/api/status", cookie + "; " + kOwnerCookie).has("\"direct\""));
}

void thisPcIsLockedMeanwhile(Fixture& f) {
    tickShare(f.state);
    const auto shown = f.code();
    CHECK(shown.size() == 6 && f.local("GET", "/api/status").has(shown));
    const auto code = f.create();
    CHECK(f.local("GET", "/api/status").has(shown));  // nobody else sees the screen yet
    CHECK(f.ask(code).status == 200);
    CHECK(f.decide(true, f.window).status == 200);

    const auto status = f.local("GET", "/api/status");
    CHECK(status.status == 200 && !status.has(shown) && !status.has("shareUrl") && !status.has("qrUrl"));
    CHECK(status.has("\"active\"") && status.has("Ann"));
    CHECK(!f.local("GET", "/").has(shown) && f.code().empty());
    int refused = 0;
    f.localSrv.eachRoute([&](const std::string& method, std::string path) {
        if (!path.starts_with("/api/")) return;
        if (const auto at = path.find('{'); at != std::string::npos) path.replace(at, path.find('}') - at + 1, "ab12");
        const bool answered = path == "/api/share/end" ||
            (method == "GET" && (path == "/api/status" || path == "/api/device" || path == "/api/share"));
        if (answered) return;
        const auto r = f.local(method, path, "{}");
        if (r.status != 423) std::fprintf(stderr, "not locked: %s %s -> %d\n", method.c_str(), path.c_str(), r.status);
        CHECK(r.status == 423 && r.code() == "share-active");
        ++refused;
    });
    CHECK(refused >= 25);
    // No restart into a new version while someone is in control, whoever asks.
    CHECK(f.visitor("POST", "/api/update/install", kOwnerCookie, "{}").status == 409);

    f.end();
    tickShare(f.state);
    CHECK(f.code().size() == 6 && f.code() != shown && f.local("GET", "/api/status").has(f.code()));
    CHECK(f.local("POST", "/api/settings", "{}").status == 200);
    CHECK(f.local("POST", "/api/direct", "{}").status == 200);
}

// Nobody new gets in with the six-character code while a guest is in control, and the one the guest
// may have seen is worth nothing afterwards.
void noNewDevicesMeanwhile(Fixture& f) {
    tickShare(f.state);
    const auto before = f.code();
    const std::string sent = "{\"token\":\"" + before + "\"}";
    {
        std::lock_guard lock(f.state.mutex);
        f.state.pairing.book.oldCode = "B4L8N6";
        f.state.pairing.book.oldCodeUntil = INT64_MAX;
    }
    const auto code = f.create();
    CHECK(f.ask(code).status == 200 && f.code() == before);
    // Nothing is handed over unless the code is gone from the disk as well.
    f.state.pairing.store = [](const std::string&, const pairing::Book&, std::string*) { return false; };
    CHECK(f.decide(true, f.window).status == 500 && !f.state.share.locked());
    CHECK(f.code() == before && f.visitor("GET", "/api/device", "tr_direct=B4L8N6").status == 200);

    std::string stored = "?", storedOld = "?";
    f.state.pairing.store = [&](const std::string& now, const pairing::Book& book, std::string*) {
        stored = now;
        storedOld = book.oldCode;
        return true;
    };
    const auto cookie = f.approve();
    CHECK(f.code().empty() && stored.empty() && storedOld.empty());
    for (const auto& typed : {sent, std::string("{\"token\":\"\"}"), std::string("{\"token\":\"WRONG1\"}")}) {
        const auto r = f.visitor("POST", "/api/auth", {}, typed);
        CHECK(r.status == 429 && r.code() == "code-paused" && !r.header("Retry-After").empty() && r.header("Set-Cookie").empty());
    }
    CHECK(f.visitor("GET", "/api/device", "tr_direct=B4L8N6").status == 401);
    CHECK(f.visitor("GET", "/api/device", kOwnerCookie).status == 200);
    tickShare(f.state);
    CHECK(!resetCode(f.state, nullptr) && ensureCode(f.state) && f.code().empty() && f.state.share.locked());
    f.end();
    tickShare(f.state);
    CHECK(f.code().size() == 6 && f.code() != before && stored == f.code());
    CHECK(f.visitor("POST", "/api/auth", {}, sent).code() == "code-wrong");
    const auto added = f.visitor("POST", "/api/auth", {}, "{\"token\":\"" + f.code() + "\"}");
    CHECK(added.status == 200 && added.cookie("tr_direct").size() == 64);
    f.state.pairing.store = nullptr;
    // A guest that was turned down saw nothing, so the code stays.
    const auto kept = f.code();
    CHECK(f.ask(f.create()).status == 200 && f.decide(false, f.window).status == 200);
    tickShare(f.state);
    CHECK(f.code() == kept);
    std::lock_guard lock(f.state.mutex);
    f.state.authFailures = {};
}

void sessionsAreSeparateAndEnd(Fixture& f) {
    const auto cookie = f.approve(15);
    const auto guest = f.guestId(cookie);
    CHECK(!guest.empty() && cookie.find(guest) == std::string::npos);
    // Same address, as when both sit behind one router.
    auto ownerSession = f.addSession("aaaa", "127.0.0.1", "");
    auto guestSession = f.addSession("bbbb", "guest:" + guest, guest);

    CHECK(f.visitor("GET", "/api/sessions/aaaa/stats", cookie).status == 404);
    CHECK(f.visitor("DELETE", "/api/sessions/aaaa", cookie).status == 404);
    CHECK(f.visitor("GET", "/api/sessions/bbbb/stats", cookie).status == 200);
    CHECK(f.visitor("GET", "/api/sessions/bbbb/stats", kOwnerCookie).status == 404);
    CHECK(f.visitor("POST", "/api/control-state", cookie, "{}").status == 403);
    // The loudspeakers of this PC are not the guest's to silence, nor anyone's in a session without sound.
    CHECK(f.visitor("POST", "/api/sessions/bbbb/speaker", cookie, "{\"on\":false}").code() == "guest-not-allowed");
    CHECK(f.visitor("POST", "/api/sessions/aaaa/speaker", kOwnerCookie, "{\"on\":false}").status == 409);
    CHECK(f.visitor("POST", "/api/sessions/aaaa/speaker", kOwnerCookie, "{\"on\":0}").status == 400);
    CHECK(f.visitor("POST", "/api/sessions/bbbb/speaker", kOwnerCookie, "{\"on\":false}").status == 404);
    CHECK(!guestSession.lock()->setSpeaker(false));
    // The owner's viewer asks who is in control and may drop its own sessions, not the guest's.
    CHECK(f.visitor("POST", "/api/control-state", kOwnerCookie, "{}").status == 200);
    CHECK(ownerSession.expired() && !guestSession.expired());

    // A short break: the session goes, the ticket stays good.
    CHECK(f.visitor("DELETE", "/api/sessions/bbbb", cookie).status == 200);
    CHECK(guestSession.expired());
    f.now += 5000;
    tickShare(f.state);
    CHECK(f.visitor("GET", "/api/status", cookie).status == 200);
    guestSession = f.addSession("cccc", "guest:" + guest, guest);
    ownerSession = f.addSession("dddd", "127.0.0.1", "");

    // Time up: the guest's session is cut, the owner's is not.
    for (int i = 0; i < 895 / 5; ++i) {
        CHECK(!guestSession.expired());
        f.local("GET", "/api/share?window=" + f.window);
        tickShare(f.state);
        f.now += 5000;
    }
    tickShare(f.state);
    CHECK(guestSession.expired() && !ownerSession.expired());
    CHECK(f.visitor("GET", "/api/status", cookie).status == 401);
    CHECK(f.visitor("POST", "/api/offer", cookie, "{}").status == 401);
    CHECK(f.visitor("GET", "/api/share/guest", cookie).str("end") == "time-up");

    // The owner's button works at once, without waiting for the next tick.
    const auto next = f.approve();
    const auto id = f.guestId(next);
    guestSession = f.addSession("eeee", "guest:" + id, id);
    f.end();
    CHECK(guestSession.expired() && !ownerSession.expired());

    // So does the guest's own exit.
    const auto last = f.approve();
    const auto lastId = f.guestId(last);
    guestSession = f.addSession("ffff", "guest:" + lastId, lastId);
    const auto left = f.visitor("POST", "/api/share/leave", last, "{}");
    CHECK(left.status == 200 && left.cookieLine("tr_guest").find("Max-Age=0") != std::string::npos);
    CHECK(guestSession.expired() && f.phase() == "idle");
    std::lock_guard lock(f.state.mutex);
    f.state.sessions.clear();
}

void offersAskAgain(Fixture& f) {
    const auto cookie = f.approve();
    const auto offer = [&](const std::string& cookies) {
        return f.visitor("POST", "/api/offer", cookies, "{\"displayID\":\"screen-1\",\"fps\":30,\"clientId\":\"one-client\"}");
    };
    // Past every gate, up to the missing connection description.
    CHECK(offer(cookie).has("Missing sdp"));
    CHECK(offer(kOwnerCookie).has("Missing sdp"));
    // A guest cannot pile up sessions, and the owner's do not count against the guest.
    const auto guest = f.guestId(cookie);
    for (int i = 0; i < 3; ++i) f.addSession("a" + std::to_string(i), "127.0.0.1", "");
    CHECK(offer(cookie).has("Missing sdp"));
    f.addSession("b1", "guest:" + guest, guest);
    f.addSession("b2", "guest:" + guest, guest);
    CHECK(offer(cookie).status == 429);
    CHECK(offer(kOwnerCookie).has("Missing sdp"));
    f.end();
    CHECK(offer(cookie).status == 401);
    std::lock_guard lock(f.state.mutex);
    f.state.sessions.clear();
}

void guessingIsLimited(Fixture& f) {
    const auto code = f.create();
    for (int i = 0; i < 5; ++i) CHECK(f.ask("0000-0000-0000").code() == "share-code");
    const auto limited = f.ask(code);
    CHECK(limited.status == 429 && limited.code() == "share-wait");
    CHECK(limited.headers.find("Retry-After: ") != std::string::npos);
    CHECK(f.phase() == "waiting");
    // Wrong share codes do not lock the owner out of the passcode.
    CHECK(f.visitor("GET", "/api/status", kOwnerCookie).status == 200);
    f.end();
    f.now += 60000;
}
} // namespace

int main() {
    // Nothing below may read or change the settings of an OptiRemote installed on this PC.
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(ARRAYSIZE(temp), temp);
    settings::useFolderForTest(std::wstring(temp) + L"optiremote-share-test-" + std::to_wstring(GetCurrentProcessId()));
    Fixture f;
    makingACode(f);
    openingTheLinkDoesNothing(f);
    approvalAndCookie(f);
    secureListener();
    everyRouteIsClosedUnlessListed(f);
    cookiesDoNotMix(f);
    thisPcIsLockedMeanwhile(f);
    noNewDevicesMeanwhile(f);
    sessionsAreSeparateAndEnd(f);
    offersAskAgain(f);
    guessingIsLimited(f);
    std::puts("test_share_http: PASS");
    return 0;
}
