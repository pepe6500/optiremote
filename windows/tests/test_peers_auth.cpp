#include <winsock2.h>
#include <ws2tcpip.h>
#include "HostInternal.h"
#include "SettingsStore.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace tv;
using namespace tv::host_detail;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                            \
        }                                                                        \
    } while (0)

namespace {

struct HttpReply {
    int status = 0;
    std::string headers;
    std::string body;
};

HttpReply rawRequest(int port, const std::string& method, const std::string& path,
                     const std::string& hostHeader,
                     const std::vector<std::pair<std::string, std::string>>& extraHeaders = {},
                     const std::string& body = {}) {
    HttpReply out;
    SOCKET fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) return out;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(fd);
        return out;
    }

    std::string req = method + " " + path + " HTTP/1.1\r\n"
                      "Host: " + hostHeader + "\r\n"
                      "Connection: close\r\n";
    for (const auto& [k, v] : extraHeaders) {
        req += k + ": " + v + "\r\n";
    }
    if (!body.empty()) {
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n" + body;

    size_t sent = 0;
    while (sent < req.size()) {
        int n = send(fd, req.data() + sent, static_cast<int>(req.size() - sent), 0);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }

    std::string raw;
    char buf[4096];
    for (;;) {
        int n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
    }
    closesocket(fd);

    const size_t sep = raw.find("\r\n\r\n");
    if (sep == std::string::npos) return out;
    out.headers = raw.substr(0, sep);
    out.body = raw.substr(sep + 4);
    const size_t sp1 = out.headers.find(' ');
    if (sp1 != std::string::npos) {
        out.status = std::atoi(out.headers.c_str() + sp1 + 1);
    }
    return out;
}

} // namespace

