// Rules of the temporary share: codes, requests, approval, expiry, limits, and what a guest's
// session lets through. No sockets, no windows, and a clock that only moves when told to.
#include <winsock2.h>
#include "rtc/Input.h"
#include "rtc/Session.h"
#include "share/DesktopGuard.h"
#include "share/GuestPolicy.h"
#include "share/Share.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            std::abort();                                                                          \
        }                                                                                          \
    } while (0)

namespace tv {
struct GuestSessionTestAccess {
    static void receive(Session& s, const void* data, size_t len) {
        Session::onDataChannelMessageCb(&s, static_cast<const uint8_t*>(data), len);
    }
    static uint64_t lastSas(Session& s) { return s.lastSasReqMs_.load(); }
    static bool closed(Session& s) { return s.closed_.load(); }
    static void paused(Session& s, bool on) { s.onGuestPaused(on); }
};
} // namespace tv

using namespace tv::share;

namespace {
constexpr uint64_t kMinute = 60 * 1000;

struct Fixture {
    uint64_t now = 1000000;
    uint8_t next = 1;
    Share share{[this] { return now; },
                [this](uint8_t* out, size_t size) {
                    for (size_t i = 0; i < size; ++i) out[i] = next = static_cast<uint8_t>(next * 73 + 41);
                    return true;
                }};
    Created made;

