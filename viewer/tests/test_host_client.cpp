// The viewer's login against the host's own login code, over 127.0.0.1.
#include <winsock2.h>
#include "HostInternal.h"
#include "../windows/SignIn.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using namespace tv;
using namespace tv::host_detail;
using R = viewer::HostClient::Result;

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        if (!(cond)) {                                                                               \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
            std::exit(1);                                                                            \
        }                                                                                            \
    } while (0)

namespace {

constexpr char kStatus[] = R"({"name":"Desk \ud55c","codecs":["H265","H264"],"displays":[)"
                           R"({"id":"\\\\.\\DISPLAY1","pixelWidth":2560,"pixelHeight":1440,"refreshRate":74.97,"primary":true},)"
                           R"({"id":"\\\\.\\DISPLAY2","name":"Side","pixelWidth":1080,"pixelHeight":1920,"refreshRate":60,"primary":false}]})";

struct Running {
    http::Server server;
    int port = 0;
    std::thread thread;
    void start() {
        CHECK(server.wsaOk());
        port = server.bind_to_any_port("127.0.0.1");
        CHECK(port > 0);
        thread = std::thread([this] { server.listen_after_bind(); });
    }
    ~Running() { server.stop(); if (thread.joinable()) thread.join(); }
    viewer::Address address() const { return {false, "127.0.0.1", port}; }
};

void directNetwork() {
    HostState state;
    state.directCfg.enabled = true;
    state.directCfg.token = "A3K9M7";
    Running host;
    registerDirectAuth(host.server, state);
    std::string offered, ended;
    host.server.Get("/api/status", [](const Req&, Res& res) { res.set_content(kStatus, "application/json"); });
    host.server.Post("/api/offer", [&](const Req& r, Res& res) {
        offered = r.body;
        res.set_content(R"({"sessionID":"abc123","sdp":"v=0\r\n"})", "application/json");
    });
    host.server.Delete("/api/sessions/{id}", [&](const Req& r, Res& res) { ended = r.path; res.set_content("{}", "application/json"); });
    host.start();

    viewer::HostClient client(host.address());
    viewer::RemoteStatus status;
    std::string detail, id, sdp;
    CHECK(client.status(status, detail) == R::NeedCode);
    CHECK(client.offer("{}", id, sdp, detail) == R::NeedCode && offered.empty()); // nothing works before the login
    std::wstring secret = L"WRONG1";
    CHECK(client.login(R::NeedCode, secret, detail) == R::Wrong && secret.empty());
    CHECK(detail.find("WRONG1") == std::string::npos);
    CHECK(client.status(status, detail) == R::NeedCode);
    secret = L" a3k9m7 ";
    const R typed = client.login(R::NeedCode, secret, detail);
    secret = L"A3K9M7";
    CHECK(typed == R::Ok || client.login(R::NeedCode, secret, detail) == R::Ok);
    CHECK(client.status(status, detail) == R::Ok);
    CHECK(status.name == "Desk \xED\x95\x9C" && status.h265 && status.displays.size() == 2);
    CHECK(status.displays[0].id == "\\\\.\\DISPLAY1" && status.displays[0].primary && status.displays[0].width == 2560);
    CHECK(status.displays[0].refreshRate > 74.9 && status.displays[1].name == "Side" && !status.displays[1].primary);
    CHECK(client.offer("{\"displayID\":" + viewer::jsonString(status.displays[0].id) + "}", id, sdp, detail) == R::Ok);
    CHECK(id == "abc123" && sdp == "v=0\r\n" && offered == R"({"displayID":"\\\\.\\DISPLAY1"})");
    client.end(id);
    CHECK(ended == "/api/sessions/abc123");

    viewer::HostClient other(host.address()); // a login belongs to one client object only
    CHECK(other.status(status, detail) == R::NeedCode);
    for (int i = 0; i < 20; ++i) {
        secret = L"WRONG" + std::to_wstring(i % 10);
        const R r = other.login(R::NeedCode, secret, detail);
        CHECK(r == R::Wrong || r == R::Limited);
        if (r == R::Limited) return; // the host's limit on guesses applies, and the viewer says so
    }
    CHECK(!"the host never limited the guesses");
}

// Tailscale's HTTPS front end cannot be had on 127.0.0.1, so this one only checks what the viewer sends.
void password() {
    Running host;
    std::string body, origin;
    bool in = false;
    host.server.Get("/api/status", [&](const Req& r, Res& res) {
        if (r.get_header_value("Cookie").find("s=1") != std::string::npos && in) return res.set_content(kStatus, "application/json");
        res.status = 401;
        res.set_content(R"({"error":"Password required.","code":"password-required","authRequired":true})", "application/json");
    });
    host.server.Post("/api/auth/password", [&](const Req& r, Res& res) {
        body = r.body;
        origin = r.get_header_value("Origin");
        in = true;
        res.set_header("Set-Cookie", "s=1; HttpOnly; SameSite=Strict; Path=/");
        res.set_content("{\"ok\":true}", "application/json");
    });
    host.server.Get("/moved", [](const Req&, Res& res) { res.status = 302; res.set_header("Location", "http://127.0.0.1:1/"); });
    host.start();
    viewer::HostClient client(host.address());
    viewer::RemoteStatus status;
    std::string detail;
    CHECK(client.status(status, detail) == R::NeedPassword);
    std::wstring secret = L"\u1112\u1161\u11AB\"\\ x"; // typed as separate letters
    CHECK(client.login(R::NeedPassword, secret, detail) == R::Ok && secret.empty());
    CHECK(body == "{\"password\":\"\xED\x95\x9C\\\"\\\\ x\"}"); // sent composed, as the page does
    CHECK(origin == "http://127.0.0.1:" + std::to_string(host.port));
    CHECK(client.status(status, detail) == R::Ok);

    CHECK(client.deviceMark().empty()); // this host gave none

    viewer::HostClient plain({false, "192.0.2.1", 7444}); // refused before anything is sent
    secret = L"secret";
    CHECK(plain.login(R::NeedPassword, secret, detail) == R::Refused && secret.empty());
}

void savedSecrets() {
    const viewer::Address desk{false, "192.0.2.1", 7444};
    const std::string saved = viewer::protectSecret(desk, L"A3K9M7");
    CHECK(!saved.empty() && saved.find("A3K9M7") == std::string::npos);
    CHECK(viewer::protectSecret(desk, L"A3K9M7") != saved); // encrypted, not just encoded
    std::wstring code;
    CHECK(viewer::openSecret(desk, saved, code) && code == L"A3K9M7");
    for (const viewer::Address& other : {viewer::Address{true, "192.0.2.1", 7444}, viewer::Address{false, "192.0.2.2", 7444}, viewer::Address{false, "192.0.2.1", 7445}}) {
        code.clear();
        CHECK(!viewer::openSecret(other, saved, code) && code.empty());
    }
    for (const std::string& broken : {std::string(), std::string("?"), std::string("c2VhbGVk"), saved.substr(0, saved.size() / 2)})
        CHECK(!viewer::openSecret(desk, broken, code) && code.empty());
    CHECK(viewer::protectSecret(desk, L"").empty());
}

std::string opened(const viewer::Address& address, const std::string& sealed) {
    std::wstring text;
    return viewer::openSecret(address, sealed, text) ? viewer::narrow(text) : std::string();
}

std::string codeOf(HostState& state) {
    std::lock_guard lock(state.mutex);
    return state.directCfg.token;
}

size_t devicesOf(HostState& state) {
    std::lock_guard lock(state.mutex);
    return state.pairing.book.devices.size();
}

void signingIn() {
    HostState state;
    state.directCfg.enabled = true;
    state.directCfg.token = "A3K9M7";
    Running host;
    registerDirectAuth(host.server, state);
    host.server.Get("/api/status", [](const Req&, Res& res) { res.set_content(kStatus, "application/json"); });
    host.start();
    viewer::Saved saved;
    std::wstring typed;
    {
        viewer::HostClient client(host.address());
        viewer::SignIn first;
        CHECK(viewer::signIn(client, typed, {}, first) == R::NeedCode && first.protectedKey.empty() && first.rejectedCode.empty() && !first.keyRejected);
        typed = L"WRONG1";
        viewer::SignIn wrong;
        CHECK(viewer::signIn(client, typed, {}, wrong) == R::Wrong && typed.empty() && wrong.protectedKey.empty() && wrong.rejectedCode.empty());
        typed = L"A3K9M7";
        viewer::SignIn right;
        CHECK(viewer::signIn(client, typed, {}, right) == R::Ok && typed.empty() && right.status.displays.size() == 2);
        saved.protectedKey = right.protectedKey;
        CHECK(opened(host.address(), saved.protectedKey).size() == 64 && opened(host.address(), saved.protectedKey) == client.key());
        CHECK(codeOf(state) != "A3K9M7" && devicesOf(state) == 1); // the code is used up
        wchar_t name[MAX_COMPUTERNAME_LENGTH + 1];
        DWORD n = ARRAYSIZE(name);
        CHECK(GetComputerNameW(name, &n) && state.pairing.book.devices[0].name == viewer::narrow({name, n}));
        viewer::SignIn again; // still logged in
        CHECK(viewer::signIn(client, typed, {}, again) == R::Ok && again.protectedKey.empty());
    }
    {
        viewer::HostClient client(host.address()); // the viewer was started again
        const std::string code = codeOf(state);
        typed = viewer::widen(code); // not needed, so it stays good for another device
        viewer::SignIn in;
        CHECK(viewer::signIn(client, typed, saved, in) == R::Ok && typed.empty() && in.status.displays.size() == 2);
        CHECK(in.protectedKey.empty() && !in.keyRejected && codeOf(state) == code && devicesOf(state) == 1);
    }
    bool found = false;
    CHECK(removeDevices(state, "", found, nullptr) && found); // in the list on the host
    {
        viewer::HostClient client(host.address());
        viewer::SignIn gone, fresh;
        CHECK(viewer::signIn(client, typed, saved, gone) == R::NeedCode && gone.keyRejected && gone.protectedKey.empty() && client.key().empty());
        typed = viewer::widen(codeOf(state));
        CHECK(viewer::signIn(client, typed, saved, fresh) == R::Ok && fresh.keyRejected && !fresh.protectedKey.empty() && fresh.protectedKey != saved.protectedKey);
    }
    {
        std::lock_guard lock(state.mutex);
        state.authFailures.clear();
        state.directCfg.token.clear(); // a guest is in control: no code at all
    }
    {
        viewer::HostClient client(host.address());
        viewer::SignIn paused;
        typed = L"A3K9M7";
        CHECK(viewer::signIn(client, typed, {}, paused) == R::Paused && paused.protectedKey.empty());
    }
}

// The host was updated: the code this computer had is the old code there now.
void fromBeforeKeys() {
    HostState state;
    state.directCfg.enabled = true;
    state.directCfg.token = "B4L8N6";
    state.pairing.book.oldCode = "A3K9M7";
    state.pairing.book.oldCodeUntil = INT64_MAX;
    Running host;
    registerDirectAuth(host.server, state);
    host.server.Get("/api/status", [](const Req&, Res& res) { res.set_content(kStatus, "application/json"); });
    host.start();
    const std::string sealed = viewer::protectSecret(host.address(), L"A3K9M7");
    std::wstring typed;
    // A viewer up to 0.5.1 kept the code to type it; a newer one that signed in to a host up to 0.5.1 has it as its key.
    for (const viewer::Saved& saved : {viewer::Saved{{}, sealed}, viewer::Saved{sealed, {}}}) {
        viewer::HostClient client(host.address());
        viewer::SignIn in;
        CHECK(viewer::signIn(client, typed, saved, in) == R::Ok && in.rejectedCode.empty() && !in.keyRejected);
        const std::string key = opened(host.address(), in.protectedKey);
        CHECK(key.size() == 64 && key == client.key() && codeOf(state) == "B4L8N6");
        viewer::HostClient later(host.address());
        viewer::SignIn next;
        CHECK(viewer::signIn(later, typed, {in.protectedKey, {}}, next) == R::Ok && next.protectedKey.empty());
    }
    CHECK(devicesOf(state) == 2);
    {
        std::lock_guard lock(state.mutex);
        state.pairing.book.oldCode.clear(); // 30 days later
    }
    viewer::HostClient client(host.address());
    viewer::SignIn late;
    CHECK(viewer::signIn(client, typed, {{}, sealed}, late) == R::Wrong && late.rejectedCode == sealed && late.protectedKey.empty());
}

// A host up to 0.5.1: its cookie is the code, and it stays good until the code is reset.
void olderHost() {
    Running host;
    std::string code = "A3K9M7", sent;
    int logins = 0;
    host.server.Get("/api/status", [&](const Req& r, Res& res) {
        if (r.get_header_value("Cookie") == "tr_direct=" + code) return res.set_content(kStatus, "application/json");
        res.status = 401;
        res.set_content(R"({"error":"Log in.","authRequired":true})", "application/json");
    });
    host.server.Post("/api/auth", [&](const Req& r, Res& res) {
        ++logins;
        const auto doc = JsonDoc::parse(r.body);
        if (doc.root().str("token") != code) { res.status = 401; return res.set_content(R"({"error":"Wrong.","authRequired":true})", "application/json"); }
        res.set_header("Set-Cookie", "tr_direct=" + code + "; Path=/; HttpOnly; SameSite=Lax; Max-Age=31536000");
        res.set_content(R"({"ok":true})", "application/json");
    });
    host.start();
    std::wstring typed = L"A3K9M7";
    viewer::SignIn first, next, reset;
    { viewer::HostClient client(host.address()); CHECK(viewer::signIn(client, typed, {}, first) == R::Ok); }
    CHECK(opened(host.address(), first.protectedKey) == "A3K9M7");
    { viewer::HostClient client(host.address()); CHECK(viewer::signIn(client, typed, {first.protectedKey, {}}, next) == R::Ok); }
    CHECK(logins == 1 && next.protectedKey.empty());
    code = "B4L8N6";
    { viewer::HostClient client(host.address()); CHECK(viewer::signIn(client, typed, {first.protectedKey, {}}, reset) == R::NeedCode); }
    CHECK(logins == 1 && reset.keyRejected);
}

// What reaches the host, seen from its side.
void savedSecretsStayWhereTheyBelong() {
    Running host;
    std::string wants = "auth-required";
    int codes = 0, passwords = 0;
    std::string body, cookie;
    int answer = 401;
    host.server.Get("/api/status", [&](const Req& r, Res& res) {
        cookie = r.get_header_value("Cookie");
        res.status = 401;
        res.set_content("{\"error\":\"Log in.\",\"code\":\"" + wants + "\"}", "application/json");
    });
    host.server.Post("/api/auth", [&](const Req& r, Res& res) { ++codes; body = r.body; res.status = answer; res.set_content("{}", "application/json"); });
    host.server.Post("/api/auth/password", [&](const Req& r, Res& res) { ++passwords; body = r.body; res.set_content("{}", "application/json"); });
    host.start();
    viewer::HostClient client(host.address());
    const std::string code = viewer::protectSecret(host.address(), L"A3K9M7");
    std::wstring typed;

    viewer::SignIn elsewhere; // saved for another port of the same computer
    const std::string others = viewer::protectSecret({false, "127.0.0.1", host.port == 65535 ? 1 : host.port + 1}, L"A3K9M7");
    CHECK(viewer::signIn(client, typed, {others, others}, elsewhere) == R::NeedCode && codes == 0 && elsewhere.rejectedCode.empty());
    CHECK(cookie.empty() && !elsewhere.keyRejected);

    viewer::SignIn wrong; // tried once
    CHECK(viewer::signIn(client, typed, {{}, code}, wrong) == R::Wrong && codes == 1 && wrong.rejectedCode == code);
    CHECK(body.starts_with("{\"token\":\"A3K9M7\",\"device\":\"") && wrong.detail.find("A3K9M7") == std::string::npos);
    answer = 429;
    viewer::SignIn limited; // the host did not look at it, so it may still be right
    CHECK(viewer::signIn(client, typed, {{}, code}, limited) == R::Limited && codes == 2 && limited.rejectedCode.empty());

    viewer::SignIn key; // shown once, then forgotten
    CHECK(viewer::signIn(client, typed, {viewer::protectSecret(host.address(), L"0123abcd"), {}}, key) == R::NeedCode && key.keyRejected);
    CHECK(cookie == "tr_direct=0123abcd" && codes == 2 && key.detail.find("0123abcd") == std::string::npos);
    CHECK(viewer::signIn(client, typed, {}, key) == R::NeedCode && cookie.empty());

    wants = "password-required";
    viewer::SignIn asked, given;
    CHECK(viewer::signIn(client, typed, {{}, code}, asked) == R::NeedPassword && codes == 2 && passwords == 0); // a code is not a password
    typed = L"a password";
    viewer::signIn(client, typed, {{}, code}, given);
    CHECK(passwords == 1 && codes == 2 && body == "{\"password\":\"a password\"}" && typed.empty() && given.protectedKey.empty()); // and is not kept
}

// An internet host counts the guesses of a device it knows separately. The viewer has to bring back what it was given.
void deviceMark() {
    Running host;
    std::string sent, statusCookie;
    int issued = 0;
    bool in = false;
    const std::string mark(64, 'a'), second(64, 'b');
    host.server.Get("/api/status", [&](const Req& r, Res& res) {
        statusCookie += r.get_header_value("Cookie");
        if (in) return res.set_content(kStatus, "application/json");
        res.status = 401;
        res.set_content(R"({"code":"password-required"})", "application/json");
    });
    host.server.Post("/api/auth/password", [&](const Req& r, Res& res) {
        sent = r.get_header_value("Cookie");
        in = r.body.find("right") != std::string::npos;
        if (!in) { res.status = 401; return res.set_content("{}", "application/json"); }
        res.cookies = {"other=" + std::string(700, 'x') + "; Path=/", "tr_pw=1; HttpOnly; Path=/", "tr_device=" + (issued++ ? second : mark) + "; HttpOnly; Path=/"};
        res.set_content("{}", "application/json");
    });
    host.start();
    std::string detail;
    std::wstring typed = L"right";
    {
        viewer::HostClient client(host.address());
        CHECK(client.login(R::NeedPassword, typed, detail) == R::Ok && sent.empty() && client.deviceMark() == mark);
    }
    in = false;
    statusCookie.clear();
    {
        viewer::HostClient client(host.address()); // the viewer was started again
        client.showDeviceMark(mark);
        viewer::RemoteStatus status;
        CHECK(client.status(status, detail) == R::NeedPassword && statusCookie == "tr_device=" + mark); // a mark signs nobody in
        typed = L"wrong";
        CHECK(client.login(R::NeedPassword, typed, detail) == R::Wrong && sent == "tr_device=" + mark && client.deviceMark() == mark);
        typed = L"right";
        CHECK(client.login(R::NeedPassword, typed, detail) == R::Ok && sent == "tr_device=" + mark && client.deviceMark() == second);
    }
    viewer::HostClient broken(host.address()); // nothing but a mark goes into the header
    broken.showDeviceMark("x\r\nEvil: 1");
    typed = L"right";
    CHECK(broken.login(R::NeedPassword, typed, detail) == R::Ok && sent.empty());
}

void unreachable() {
    int port;
    { Running gone; gone.start(); port = gone.port; }
    viewer::HostClient client({false, "127.0.0.1", port});
    viewer::RemoteStatus status;
    std::string detail;
    CHECK(client.status(status, detail) == R::Unreachable && !detail.empty());
    std::wstring typed;
    viewer::SignIn in; // what was saved is not to blame
    CHECK(viewer::signIn(client, typed, {viewer::protectSecret(client.address(), L"0123abcd"), viewer::protectSecret(client.address(), L"A3K9M7")}, in) == R::Unreachable);
    CHECK(in.rejectedCode.empty() && !in.keyRejected && client.key() == "0123abcd");
}

} // namespace

