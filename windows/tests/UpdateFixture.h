#pragma once
// A release of our own for the update tests: a key made for this run, and a server on 127.0.0.1.
#include <winsock2.h>
#include "ProtectedFs.h"
#include "updater/SignedUpdate.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::_Exit(1);                                                                  \
        }                                                                                   \
    } while (0)

namespace fixture {

namespace fs = tv::fs;
namespace update = tv::update;

class Key {
public:
    Key() {
        CHECK(BCryptGenerateKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, &key_, 256, 0) == 0 && BCryptFinalizeKeyPair(key_, 0) == 0);
        uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64];
        ULONG size = 0;
        CHECK(BCryptExportKey(key_, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob, sizeof(blob), &size, 0) == 0 && size == sizeof(blob));
        std::copy(blob + sizeof(BCRYPT_ECCKEY_BLOB), blob + sizeof(blob), publicPart.begin());
    }
    std::string sign(const std::string& data) const {
        uint8_t digest[32], signature[64];
        ULONG size = 0;
        CHECK(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, PUCHAR(data.data()), ULONG(data.size()), digest, sizeof(digest)) == 0);
        CHECK(BCryptSignHash(key_, nullptr, digest, sizeof(digest), signature, sizeof(signature), &size, 0) == 0 && size == 64);
        return {signature, signature + 64};
    }
    update::PublicKey publicPart{};

private:
    BCRYPT_KEY_HANDLE key_ = nullptr;
};

struct Reply {
    int status = 200;
    std::string body;
    long long claims = -1;            // a Content-Length that is not true
    std::string location;             // for a redirect
    std::function<void()> beforeBody; // what happens while the client waits
};

class Server {
public:
    Server() {
        WSADATA data;
        CHECK(WSAStartup(MAKEWORD(2, 2), &data) == 0);
        listener_ = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof(at);
        CHECK(bind(listener_, reinterpret_cast<sockaddr*>(&at), sizeof(at)) == 0 && listen(listener_, 16) == 0);
        CHECK(getsockname(listener_, reinterpret_cast<sockaddr*>(&at), &size) == 0);
        origin = "http://127.0.0.1:" + std::to_string(ntohs(at.sin_port));
        thread_ = std::thread([this] {
            for (SOCKET s; (s = accept(listener_, nullptr, nullptr)) != INVALID_SOCKET;) std::thread([this, s] { answer(s); }).detach();
        });
    }
    ~Server() { stop(); }
    void stop() {
        if (listener_ != INVALID_SOCKET) closesocket(std::exchange(listener_, INVALID_SOCKET));
        if (thread_.joinable()) thread_.join();
    }
    void set(const std::string& path, Reply reply) { std::lock_guard lock(mutex_); replies_[path] = std::move(reply); }
    void remove(const std::string& path) { std::lock_guard lock(mutex_); replies_.erase(path); }
    int asked(const std::string& path) { std::lock_guard lock(mutex_); return asked_[path]; }
    std::string origin;

private:
    void answer(SOCKET s) {
        std::string request;
        char buffer[2048];
        while (request.find("\r\n\r\n") == request.npos) {
            const int n = recv(s, buffer, sizeof(buffer), 0);
            if (n <= 0) { closesocket(s); return; }
            request.append(buffer, size_t(n));
        }
        const std::string path = request.substr(4, request.find(' ', 4) - 4);
        Reply reply{404};
        {
            std::lock_guard lock(mutex_);
            ++asked_[path];
            if (const auto at = replies_.find(path); at != replies_.end()) reply = at->second;
        }
        const long long length = reply.claims < 0 ? static_cast<long long>(reply.body.size()) : reply.claims;
        std::string head = "HTTP/1.1 " + std::to_string(reply.status) + " x\r\nConnection: close\r\nContent-Length: " + std::to_string(length) + "\r\n";
        if (!reply.location.empty()) head += "Location: " + reply.location + "\r\n";
        head += "\r\n";
        send(s, head.data(), int(head.size()), 0);
        if (reply.beforeBody) reply.beforeBody();
        for (size_t sent = 0; sent < reply.body.size();) {
            const int n = send(s, reply.body.data() + sent, int(reply.body.size() - sent), 0);
            if (n <= 0) break;
            sent += size_t(n);
        }
        shutdown(s, SD_SEND);
        while (recv(s, buffer, sizeof(buffer), 0) > 0) {}
        closesocket(s);
    }

    SOCKET listener_ = INVALID_SOCKET;
    std::thread thread_;
    std::mutex mutex_;
    std::map<std::string, Reply> replies_;
    std::map<std::string, int> asked_;
};

inline std::string hashOf(const std::string& data) {
    uint8_t digest[32];
    CHECK(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, PUCHAR(data.data()), ULONG(data.size()), digest, sizeof(digest)) == 0);
    std::string text;
    for (uint8_t b : digest) { char h[3]; std::snprintf(h, sizeof(h), "%02x", b); text += h; }
    return text;
}

struct World {
    Key key;
    Server server;
    std::wstring manifestUrl = std::wstring(server.origin.begin(), server.origin.end()) + L"/latest/update.json";
    std::string prefix = server.origin + "/releases/download/";
    update::Trust trust{manifestUrl.c_str(), prefix, key.publicPart, true};

    std::string manifest(const std::string& version, const char* file, const std::string& url, const std::string& hash, long long size) const {
        return "{\"version\":\"" + version + "\",\"notes\":\"what changed\",\"files\":{\"" + file + "\":{\"url\":\"" + url + "\",\"sha256\":\"" + hash +
               "\",\"size\":" + std::to_string(size) + "}}}";
    }
    void publish(const std::string& manifest, const std::string& signature) {
        server.set("/latest/update.json", {200, manifest});
        server.set("/latest/update.json.sig", {200, signature});
    }
    // A release with this content behind file. What the server really sends for it can be changed afterwards.
    void release(const std::string& version, const char* file, const std::string& content) {
        const std::string text = manifest(version, file, prefix + "v" + version + "/file", hashOf(content), static_cast<long long>(content.size()));
        publish(text, key.sign(text));
        server.set(path(version), {200, content});
    }
    static std::string path(const std::string& version) { return "/releases/download/v" + version + "/file"; }
};
inline World& world() { static World w; return w; }

} // namespace fixture

namespace tv::update {
const Trust& trust() { return fixture::world().trust; } // in place of UpdateTrust.cpp
} // namespace tv::update