    void create(int minutes = 30) { CHECK(share.create(minutes, made) == CreateResult::Ok); }
    // Moves the clock the way real life does: the owner's window keeps reporting in.
    void pass(uint64_t ms, bool guestConnected = true) {
        while (ms > 0) {
            const uint64_t step = ms < 1000 ? ms : 1000;
            now += step;
            ms -= step;
            share.tick(guestConnected);
            share.view(made.window);
        }
    }
    std::string ask(const char* name = "Ann", const char* peer = "192.0.2.10") {
        std::string ticket;
        CHECK(share.request(made.code, name, peer, Via::Lan, ticket) == RequestResult::Ok);
        return ticket;
    }
    std::string approve(int minutes = 30) {
        create(minutes);
        auto ticket = ask();
        CHECK(share.decide(made.window, share.view().request, true));
        return ticket;
    }
    RequestResult tryCode(const std::string& code, const char* peer) {
        std::string ticket;
        const auto r = share.request(code, "Ann", peer, Via::Lan, ticket);
        CHECK(ticket.empty() || r == RequestResult::Ok);
        return r;
    }
};

void codes() {
    Fixture f;
    f.create();
    CHECK(f.made.code.size() == 12);
    CHECK(f.made.code.find_first_not_of("0123456789") == std::string::npos);
    CHECK(groupedCode("123456789012") == "1234-5678-9012");
    CHECK(normalizeCode(" 1234-5678 9012\n") == "123456789012");
    CHECK(normalizeCode("12345678901").empty());
    CHECK(normalizeCode("1234567890123").empty());
    CHECK(normalizeCode("12345678901a").empty());
    for (int bad : {0, 1, 29, 31, 61, 600, -15}) CHECK(!minutesAllowed(bad));

    Share real;
    Created a, b;
    CHECK(real.create(15, a) == CreateResult::Ok);
    CHECK(real.end(End::Cancelled));
    CHECK(real.create(15, b) == CreateResult::Ok);
    CHECK(a.code != b.code && a.window != b.window);

    Share broken([] { return uint64_t{5}; }, [](uint8_t*, size_t) { return false; });
    CHECK(broken.create(15, a) == CreateResult::NoRandom);
    CHECK(broken.view().phase == Phase::Idle);
}

void codeLivesFiveMinutesAndIsUsedOnce() {
    Fixture f;
    f.create();
    f.pass(5 * kMinute - 1000);
    CHECK(f.share.view().phase == Phase::Waiting);
    f.pass(1000);
    CHECK(f.share.view().phase == Phase::Idle);
    CHECK(f.share.view().lastEnd == End::CodeExpired);
    CHECK(f.tryCode(f.made.code, "192.0.2.10") == RequestResult::WrongCode);

    f.create();
    const auto first = f.ask("Ann", "192.0.2.10");
    // The second person has the right code but comes too late.
    CHECK(f.tryCode(f.made.code, "192.0.2.11") == RequestResult::WrongCode);
    CHECK(f.share.guestView(first).state == TicketState::Requested);
    Created other;
    CHECK(f.share.create(30, other) == CreateResult::Busy);
    CHECK(f.share.decide(f.made.window, f.share.view().request, true));
    CHECK(f.tryCode(f.made.code, "192.0.2.12") == RequestResult::WrongCode);

    // Two at the very same moment: exactly one gets in.
    for (int round = 0; round < 50; ++round) {
        Share share;
        Created made;
        CHECK(share.create(30, made) == CreateResult::Ok);
        std::atomic<int> in{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i) {
            threads.emplace_back([&, i] {
                std::string ticket;
                const std::string peer = "192.0.2." + std::to_string(i + 1);
                if (share.request(made.code, "x", peer, Via::Lan, ticket) == RequestResult::Ok) ++in;
            });
        }
        for (auto& t : threads) t.join();
        CHECK(in == 1);
    }
}

void requestNeedsAnAnswer() {
    Fixture f;
    f.create();
    auto ticket = f.ask();
    CHECK(f.share.guestFor(ticket).empty());
    CHECK(!f.share.locked());
    CHECK(f.share.busy());
    f.pass(59 * 1000);
    CHECK(f.share.guestView(ticket).state == TicketState::Requested);
    f.pass(1000);
    CHECK(f.share.guestView(ticket).state == TicketState::Ended);
    CHECK(f.share.guestView(ticket).end == End::NoAnswer);
    CHECK(f.share.view().phase == Phase::Idle);

    f.create();
    ticket = f.ask();
    const std::string request = f.share.view().request;
    CHECK(!f.share.decide("", request, true));
    CHECK(!f.share.decide("0123", request, true));
    CHECK(!f.share.decide(f.made.window, "other", true));
    CHECK(f.share.decide(f.made.window, request, false));
    CHECK(f.share.guestView(ticket).end == End::Denied);
    // Refusing also uses up the code.
    CHECK(f.tryCode(f.made.code, "192.0.2.10") == RequestResult::WrongCode);
    CHECK(!f.share.decide(f.made.window, request, true));
}

void timeRunsOut() {
    for (int minutes : {15, 30, 60}) {
        Fixture f;
        const auto ticket = f.approve(minutes);
        const auto guest = f.share.guestFor(ticket);
        CHECK(!guest.empty() && guest != ticket);
        CHECK(f.share.locked());
        CHECK(f.share.cookieSeconds(ticket) == minutes * 60);
        f.pass(minutes * kMinute - 1);
        CHECK(f.share.alive(guest));
        f.now += 1;
        // No tick in between: the clock alone is enough.
        CHECK(!f.share.alive(guest));
        CHECK(f.share.guestFor(ticket).empty());
        CHECK(f.share.guestView(ticket).end == End::TimeUp);
        CHECK(!f.share.locked());
        CHECK(f.share.tick(false));
        CHECK(!f.share.tick(false));
    }
}

void endings() {
    Fixture f;
    auto ticket = f.approve();
    CHECK(f.share.end(End::OwnerEnded));
    CHECK(f.share.guestView(ticket).end == End::OwnerEnded);
    CHECK(!f.share.end(End::OwnerEnded));

    ticket = f.approve();
    CHECK(!f.share.leave("not-a-ticket"));
    CHECK(f.share.leave(ticket));
    CHECK(f.share.guestView(ticket).end == End::GuestLeft);
    CHECK(f.share.view().lastEnd == End::GuestLeft);

    // A dropped connection may come back; a long absence ends it.
    ticket = f.approve();
    f.pass(kGuestAbsenceMs - 1000, false);
    CHECK(!f.share.guestFor(ticket).empty());
    f.pass(1000, true);
    f.pass(kGuestAbsenceMs - 1000, false);
    CHECK(!f.share.guestFor(ticket).empty());
    f.pass(1000, false);
    CHECK(f.share.guestView(ticket).end == End::GuestGone);

    // Nobody sees the bar any more.
    ticket = f.approve();
    f.now += kWindowSilenceMs - 1;
    f.share.view("someone else");
    CHECK(f.share.locked());
    f.now += 1;
    CHECK(!f.share.locked());
    CHECK(f.share.guestView(ticket).end == End::WindowGone);

    // An old ticket stays dead during the next share, and is forgotten later.
    const auto old = ticket;
    ticket = f.approve();
    CHECK(f.share.guestFor(old).empty() && !f.share.guestFor(ticket).empty());
    f.pass(11 * kMinute);
    CHECK(f.share.guestView(old).state == TicketState::Unknown);
    CHECK(f.share.guestView("").state == TicketState::Unknown);
}

void attemptsAreLimited() {
    Fixture f;
    f.create();
    for (int i = 0; i < 5; ++i) CHECK(f.tryCode("000000000000", "192.0.2.50") == RequestResult::WrongCode);
    std::string ticket;
    int wait = 0;
    CHECK(f.share.request(f.made.code, "Ann", "192.0.2.50", Via::Lan, ticket, &wait) == RequestResult::TooManyTries);
    CHECK(wait > 0 && wait <= 60);
    CHECK(f.share.view().phase == Phase::Waiting);
    f.pass(kMinute);
    CHECK(f.tryCode(f.made.code, "192.0.2.50") == RequestResult::Ok);

    // Many addresses together.
    Fixture g;
    g.create();
    for (int i = 0; i < 60; ++i) {
        const std::string peer = "192.0.2." + std::to_string(i);
        CHECK(g.tryCode("000000000000", peer.c_str()) == RequestResult::WrongCode);
    }
    CHECK(g.tryCode("000000000000", "198.51.100.1") == RequestResult::TooManyTries);

    // Wrong codes from the internet do not hold up a guest at home, and the other way round.
    Fixture n;
    n.create();
    const auto fromAway = [&](const char* code, const std::string& peer) { return n.share.request(code, "Ann", peer, Via::Internet, ticket); };
    // More than the listener lets strangers send in a minute: 200 new connections in ten seconds, five tries for each address.
    for (int i = 0; i < 1400 * 5; ++i) CHECK(fromAway("000000000000", "a" + std::to_string(i / 5)) == RequestResult::WrongCode);
    CHECK(fromAway(n.made.code.c_str(), "a7") == RequestResult::TooManyTries && fromAway("", "b") == RequestResult::WrongCode);
    CHECK(n.tryCode("000000000000", "192.0.2.50") == RequestResult::WrongCode);
    CHECK(fromAway(n.made.code.c_str(), "b") == RequestResult::Ok);
    // There is an end to it: five minutes of guessing stay far from a millionth of all codes.
    Fixture m;
    m.create();
    size_t tried = 0;
    for (int i = 0; i < 12000; ++i)
        tried += m.share.request("000000000000", "Ann", "a" + std::to_string(i), Via::Internet, ticket) == RequestResult::WrongCode;
    CHECK(tried == kInternetTriesOverall && kInternetTriesOverall * (kCodeLifeMs / kTryWindowMs + 1) < 1000000);
    CHECK(m.tryCode(m.made.code, "192.0.2.50") == RequestResult::Ok);

    // Only those who came in that way go when the internet door closes.
    Fixture o;
    o.create();
    CHECK(!o.share.endFrom(Via::Internet, End::OwnerEnded) && o.share.view().phase == Phase::Waiting);
    CHECK(o.tryCode(o.made.code, "192.0.2.50") == RequestResult::Ok);
    CHECK(!o.share.endFrom(Via::Internet, End::OwnerEnded) && o.share.endFrom(Via::Lan, End::OwnerEnded));

    // One IPv6 home counts as one visitor, however many addresses it uses.
    CHECK(attemptKey("2001:db8:1:2::1") == attemptKey("2001:db8:1:2:ffff::9"));
    CHECK(attemptKey("2001:db8:1:2::1") != attemptKey("2001:db8:1:3::1"));
    CHECK(attemptKey("192.0.2.1") == "192.0.2.1");

    // A missing name does not cost the code.
    Fixture h;
    h.create();
    CHECK(h.share.request(h.made.code, "  \n", "192.0.2.1", Via::Lan, ticket) == RequestResult::BadName);
    CHECK(h.share.view().phase == Phase::Waiting);
}

void namesAndPlaces() {
    CHECK(cleanGuestName("  김 \t 민수\n") == "김 민수");
    CHECK(cleanGuestName("a\u202Eb\u200Bc") == "abc");
    CHECK(cleanGuestName("\u200B\u3000\u2060").empty());
    CHECK(cleanGuestName("bad\xFF").empty());
    CHECK(cleanGuestName(std::string(100, 'x')) == std::string(kMaxNameChars, 'x'));
    for (const char* home : {"192.168.0.7", "10.1.2.3", "172.16.0.1", "172.31.9.9", "169.254.1.1", "127.0.0.1",
                             "::1", "fe80::1", "fd00::1", "::ffff:192.168.0.7"}) {
        CHECK(viaForAddress(home) == Via::Lan);
    }
    for (const char* away : {"192.0.2.1", "172.32.0.1", "100.64.0.9", "2001:db8::1", "::ffff:192.0.2.1", "", "?"}) {
        CHECK(viaForAddress(away) == Via::Internet);
    }
}

void allowLists() {
    CHECK(guestMayCall("GET", "/api/status") && guestMayCall("HEAD", "/api/status"));
    CHECK(guestMayCall("POST", "/api/sessions/ab-12/stream"));
    CHECK(guestMayCall("DELETE", "/api/sessions/ab-12"));
    CHECK(guestMayCall("GET", "/app.js") && guestMayCall("GET", "/i18n/ko.json") && guestMayCall("GET", "/display/D1"));
    const std::pair<const char*, const char*> no[] = {
        {"POST", "/api/status"}, {"GET", "/api/statusx"}, {"GET", "/api/status/"}, {"GET", "/api/new"},
        {"POST", "/api/sessions/ab-12"}, {"DELETE", "/api/sessions/"}, {"DELETE", "/api/sessions/a/b"},
        {"GET", "/api/sessions/a/b/stats"}, {"GET", "/api/files/download"}, {"GET", "/api/x.js"},
        {"GET", "/t/ABC.js"}, {"GET", "/T/ABC.js"}, {"POST", "/app.js"}, {"GET", "/secret"}, {"GET", "//api/status"},
    };
    for (const auto& [method, path] : no) CHECK(!guestMayCall(method, path));

    const auto may = [](std::string_view text) {
        return guestMaySend(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    };
    CHECK(may("request-keyframe") && may("\x01") && may("\x08"));
    CHECK(!may("sas") && !may("") && !may("\x09") && !may("\x12 text") && !may("video-ready") && !may("request-keyframe2"));
    for (int tag = 0; tag < 256; ++tag) {
        const uint8_t frame[2] = {static_cast<uint8_t>(tag), 1};
        CHECK(guestMayReceive(frame, 2) == (tag == 0x10 || tag == 0x11 || tag == 0x20));
        CHECK(guestMaySend(frame, 2) == (tag >= 0x01 && tag <= 0x08));
    }
}

void guard() {
    bool desktop = true, prompt = false;
    uint64_t now = 10000;
    int slowAsked = 0;
    tv::DesktopGuard g({[&] { return desktop; }, [&] { ++slowAsked; return prompt; }, [&] { return now; }});
    CHECK(g.open());
    CHECK(g.open() && slowAsked == 1);
    desktop = false;
    CHECK(!g.open());
    // Back on the user's desktop, but still locked: the slow check is not skipped.
    desktop = true;
    prompt = true;
    CHECK(!g.open());
    prompt = false;
    now += 150;
    CHECK(g.open());
    prompt = true;
    now += 150;
    CHECK(!g.open());
}

struct Sink {
    std::mutex m;
    std::vector<INPUT> events;
    static void cb(void* ctx, UINT count, const INPUT* ev) {
        auto* self = static_cast<Sink*>(ctx);
        std::lock_guard lock(self->m);
        self->events.insert(self->events.end(), ev, ev + count);
    }
    size_t take() {
        std::lock_guard lock(m);
        const size_t n = events.size();
        events.clear();
        return n;
    }
};

std::vector<uint8_t> key(bool down, const char* code) {
    std::vector<uint8_t> f{static_cast<uint8_t>(down ? 5 : 6), 0, 0, static_cast<uint8_t>(std::strlen(code))};
    f.insert(f.end(), code, code + std::strlen(code));
    return f;
}

void sessionFiltersTheDataChannel() {
    using Access = tv::GuestSessionTestAccess;
    tv::Rtc rtc;
    tv::Display display{};
    display.id = "test";
    display.bounds = RECT{0, 0, 1280, 720};
    std::atomic_bool usersDesktop{true};
    auto guard = std::make_shared<tv::DesktopGuard>(
        tv::DesktopGuard::Probe{[&] { return usersDesktop.load(); }, [] { return false; }, [] { return GetTickCount64(); }});
    Sink sink;
    tv::Session guest(rtc, display, 30, 5000000, false, Sink::cb, &sink, guard);
    CHECK(guest.valid());

    const auto down = key(true, "KeyA"), up = key(false, "KeyA");
    Access::receive(guest, down.data(), down.size());
    Access::receive(guest, up.data(), up.size());
    CHECK(sink.take() == 2);
    Access::receive(guest, "request-keyframe", 16);
    CHECK(guest.stats->forceKeyFrame.load());

    // Ctrl+Alt+Del, clipboard and unknown messages have no effect.
    Access::receive(guest, "sas", 3);
    CHECK(Access::lastSas(guest) == 0);
    for (const char* text : {"\x12\x01\x00\x00\x00\x00", "\x13\x01", "\x15", "clipboard", "\x30"}) {
        Access::receive(guest, text, std::strlen(text));
    }
    CHECK(sink.take() == 0);

    // Lock screen or administrator prompt: held keys are let go, new input is dropped.
    const auto ctrl = key(true, "ControlLeft");
    Access::receive(guest, ctrl.data(), ctrl.size());
    CHECK(sink.take() == 1);
    usersDesktop = false;
    Access::paused(guest, true);
    CHECK(sink.take() == 1);
    Access::receive(guest, down.data(), down.size());
    const uint8_t click[11] = {2, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0};
    Access::receive(guest, click, sizeof(click));
    CHECK(sink.take() == 0);
    usersDesktop = true;
    Access::paused(guest, false);
    CHECK(sink.take() == 1);  // Ctrl again, in case it could not be reached before
    Access::receive(guest, down.data(), down.size());
    CHECK(sink.take() == 1);

    // The end lets go of what is held and takes nothing more.
    guest.endWith("share-ended");
    CHECK(sink.take() == 1);
    CHECK(Access::closed(guest) && guest.expired());
    Access::receive(guest, down.data(), down.size());
    CHECK(sink.take() == 0);

    // The owner's session keeps working through the same screens.
    Sink ownerSink;
    tv::Session owner(rtc, display, 30, 5000000, false, Sink::cb, &ownerSink);
    usersDesktop = false;
    Access::receive(owner, down.data(), down.size());
    CHECK(ownerSink.take() == 1);
}
} // namespace

int main() {
    WSADATA wsa{};
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    codes();
    codeLivesFiveMinutesAndIsUsedOnce();
    requestNeedsAnAnswer();
    timeRunsOut();
    endings();
    attemptsAreLimited();
    namesAndPlaces();
    allowLists();
    guard();
    sessionFiltersTheDataChannel();
    std::puts("test_share: PASS");
    return 0;
}