// What the viewer asks for while a session goes on, from a client of its own.
void duringASession() {
    Running host;
    std::string sound, stream, speaker, clipboard = "over there", cookie;
    int refuse = 0;
    host.server.Get("/api/status", [&](const Req& r, Res& res) {
        std::string body = kStatus;
        if (!refuse) body.insert(1, "\"speaker\":true,");
        res.set_content(body, "application/json");
    });
    auto answered = [&](Res& res) { if (refuse) { res.status = refuse; res.set_content(R"({"error":"No."})", "application/json"); } return refuse != 0; };
    host.server.Post("/api/sessions/{session}/audio", [&](const Req& r, Res& res) {
        if (answered(res)) return;
        sound = r.path + r.body;
        res.set_content(R"({"sdp":"v=0\r\n"})", "application/json");
    });
    host.server.Post("/api/sessions/{session}/stream", [&](const Req& r, Res& res) { if (!answered(res)) { stream = r.path + r.body; res.set_content("{}", "application/json"); } });
    host.server.Post("/api/sessions/{session}/speaker", [&](const Req& r, Res& res) { if (!answered(res)) { speaker = r.path + r.body; res.set_content("{}", "application/json"); } });
    host.server.Get("/api/clipboard", [&](const Req&, Res& res) {
        if (!answered(res)) res.set_content("{\"text\":" + viewer::jsonString(clipboard) + "}", "application/json");
    });
    host.server.Post("/api/clipboard", [&](const Req& r, Res& res) {
        if (answered(res)) return;
        cookie = r.get_header_value("Cookie");
        clipboard = JsonDoc::parse(r.body).root().str("text");
        res.set_content("{}", "application/json");
    });
    host.start();
    viewer::HostClient first(host.address());
    first.setKey("0123abcd");
    viewer::RemoteStatus status;
    std::string detail, text;
    CHECK(first.status(status, detail) == R::Ok && status.speaker);
    const auto side = first.another();
    CHECK(side->address() == first.address());
    CHECK(side->offerSound("abc", "v=0\r\n", text) == 200 && text == "v=0\r\n" && sound == "/api/sessions/abc/audio{\"sdp\":\"v=0\\u000d\\u000a\"}");
    CHECK(side->changeStream("abc", "{\"fps\":30}") == 200 && stream == "/api/sessions/abc/stream{\"fps\":30}");
    CHECK(side->setSpeaker("abc", false) == 200 && speaker == "/api/sessions/abc/speaker{\"on\":false}");
    CHECK(side->setSpeaker("abc", true) == 200 && speaker == "/api/sessions/abc/speaker{\"on\":true}");
    CHECK(side->clipboard(text) == 200 && text == "over there");
    for (const std::string& copied : {std::string("\xED\x95\x9C\r\n\t\"\\\x01"), std::string(viewer::HostClient::kMaxClipboard, 'x')}) {
        CHECK(side->setClipboard(copied) == 200 && clipboard == copied && cookie == "tr_direct=0123abcd");
        CHECK(side->clipboard(text) == 200 && text == copied);
    }
    CHECK(side->setClipboard(std::string(viewer::HostClient::kMaxClipboard + 1, 'x')) == 413 && clipboard.size() == viewer::HostClient::kMaxClipboard);
    CHECK(side->setClipboard(std::string(1024 * 1024, '\x01')) == 413); // six times as long on the way
    for (const int code : {403, 423, 500}) {
        refuse = code;
        CHECK(side->setClipboard("no") == code && side->clipboard(text) == code && side->setSpeaker("abc", false) == code);
        CHECK(side->changeStream("abc", "{}") == code && side->offerSound("abc", "", text) == code);
    }
    CHECK(first.status(status, detail) == R::Ok && !status.speaker); // a host up to 0.7.0 does not say
    viewer::HostClient nobody({false, "127.0.0.1", 1});
    CHECK(nobody.setClipboard("no") == 0 && nobody.clipboard(text) == 0);
}

