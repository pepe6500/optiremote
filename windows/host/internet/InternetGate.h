#pragma once
#include "HostInternal.h"
#include "PasswordCheck.h"
#include <deque>

// The door of the internet listener. Everything that comes in through the public address passes
// Gate::judge, and nothing else decides what a request may do.
namespace tv::internet {

struct Caller {
    // A guest is someone the owner let in for a while (share/Share.h). Until then he is a stranger.
    enum class Kind { Stranger, Guest, Owner };
    Kind kind = Kind::Stranger;
    std::string id;      // Names the sign-in or the share. A session belongs to the id that opened it.
    std::string guest;   // Which guest of share::Share
};

// Wrong passwords. Each device that has signed in before (`device`, see Gate::deviceOf) has a count of its own, so
// what strangers do never holds it up. Everyone else is counted by address and all together, against guessing spread
// over many addresses. When that total is reached, an address still gets one wrong password every ten minutes, so
// that three addresses cannot lock out a new phone; that ends at kTotal + kFirstTries, 150 in ten minutes or 21600 a day.
class LoginLimit {
public:
    static constexpr uint64_t kShortMs = 60'000, kLongMs = 600'000;
    static constexpr size_t kPerShort = 5, kPerLong = 10, kTotal = 30, kFirstTries = 120;

    struct Who {
        std::string name;      // An address, or the hash of a device's mark
        bool device = false;
        bool operator==(const Who&) const = default;
    };
    // Seconds until the next try. 0: now.
    int retryAfter(const Who& who, uint64_t nowMs) const;
    void failed(const Who& who, uint64_t nowMs);
    void succeeded(const Who& who);
    bool allHeldUp(uint64_t nowMs) const;
    void forget() { failures_.clear(); }

private:
    struct Failure { Who who; uint64_t at; };
    std::deque<Failure> failures_;
};

// A device that has signed in with the password. It keeps a random mark in a cookie; here is only the hash of it.
// The mark opens nothing. It only decides whose count a wrong password goes to.
struct KnownDevice {
    std::string hash;
    int64_t since = 0, used = 0;   // Unix seconds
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

    // Puts judge() in front of every route and adds the routes for signing in and for asking to be let in.
    void guard(http::Server& server);

    Caller callerOf(const host_detail::Req& r) const { return judge(r).caller; }
    bool isOwner(const host_detail::Req& r) const {
        const auto v = judge(r);
        return v.allowed && v.caller.kind == Caller::Kind::Owner;
    }
    Media mediaFor(const host_detail::Req& r) const;

    // What the listener puts up with from people who have not signed in.
    http::Limits limits() const;

    // Whether this sign-in still stands. An open session counts as using it.
    bool keepsSignIn(const std::string& callerId);
    void signOutEveryone();
    void forgetFailures();

    std::vector<KnownDevice> devices() const;
    void setDevices(std::vector<KnownDevice> devices);
    std::function<void()> devicesChanged;   // Called without any lock held
    std::vector<LoginRecord> recentLogins() const;
    bool allHeldUp() const;

private:
    void signIn(const host_detail::Req& r, host_detail::Res& res);
    void note(bool ok, const std::string& address);
    // The hash of the mark this request carries, or nothing when we did not give it out.
    std::string deviceOf(const host_detail::Req& r) const;
    void heardFrom(const std::string& address);
    bool isKnownAddress(const std::string& address) const;

    host_detail::HostState& state_;
    // Never held while taking state_.mutex. The other way round is fine.
    mutable std::mutex mutex_;
    std::mutex kdf_;
    std::string host_, outside_;
    uint16_t firstPort_ = 0, lastPort_ = 0;
    mutable pwa_sessions_t signIns_{};
    LoginLimit limit_;
    std::vector<KnownDevice> devices_;
    std::vector<std::string> checking_;                      // Addresses whose password is being checked right now
    std::vector<std::pair<std::string, uint64_t>> heard_;    // Addresses that signed-in devices use
    std::string guestAddress_, guestThere_;                  // Where the present guest was last heard from
    std::deque<LoginRecord> logins_;
};

} // namespace tv::internet
