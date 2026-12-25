// Everything the viewer decides without Windows: where keys go, what goes on the wire, when a frame is shown.
#include "Address.h"
#include "Bits.h"
#include "ConnectLayout.h"
#include "Keys.h"
#include "Label.h"
#include "Pacer.h"
#include "RecentHosts.h"
#include "Stats.h"
#include "StreamChoice.h"
#include "Turn.h"
#include "UpdatePolicy.h"
#include "Wire.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

using namespace viewer;

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        if (!(cond)) {                                                                               \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
            std::exit(1);                                                                            \
        }                                                                                            \
    } while (0)

namespace {

struct Recorder : KeySink {
    std::string log;
    std::vector<std::string> down;
    int toggles = 0, statsToggles = 0, attention = 0;
    KeyPolicy* policy = nullptr;
    void remoteKey(const char* code, bool isDown, bool repeat, uint8_t mods) override {
        log += (isDown ? repeat ? "=" : "+" : "-") + std::string(code) + (isDown && mods ? "/" + std::to_string(mods) : "") + " ";
        std::erase(down, code);
        if (isDown) down.push_back(code);
    }
    void secureAttention() override { ++attention; log += "SAS "; CHECK(down.empty()); }
    void toggleFullscreen() override { ++toggles; log += "TOGGLE "; CHECK(down.empty()); }
    void toggleStats() override { ++statsToggles; log += "STATS "; CHECK(down.empty()); }
    std::string take() { std::string s; s.swap(log); return s; }
};

struct Rig {
    Recorder out;
    KeyPolicy policy{out};
    explicit Rig(bool capture, bool connected = true) {
        policy.setConnected(connected);
        policy.gainFocus({});
        if (capture) policy.beginCapture({});
    }
    bool down(Key k) { return policy.key(k, true); }
    bool up(Key k) { return policy.key(k, false); }
    // Presses in order, releases in reverse. True when this PC saw none of it.
    bool chord(std::initializer_list<Key> list) {
        bool hidden = true;
        std::vector<Key> all(list);
        for (Key k : all) hidden &= down(k);
        for (auto it = all.rbegin(); it != all.rend(); ++it) hidden &= up(*it);
        return hidden;
    }
};

using namespace keys;
constexpr Key A = 0x1E, VolumeUp = 0x130;

void systemCombinationsGoRemoteWhileCaptured() {
    Rig r(true);
    struct { std::initializer_list<Key> keys; const char* sent; } cases[] = {
        {{AltLeft, Tab}, "+AltLeft/4 +Tab/4 -Tab -AltLeft "},
        {{AltLeft, ShiftLeft, Tab}, "+AltLeft/4 +ShiftLeft/5 +Tab/5 -Tab -ShiftLeft -AltLeft "},
        {{ControlLeft, Escape}, "+ControlLeft/2 +Escape/2 -Escape -ControlLeft "},
        {{ControlLeft, ShiftLeft, Escape}, "+ControlLeft/2 +ShiftLeft/3 +Escape/3 -Escape -ShiftLeft -ControlLeft "},
        {{AltLeft, F4}, "+AltLeft/4 +F4/4 -F4 -AltLeft "},
        {{AltLeft, Space}, "+AltLeft/4 +Space/4 -Space -AltLeft "},
        {{AltLeft, Escape}, "+AltLeft/4 +Escape/4 -Escape -AltLeft "},
        {{MetaLeft}, "+MetaLeft/8 -MetaLeft "},
        {{MetaRight}, "+MetaRight/8 -MetaRight "},
        {{MetaLeft, 0x20}, "+MetaLeft/8 +KeyD/8 -KeyD -MetaLeft "},
        {{MetaLeft, Tab}, "+MetaLeft/8 +Tab/8 -Tab -MetaLeft "},
        {{ControlLeft, AltLeft, Tab}, "+ControlLeft/2 +AltLeft/6 +Tab/6 -Tab -AltLeft -ControlLeft "},
        {{0x137}, "+PrintScreen -PrintScreen "},
    };
    for (const auto& c : cases) {
        CHECK(r.chord(c.keys));
        CHECK(r.out.take() == c.sent);
    }
    CHECK(!r.policy.anyHeldRemotely() && r.out.toggles == 0 && r.out.attention == 0);
}

void systemCombinationsStayLocalInAWindow() {
    for (std::initializer_list<Key> keys : {std::initializer_list<Key>{AltLeft, Tab}, {AltLeft, F4}, {AltLeft, Space}, {AltRight, Escape}}) {
        Rig r(false);
        const Key alt = *keys.begin(), other = *(keys.begin() + 1);
        CHECK(r.down(alt));
        CHECK(!r.down(other)); // left to Windows
        CHECK(r.out.down.empty()); // and the remote PC does not keep Alt
        r.up(other); r.up(alt);
        r.out.take();
        CHECK(r.down(alt) && r.out.down.size() == 1); // pressed again it counts again
    }
    Rig r(false);
    CHECK(!r.down(MetaLeft) && r.out.take().empty());
    r.up(MetaLeft);
    CHECK(r.chord({ControlLeft, 0x2E}) && r.out.take() == "+ControlLeft/2 +KeyC/2 -KeyC -ControlLeft ");
}

void leavingFullScreenAlwaysWorks() {
    for (bool connected : {true, false})
        for (Key c : {ControlLeft, ControlRight}) for (Key a : {AltLeft, AltRight}) for (Key s : {ShiftLeft, ShiftRight}) {
            Rig r(connected, connected);
            r.down(s); r.down(c); r.down(a);
            CHECK(r.down(F) && r.out.toggles == 1 && r.out.down.empty());
            r.policy.endCapture();
            r.out.take();
            for (int i = 0; i < 5; ++i) CHECK(r.down(F)); // the key still held repeats; nothing may come of it
            CHECK(r.out.toggles == 1 && r.out.take().empty());
            r.up(F);
            CHECK(r.down(F) && r.out.toggles == 2); // pressed again it goes back
            for (Key k : {F, a, c, s}) r.up(k);
            CHECK(r.out.down.empty());
        }
    Rig r(true);
    CHECK(r.chord({ControlLeft, AltLeft, F}) && r.out.toggles == 0); // Ctrl+Alt+F is the remote PC's
    CHECK(r.chord({ControlLeft, ShiftLeft, F}) && r.out.toggles == 0);
}

void statisticsShortcut() {
    for (bool capture : {true, false}) for (bool connected : {true, false}) {
        if (capture && !connected) continue;
        for (Key c : {ControlLeft, ControlRight}) for (Key a : {AltLeft, AltRight}) for (Key s : {ShiftLeft, ShiftRight}) {
            Rig r(capture, connected);
            r.down(c); r.down(a); r.down(s);
            r.out.take();
            CHECK(r.down(S) && r.out.statsToggles == 1 && r.out.toggles == 0 && r.out.down.empty());
            CHECK(r.out.take().find("KeyS") == std::string::npos);
            for (int i = 0; i < 5; ++i) CHECK(r.down(S)); // held: it must not flicker
            CHECK(r.out.statsToggles == 1 && r.out.take().empty());
            r.up(S);
            CHECK(r.down(S) && r.out.statsToggles == 2);
            for (Key k : {S, s, a, c}) r.up(k);
            CHECK(r.out.down.empty() && !r.policy.anyHeldRemotely());
        }
    }
    Rig r(true);
    CHECK(r.chord({ControlLeft, AltLeft, S}) && r.chord({ControlLeft, ShiftLeft, S}) && r.out.statsToggles == 0);
}

void statistics() {
    const StatsSample before{1000000, 5000000, 10, 2, 0, true, {}};
    const StatsSample now{3000000, 8000000, 14, 3, 2.125, true, {4000, 1000, 9000, 2000}};
    const StatsRates r = statsRates(before, now);
    CHECK(r.fps == 2.0 && r.mbps == 12.0 && r.rttMs == 2.125 && r.medianMs == 3.0 && r.maxMs == 9.0);
    CHECK(r.recovered == 4u && r.skipped == 1u);
    // Another connection counts from nothing again.
    const StatsRates again = statsRates(now, StatsSample{4000000, 100, 0, 0, 0, false, {}});
    CHECK(again.fps == 0.0 && again.mbps == 0.0 && again.recovered == 0u && again.skipped == 0u);
    CHECK(!again.rttMs && !again.medianMs && !again.maxMs);
    // No time has passed: nothing can be said of a second.
    const StatsRates none = statsRates(now, now);
    CHECK(!none.fps && !none.mbps && !none.recovered && !none.skipped && !none.medianMs && none.rttMs == 2.125);

    auto en = [](const wchar_t*, const wchar_t* text) { return text; };
    auto ko = [](const wchar_t* text, const wchar_t*) { return text; };
    CHECK(statsText(r, en) == L"H.265 · 2 fps · 12.0 Mbps · network RTT 2.1 ms\n"
                              L"Received→Present median 3.0 / max 9.0 ms · missed frames 1 · resent packets 4");
    CHECK(statsText(r, en, 1) == L"H.265 · 2 fps · 12.0 Mbps\nRTT 2.1 · Present 3.0/9.0 ms");
    CHECK(statsText(r, en, 2) == L"2 fps\nRTT 2.1 ms" && statsText(StatsRates{}, ko, 2) == L"- fps\n왕복 - ms");
    CHECK(statsText(StatsRates{}, ko) == L"H.264 · - fps · - Mbps · 네트워크 왕복 - ms\n"
                                         L"받기 끝→Present 가운데 - / 최대 - ms · 놓친 화면 - · 다시 받은 패킷 -");
}

void secureAttention() {
    for (bool capture : {true, false}) {
        Rig r(capture);
        r.down(ControlLeft); r.down(AltLeft);
        CHECK(r.down(End) && r.out.attention == 1);
        CHECK(r.down(End) && r.out.attention == 1); // held
        CHECK(r.up(End) && r.up(AltLeft) && r.up(ControlLeft));
        CHECK(r.out.take() == "+ControlLeft/2 +AltLeft/6 -ControlLeft -AltLeft SAS " || r.out.down.empty());
        CHECK(r.chord({End}) && r.out.take() == "+End -End ");
    }
    Rig r(true); // the real one: Windows takes over and the releases never arrive
    r.down(ControlLeft); r.down(AltLeft);
    CHECK(!r.down(Delete) && r.out.attention == 0 && r.out.down.empty());
    r.policy.loseFocus();
    r.policy.beginCapture({});
    r.out.take();
    CHECK(r.chord({A}) && r.out.take() == "+KeyA -KeyA ");
}

void releasesFollowTheirPress() {
    Rig r(false);
    r.policy.loseFocus();
    r.policy.beginCapture({AltLeft}); // held since before, as after Alt+Tab into the window
    CHECK(!r.down(AltLeft)); // its repeats
    CHECK(r.out.take().empty());
    CHECK(!r.up(AltLeft)); // this PC must see it go up
    CHECK(r.down(AltLeft) && r.up(AltLeft) && r.out.take() == "+AltLeft/4 -AltLeft ");
    CHECK(!r.up(A)); // never seen going down
    CHECK(r.out.take().empty());

    CHECK(r.down(A) && r.down(A) && r.out.take() == "+KeyA =KeyA ");
    CHECK(r.up(A) && r.out.take() == "-KeyA ");
}

void everythingIsReleasedWhenKeysAreGivenBack() {
    enum How { EndCapture, LoseFocus, Disconnect, ReleaseAll };
    for (How how : {EndCapture, LoseFocus, Disconnect, ReleaseAll}) {
        Rig r(true);
        for (Key k : {MetaLeft, ControlLeft, AltLeft, ShiftLeft, A, Tab, Key(0x14B)}) r.down(k);
        CHECK(r.out.down.size() == 7);
        if (how == EndCapture) r.policy.endCapture();
        else if (how == LoseFocus) r.policy.loseFocus();
        else if (how == Disconnect) r.policy.setConnected(false);
        else r.policy.releaseAll();
        CHECK(r.out.down.empty() && !r.policy.anyHeldRemotely());
        const std::string log = r.out.take();
        CHECK(log.find("-KeyA") < log.find("-ControlLeft")); // letters before modifiers
    }
}

void localAndUnusualKeys() {
    Rig r(true);
    CHECK(!r.down(VolumeUp) && !r.up(VolumeUp) && r.out.take().empty());
    CHECK(!r.policy.key(5000, true));
    CHECK(r.down(Hangul) && r.out.take() == "+Lang1 -Lang1 "); // a second press must not be a repeat
    CHECK(r.down(Hangul) && r.out.take() == "+Lang1 -Lang1 ");
    r.policy.beginCapture({Hangul}); // Windows may still call it pressed
    CHECK(r.down(Hangul) && r.out.take() == "+Lang1 -Lang1 ");
    CHECK(r.down(Synthetic) && r.down(AltRight) && r.up(Synthetic) && r.up(AltRight)); // AltGr
    CHECK(r.out.take() == "+AltRight/4 -AltRight ");
    Rig off(true, false);
    CHECK(!off.down(A) && !off.down(MetaLeft) && off.out.take().empty()); // nothing to send it to
}

void ownershipDoesNotChangeWhileHeld() {
    Rig r(true); // Delete is held and repeating when Ctrl+Alt join it, so Windows takes it from there
    CHECK(r.down(Delete) && r.down(ControlLeft) && r.down(AltLeft));
    CHECK(!r.down(Delete) && r.out.down.empty());
    CHECK(!r.up(Delete)); // it has to see the release as well
    r.up(AltLeft); r.up(ControlLeft);
    r.out.take();
    r.down(ControlLeft); r.down(AltLeft); r.down(Delete); r.up(AltLeft); r.up(ControlLeft);
    r.out.take();
    CHECK(!r.down(Delete) && !r.up(Delete) && r.out.take().empty()); // still Windows' while it repeats
}

void randomKeysNeverStick() {
    std::mt19937 rng(1);
    const Key pool[] = {ControlLeft, AltLeft, ShiftLeft, MetaLeft, F, End, Delete, Tab, F4, Space, A, Hangul, VolumeUp, AltRight};
    for (int round = 0; round < 300; ++round) {
        Rig r(rng() % 2);
        std::vector<Key> held, seenLocally;
        for (int i = 0; i < 200; ++i) {
            const Key k = pool[rng() % std::size(pool)];
            if (k == Hangul) { r.down(k); continue; } // never reports a release
            const bool isDown = std::find(held.begin(), held.end(), k) != held.end();
            const bool captured = r.policy.captured();
            if (isDown && rng() % 3) {
                const bool hidden = r.up(k);
                std::erase(held, k);
                const bool local = std::find(seenLocally.begin(), seenLocally.end(), k) != seenLocally.end();
                if (captured && local) CHECK(!hidden); // or it would stay down on this PC
                std::erase(seenLocally, k);
            } else {
                const bool hidden = r.down(k);
                if (!isDown) held.push_back(k);
                if (captured ? !hidden : true) { std::erase(seenLocally, k); seenLocally.push_back(k); }
            }
            switch (rng() % 40) {
            case 0: r.policy.beginCapture(seenLocally); break;
            case 1: r.policy.endCapture(); break;
            case 2: r.policy.setConnected(false); CHECK(r.out.down.empty()); r.policy.setConnected(true); break;
            case 3: r.policy.loseFocus(); CHECK(r.out.down.empty()); r.policy.gainFocus(seenLocally); break;
            }
        }
        for (Key k : held) r.up(k);
        CHECK(r.out.down.empty() && !r.policy.anyHeldRemotely());
    }
}

std::string hex(const wire::Message& m) {
    std::string s; char b[4];
    for (size_t i = 0; i < m.size; ++i) { std::snprintf(b, sizeof(b), "%02x", m.bytes[i]); s += b; }
    return s;
}

void messagesMatchTheHost() {
    CHECK(hex(wire::move(2, {0x1234, 0xFFFF}, 7)) == "01023412ffff07000000");
    CHECK(hex(wire::button(true, 0, 2, {1, 2}, 0x01020304)) == "0200020100020004030201");
    CHECK(hex(wire::button(false, 1, 0, {0, 0}, 1)).substr(0, 6) == "030100");
    CHECK(hex(wire::wheel(0, {0, 0}, 0, -120)) == "040002" "00000000" "00000000" "0000f0c2");
    CHECK(hex(wire::key(true, true, 8, "Tab")) == "05080103546162");
    CHECK(wire::key(true, false, 0, std::string(80, 'x')).size == 0);
    CHECK(wire::toPoint(100, 50, 100, 50, 2660, 1490).x == 0);
    CHECK(wire::toPoint(2659, 1489, 100, 50, 2660, 1490).x == 65535 && wire::toPoint(2659, 1489, 100, 50, 2660, 1490).y == 65535);
    CHECK(wire::toPoint(-5, 9999, 100, 50, 2660, 1490).x == 0 && wire::toPoint(-5, 9999, 100, 50, 2660, 1490).y == 65535);
    CHECK(wire::toPoint(3, 3, 0, 0, 0, 0).x == 0);
}

void addresses() {
    auto is = [](const char* text, const char* origin) { Address a; return parseAddress(text, a) && a.origin() == origin; };
    CHECK(is("192.168.0.7", "http://192.168.0.7:7444"));
    CHECK(is(" 192.168.0.7:8080 ", "http://192.168.0.7:8080"));
    CHECK(is("http://192.168.0.7:7444/#code=123456", "http://192.168.0.7:7444"));
    CHECK(is("desk", "http://desk:7444") && is("Desk.local", "http://desk.local:7444"));
    CHECK(is("desk.tail1234.ts.net", "https://desk.tail1234.ts.net:7443") && is("Desk.tail1234.ts.net/", "https://desk.tail1234.ts.net:7443"));
    CHECK(is("desk.tail1234.ts.net:8443", "https://desk.tail1234.ts.net:8443") && is("desk.example.com", "https://desk.example.com"));
    CHECK(is("https://Desk.tail1234.ts.net/x?y", "https://desk.tail1234.ts.net"));
    CHECK(is("https://desk.tail1234.ts.net:8443", "https://desk.tail1234.ts.net:8443"));
    CHECK(is("http://127.0.0.1:50123", "http://127.0.0.1:50123"));
    Address a;
    for (const char* bad : {"", "  ", "https://", "a b", "host:", "host:0", "host:99999", "host:12x", "a@b", "ftp://x", "-x", "x\ny"}) CHECK(!parseAddress(bad, a));
}

void frameRates() {
    CHECK(chooseFps(74.971, 74.94, 2560, 1440) == 75);
    CHECK(chooseFps(60, 144, 1920, 1080) == 60 && chooseFps(144, 60, 1920, 1080) == 60);
    CHECK(chooseFps(75, 75, 3840, 2160) == 60 && chooseFps(144, 120, 3840, 2160) == 120);
    CHECK(chooseFps(0, 0, 1920, 1080) == 60);
}

void labels() {
    CHECK((placeLabel(420, 34, 2560, 1440) == Box{1070, 34, 1490, 68}));
    CHECK((placeLabel(420, 34, 800, 40) == Box{190, 6, 610, 40})); // it must not reach past the bottom edge
    CHECK((placeLabel(420, 34, 420, 34) == Box{0, 0, 420, 34}));
    CHECK(placeLabel(420, 34, 419, 200) == Box{} && placeLabel(420, 34, 800, 33) == Box{} && placeLabel(0, 0, 0, 0) == Box{});
    // The statistics keep to the top left corner, and move down where the notice would cover them.
    CHECK((placeStats(400, 40, Box{}, 2560, 1440) == Box{8, 8, 408, 48}));
    CHECK((placeStats(400, 40, placeLabel(420, 34, 2560, 1440), 2560, 1440) == Box{8, 8, 408, 48}));
    CHECK((placeStats(400, 40, placeLabel(420, 34, 800, 600), 800, 600) == Box{8, 76, 408, 116}));
    CHECK(placeStats(400, 40, placeLabel(420, 34, 800, 100), 800, 100) == Box{});
    CHECK(placeStats(400, 40, Box{}, 407, 600) == Box{} && placeStats(400, 40, Box{}, 800, 47) == Box{} && placeStats(0, 0, Box{}, 800, 600) == Box{});
    const Label none, tooFewPixels{{1, 2, 3}, 2, 2}, whole{{1, 2, 3, 4}, 2, 2};
    CHECK(!none && !tooFewPixels && whole);
}

void sidewaysMonitors() {
    // Only a monitor that Windows turns, only when the window covers it, and only with a GPU that can turn the video.
    CHECK(turnFor(1, true, true) == 0 && turnFor(0, true, true) == 0);
    CHECK(turnFor(2, true, true) == 3 && turnFor(3, true, true) == 2 && turnFor(4, true, true) == 1);
    CHECK(turnFor(2, false, true) == 0 && turnFor(2, true, false) == 0 && turnFor(5, true, true) == 0);

    // A picture three wide and two high, by hand.
    const std::vector<uint32_t> upright{1, 2, 3, 4, 5, 6};
    CHECK((turned(upright, 3, 2, 0) == upright));
    CHECK((turned(upright, 3, 2, 1) == std::vector<uint32_t>{4, 1, 5, 2, 6, 3}));
    CHECK((turned(upright, 3, 2, 2) == std::vector<uint32_t>{6, 5, 4, 3, 2, 1}));
    CHECK((turned(upright, 3, 2, 3) == std::vector<uint32_t>{3, 6, 2, 5, 1, 4}));

    // Boxes go where the pixels go, keep their size, stay inside, and come back after the opposite turn.
    const Box label = placeLabel(420, 34, 1080, 1920);
    CHECK((turned(label, 1080, 1920, 3) == Box{34, 330, 68, 750}));
    for (int turn = 0; turn < 4; ++turn) {
        const int width = turn % 2 ? 1920 : 1080, height = turn % 2 ? 1080 : 1920;
        const Box b = turned(label, 1080, 1920, turn);
        CHECK(b.left >= 0 && b.top >= 0 && b.right <= width && b.bottom <= height);
        CHECK((b.right - b.left) * (b.bottom - b.top) == 420 * 34);
        CHECK(turned(b, width, height, (4 - turn) % 4) == label);
    }
}

void pacing() {
    constexpr double period = 40.0 / 3;
    Pacer p;
    p.setRefresh(0, period);
    p.displayReady(0.1);
    p.frameArrived();
    CHECK(p.shouldPresent(1)); // nothing queued: show it at once
    p.presented();
    p.frameArrived();
    CHECK(!p.shouldPresent(2)); // one is on its way to the screen already
    p.displayReady(period + 0.1);
    CHECK(!p.shouldPresent(period + 0.2)); // it waited, so give a newer one the chance
    p.frameArrived();
    CHECK(p.dropped() == 1 && p.shouldPresent(period + 5));
    p.presented();
    p.frameArrived();
    p.displayReady(2 * period + 0.1);
    CHECK(p.shouldPresent(3 * period - 2.9)); // none came: show it for the coming refresh
}

void bitstreams() {
    const uint8_t data[] = {0, 0, 0, 1, 0x40, 1, 2, 0, 0, 1, 0x42, 9, 0, 0, 3, 1, 0, 0, 0, 1, 0x44, 0};
    const auto nals = splitAnnexB(data, sizeof(data));
    CHECK(nals.size() == 3 && nals[0].size == 3 && nals[1].data[0] == 0x42 && nals[2].data[0] == 0x44);
    const uint8_t escaped[] = {0x01, 0, 0, 3, 1, 0xA3, 0x40, 0x80};
    BitReader b({escaped, sizeof(escaped)}, 1);
    CHECK(b.bits(24) == 1); // 00 00 03 01 reads as 00 00 01
    CHECK(b.ue() == 0 && b.ue() == 1 && b.ue() == 5 && b.ok()); // 1 010 00110
    b.skip(1000);
    b.bits(8);
    CHECK(!b.ok());
}

void addressesReadBack() {
    const struct { const char *typed, *full, *brief; } cases[] = {
        {"192.0.2.7", "http://192.0.2.7:7444", "192.0.2.7"},
        {"http://192.0.2.7:80", "http://192.0.2.7:80", "192.0.2.7:80"},
        {"192.0.2.7:8000", "http://192.0.2.7:8000", "192.0.2.7:8000"},
        {"https://192.0.2.7", "https://192.0.2.7:443", "https://192.0.2.7:443"},
        {"Desk", "http://desk:7444", "desk"},
        {"desk.example.ts.net", "https://desk.example.ts.net:7443", "desk.example.ts.net"},
        {"https://desk.example.ts.net", "https://desk.example.ts.net:443", "desk.example.ts.net:443"},
        {"http://desk.example.com", "http://desk.example.com:80", "http://desk.example.com:80"},
    };
    for (const auto& c : cases) {
        Address a, again;
        CHECK(parseAddress(c.typed, a) && a.full() == c.full && a.brief() == c.brief);
        CHECK(parseAddress(a.full(), again) && again == a);
        CHECK(parseAddress(a.brief(), again) && again == a);
    }
}

Address at(const std::string& text) {
    Address a;
    CHECK(parseAddress(text, a));
    return a;
}

void writeText(const std::filesystem::path& file, const std::string& text) {
    FILE* f = nullptr;
    CHECK(_wfopen_s(&f, file.c_str(), L"wb") == 0);
    CHECK(fwrite(text.data(), 1, text.size(), f) == text.size());
    fclose(f);
}

void recentHosts() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("optiremote-test-" + std::to_string(std::random_device{}()));
    const fs::path file = root / L"새 폴더" / "viewer-hosts.json";
    {
        RecentHosts hosts(file); // neither the folder nor the file is there
        CHECK(hosts.list().empty() && !hosts.find(at("desk")) && !fs::exists(root));
        CHECK(hosts.remember(at("192.0.2.1"), "First", "c2VhbGVk", 100));
        CHECK(hosts.remember(at("desk.example.ts.net"), "\xED\x95\x9C\"\\\n", "", 200));
        CHECK(hosts.list()[0].name == "\xED\x95\x9C\"\\"); // on one line
        CHECK(!fs::exists(file.wstring() + L".tmp"));
    }
    {
        RecentHosts hosts(file); // latest first, as it was left
        CHECK(hosts.list().size() == 2 && hosts.list()[0].address == at("desk.example.ts.net") && hosts.list()[0].connectedAt == 200);
        CHECK(hosts.list()[0].name == "\xED\x95\x9C\"\\" && hosts.list()[0].protectedKey.empty());
        CHECK(hosts.list()[1].address == at("192.0.2.1") && hosts.list()[1].name == "First" && hosts.list()[1].protectedKey == "c2VhbGVk");

        CHECK(hosts.remember(at("http://192.0.2.1:7444"), "Renamed", "", 300)); // the same address, written another way
        CHECK(hosts.list().size() == 2 && hosts.list()[0].name == "Renamed" && hosts.list()[0].connectedAt == 300);
        CHECK(hosts.list()[0].protectedKey == "c2VhbGVk"); // no new key: the old one stays
        CHECK(hosts.remember(at("192.0.2.1:7445"), "Other port", "", 400) && hosts.list().size() == 3);
        CHECK(hosts.remember(at("https://192.0.2.1:7444"), "Other scheme", "", 500) && hosts.list().size() == 4);
        CHECK(hosts.find(at("192.0.2.1:7445"))->protectedKey.empty() && hosts.find(at("https://192.0.2.1:7444"))->protectedKey.empty());

        CHECK(hosts.forgetSecret(at("192.0.2.1"), "b3RoZXI=") && hosts.find(at("192.0.2.1"))->protectedKey == "c2VhbGVk"); // not the one that failed
        CHECK(hosts.forgetSecret(at("192.0.2.1"), "c2VhbGVk") && hosts.find(at("192.0.2.1"))->protectedKey.empty());
        CHECK(RecentHosts(file).find(at("192.0.2.1"))->protectedKey.empty() && hosts.list().size() == 4);

        CHECK(hosts.keepMark(at("192.0.2.1"), "bWFyaw==") && hosts.keepMark(at("192.0.2.77"), "bWFyaw==") && !hosts.find(at("192.0.2.77")));
        CHECK(hosts.remember(at("192.0.2.1"), "First", "bmV3", 600));
        CHECK(RecentHosts(file).find(at("192.0.2.1"))->protectedMark == "bWFyaw==" && RecentHosts(file).find(at("192.0.2.1"))->protectedKey == "bmV3");
        RecentHosts other(file); // a second viewer
        CHECK(other.remember(at("192.0.2.9"), "Ninth", "", 700));
        CHECK(hosts.forget(at("192.0.2.1")) && !hosts.find(at("192.0.2.1")) && hosts.find(at("192.0.2.9")));
        FILE* f = nullptr;
        CHECK(_wfopen_s(&f, file.c_str(), L"rb") == 0);
        std::string text(4096, '\0');
        text.resize(fread(text.data(), 1, text.size(), f));
        fclose(f);
        CHECK(text.find("Ninth") != std::string::npos && text.find("bmV3") == std::string::npos); // the key went with it

        for (int i = 0; i < 12; ++i) CHECK(hosts.remember(at("host" + std::to_string(i)), std::string(63, 'n') + "\xED\x95\x9C", "", 1000 + i));
        CHECK(hosts.list().size() == RecentHosts::kMax && hosts.list()[0].address.host == "host11" && hosts.list()[7].address.host == "host4");
        CHECK(hosts.list()[0].name == std::string(63, 'n')); // cut between characters
        CHECK(RecentHosts(file).list().size() == RecentHosts::kMax);
    }
    const std::string good = R"({"hosts":[{"name":"A","address":"http://192.0.2.1:7444","connectedAt":5,"protectedCode":"c2VhbGVk"}]})";
    for (const std::string& broken : {std::string(), std::string("{"), good.substr(0, good.size() / 2), std::string(300, '\0'), std::string("[1,2]"),
                                      std::string(R"({"hosts":7})"), good + std::string(70000, ' ')}) {
        writeText(file, broken);
        RecentHosts hosts(file);
        CHECK(hosts.list().empty());
        CHECK(hosts.remember(at("192.0.2.2"), "B", "", 1) && RecentHosts(file).list().size() == 1); // and it works again
    }
    writeText(file, R"({"hosts":[3,{"name":"no address"},{"address":"not an address"},{"address":"http://192.0.2.1:7444","name":7,"protectedCode":[]},)"
                    R"({"address":"192.0.2.1","name":"twice"},{"address":"desk","name":"Desk"}]})");
    {
        RecentHosts hosts(file); // what can be used of a damaged list
        CHECK(hosts.list().size() == 2 && hosts.list()[0].address == at("192.0.2.1") && hosts.list()[0].name.empty() && hosts.list()[1].name == "Desk");
    }
    writeText(file, good);
    writeText(file.wstring() + L".tmp", good.substr(0, 20)); // the last viewer was stopped while writing
    {
        RecentHosts hosts(file);
        CHECK(hosts.list().size() == 1 && hosts.list()[0].protectedCode == "c2VhbGVk"); // the list of a viewer up to 0.5.1
        FILE* f = _wfsopen(file.c_str(), L"rb", _SH_DENYRW); // another program is reading it
        CHECK(f && RecentHosts(file).list().empty());
        CHECK(!hosts.remember(at("desk"), "Desk", "", 9) && hosts.list().size() == 2); // kept in memory
        fclose(f);
        CHECK(RecentHosts(file).list().size() == 1 && !fs::exists(file.wstring() + L".tmp"));
    }
    {
        RecentHosts hosts(file);
        CHECK(hosts.remember(at("192.0.2.1"), "", "", 10)); // signed in without a word about a key: nothing is lost
        CHECK(hosts.list()[0].name == "A" && hosts.list()[0].protectedCode == "c2VhbGVk" && hosts.list()[0].protectedKey.empty());
        CHECK(hosts.remember(at("192.0.2.1"), "A", "a2V5", 11)); // the code got a key and is not needed any more
        RecentHosts again(file);
        CHECK(again.list().size() == 1 && again.list()[0].protectedCode.empty() && again.list()[0].protectedKey == "a2V5");
    }
    writeText(file, good);
    {
        RecentHosts hosts(file);
        CHECK(hosts.forgetSecret(at("192.0.2.1"), "c2VhbGVk") && RecentHosts(file).list()[0].protectedCode.empty()); // a refused code
    }
    RecentHosts nowhere({});
    CHECK(!nowhere.remember(at("desk"), "Desk", "", 1) && nowhere.list().size() == 1);
    fs::remove_all(root);
}

