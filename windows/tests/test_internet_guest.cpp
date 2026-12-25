// A temporary-share guest at the internet listener: what is open to whom, how he gets in, and what others can do to him.
#include "InternetDoor.h"
#include "rtc/Session.h"
#include "share/ShareRoutes.h"
#include <algorithm>
#include <set>

namespace {
using share::Phase;

// The owner's side of a share, and a clock that moves only when told to.
struct Shared {
    Door& door;
    std::atomic<uint64_t> now{1'000'000};
    share::Created made;

    explicit Shared(Door& d) : door(d) {
        door.state.share.useClock([this] { return now.load(); });
    }
    std::string create() {
        CHECK(door.state.share.create(30, made) == share::CreateResult::Ok);
        return made.code;
    }
    share::OwnerView view() { return door.state.share.view(made.window); }
    bool decide(bool allow) { return door.state.share.decide(made.window, view().request, allow); }
};
Ask asking(const std::string& code, const std::string& name = "Ann", const std::string& cookie = {}, const std::string& origin = kOrigin) {
    return post("/api/share/request", R"({"code":")" + code + R"(","name":")" + name + "\"}", cookie, origin);
}
std::string stateOf(const Reply& r) { return JsonDoc::parse(r.body).root().str("state"); }
bool isRefusal(const std::string& code) { return code == "password-required" || code == "local-only" || code == "guest-not-allowed"; }

using Routes = std::set<std::pair<std::string, std::string>>;

// Every route in the program's source, whichever listener it is meant for.
void readRoutes(const std::wstring& folder, Routes& out) {
    WIN32_FIND_DATAW entry;
    HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &entry);
    CHECK(find != INVALID_HANDLE_VALUE);
    do {
        const std::wstring name = entry.cFileName;
        if (name == L"." || name == L"..") continue;
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { readRoutes(folder + L"\\" + name, out); continue; }
        if (!name.ends_with(L".cpp")) continue;
        FILE* file = _wfopen((folder + L"\\" + name).c_str(), L"rb");
        CHECK(file);
        std::string text;
        char buffer[65536];
        for (size_t n; (n = fread(buffer, 1, sizeof(buffer), file)) > 0;) text.append(buffer, n);
        fclose(file);
        for (const auto& [call, method] : {std::pair{".Get(", "GET"}, {".Post(", "POST"}, {".Delete(", "DELETE"}}) {
            for (size_t at = 0; (at = text.find(call, at)) != text.npos;) {
                at += strlen(call);
                if (text[at] == ')') continue;    // A smart pointer
                CHECK(text[at] == '"');           // Written out, so that this test can see it
                out.insert({method, text.substr(at + 1, text.find('"', at + 1) - at - 1)});
            }
        }
    } while (FindNextFileW(find, &entry));
    FindClose(find);
}

