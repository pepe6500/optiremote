#pragma once
#include "SmallContainers.h"
#include "../../shared/transfer_pacer.h"
#include <winsock2.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tv::http {
class TransferPacer {
public:
    void sessionStarted();
    void sessionEnded();
    void noteCongestion();
    uint64_t reserveDeadlineNs(size_t bytes);
    void pace(size_t bytes, const std::atomic<bool>* abort = nullptr);

private:
    static uint64_t monotonicNowNs();

    std::atomic<uint64_t> capBytesPerSec_{0};
    std::mutex mutex_;
    int activeSessions_ = 0;
    tr_pacer_clock_t clock_{};
};

TransferPacer& globalTransferPacer();

using Fields = tv::FlatMap<std::string, std::string>;
struct Request {
    std::string method, path, segment, body, remote_addr;
    int remote_port{};
    uint64_t contentLength{};
    Fields headers, params;
    // Set by the pre-routing handler when the caller is a temporary-share guest; empty for everyone else.
    mutable std::string guest;
    // Likewise the paired device that sent this over Direct Network.
    mutable std::string device;
    bool has_header(std::string_view key) const;
    std::string get_header_value(std::string_view key) const;
    bool has_param(const std::string& key) const { return params.contains(key); }
    std::string get_param_value(const std::string& key) const;
};
using Sink = std::function<bool(const char*, size_t)>;
using ContentReader = std::function<bool(const Sink&)>;
struct Response {
    int status = 200;
    Fields headers;
    std::string body;
    uint64_t fileSize{};
    std::function<bool(const Sink&)> provider;
    const std::atomic<bool>* stopFlag = nullptr;
    // Longest time the whole answer may take to leave. 0: only each send on its own is limited.
    DWORD sendBudgetMs = 0;
    std::vector<std::string> cookies;   // Each becomes a Set-Cookie line of its own
    bool vouched = false;               // Someone who has signed in is asking. See Limits::strangers.
    void set_header(std::string key, std::string value) { headers[std::move(key)] = std::move(value); }
    void set_content(std::string data, std::string type);
    bool file(const std::wstring& path, std::string type);
    bool file(HANDLE handle, std::string type);
};

// Encryption on top of an accepted socket. The server keeps owning the socket.
class Tunnel {
public:
    virtual ~Tunnel() = default;
    // Bytes read, or 0 and below when the connection ended or `budgetMs` ran out.
    virtual int read(char* out, int size, DWORD budgetMs) = 0;
    // `deadline` is in GetTickCount64 time. 0: none.
    virtual bool write(const char* data, size_t size, ULONGLONG deadline) = 0;
    virtual void finish() = 0;
};
using TunnelFactory = std::function<std::unique_ptr<Tunnel>(SOCKET, DWORD budgetMs)>;

struct Limits {
    size_t headerBytes = 65536;
    size_t bodyBytes = 0;    // For bodies a route takes whole. 0: the route checks for itself.
    DWORD handshakeMs = 10000;
    DWORD headerMs = 30000;
    DWORD idleMs = 30000;
    size_t connections = 64;
    size_t perAddress = 0;   // 0: no limit
    // A stranger is a connection whose latest request was not vouched for (Response::vouched). When their room is
    // used up, the one that has been a stranger the longest is cut off for the next. 0: nobody is a stranger
    size_t strangers = 0, strangersPerAddress = 0;
    DWORD strangerMs = 0;           // How long a connection may stay a stranger,
    size_t strangerRequests = 0;    // and how much it may ask for as one
    // New connections in ten seconds. Each costs a key exchange before anything is known about it. 0: no limit
    size_t arrivals = 0, arrivalsPerAddress = 0;
    std::function<bool(const std::string& address)> known;   // Someone signed in from there lately
};

// Counts new connections in spans of ten seconds. An address someone signed in from has a count of its own.
class Arrivals {
public:
    static constexpr uint64_t kSpanMs = 10'000;
    static constexpr size_t kQuiet = 8, kStretch = 10;
    bool admit(const std::string& address, bool known, const Limits& limits, uint64_t nowMs);

private:
    uint64_t since_ = 0;
    size_t strangers_ = 0;
    std::unordered_map<std::string, size_t> from_;
};

class Server {
public:
    enum class HandlerResponse { Handled, Unhandled };
    using Handler = std::function<void(const Request&, Response&)>;
    using StreamHandler = std::function<void(const Request&, Response&, const ContentReader&)>;
    using PreRoute = std::function<HandlerResponse(const Request&, Response&)>;
    Server();
    ~Server();
    bool wsaOk() const { return wsaOk_; }
    void Get(std::string path, Handler h) { routes.push_back({"GET", std::move(path), std::move(h), {}}); }
    void Delete(std::string path, Handler h) { routes.push_back({"DELETE", std::move(path), std::move(h), {}}); }
    void Post(std::string path, Handler h) { routes.push_back({"POST", std::move(path), std::move(h), {}}); }
    void Post(std::string path, StreamHandler h) { routes.push_back({"POST", std::move(path), {}, std::move(h)}); }
    void set_pre_routing_handler(PreRoute h) { pre = std::move(h); }
    template <class Fn> void eachRoute(Fn fn) const { for (const auto& r : routes) fn(r.method, r.path); }
    void mount(const std::wstring& path);
    // Both have to be set before the first connection.
    void encrypt(TunnelFactory factory) { tunnels = std::move(factory); }
    void restrict(Limits next) { limits = std::move(next); }
    int bind_to_any_port(const char* address) { return bind(address, 0); }
    bool bind_to_port(const char* address, int port) { return bind(address, port) > 0; }
    void listen_after_bind();
    void stop();
private:
    struct Route { std::string method, path; Handler handler; StreamHandler stream; };
    int bind(const char*, int);
    void serve(SOCKET, const std::string&, int, uint64_t begun);
    bool makeRoom(const std::string& address);
    bool staticFile(const std::string&, Response&) const;
    std::wstring root;
    std::vector<Route> routes;
    PreRoute pre;
    bool wsaOk_ = false;
    SOCKET listener = INVALID_SOCKET;
    std::atomic<bool> stopping_{false};
    std::mutex mutex;
    std::condition_variable done;
    struct Worker { SOCKET socket; std::string address; bool stranger; uint64_t since; bool leaving = false; };
    std::vector<Worker> workers;
    TunnelFactory tunnels;
    Limits limits;
    Arrivals arrivals;
};
} // namespace tv::http
