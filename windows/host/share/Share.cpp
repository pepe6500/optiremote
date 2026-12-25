#include "Share.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>

namespace tv::share {
namespace {
constexpr size_t kMaxPast = 8;
constexpr uint64_t kPastLifeMs = 10 * 60 * 1000;

bool sameSecret(std::string_view a, std::string_view b) {
    if (a.empty() || a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

uint64_t left(uint64_t deadline, uint64_t now) { return deadline > now ? deadline - now : 0; }

bool isHiddenCodePoint(uint32_t c) {
    return c < 0x20 || (c >= 0x7F && c <= 0x9F) || c == 0x00AD || c == 0x061C || c == 0x180E ||
           (c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) ||
           c == 0xFEFF || (c >= 0xFFF0 && c <= 0xFFFB) || (c >= 0xE0000 && c <= 0xE007F);
}
bool isBlankCodePoint(uint32_t c) {
    return c == 0x20 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F ||
           c == 0x205F || c == 0x3000 || c == 0x3164 || c == 0x115F || c == 0x1160 || c == 0xFFA0 || c == 0x2800;
}
} // namespace

const char* phaseName(Phase phase) {
    switch (phase) {
    case Phase::Waiting: return "waiting";
    case Phase::Requested: return "requested";
    case Phase::Active: return "active";
    case Phase::Idle: break;
    }
    return "idle";
}

const char* endName(End end) {
    switch (end) {
    case End::Cancelled: return "cancelled";
    case End::CodeExpired: return "code-expired";
    case End::Denied: return "denied";
    case End::NoAnswer: return "no-answer";
    case End::TimeUp: return "time-up";
    case End::OwnerEnded: return "owner-ended";
    case End::GuestLeft: return "guest-left";
    case End::GuestGone: return "guest-gone";
    case End::WindowGone: return "window-gone";
    case End::None: break;
    }
    return "";
}

bool minutesAllowed(int minutes) { return minutes == 15 || minutes == 30 || minutes == 60; }

std::string normalizeCode(std::string_view typed) {
    std::string digits;
    for (char c : typed) {
        if (c >= '0' && c <= '9') digits.push_back(c);
        else if (c != ' ' && c != '-' && c != '\t' && c != '\r' && c != '\n') return {};
        if (digits.size() > kCodeDigits) return {};
    }
    return digits.size() == kCodeDigits ? digits : std::string{};
}

std::string groupedCode(std::string_view digits) {
    std::string out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && i % 4 == 0) out.push_back('-');
        out.push_back(digits[i]);
    }
    return out;
}

std::string cleanGuestName(std::string_view typed) {
    if (typed.empty() || typed.size() > 1024) return {};
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, typed.data(), static_cast<int>(typed.size()),
                            nullptr, 0) <= 0) {
        return {};
    }
    std::string out;
    size_t kept = 0;
    bool gap = false;
    for (size_t i = 0; i < typed.size() && kept < kMaxNameChars;) {
        const auto lead = static_cast<unsigned char>(typed[i]);
        const size_t len = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
        uint32_t c = len == 1 ? lead : lead & (0xFFu >> (len + 1));
        for (size_t k = 1; k < len; ++k) c = (c << 6) | (static_cast<unsigned char>(typed[i + k]) & 0x3Fu);
        if (isBlankCodePoint(c) || c == '\t' || c == '\n' || c == '\r') {
            gap = !out.empty();
        } else if (!isHiddenCodePoint(c)) {
            if (gap) { out.push_back(' '); gap = false; ++kept; }
            if (kept < kMaxNameChars) { out.append(typed.substr(i, len)); ++kept; }
        }
        i += len;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string attemptKey(std::string_view address) {
    const std::string text(address);
    in6_addr v6{};
    if (inet_pton(AF_INET6, text.c_str(), &v6) == 1 && !IN6_IS_ADDR_V4MAPPED(&v6)) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string key = "v6/";
        for (int i = 0; i < 8; ++i) {
            key.push_back(kHex[v6.s6_addr[i] >> 4]);
            key.push_back(kHex[v6.s6_addr[i] & 15]);
        }
        return key;
    }
    return text.empty() ? std::string("unknown") : text;
}

