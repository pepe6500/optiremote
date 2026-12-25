#pragma once
#include "../SmallContainers.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// Temporary share: this PC's owner lends control to one other person for a while.
//
// This file holds every rule about codes, requests, approval and expiry, and nothing
// about HTTP, listeners or windows. Everything lives in memory: a restart ends the share.
// Time passes inside each call, so an expired share never authorizes anything even if
// nobody called tick().
namespace tv::share {

inline constexpr size_t kCodeDigits = 12;
inline constexpr uint64_t kCodeLifeMs = 5 * 60 * 1000;
inline constexpr uint64_t kRequestLifeMs = 60 * 1000;
// The window that made the code reports in about once a second. When it stops, nobody
// is left to see the bar or press "end", so the share ends.
inline constexpr uint64_t kWindowSilenceMs = 10 * 1000;
// A guest whose page is gone can come back within this time; after that the share ends.
inline constexpr uint64_t kGuestAbsenceMs = 3 * 60 * 1000;
inline constexpr size_t kTriesPerPeer = 5;
inline constexpr size_t kTriesOverall = 60;
inline constexpr uint64_t kTryWindowMs = 60 * 1000;
// Wrong codes from the internet are counted apart, so nobody out there can hold up a guest at home.
// The total is far above what the listener lets strangers send (Gate::limits(): 200 new connections in ten
// seconds, 5 tries for each address), so flooding it with wrong codes does not hold up the real guest either.
// A code lives five minutes: at most 60,000 of 10^12 are tried, and the owner still has to approve.
inline constexpr size_t kInternetTriesOverall = 10000;
inline constexpr size_t kMaxNameChars = 40;

enum class Phase : uint8_t { Idle, Waiting, Requested, Active };
enum class End : uint8_t {
    None, Cancelled, CodeExpired, Denied, NoAnswer, TimeUp, OwnerEnded, GuestLeft, GuestGone, WindowGone,
};
enum class Via : uint8_t { Lan, Internet };

const char* phaseName(Phase phase);
const char* endName(End end);

bool minutesAllowed(int minutes);
// Digits only; spaces and dashes that people read out or paste are ignored.
// Empty unless exactly kCodeDigits digits remain.
std::string normalizeCode(std::string_view typed);
// "1234-5678-9012"
std::string groupedCode(std::string_view digits);
// Removes control and direction-override characters, trims, and limits the length.
// Empty when nothing readable is left.
std::string cleanGuestName(std::string_view typed);
// What a wrong attempt is counted against: the address, or the /64 for IPv6.
std::string attemptKey(std::string_view address);
// Whether an address belongs to a home network. Anything unclear counts as the internet.
Via viaForAddress(std::string_view address);

struct Created {
    std::string code;    // digits only
    std::string window;  // secret of the window that made it; needed to approve
};

struct OwnerView {
    Phase phase = Phase::Idle;
    End lastEnd = End::None;   // why the previous share ended, while idle
    int minutes = 0;
    uint64_t remainingMs = 0;  // of the current phase
    std::string request;       // names the request being decided
    std::string guestName;
    Via via = Via::Lan;
};

enum class TicketState : uint8_t { Unknown, Requested, Active, Ended };
struct GuestView {
    TicketState state = TicketState::Unknown;
    End end = End::None;
    uint64_t remainingMs = 0;
    std::string name;
};

enum class CreateResult : uint8_t { Ok, Busy, BadMinutes, NoRandom };
enum class RequestResult : uint8_t { Ok, WrongCode, TooManyTries, BadName, NoRandom };

class Share {
public:
    using Now = std::function<uint64_t()>;
    using Random = std::function<bool(uint8_t*, size_t)>;

    Share();
    Share(Now now, Random random);
    void useClock(Now now) { std::lock_guard lock(mutex_); now_ = std::move(now); }  // for tests

    // --- the owner's side ---
    CreateResult create(int minutes, Created& out);
    // `window` keeps the share alive when it is the secret from create().
    OwnerView view(std::string_view window = {});
    // Only the window that made the code may answer, and only the request it is showing.
    bool decide(std::string_view window, std::string_view request, bool allow);
    // Ends whatever is going on. Returns false when there was nothing.
    bool end(End reason);
    // The same for a guest or a request that came in this way. A code nobody used yet stays.
    bool endFrom(Via via, End reason);

    // --- the guest's side ---
    RequestResult request(std::string_view code, std::string_view name, std::string_view peer, Via via,
                          std::string& ticketOut, int* retryAfterSeconds = nullptr);
    GuestView guestView(std::string_view ticket);
    // The guest's own exit, by ticket.
    bool leave(std::string_view ticket);
    // Identity of an approved guest whose time is not up; empty for everyone else.
    std::string guestFor(std::string_view ticket);
    // Whether that identity may still use this PC right now.
    bool alive(std::string_view guest);

    // True while a guest is in control: the PC's own screens must hide codes and lock settings.
    bool locked();
    // True from the moment someone asks until the end: not a time to restart the program.
    bool busy();
    // Lifetime of the guest's cookie in seconds from now.
    int cookieSeconds(std::string_view ticket);

    // Called a few times a second. Returns true when a share ended since the last call.
    bool tick(bool guestConnected);

private:
    struct Past {
        std::string ticket, name;
        End end = End::None;
        uint64_t atMs = 0;
    };

    // Wrong codes of the last minute.
    struct Tries {
        size_t overall, peers;  // how many are allowed together, and how many senders are told apart
        tv::FlatMap<std::string, std::vector<uint64_t>> byPeer;
        std::vector<uint64_t> all;
    };

    void advanceLocked(uint64_t now);
    void endLocked(End reason, uint64_t now);
    bool ticketMatchesLocked(std::string_view ticket) const;
    static int retryAfter(Tries& tries, const std::string& peer, uint64_t now);
    static void recordTry(Tries& tries, const std::string& peer, uint64_t now);
    std::string randomHexLocked(size_t bytes);
    std::string randomCodeLocked();

    Now now_;
    Random random_;
    std::mutex mutex_;
    Phase phase_ = Phase::Idle;
    End lastEnd_ = End::None;
    bool endedSinceTick_ = false;
    int minutes_ = 0;
    uint64_t deadlineMs_ = 0;
    uint64_t windowSeenMs_ = 0;
    uint64_t guestSeenMs_ = 0;
    std::string code_, window_, request_, ticket_, guest_, name_;
    Via via_ = Via::Lan;
    std::vector<Past> past_;
    Tries lanTries_{kTriesOverall, 256, {}, {}};
    Tries internetTries_{kInternetTriesOverall, 4096, {}, {}};
};

} // namespace tv::share