// Sizes of displays, and a virtual one.
void otherSizes() {
    Running host;
    std::string asked;
    int refuse = 0;
    const std::string row = R"("name":"Virtual Display","pixelWidth":2560,"pixelHeight":1440,"refreshRate":60,"isVirtual":true,"canRestore":false)";
    auto answer = [&](const char* method, const std::string& json) {
        return [&, method, json](const Req& r, Res& res) {
            asked = method + (" " + r.path + r.body) + " " + r.segment;
            if (refuse) res.status = refuse;
            res.set_content(refuse ? R"({"error":"No.","code":"vdd-not-installed"})" : json, "application/json");
        };
    };
    host.server.Get("/api/status", answer("GET", R"({"name":"PC","displayModes":true,"virtualDisplays":true,"virtualDisplayDriverInstalled":true,"codecs":[],"displays":[)"
                                                 R"({"id":"\\\\.\\DISPLAY1","pixelWidth":1920,"pixelHeight":1080,"primary":true,"canRestore":true},{"id":"v 1",)" + row +
                                                 R"(}],"lan":[{"mac":"02:00:5e:00:53:01","ip":"192.0.2.10","broadcast":"192.0.2.255","subnet":"192.0.2.0/24"},{"mac":"?"}]})"));
    host.server.Get("/api/displays/{id}/modes", answer("GET", R"([{"width":1920,"height":1080},{"width":1280,"height":720},{"width":0,"height":5},7])"));
    host.server.Post("/api/displays/{id}/mode", answer("POST", "{\"id\":\"v2\",\"reconnectRequired\":true," + row + "}"));
    host.server.Post("/api/displays", answer("POST", "{\"id\":\"v2\"," + row + "}"));
    host.server.Delete("/api/displays/{id}", [&](const Req& r, Res& res) { asked = "DELETE " + r.segment; res.status = refuse ? refuse : 204; });
    host.start();
    viewer::HostClient client(host.address());
    viewer::RemoteStatus status;
    std::string detail;
    CHECK(client.status(status, detail) == R::Ok && status.displayModes && status.virtualDisplays && status.virtualDriver && status.displays.size() == 2);
    CHECK(status.displays[0].canRestore && !status.displays[0].isVirtual && status.displays[1].isVirtual && status.displays[1].height == 1440);
    CHECK(status.lan.size() == 1 && status.lan[0] == (LanInterface{"", "02:00:5E:00:53:01", "192.0.2.10", "192.0.2.255", "192.0.2.0/24"}));
    using Size = viewer::HostClient::Size;
    std::vector<Size> sizes{{1, 1}};
    const std::string id = status.displays[0].id; // of a Windows host: with backslashes
    CHECK(client.displaySizes(id, sizes) == 200 && sizes == (std::vector<Size>{{1920, 1080}, {1280, 720}}) && asked.ends_with(" " + id));
    viewer::RemoteDisplay now;
    bool reconnect = false;
    CHECK(client.resizeDisplay("v 1", "abc", {2560, 1440}, now, reconnect) == 200 && reconnect && now.id == "v2" && now.width == 2560 && now.isVirtual);
    CHECK(asked.find(R"({"width":2560,"height":1440,"sessionID":"abc"} v 1)") != std::string::npos);
    CHECK(client.resizeDisplay(id, "abc", {}, now, reconnect) == 200 && asked.find(R"({"restore":true,"sessionID":"abc"})") != std::string::npos);
    viewer::RemoteDisplay added;
    CHECK(client.addVirtualDisplay({1280, 800}, added) == 200 && added.id == "v2" && asked.find(R"(/api/displays{"width":1280,"height":800})") != std::string::npos);
    CHECK(client.removeVirtualDisplay(id) == 204 && asked == "DELETE " + id);
    for (const int code : {404, 412, 422}) {
        refuse = code;
        added = {};
        CHECK(client.addVirtualDisplay({1280, 800}, added) == code && added.id.empty() && client.removeVirtualDisplay("v2") == code);
        CHECK(client.resizeDisplay("v2", "abc", {1280, 720}, now, reconnect) == code && client.displaySizes("v2", sizes) == code && sizes.empty());
    }
}

int main() {
    duringASession();
    otherSizes();
    directNetwork();
    password();
    savedSecrets();
    signingIn();
    fromBeforeKeys();
    olderHost();
    savedSecretsStayWhereTheyBelong();
    deviceMark();
    unreachable();
    std::puts("test_host_client passed");
}
