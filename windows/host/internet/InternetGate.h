#pragma once
#include "HostInternal.h"
#include <deque>

// The door of the internet listener. Everything that comes in through the public address passes
// Gate::judge, and nothing else decides what a request may do.
namespace tv::internet {

inline constexpr size_t kMinPasswordChars = 12;
size_t passwordChars(std::string_view password);

struct Caller {
    enum class Kind { Stranger, Owner };
    Kind kind = Kind::Stranger;
    std::string id;   // Names the sign-in. A session belongs to the id that opened it.
};

// Wrong passwords, counted per address and over all addresses together. The second count is what stops
// guessing spread over many addresses; an address that signed in lately is not held up by it.
class LoginLimit {
public:
    static constexpr uint64_t kShortMs = 60'000, kLongMs = 600'000, kKnownMs = 7ull * 24 * 60 * 60 * 1000;
    static constexpr size_t kPerShort = 5, kPerLong = 10, kTotal = 30;

    // Seconds until this address may try again. 0: now.
    int retryAfter(const std::string& address, uint64_t nowMs) const;
    void failed(const std::string& address, uint64_t nowMs);
    void succeeded(const std::string& address, uint64_t nowMs);
    bool knows(const std::string& address, uint64_t nowMs) const;
    bool allHeldUp(uint64_t nowMs) const;
    void forget() { failures_.clear(); known_.clear(); }

private:
    struct Failure { std::string address; uint64_t at; bool counted; };
    std::deque<Failure> failures_;
    std::vector<std::pair<std::string, uint64_t>> known_;
};

struct LoginRecord {
    int64_t at = 0;       // Unix seconds
    bool ok = false;
    std::string from;     // Address without its last part
};
std::string maskAddress(const std::string& address);

class Gate {
public:
    struct Verdict {
        bool allowed = false;
        int status = 200;
        const char* code = "";
        const char* message = "";
        Caller caller;
    };
    // Where the video goes: the addresses to offer, best first, and the UDP ports to use.
    struct Media {
        std::vector<std::string> addresses;
        uint16_t firstPort = 0, lastPort = 0;
    };

    explicit Gate(host_detail::HostState& state) : state_(state) {}

    // `host` is exactly what a browser sends in the Host header for our address.
    void open(std::string host, uint16_t firstUdpPort, uint16_t lastUdpPort);
    void setOutsideAddress(std::string address);

    // The one place that says whose request this is and whether it may go on.
    Verdict judge(const host_detail::Req& r) const;

    // Puts judge() in front of every route and adds the sign-in route.
    void guard(http::Server& server);

    Caller callerOf(const host_detail::Req& r) const { return judge(r).caller; }
    bool isOwner(const host_detail::Req& r) const {
        const auto v = judge(r);
        return v.allowed && v.caller.kind == Caller::Kind::Owner;
    }
    Media mediaFor(const host_detail::Req& r) const;

    bool knows(const std::string& address) const;
    void signOutEveryone();
    std::vector<LoginRecord> recentLogins() const;
    bool allHeldUp() const;

private:
    void signIn(const host_detail::Req& r, host_detail::Res& res);
    void note(bool ok, const std::string& address);

    host_detail::HostState& state_;
    // Never held while taking state_.mutex. The other way round is fine.
    mutable std::mutex mutex_;
    std::mutex kdf_;
    std::string host_, outside_;
    uint16_t firstPort_ = 0, lastPort_ = 0;
    mutable pwa_sessions_t signIns_{};
    LoginLimit limit_;
    std::deque<LoginRecord> logins_;
};

} // namespace tv::internet