// Goes through every route there is, with every method, as each kind of visitor.
void everyRoute() {
    Door door([](http::Limits& l) { l.arrivals = 0; });
    Shared shared(door);
    const std::string owner = ask(post("/api/auth/password", passwordBody(kPassword))).cookie();
    CHECK(owner.starts_with("tr_pw="));

    Routes here, all;
    door.server.eachRoute([&](const std::string& method, const std::string& path) { here.insert({method, path}); });
    readRoutes(i18n::toWide(TV_WEB_DIR) + L"\\..\\windows\\host", all);
    CHECK(here.size() >= 30 && all.size() >= here.size() + 8);
    for (const auto& route : here) CHECK(all.contains(route));
    for (const char* path : {"/api/share", "/api/share/decision", "/api/share/end", "/api/direct", "/api/direct/devices", "/api/internet", "/api/settings", "/api/password"})
        CHECK(std::any_of(all.begin(), all.end(), [&](const auto& r) { return r.second == path; }) &&
              std::none_of(here.begin(), here.end(), [&](const auto& r) { return r.second == path; }));
    all.insert({"GET", "/api/added-later"});
    all.insert({"POST", "/api/sessions/{session}/added-later"});

    auto filled = [](std::string path) {
        if (const auto at = path.find('{'); at != path.npos) path.replace(at, path.find('}') - at + 1, "ab12");
        return path;
    };
    auto openTo = [&](const std::string& cookie) {
        std::vector<std::string> open;
        for (const auto& [ignored, path] : all) {
            bool get = false;
            for (const char* method : {"GET", "HEAD", "POST", "DELETE", "PUT", "PATCH", "OPTIONS", "CONNECT", "BREW"}) {
                Req r;
                r.method = method;
                r.path = filled(path);
                r.remote_addr = "198.51.100.20";
                r.headers = {{"host", kHost}, {"origin", kOrigin}, {"cookie", cookie}};
                const bool allowed = door.gate.judge(r).allowed;
                if (r.method == "GET") get = allowed;
                if (r.method == "HEAD") CHECK(allowed == get);
                else if (allowed) open.push_back(method + (" " + path));
            }
        }
        std::sort(open.begin(), open.end());
        open.erase(std::unique(open.begin(), open.end()), open.end());
        return open;
    };
    auto same = [](const char* who, const std::vector<std::string>& open, const std::vector<std::string>& expected) {
        for (const auto& o : open) if (!std::binary_search(expected.begin(), expected.end(), o)) std::fprintf(stderr, "open to %s: %s\n", who, o.c_str());
        for (const auto& e : expected) if (!std::binary_search(open.begin(), open.end(), e)) std::fprintf(stderr, "closed to %s: %s\n", who, e.c_str());
        return open == expected;
    };
    const std::vector<std::string> strangers = {
        "GET /", "GET /api/share/guest", "GET /display/{id}", "GET /icon-180.png", "GET /index.html",
        "POST /api/auth/password", "POST /api/share/leave", "POST /api/share/request",
    };
    const std::vector<std::string> owners = {
        "DELETE /api/displays/{id}", "DELETE /api/sessions/{session}",
        "GET /", "GET /api/clipboard", "GET /api/control-state", "GET /api/device", "GET /api/displays/{id}/modes", "GET /api/drop-target",
        "GET /api/files/download", "GET /api/sessions/{session}/stats", "GET /api/share/guest", "GET /api/status",
        "GET /display/{id}", "GET /icon-180.png", "GET /index.html",
        "POST /api/auth/password", "POST /api/clipboard", "POST /api/control-state", "POST /api/displays", "POST /api/displays/{id}/mode",
        "POST /api/drop-target", "POST /api/files/upload", "POST /api/offer", "POST /api/sessions/{session}/audio",
        "POST /api/sessions/{session}/display", "POST /api/sessions/{session}/speaker", "POST /api/sessions/{session}/stream",
        "POST /api/share/leave", "POST /api/share/request", "POST /api/update/install",
    };
    const std::vector<std::string> guests = {
        "DELETE /api/sessions/{session}", "GET /", "GET /api/sessions/{session}/stats", "GET /api/share/guest", "GET /api/status",
        "GET /display/{id}", "GET /icon-180.png", "GET /index.html", "POST /api/offer", "POST /api/sessions/{session}/audio",
        "POST /api/sessions/{session}/display", "POST /api/sessions/{session}/stream", "POST /api/share/leave", "POST /api/share/request",
    };
    CHECK(same("strangers", openTo({}), strangers));
    CHECK(same("strangers", openTo("tr_guest=" + std::string(64, 'a') + "; tr_pw=" + std::string(64, 'a')), strangers));
    CHECK(same("the owner", openTo(owner), owners));

    const auto in = ask(asking(shared.create()));
    const std::string ticket = in.cookie();
    CHECK(in.status == 200 && ticket.starts_with("tr_guest="));
    CHECK(same("someone who waits", openTo(ticket), strangers));
    CHECK(same("the owner who waits", openTo(owner + "; " + ticket), owners));
    CHECK(shared.decide(true));
    CHECK(same("a guest", openTo(ticket), guests));
    // The lesser right wins, in either order.
    CHECK(same("a guest", openTo(ticket + "; " + owner), guests) && same("a guest", openTo(owner + "; " + ticket), guests));
    CHECK(same("the owner", openTo(owner), owners));

    // The listener does what the verdict says.
    auto refused = [&](const std::string& cookie, const std::vector<std::string>& expected) {
        for (const auto& [method, path] : here) {
            if (std::binary_search(expected.begin(), expected.end(), method + " " + path)) continue;
            Ask a = method == "GET" ? get(filled(path), cookie) : post(filled(path), "{}", cookie);
            a.method = method;
            const auto r = ask(a);
            if (!isRefusal(r.code())) std::fprintf(stderr, "%s %s -> %d\n", method.c_str(), path.c_str(), r.status);
            CHECK(isRefusal(r.code()) && (r.status == 401 || r.status == 403));
        }
    };
    refused({}, strangers);
    refused(ticket, guests);
    refused(owner, owners);
    CHECK(shared.view().phase == Phase::Active);

    shared.now += 30 * 60 * 1000;   // Time is up, though nobody has looked after the share since
    CHECK(same("a guest whose time is up", openTo(ticket), strangers) && same("the owner", openTo(ticket + "; " + owner), owners));
}