void connectWindow() {
    for (const int dpi : {96, 110, 120, 144, 168, 192, 240, 288, 480}) {
        for (const bool recent : {false, true}) {
            const ConnectLayout l = connectLayout(recent, dpi);
            CHECK(l.boxes.size() == (recent ? 10u : 7u));
            for (size_t i = 0; i < l.boxes.size(); ++i) {
                const PartBox& a = l.boxes[i];
                CHECK(a.x > 0 && a.y > 0 && a.w > 0 && a.h > 0 && a.x + a.w < l.width && a.y + a.h < l.height);
                for (size_t j = i + 1; j < l.boxes.size(); ++j) {
                    const PartBox& b = l.boxes[j];
                    CHECK(a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y);
                }
            }
        }
    }
    const ConnectLayout empty = connectLayout(false, 96);
    CHECK(empty.width == 380 && empty.height == 280 && empty.boxes[1].id == kAddress && empty.boxes[1].y == 36);
}

void updateMoments() {
    const uint64_t at = 1000000, fresh = at + kUpdateFreshMs - 1, stale = at + kUpdateFreshMs;
    for (const auto checked : {std::optional<uint64_t>(), std::optional<uint64_t>(at)}) {
        CHECK(updateCheckDue(UpdateMoment::Start, checked, fresh));
        CHECK(updateCheckDue(UpdateMoment::Return, checked, fresh)); // after every session
        CHECK(!updateCheckDue(UpdateMoment::Reconnect, checked, stale));
    }
    CHECK(updateCheckDue(UpdateMoment::Connect, std::nullopt, 0));
    CHECK(!updateCheckDue(UpdateMoment::Connect, at, fresh) && updateCheckDue(UpdateMoment::Connect, at, stale));
    CHECK(beforeConnect(true, at, fresh) == BeforeConnect::Ask && beforeConnect(true, std::nullopt, 0) == BeforeConnect::Ask);
    CHECK(beforeConnect(false, at, fresh) == BeforeConnect::Connect && beforeConnect(false, at, stale) == BeforeConnect::Look);

    CHECK(quoteArgument(L"a b") == L"\"a b\"" && quoteArgument(L"") == L"\"\"");
    CHECK(quoteArgument(L"a\"b") == L"\"a\\\"b\"");
    CHECK(quoteArgument(L"a\\b") == L"\"a\\b\"" && quoteArgument(L"a\\") == L"\"a\\\\\"");
    CHECK(restartCommand(L"C:\\x y\\v.exe", L"", false) == L"\"C:\\x y\\v.exe\"");
    CHECK(restartCommand(L"v.exe", L"http://desk:7444", false) == L"\"v.exe\" --resume \"http://desk:7444\"");
    CHECK(restartCommand(L"v.exe", L"http://desk:7444", true) == L"\"v.exe\" --address \"http://desk:7444\"");

    // A notice about a new version makes room for itself and its buttons, without covering anything.
    const ConnectLayout plain = connectLayout(true, 96);
    for (int buttons = 0; buttons <= 2; ++buttons) {
        const ConnectLayout l = connectLayout(true, 96, true, buttons);
        CHECK(l.height == plain.height + 72 + (buttons ? 36 : 0) && l.boxes.size() == plain.boxes.size() + size_t(buttons));
        for (const PartBox& a : l.boxes) {
            CHECK(a.y + a.h <= l.height && a.x + a.w <= l.width);
            for (const PartBox& b : l.boxes)
                CHECK(a.id == b.id || a.id == kRemove || b.id == kRemove || a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y);
        }
    }
}

} // namespace

int main() {
    systemCombinationsGoRemoteWhileCaptured();
    systemCombinationsStayLocalInAWindow();
    leavingFullScreenAlwaysWorks();
    statisticsShortcut();
    statistics();
    secureAttention();
    releasesFollowTheirPress();
    everythingIsReleasedWhenKeysAreGivenBack();
    localAndUnusualKeys();
    ownershipDoesNotChangeWhileHeld();
    randomKeysNeverStick();
    messagesMatchTheHost();
    addresses();
    addressesReadBack();
    recentHosts();
    connectWindow();
    frameRates();
    labels();
    sidewaysMonitors();
    pacing();
    bitstreams();
    updateMoments();
    std::puts("test_viewer_core passed");
}
