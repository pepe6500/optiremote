#pragma once
// A bare HTTP client for the tests: what is sent and what comes back, byte for byte.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "json/Json.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

namespace rawhttp {
using Headers = std::vector<std::pair<std::string, std::string>>;

struct Reply {
    int status = 0;
    std::string headers, body;
    bool has(std::string_view text) const { return body.find(text) != std::string::npos; }
    std::string str(const char* key) const { return tv::JsonDoc::parse(body).root().str(key); }
    std::string code() const { return str("code"); }
    std::string header(const std::string& name) const {
        const size_t at = headers.find("\r\n" + name + ": ");
        if (at == std::string::npos) return {};
        const size_t from = at + name.size() + 4;
        return headers.substr(from, headers.find('\r', from) - from);
    }
    // The whole line, for its flags; empty when this cookie was not set.
    std::string cookieLine(const std::string& name) const {
        const std::string line = header("Set-Cookie");
        return line.starts_with(name + "=") ? line : std::string{};
    }
    std::string cookie(const std::string& name) const {
        const std::string line = cookieLine(name);
        return line.empty() ? line : line.substr(name.size() + 1, line.find(';') - name.size() - 1);
    }
};

inline Reply send(int port, const std::string& method, const std::string& path, const std::string& host,
                  const Headers& extra = {}, const std::string& body = {}, const char* from = "127.0.0.1") {
    Reply out;
    SOCKET fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(fd != INVALID_SOCKET);
    sockaddr_in addr{}, own{};
    own.sin_family = AF_INET;
    inet_pton(AF_INET, from, &own.sin_addr);
    CHECK(bind(fd, reinterpret_cast<sockaddr*>(&own), sizeof(own)) == 0);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    CHECK(connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n";
    for (const auto& [k, v] : extra) req += k + ": " + v + "\r\n";
    if (method == "POST") req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n" + body;
    size_t sent = 0;
    while (sent < req.size()) {
        const int n = ::send(fd, req.data() + sent, static_cast<int>(req.size() - sent), 0);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
    std::string raw;
    char buf[4096];
    for (int n; (n = recv(fd, buf, sizeof(buf), 0)) > 0;) raw.append(buf, static_cast<size_t>(n));
    closesocket(fd);
    const size_t sep = raw.find("\r\n\r\n");
    if (sep == std::string::npos) return out;
    out.headers = raw.substr(0, sep + 2);
    out.body = raw.substr(sep + 4);
    out.status = std::atoi(out.headers.c_str() + out.headers.find(' ') + 1);
    return out;
}
} // namespace rawhttp