int main() {
    HostState state;
    state.test = false;
    state.localKey = settings::generateLocalKey();
    state.net.authority = "win.ts.net:7443";
    state.net.selfIps = {"100.64.0.10"};
    TailnetPeer viewerPeer;
    viewerPeer.id = "viewer-phone";
    viewerPeer.name = "Phone";
    viewerPeer.dns = "phone.ts.net";
    viewerPeer.os = "iOS";
    viewerPeer.online = true;
    viewerPeer.ips = {"100.64.0.99"};
    state.net.peers.push_back(viewerPeer);

    state.directCfg.enabled = true;
    state.directCfg.token = "A3K9M7";
    const std::string directKey(64, 'c');
    state.pairing.book.devices.push_back({"phone", pairing::hashKey(directKey), "Phone", time(nullptr), time(nullptr)});

    std::atomic<bool> trustedProxy{true};
    state.tailscaleProxyVerifier = [&](int, int) { return trustedProxy.load(); };

    http::Server mainSrv;
    CHECK(mainSrv.wsaOk());
    const int mainPort = mainSrv.bind_to_any_port("127.0.0.1");
    CHECK(mainPort > 0);
    state.port = mainPort;
    state.localHost = "127.0.0.1:" + std::to_string(mainPort);
    state.local = [&](const Req& r) {
        if (r.get_header_value("Host") != state.localHost || r.has_header("X-Forwarded-For")) return false;
        return constantTimeEqual(r.get_header_value("X-TailRemote-Local"), state.localKey);
    };

    ProgressiveDiscovery progDisc;
    std::atomic<bool> quitting{false};
    registerTailnetAuth(mainSrv, state);
    registerPeersRoute(mainSrv, state, progDisc, quitting);
    registerPasswordRoutes(mainSrv, state, false);
    mainSrv.Get("/api/status", [](const Req&, Res& res) { replyEmpty(res); });
    mainSrv.Get("/api/device", [](const Req&, Res& res) { replyEmpty(res); });
    mainSrv.Post("/api/settings", [&](const Req& r, Res& res) {
        if (!state.local(r)) return replyError(res, "Local settings required", 403);
        auto doc = MutJsonDoc::object();
        doc.root().set("ok", true);
        reply(res, doc);
    });

    http::Server directSrv;
    CHECK(directSrv.wsaOk());
    const int directPort = directSrv.bind_to_any_port("127.0.0.1");
    CHECK(directPort > 0);
    registerDirectAuth(directSrv, state);
    registerPeersRoute(directSrv, state, progDisc, quitting);

    std::thread mainThread([&] { mainSrv.listen_after_bind(); });
    std::thread directThread([&] { directSrv.listen_after_bind(); });

    int rc = 0;
    do {
        // 1. Local panel request -> 200
        auto rLocal = rawRequest(mainPort, "GET", "/api/peers", state.localHost,
                                 {{"X-TailRemote-Local", state.localKey}});
        auto localJson = JsonDoc::parse(rLocal.body);
        if (rLocal.status != 200 || !localJson || !localJson.root().isArray()) {
            std::fprintf(stderr, "FAIL: local /api/peers status=%d body=%s\n", rLocal.status, rLocal.body.c_str());
            rc = 1;
            break;
        }

        // 2. Tailnet device: nothing before a password is set, then only with it
        auto tailnet = [&](const std::string& method, const std::string& path, const std::string& cookie = {},
                           const std::string& body = {}, const std::string& ip = "100.64.0.99") {
            std::vector<std::pair<std::string, std::string>> headers = {
                {"X-Forwarded-For", ip}, {"Origin", "https://win.ts.net:7443"}, {"Content-Type", "application/json"}};
            if (!cookie.empty()) headers.push_back({"Cookie", cookie});
            return rawRequest(mainPort, method, path, "win.ts.net:7443", headers, body);
        };
        auto localPost = [&](const std::string& path, const std::string& body) {
            return rawRequest(mainPort, "POST", path, state.localHost,
                              {{"X-TailRemote-Local", state.localKey}, {"Origin", "http://" + state.localHost},
                               {"Content-Type", "application/json"}}, body);
        };
        auto cookieOf = [](const HttpReply& r) {
            const std::string mark = "Set-Cookie: tr_pw=";
            const size_t at = r.headers.find(mark);
            if (at == std::string::npos) return std::string{};
            const size_t from = at + 12;
            return r.headers.substr(from, r.headers.find(';', from) - from);
        };
        const std::string right = R"({"password":"correct horse"})";
        const std::string wrong = R"({"password":"correct horsf"})";
        auto expect = [&](const char* what, bool ok) {
            if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); rc = 1; }
        };

        auto rNotSet = tailnet("GET", "/api/peers");
        expect("closed before a password is set",
               rNotSet.status == 401 && rNotSet.body.find("password-not-set") != std::string::npos);
        expect("no sign-in before a password is set", tailnet("POST", "/api/auth/password", {}, right).status == 401);
        expect("remote cannot set the password", tailnet("POST", "/api/password", {}, right).status == 401);
        expect("short password refused", localPost("/api/password", R"({"password":"short"})").status == 400);
        expect("local can set the password", localPost("/api/password", right).status == 200);
        expect("only a verifier is kept",
               state.passwordVerifier.starts_with("pbkdf2-sha256$") &&
                   state.passwordVerifier.find("correct") == std::string::npos);
        for (const char* path : {"/api/status", "/api/peers", "/api/clipboard", "/api/displays", "/%61pi/status"}) {
            auto r = tailnet("GET", path);
            expect(path, r.status == 401 && r.body.find("password-required") != std::string::npos);
        }
        expect("offer needs the password", tailnet("POST", "/api/offer", {}, "{}").status == 401);
        expect("upload needs the password", tailnet("POST", "/api/files/upload", {}, "x").status == 401);
        expect("discovery stays open", tailnet("GET", "/api/device").status == 200);

        auto rWrong = tailnet("POST", "/api/auth/password", {}, wrong);
        expect("wrong password", rWrong.status == 401 && cookieOf(rWrong).empty());
        auto rRight = tailnet("POST", "/api/auth/password", {}, right);
        const std::string cookie = cookieOf(rRight);
        expect("right password", rRight.status == 200 && !cookie.empty());
        expect("cookie flags",
               rRight.headers.find("; HttpOnly; Secure; SameSite=Strict; Path=/") != std::string::npos);
        expect("signed in", tailnet("GET", "/api/status", cookie).status == 200);
        state.net.peers.front().ips.push_back("100.64.0.98");
        state.net.peers.front().ips.push_back("100.64.0.66");
        expect("cookie is bound to the device",
               tailnet("GET", "/api/status", cookie, {}, "100.64.0.98").status == 401);
        expect("signed in is not local", tailnet("POST", "/api/password", cookie, R"({"clear":true})").status == 403);
        for (int i = 0; i < 5; ++i) tailnet("POST", "/api/auth/password", {}, wrong, "100.64.0.66");
        expect("locked out after five", tailnet("POST", "/api/auth/password", {}, right, "100.64.0.66").status == 429);
        expect("others are not", tailnet("POST", "/api/auth/password", {}, right, "100.64.0.98").status == 200);
        if (rc != 0) break;

        auto rTailnet = tailnet("GET", "/api/peers", cookie);
        auto tailnetJson = JsonDoc::parse(rTailnet.body);
        if (rTailnet.status != 200 || !tailnetJson || !tailnetJson.root().isArray() || rTailnet.body != rLocal.body) {
            std::fprintf(stderr, "FAIL: tailnet /api/peers status=%d body=%s\n", rTailnet.status, rTailnet.body.c_str());
            rc = 1;
            break;
        }

        // 3. Direct Network authenticated request -> 403
        auto rDirectAuth = rawRequest(directPort, "GET", "/api/peers",
                                      "127.0.0.1:" + std::to_string(directPort),
                                      {{"Cookie", "tr_direct=" + directKey}});
        if (rDirectAuth.status != 403) {
            std::fprintf(stderr, "FAIL: direct auth /api/peers status=%d\n", rDirectAuth.status);
            rc = 1;
            break;
        }

        // 4. Direct Network unauthenticated request -> 401/403
        auto rDirectUnauth = rawRequest(directPort, "GET", "/api/peers",
                                        "127.0.0.1:" + std::to_string(directPort));
        if (rDirectUnauth.status != 401 && rDirectUnauth.status != 403) {
            std::fprintf(stderr, "FAIL: direct unauth /api/peers status=%d\n", rDirectUnauth.status);
            rc = 1;
            break;
        }

        // 5. Unauthenticated / untrusted remote requests on main listener -> 403
        auto rNoXff = rawRequest(mainPort, "GET", "/api/peers", "win.ts.net:7443");
        auto rWrongHost = rawRequest(mainPort, "GET", "/api/peers", "other.ts.net:7443",
                                     {{"X-Forwarded-For", "100.64.0.99"}});
        auto rUnknownIp = rawRequest(mainPort, "GET", "/api/peers", "win.ts.net:7443",
                                     {{"X-Forwarded-For", "100.64.0.200"}});
        auto rFunnel = rawRequest(mainPort, "GET", "/api/peers", "win.ts.net:7443",
                                  {{"X-Forwarded-For", "100.64.0.99"}, {"Tailscale-Funnel-Request", "?1"}});
        trustedProxy.store(false);
        auto rUntrustedProxy = rawRequest(mainPort, "GET", "/api/peers", "win.ts.net:7443",
                                          {{"X-Forwarded-For", "100.64.0.99"}});
        trustedProxy.store(true);
        if (rNoXff.status != 403 || rWrongHost.status != 403 || rUnknownIp.status != 403 ||
            rFunnel.status != 403 || rUntrustedProxy.status != 403) {
            std::fprintf(stderr, "FAIL: unauth checks %d %d %d %d %d\n",
                         rNoXff.status, rWrongHost.status, rUnknownIp.status,
                         rFunnel.status, rUntrustedProxy.status);
            rc = 1;
            break;
        }

        // 6. Local-only admin route remains 403 for Tailscale remote viewer
        auto rRemoteSettings = rawRequest(mainPort, "POST", "/api/settings", "win.ts.net:7443",
                                          {{"X-Forwarded-For", "100.64.0.99"},
                                           {"Cookie", cookie},
                                           {"Origin", "https://win.ts.net:7443"},
                                           {"Content-Type", "application/json"}},
                                          "{}");
        if (rRemoteSettings.status != 403) {
            std::fprintf(stderr, "FAIL: remote /api/settings status=%d\n", rRemoteSettings.status);
            rc = 1;
            break;
        }

        // 7. A new password signs everyone out
        expect("change the password", localPost("/api/password", R"({"password":"battery staple"})").status == 200);
        expect("old sign-in ended", tailnet("GET", "/api/status", cookie).status == 401);
        expect("remove the password", localPost("/api/password", R"({"clear":true})").status == 200);
        expect("closed again",
               tailnet("GET", "/api/status").body.find("password-not-set") != std::string::npos);
    } while (false);

    quitting.store(true);
    mainSrv.stop();
    directSrv.stop();
    mainThread.join();
    directThread.join();
    if (progDisc.worker.joinable()) progDisc.worker.join();

    if (rc == 0) std::puts("test_peers_auth: PASS");
    return rc;
}
