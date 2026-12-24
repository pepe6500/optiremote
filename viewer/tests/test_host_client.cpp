// The viewer's login against the host's own login code, over 127.0.0.1.
#include <winsock2.h>
#include "HostInternal.h"
#include "../windows/HostClient.h"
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

    viewer::HostClient plain({false, "192.0.2.1", 7444}); // refused before anything is sent
    secret = L"secret";
    CHECK(plain.login(R::NeedPassword, secret, detail) == R::Refused && secret.empty());
}

void unreachable() {
    int port;
    { Running gone; gone.start(); port = gone.port; }
    viewer::HostClient client({false, "127.0.0.1", port});
    viewer::RemoteStatus status;
    std::string detail;
    CHECK(client.status(status, detail) == R::Unreachable && !detail.empty());
}

} // namespace

int main() {
    directNetwork();
    password();
    unreachable();
    std::puts("test_host_client passed");
}