Via viaForAddress(std::string_view address) {
    std::string text(address);
    if (text.starts_with("::ffff:") && text.find('.') != std::string::npos) text.erase(0, 7);
    in_addr v4{};
    if (inet_pton(AF_INET, text.c_str(), &v4) == 1) {
        const auto* b = reinterpret_cast<const uint8_t*>(&v4);
        const bool home = b[0] == 127 || b[0] == 10 || (b[0] == 172 && b[1] >= 16 && b[1] <= 31) ||
                          (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254);
        return home ? Via::Lan : Via::Internet;
    }
    in6_addr v6{};
    if (auto zone = text.find('%'); zone != std::string::npos) text.erase(zone);
    if (inet_pton(AF_INET6, text.c_str(), &v6) == 1) {
        const bool home = IN6_IS_ADDR_LOOPBACK(&v6) || IN6_IS_ADDR_LINKLOCAL(&v6) || (v6.s6_addr[0] & 0xFE) == 0xFC;
        return home ? Via::Lan : Via::Internet;
    }
    return Via::Internet;
}

Share::Share()
    : Share([] { return static_cast<uint64_t>(GetTickCount64()); },
            [](uint8_t* out, size_t size) {
                return BCryptGenRandom(nullptr, out, static_cast<ULONG>(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
            }) {}

Share::Share(Now now, Random random) : now_(std::move(now)), random_(std::move(random)) {}

std::string Share::randomHexLocked(size_t bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    uint8_t raw[32]{};
    if (bytes > sizeof(raw) || !random_(raw, bytes)) return {};
    std::string out;
    out.reserve(bytes * 2);
    for (size_t i = 0; i < bytes; ++i) {
        out.push_back(kHex[raw[i] >> 4]);
        out.push_back(kHex[raw[i] & 15]);
    }
    SecureZeroMemory(raw, sizeof(raw));
    return out;
}

std::string Share::randomCodeLocked() {
    std::string out;
    for (int round = 0; round < 64 && out.size() < kCodeDigits; ++round) {
        uint8_t raw[32]{};
        if (!random_(raw, sizeof(raw))) return {};
        for (uint8_t b : raw) {
            // 250 is the largest multiple of ten that fits; the rest would favour small digits.
            if (b < 250 && out.size() < kCodeDigits) out.push_back(static_cast<char>('0' + b % 10));
        }
    }
    return out.size() == kCodeDigits ? out : std::string{};
}

void Share::endLocked(End reason, uint64_t now) {
    if (phase_ == Phase::Idle) return;
    if (!ticket_.empty()) {
        if (past_.size() >= kMaxPast) past_.erase(past_.begin());
        past_.push_back({ticket_, name_, reason, now});
    }
    phase_ = Phase::Idle;
    lastEnd_ = reason;
    endedSinceTick_ = true;
    minutes_ = 0;
    deadlineMs_ = 0;
    code_.clear();
    window_.clear();
    request_.clear();
    ticket_.clear();
    guest_.clear();
    name_.clear();
}

void Share::advanceLocked(uint64_t now) {
    std::erase_if(past_, [&](const Past& p) { return now - p.atMs >= kPastLifeMs; });
    if (phase_ == Phase::Idle) return;
    if (now >= deadlineMs_) {
        endLocked(phase_ == Phase::Waiting ? End::CodeExpired
                  : phase_ == Phase::Requested ? End::NoAnswer : End::TimeUp, now);
    } else if (now - windowSeenMs_ >= kWindowSilenceMs) {
        endLocked(End::WindowGone, now);
    } else if (phase_ == Phase::Active && now - guestSeenMs_ >= kGuestAbsenceMs) {
        endLocked(End::GuestGone, now);
    }
}

CreateResult Share::create(int minutes, Created& out) {
    if (!minutesAllowed(minutes)) return CreateResult::BadMinutes;
    std::lock_guard lock(mutex_);
    const uint64_t now = now_();
    advanceLocked(now);
    if (phase_ != Phase::Idle) return CreateResult::Busy;
    std::string code = randomCodeLocked();
    std::string window = randomHexLocked(16);
    if (code.empty() || window.empty()) return CreateResult::NoRandom;
    phase_ = Phase::Waiting;
    lastEnd_ = End::None;
    minutes_ = minutes;
    deadlineMs_ = now + kCodeLifeMs;
    windowSeenMs_ = now;
    code_ = code;
    window_ = window;
    out.code = std::move(code);
    out.window = std::move(window);
    return CreateResult::Ok;
}

OwnerView Share::view(std::string_view window) {
    std::lock_guard lock(mutex_);
    const uint64_t now = now_();
    advanceLocked(now);
    if (phase_ != Phase::Idle && sameSecret(window, window_)) windowSeenMs_ = now;
    OwnerView out;
    out.phase = phase_;
    out.lastEnd = phase_ == Phase::Idle ? lastEnd_ : End::None;
    out.minutes = minutes_;
    out.remainingMs = left(deadlineMs_, now);
    out.request = request_;
    out.guestName = name_;
    out.via = via_;
    return out;
}

bool Share::decide(std::string_view window, std::string_view request, bool allow) {
    std::lock_guard lock(mutex_);
    const uint64_t now = now_();
    advanceLocked(now);
    if (phase_ != Phase::Requested || !sameSecret(window, window_) || !sameSecret(request, request_)) return false;
    windowSeenMs_ = now;
    if (!allow) {
        endLocked(End::Denied, now);
        return true;
    }
    std::string guest = randomHexLocked(8);
    if (guest.empty()) return false;
    guest_ = std::move(guest);
    phase_ = Phase::Active;
    deadlineMs_ = now + static_cast<uint64_t>(minutes_) * 60000;
    guestSeenMs_ = now;
    request_.clear();
    return true;
}

bool Share::end(End reason) {
    std::lock_guard lock(mutex_);
    const uint64_t now = now_();
    advanceLocked(now);
    if (phase_ == Phase::Idle) return false;
    endLocked(reason, now);
    return true;
}

bool Share::endFrom(Via via, End reason) {
    std::lock_guard lock(mutex_);
    const uint64_t now = now_();
    advanceLocked(now);
    if ((phase_ != Phase::Requested && phase_ != Phase::Active) || via_ != via) return false;
    endLocked(reason, now);
    return true;
}

int Share::retryAfter(Tries& tries, const std::string& peer, uint64_t now) {
    const auto old = [&](uint64_t t) { return now - t >= kTryWindowMs; };
    std::erase_if(tries.all, old);
    uint64_t oldest = 0;
    bool limited = false;
    if (tries.all.size() >= tries.overall) {
        oldest = tries.all.front();
        limited = true;
    }
    if (auto it = tries.byPeer.find(peer); it != tries.byPeer.end()) {
        std::erase_if(it->second, old);
        if (it->second.empty()) {
            tries.byPeer.erase(it);
        } else if (it->second.size() >= kTriesPerPeer) {
            oldest = std::max(oldest, it->second.front());
            limited = true;
        }
    }
    if (!limited) return 0;
    return static_cast<int>(std::max<uint64_t>(1, (oldest + kTryWindowMs - now + 999) / 1000));
}

void Share::recordTry(Tries& tries, const std::string& peer, uint64_t now) {
    tries.all.push_back(now);
    if (tries.byPeer.find(peer) == tries.byPeer.end() && tries.byPeer.size() >= tries.peers) {
        auto oldest = tries.byPeer.begin();
        for (auto it = tries.byPeer.begin(); it != tries.byPeer.end(); ++it) {
            if (it->second.back() < oldest->second.back()) oldest = it;
        }
        tries.byPeer.erase(oldest);
    }
    tries.byPeer[peer].push_back(now);
}

RequestResult Share::request(std::string_view code, std::string_view name, std::string_view peer, Via via,
                             std::string& ticketOut, int* retryAfterSeconds) {
    const std::string key = attemptKey(peer);
    const std::string digits = normalizeCode(code);
    std::string shown = cleanGuestName(name);
    std::lock_guard lock(mutex_);
    Tries& tries = via == Via::Internet ? internetTries_ : lanTries_;
    const uint64_t now = now_();
    advanceLocked(now);
    if (const int wait = retryAfter(tries, key, now); wait > 0) {
        if (retryAfterSeconds) *retryAfterSeconds = wait;
        return RequestResult::TooManyTries;
    }
    // Checked before the code so a missing name neither spends the code nor tells whether it was right.
    if (shown.empty()) return RequestResult::BadName;
    if (phase_ != Phase::Waiting || !sameSecret(digits, code_)) {
        recordTry(tries, key, now);
        return RequestResult::WrongCode;
    }
    std::string ticket = randomHexLocked(32);
    std::string request = randomHexLocked(8);
    if (ticket.empty() || request.empty()) return RequestResult::NoRandom;
    code_.clear();
    ticket_ = ticket;
    request_ = std::move(request);
    name_ = std::move(shown);
    via_ = via;
    phase_ = Phase::Requested;
    deadlineMs_ = now + kRequestLifeMs;
    ticketOut = std::move(ticket);
    return RequestResult::Ok;
}

bool Share::ticketMatchesLocked(std::string_view ticket) const {
    return phase_ != Phase::Idle && sameSecret(ticket, ticket_);
}

GuestView Share::guestView(std::string_view ticket) {
    std::lock_guard lock(mutex_);
    const uint64_t now = now_();
    advanceLocked(now);
    GuestView out;
    if (ticketMatchesLocked(ticket)) {
        out.state = phase_ == Phase::Active ? TicketState::Active : TicketState::Requested;
        out.remainingMs = left(deadlineMs_, now);
        out.name = name_;
        return out;
    }
    for (const auto& p : past_) {
        if (sameSecret(ticket, p.ticket)) {
            out.state = TicketState::Ended;
            out.end = p.end;
            out.name = p.name;
        }
    }
    return out;
}

bool Share::leave(std::string_view ticket) {
    std::lock_guard lock(mutex_);
    const uint64_t now = now_();
    advanceLocked(now);
    if (!ticketMatchesLocked(ticket)) return false;
    endLocked(End::GuestLeft, now);
    return true;
}

std::string Share::guestFor(std::string_view ticket) {
    std::lock_guard lock(mutex_);
    advanceLocked(now_());
    return phase_ == Phase::Active && ticketMatchesLocked(ticket) ? guest_ : std::string{};
}

bool Share::alive(std::string_view guest) {
    std::lock_guard lock(mutex_);
    advanceLocked(now_());
    return phase_ == Phase::Active && sameSecret(guest, guest_);
}

bool Share::locked() {
    std::lock_guard lock(mutex_);
    advanceLocked(now_());
    return phase_ == Phase::Active;
}

bool Share::busy() {
    std::lock_guard lock(mutex_);
    advanceLocked(now_());
    return phase_ == Phase::Requested || phase_ == Phase::Active;
}

int Share::cookieSeconds(std::string_view ticket) {
    std::lock_guard lock(mutex_);
    const uint64_t now = now_();
    advanceLocked(now);
    if (!ticketMatchesLocked(ticket)) return 0;
    uint64_t ms = left(deadlineMs_, now);
    if (phase_ == Phase::Requested) ms += static_cast<uint64_t>(minutes_) * 60000;
    return static_cast<int>((ms + 999) / 1000);
}

bool Share::tick(bool guestConnected) {
    std::lock_guard lock(mutex_);
    const uint64_t now = now_();
    if (guestConnected && phase_ == Phase::Active) guestSeenMs_ = now;
    advanceLocked(now);
    return std::exchange(endedSinceTick_, false);
}

} // namespace tv::share