void wayIn() {
    Door door([](http::Limits& l) { l.arrivals = 0; });
    Shared shared(door);
    door.state.directCfg.enabled = true;
    door.state.directCfg.token = "A3K9M7";
    const std::string owner = ask(post("/api/auth/password", passwordBody(kPassword))).cookie();
    const std::string code = shared.create();

    CHECK(stateOf(ask(get("/api/share/guest"))) == "none" && ask(get("/api/share/guest")).header("set-cookie").empty());
    // Opening the link does not send the code. If something put it into the address, that would not use it either.
    CHECK(ask(get("/?share=" + code)).status == 200 && ask(get("/api/share/request?code=" + code)).status == 401);
    for (const char* origin : {"", "null", "https://evil.example.com", "http://myhome.duckdns.org"}) CHECK(ask(asking(code, "Ann", {}, origin)).status == 403);
    for (const auto& cookie : {std::string(), owner}) CHECK(ask(asking(code, std::string(5000, 'a'), cookie)).status == 413);
    CHECK(ask(asking(code, "")).code() == "share-name" && ask(post("/api/share/request", "[1")).status == 400);
    CHECK(shared.view().phase == Phase::Waiting);

    Ask pretending = asking(code);
    pretending.headers.push_back({"X-Forwarded-For", "192.168.0.7"});
    const auto in = ask(pretending);
    CHECK(in.status == 200 && stateOf(in) == "requested" && in.body.find("tr_guest") == in.body.npos);
    const std::string setCookie = in.header("set-cookie"), ticket = in.cookie();
    CHECK(ticket.starts_with("tr_guest=") && ticket.size() == 9 + 64);
    for (const char* flag : {"; HttpOnly", "; Secure", "; SameSite=Strict", "; Path=/", "; Max-Age="}) CHECK(setCookie.find(flag) != setCookie.npos);
    CHECK(shared.view().via == share::Via::Internet && shared.view().guestName == "Ann");   // Whatever the address looks like
    CHECK(ask(asking(code), "127.0.0.2").code() == "share-code");                            // Used once

    CHECK(stateOf(ask(get("/api/share/guest", ticket))) == "requested");
    CHECK(ask(get("/api/status", ticket)).status == 401 && ask(post("/api/offer", "{}", ticket)).status == 401);
    CHECK(ask(get("/", ticket)).body.find("window.__trInitialStatus=") == std::string::npos);

    CHECK(shared.decide(true));
    const auto active = ask(get("/api/share/guest", ticket));
    CHECK(stateOf(active) == "active" && active.header("set-cookie").find("; Secure") != std::string::npos);
    const auto status = ask(get("/api/status", ticket));
    CHECK(status.status == 200 && status.body.find("\"guest\"") != std::string::npos);
    for (const char* kept : {"A3K9M7", "\"direct\"", "lan", kHost, "passwordSet", "\"update\""}) CHECK(status.body.find(kept) == std::string::npos);
    CHECK(ask(get("/", ticket)).body.find("window.__trInitialStatus=") == std::string::npos);
    CHECK(ask(get("/api/status", owner + "; " + ticket)).body.find("\"guest\"") != std::string::npos);
    CHECK(ask(post("/api/auth/password", passwordBody(kPassword), ticket)).code() == "guest-not-allowed");
    CHECK(ask(get("/api/status", ticket), "127.0.0.9").status == 200);          // A phone changes its address
    CHECK(ask(get("/api/status", "tr_guest=" + std::string(64, 'a'))).status == 401);
    CHECK(ask(get("/api/status", ticket, "other.duckdns.org")).status == 403);
    CHECK(ask(post("/api/offer", "{}", ticket, "https://evil.example.com")).status == 403);
    {
        Ask big = post("/api/offer", {}, ticket);
        big.headers.push_back({"Content-Length", "99999999"});
        CHECK(ask(big).status == 413);
    }

    // The video of a guest takes the ports that are open at the router, and only a visitor from home learns a home address.
    door.gate.setOutsideAddress("203.0.113.50");
    Req away;
    away.headers = {{"host", kHost}, {"cookie", ticket}};
    away.remote_addr = "198.51.100.20";
    CHECK(door.gate.callerOf(away).id.starts_with("guest:") && !door.gate.isOwner(away));
    auto media = door.gate.mediaFor(away);
    CHECK(media.addresses == std::vector<std::string>{"203.0.113.50"} && media.firstPort == 7446 && media.lastPort == 7449);

    // His connection belongs to the share, not to a sign-in, and ends with it.
    const std::string guest = door.state.share.guestFor(ticket.substr(9));
    std::vector<Display> screens(1);
    auto session = std::make_shared<Session>(door.state.rtc, screens[0], 30, 5000000, false, nullptr, nullptr, door.state.guestGuard);
    {
        std::lock_guard lock(door.state.mutex);
        door.state.sessions.emplace("guest", Active{"guest:" + guest, {}, {}, false, session, guest, {}, true});
        door.state.sessions.emplace("owner", Active{"internet:1", {}, {}, false, nullptr, {}, {}, true});
        door.gate.signOutEveryone();
        takeEndedSessionsLocked(door.state, [&](const std::string& id) { return door.gate.keepsSignIn(id); });
        CHECK(door.state.sessions.size() == 1 && door.state.sessions.contains("guest"));
    }
    const auto left = ask(post("/api/share/leave", "{}", ticket));
    CHECK(left.status < 300 && left.header("set-cookie").find("Max-Age=0") != std::string::npos);
    {
        std::lock_guard lock(door.state.mutex);
        CHECK(door.state.sessions.empty());
    }
    CHECK(ask(get("/api/status", ticket)).status == 401 && stateOf(ask(get("/api/share/guest", ticket))) == "ended");
}

