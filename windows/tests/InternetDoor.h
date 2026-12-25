#pragma once
// The internet listener with its real gate and limits, and visitors who come from many addresses.
#include "InternetFixture.h"
#include "I18n.h"

using namespace fixture;
using namespace tv::host_detail;

inline constexpr const char* kHost = "myhome.duckdns.org";
inline constexpr const char* kPassword = "correct horse battery";
inline const std::string kOrigin = std::string("https://") + kHost;

inline int gPort = 0;

// Every address in 127.0.0.0/8 is this PC, so one PC can play many visitors.
inline SOCKET connectFrom(const char* from) {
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
inline std::string exchange(const std::string& bytes, const char* from = "127.0.0.1", int waitMs = 5000) {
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
inline Reply ask(Ask what, const char* from = "127.0.0.1") {
    std::string text = exchange(what.text(), from);
    Reply out;
    takeReply(text, out);
    return out;
}
inline Ask get(const std::string& path, const std::string& cookie = {}, const std::string& host = kHost) {
    Ask a{"GET", path, {}, {{"Host", host}}};
    if (!cookie.empty()) a.headers.push_back({"Cookie", cookie});
    return a;
}
inline Ask post(const std::string& path, const std::string& body, const std::string& cookie = {}, const std::string& origin = kOrigin) {
    Ask a{"POST", path, body, {{"Host", kHost}, {"Content-Type", "application/json"}}};
    if (!origin.empty()) a.headers.push_back({"Origin", origin});
    if (!cookie.empty()) a.headers.push_back({"Cookie", cookie});
    return a;
}
inline std::string passwordBody(const std::string& password) { return R"({"password":")" + password + "\"}"; }

// One more request on a connection that stays open. Status 0: the server has closed it.
inline Reply askOn(SOCKET s, const Ask& what) {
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
inline bool stillOpen(SOCKET s) {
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
    explicit Door(const std::function<void(http::Limits&)>& change = {}) {
        state.web = i18n::toWide(TV_WEB_DIR);
        state.available = [] { return std::vector<Display>{}; };
        state.local = [](const Req&) { return false; };
        char verifier[PWA_VERIFIER_CAP];
        CHECK(pwa_make_verifier(kPassword, strlen(kPassword), verifier));
        state.passwordVerifier = verifier;
        auto limits = gate.limits();
        if (change) change(limits);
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