// The page asks once a second while the owner decides. A stranger's connection has an end, so it goes through several.
void waiting() {
    Door door([](http::Limits& l) { l.strangerMs = 700; });
    Shared shared(door);
    const std::string ticket = ask(asking(shared.create())).cookie();
    SOCKET line = INVALID_SOCKET;
    int connections = 0;
    auto poll = [&] {
        for (int tries = 0; tries < 3; ++tries) {
            if (line == INVALID_SOCKET) { line = connectFrom("127.0.0.1"); ++connections; }
            if (const auto r = askOn(line, get("/api/share/guest", ticket)); r.status) return stateOf(r);
            closesocket(line);
            line = INVALID_SOCKET;
        }
        return std::string("lost");
    };
    for (int i = 0; i < 250; ++i) CHECK(poll() == "requested");
    CHECK(connections >= 3 && connections <= 8);   // 100 requests each
    const int before = connections;
    for (int i = 0; i < 4; ++i) { Sleep(400); CHECK(poll() == "requested"); }
    CHECK(connections > before);                   // Too old

    // From now on he is no stranger, and one connection is enough.
    CHECK(shared.decide(true));
    CHECK(poll() == "active");
    const int approved = connections;
    for (int i = 0; i < 150; ++i) CHECK(poll() == "active");
    Sleep(1000);
    CHECK(poll() == "active" && connections == approved);
    closesocket(line);
}

// People who take up all the room do not get a guest out, and have no way to pass for one.
void crowded() {
    Door door;
    Shared shared(door);
    const auto known = door.gate.limits().known;
    const std::string ticket = ask(asking(shared.create()), "127.0.6.1").cookie();
    CHECK(!known("127.0.6.1"));
    CHECK(shared.decide(true));
    SOCKET guest = connectFrom("127.0.6.1");
    CHECK(askOn(guest, get("/api/status", ticket)).status == 200);
    CHECK(known("127.0.6.1") && !known("127.0.6.2"));

    std::vector<SOCKET> hogs;
    for (int a = 1; a <= 12; ++a) for (int i = 0; i < 20; ++i) {
        const SOCKET s = connectFrom(("127.0.7." + std::to_string(a)).c_str());
        if (s == INVALID_SOCKET) continue;
        askOn(s, get("/icon.svg"));
        hogs.push_back(s);
    }
    CHECK(askOn(guest, get("/api/status", ticket)).status == 200);
    CHECK(ask(get("/api/status", ticket), "127.0.6.1").status == 200);
    for (SOCKET s : hogs) closesocket(s);
    closesocket(guest);
    CHECK(door.state.share.end(share::End::OwnerEnded) && !known("127.0.6.1"));
}

void guessing() {
    Door door([](http::Limits& l) { l.arrivals = 0; });
    Shared shared(door);
    const std::string code = shared.create(), wrong = code == "000000000000" ? "000000000001" : "000000000000";
    for (int i = 0; i < 5; ++i) CHECK(ask(asking(wrong), "127.0.8.1").code() == "share-code");
    const auto held = ask(asking(code), "127.0.8.1");
    CHECK(held.status == 429 && held.code() == "share-wait" && std::atoi(held.header("retry-after").c_str()) > 0);
    // More than the sixty that hold everyone up at home.
    for (int a = 2; a <= 21; ++a) for (int i = 0; i < 5; ++i)
        CHECK(ask(asking(wrong), ("127.0.8." + std::to_string(a)).c_str()).code() == "share-code");
    CHECK(ask(asking(code), "127.0.9.1").status == 200 && shared.view().phase == Phase::Requested);
}
} // namespace

int main() {
    everyRoute();
    wayIn();
    waiting();
    crowded();
    guessing();
    std::puts("internet guest: ok");
    return 0;
}
