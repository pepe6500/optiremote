// Everything the viewer decides without Windows: where keys go, what goes on the wire, when a frame is shown.
#define NOGDI
#define NOMINMAX
#include <winsock2.h>
#include "Address.h"
#include "Bits.h"
#include "ClipboardLink.h"
#include "ConnectLayout.h"
#include "Keys.h"
#include "Label.h"
#include "Pacer.h"
#include "PasteGate.h"
#include "RecentHosts.h"
#include "Wake.h"
#include "Settings.h"
#include "Stats.h"
#include "StreamChoice.h"
#include "Turn.h"
#include "UpdatePolicy.h"
#include "View.h"
#include "Wire.h"
#include <algorithm>
#include <chrono>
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
    int toggles = 0, statsToggles = 0, menus = 0, attention = 0;
    KeyPolicy* policy = nullptr;
    void remoteKey(const char* code, bool isDown, bool repeat, uint8_t mods) override {
        log += (isDown ? repeat ? "=" : "+" : "-") + std::string(code) + (isDown && mods ? "/" + std::to_string(mods) : "") + " ";
        std::erase(down, code);
        if (isDown) down.push_back(code);
    }
    void secureAttention() override { ++attention; log += "SAS "; CHECK(down.empty()); }
    void toggleFullscreen() override { ++toggles; log += "TOGGLE "; CHECK(down.empty()); }
    void toggleStats() override { ++statsToggles; log += "STATS "; CHECK(down.empty()); }
    void openMenu() override { ++menus; log += "MENU "; CHECK(down.empty()); }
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
    {
        // What a PC is woken by. An older viewer ignores it, and its own list, without it, is read as before.
        const std::vector<tv::LanInterface> card{{"", "02:00:5E:00:53:01", "192.0.2.10", "192.0.2.255", "192.0.2.0/24"}}, other{{"", "02:00:5E:00:53:02", "192.0.2.10", "192.0.2.255", "192.0.2.0/24"}};
        writeText(file, good);
        RecentHosts hosts(file);
        CHECK(hosts.list()[0].lan.empty());
        CHECK(hosts.remember(at("192.0.2.1"), "A", "", 12, card) && RecentHosts(file).list()[0].lan == card);
        CHECK(hosts.remember(at("192.0.2.1"), "A", "", 13) && RecentHosts(file).list()[0].lan == card); // it said nothing this time
        CHECK(hosts.keepMark(at("192.0.2.1"), "bWFyaw==") && hosts.forgetSecret(at("192.0.2.1"), "c2VhbGVk") && RecentHosts(file).list()[0].lan == card);
        CHECK(hosts.remember(at("192.0.2.1"), "A", "", 14, other) && RecentHosts(file).list()[0].lan == other); // another card
        CHECK(hosts.remember(at("192.0.2.2"), "B", "", 15) && RecentHosts(file).list()[0].lan.empty() && RecentHosts(file).list()[1].lan == other);
    }
    for (const char* lan : {"7", "{}", "[]", "[3,null]", R"([{"mac":"no","ip":"192.0.2.1","broadcast":"192.0.2.255"}])", R"([{"mac":"02:00:5E:00:53:01","ip":"desk","broadcast":"192.0.2.255"}])",
                            R"([{"mac":"02:00:5E:00:53:01","ip":"192.0.2.1","broadcast":"127.0.0.1"}])"}) {
        writeText(file, std::string(R"({"hosts":[{"address":"192.0.2.1","name":"A","lan":)") + lan + "}]}");
        CHECK(RecentHosts(file).list().size() == 1 && RecentHosts(file).list()[0].name == "A" && RecentHosts(file).list()[0].lan.empty());
    }
    RecentHosts nowhere({});
    CHECK(!nowhere.remember(at("desk"), "Desk", "", 1) && nowhere.list().size() == 1);
    fs::remove_all(root);
}

// Nothing here leaves this PC: the only packets sent go to 127.0.0.1.
void waking() {
    using namespace std::chrono_literals;
    using Cards = std::vector<tv::LanInterface>;
    const Cards host{{"", "02:00:5E:00:53:01", "192.0.2.10", "192.0.2.255", "192.0.2.0/24"}};
    const Cards wired{{"", "02:00:5E:00:53:0A", "192.0.2.20", "192.0.2.255", "192.0.2.0/24"}}, away{{"", "02:00:5E:00:53:0B", "198.51.100.7", "198.51.100.127", "198.51.100.0/25"}};
    const std::string mac = host[0].mac;

    CHECK(!onAnotherNetwork(host, wired) && onAnotherNetwork(host, away) && onAnotherNetwork(host, {}));
    CHECK(!onAnotherNetwork(host, {away[0], wired[0]}) && !onAnotherNetwork({away[0], host[0]}, wired)); // one in common is enough
    CHECK(!onAnotherNetwork({{"", mac, "192.0.2.10", "192.0.2.255", ""}}, wired));

    using Packets = std::vector<WakePacket>;
    CHECK((wakePackets(host, wired) == Packets{{mac, "192.0.2.20", "192.0.2.255"}, {mac, "192.0.2.20", "255.255.255.255"}}));
    CHECK((wakePackets(host, away) == Packets{{mac, "198.51.100.7", "198.51.100.127"}, {mac, "198.51.100.7", "255.255.255.255"}, {mac, "", "192.0.2.255"}}));
    CHECK((wakePackets(host, {}) == Packets{{mac, "", "192.0.2.255"}}) && wakePackets({}, wired).empty());
    CHECK(wakePackets({host[0], away[0]}, {wired[0], away[0]}).size() == 8); // every card of it, through every one of ours

    WSADATA data;
    CHECK(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in here{}, sender{};
    here.sin_family = AF_INET;
    here.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(here);
    const DWORD patience = 5000;
    CHECK(s != INVALID_SOCKET && bind(s, reinterpret_cast<sockaddr*>(&here), size) == 0 && getsockname(s, reinterpret_cast<sockaddr*>(&here), &size) == 0);
    CHECK(setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&patience), sizeof(patience)) == 0);
    CHECK(sendWake({{mac, "127.0.0.1", "127.0.0.1"}}, ntohs(here.sin_port)));
    for (int i = 0; i < 3; ++i) {
        uint8_t got[200]{};
        size = sizeof(sender);
        CHECK(recvfrom(s, reinterpret_cast<char*>(got), sizeof(got), 0, reinterpret_cast<sockaddr*>(&sender), &size) == 102 && sender.sin_addr.s_addr == here.sin_addr.s_addr);
        const uint8_t card[6] = {0x02, 0x00, 0x5E, 0x00, 0x53, 0x01};
        for (int k = 0; k < 102; ++k) CHECK(got[k] == (k < 6 ? 0xFF : card[k % 6]));
    }
    CHECK(!sendWake({}) && !sendWake({{"not a card", "127.0.0.1", "127.0.0.1"}, {mac, "127.0.0.1", "nowhere"}, {mac, "192.0.2.20", "127.0.0.1"}}, ntohs(here.sin_port)));
    closesocket(s);
    WSACleanup();

    std::atomic<bool> stop = false;
    int sent = 0, asked = 0;
    const auto send = [&] { return ++sent > 0; };
    const auto never = [&] { ++asked; return false; };
    CHECK(wakeAndWait(send, [&] { return ++asked == 4; }, stop, 1min, 1ms) == Waking::Answered && sent == 4); // and sent again meanwhile
    sent = asked = 0;
    CHECK(wakeAndWait(send, [] { return true; }, stop, 1min, 1min) == Waking::Answered && sent == 1); // it was on: no waiting
    CHECK(wakeAndWait([] { return false; }, never, stop, 1min, 1ms) == Waking::NotSent && asked == 1);
    CHECK(wakeAndWait([] { return false; }, [] { return true; }, stop, 1min, 1ms) == Waking::Answered);
    const auto began = std::chrono::steady_clock::now();
    sent = asked = 0;
    CHECK(wakeAndWait(send, never, stop, 100ms, 10ms) == Waking::NoAnswer && sent == asked && sent >= 1);
    CHECK(std::chrono::steady_clock::now() - began >= 80ms);
    sent = 0;
    CHECK(wakeAndWait([&] { return ++sent < 3; }, never, stop, 100ms, 1ms) == Waking::NoAnswer); // the network went away meanwhile
    sent = 0;
    CHECK(wakeAndWait(send, [&] { stop = sent == 3; return stop.load(); }, stop, 1min, 1ms) == Waking::Stopped && sent == 3); // an answer after that does not count
    CHECK(wakeAndWait(send, never, stop, 1min, 1ms) == Waking::Stopped && sent == 3);
}

void connectWindow() {
    for (const int dpi : {96, 110, 120, 144, 168, 192, 240, 288, 480}) {
        for (const bool recent : {false, true}) {
            const ConnectLayout l = connectLayout(recent, dpi);
            CHECK(l.boxes.size() == (recent ? 11u : 7u));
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
    CHECK(restartCommand(L"v.exe", L"", false, true) == L"\"v.exe\" --moved");

    // Only that one argument, and nothing with it, makes the viewer the one that updates with more rights.
    const wchar_t* alone[] = {L"v.exe", L"--apply-update"};
    const wchar_t* more[] = {L"v.exe", L"--apply-update", L"C:\\other.exe"};
    const wchar_t* other[] = {L"v.exe", L"--apply-updates"};
    CHECK(isApplyCommand(2, alone) && !isApplyCommand(3, more) && !isApplyCommand(2, other) && !isApplyCommand(1, alone));
    for (const unsigned kind : {0u, 1u, 10u}) {
        unsigned got = 99;
        unsigned long error = 99;
        CHECK(readApplyExitCode(applyExitCode(kind, 5), got, error) && got == kind && error == 5);
    }
    for (const uint32_t code : {0u, 1u, 0xC0000005u, 0xC0000409u, 259u}) { // a program that just ends or crashes
        unsigned got = 99;
        unsigned long error = 99;
        CHECK(!readApplyExitCode(code, got, error) && got == 99 && error == 99);
    }

    // What the window offers. Asking and being busy come first; the two ways out of a closed folder go together.
    CHECK(updateOffer(true, true, true, true, true, true) == UpdateOffer::Ask);
    CHECK(updateOffer(false, true, true, true, true, true) == UpdateOffer::None);
    CHECK(updateOffer(false, false, true, true, true, true) == UpdateOffer::Restart);
    CHECK(updateOffer(false, false, false, true, true, true) == UpdateOffer::OpenOther);
    CHECK(updateOffer(false, false, false, false, true, true) == UpdateOffer::ElevateOrMove);
    CHECK(updateOffer(false, false, false, false, true, false) == UpdateOffer::Elevate);
    CHECK(updateOffer(false, false, false, false, false, true) == UpdateOffer::Move);
    CHECK(updateOffer(false, false, false, false, false, false) == UpdateOffer::None);

    // A notice about a new version makes room for itself and its buttons, without covering anything.
    const ConnectLayout plain = connectLayout(true, 96);
    for (int buttons = 0; buttons <= 2; ++buttons) {
        const ConnectLayout l = connectLayout(true, 96, 72, buttons);
        CHECK(l.height == plain.height + 72 + (buttons ? 36 : 0) && l.boxes.size() == plain.boxes.size() + size_t(buttons));
        for (const PartBox& a : l.boxes) {
            CHECK(a.y + a.h <= l.height && a.x + a.w <= l.width);
            for (const PartBox& b : l.boxes)
                CHECK(a.id == b.id || a.id == kRemove || b.id == kRemove || a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y);
        }
    }
}

} // namespace

// Ctrl+Alt+Shift+M. The menu opens only when M is let go, so that its repeats choose nothing in it.
void menuShortcut() {
    for (const bool capture : {true, false})
        for (const bool connected : {true, false}) {
            if (capture && !connected) continue;
            Rig rig(capture, connected);
            rig.policy.key(keys::ControlLeft, true);
            rig.policy.key(keys::AltLeft, true);
            rig.policy.key(keys::ShiftLeft, true);
            rig.out.take();
            CHECK(rig.policy.key(keys::M, true) && rig.policy.key(keys::M, true) && rig.out.menus == 0);
            CHECK(rig.out.down.empty() && rig.out.take().find("KeyM") == std::string::npos); // nothing stays down over there
            CHECK(rig.policy.key(keys::M, false) && rig.out.menus == 1);
            rig.policy.key(keys::M, true);
            rig.policy.key(keys::M, false);
            CHECK(rig.out.menus == 2 && rig.out.take().find("KeyM") == std::string::npos); // the others were not let go
        }
    Rig rig(true); // the window is left before M is let go
    for (const Key k : {keys::ControlLeft, keys::AltLeft, keys::ShiftLeft, keys::M}) rig.policy.key(k, true);
    rig.policy.loseFocus();
    rig.policy.gainFocus({});
    rig.policy.key(keys::M, false);
    rig.policy.key(keys::M, true);
    rig.policy.key(keys::M, false);
    CHECK(rig.out.menus == 0 && rig.out.take().ends_with("+KeyM -KeyM "));
}

void pastesWaitForTheClipboard() {
    using V = PasteGate::Verdict;
    constexpr uint8_t ctrl = wire::kControl, shift = wire::kShift, alt = wire::kAlt;
    PasteGate gate;
    std::string sent;
    auto send = [&](const char* code, bool down, uint8_t) { sent += (down ? "+" : "-") + std::string(code) + " "; };
    auto took = [&] { std::string s; s.swap(sent); return s; };
    auto press = [&](const char* code, uint8_t mods) { return gate.key(code, true, false, mods); };
    auto release = [&](const char* code) { return gate.key(code, false, false, 0); };

    CHECK(press("ControlLeft", ctrl) == V::Pass && press("KeyV", ctrl) == V::Pass && release("KeyV") == V::Pass); // nothing to wait for
    gate.close();
    CHECK(press("KeyA", ctrl) == V::Pass && release("KeyA") == V::Pass); // only pastes wait
    CHECK(press("KeyV", ctrl) == V::Kept && gate.key("KeyV", true, true, ctrl) == V::Kept && release("KeyV") == V::Kept);
    CHECK(press("KeyV", ctrl) == V::Kept); // still held when the clipboard arrives
    CHECK(gate.open(true, send) && took() == "+KeyV -KeyV +KeyV -KeyV ");
    CHECK(gate.key("KeyV", true, true, ctrl) == V::Kept && release("KeyV") == V::Kept && press("KeyV", ctrl) == V::Pass && release("KeyV") == V::Pass);

    gate.close(); // the modifier is let go before it arrives
    CHECK(press("KeyV", ctrl) == V::Kept && release("KeyV") == V::Kept && release("ControlLeft") == V::Pass);
    CHECK(gate.open(true, send) && took() == "+ControlLeft +KeyV -KeyV -ControlLeft ");
    gate.close(); // another one is pressed by then
    CHECK(press("ShiftRight", shift) == V::Pass && press("Insert", shift) == V::Kept && release("Insert") == V::Kept);
    CHECK(release("ShiftRight") == V::Pass && press("AltLeft", alt) == V::Pass);
    CHECK(gate.open(true, send) && took() == "+ShiftLeft -AltLeft +Insert -Insert -ShiftLeft +AltLeft ");
    release("AltLeft");
    gate.close();
    CHECK(press("KeyV", ctrl | shift) == V::Kept && release("KeyV") == V::Kept && press("KeyV", 0) == V::Pass && press("KeyV", ctrl | alt) == V::Pass);
    CHECK(gate.open(false, send) && took().empty()); // it did not arrive
    CHECK(!gate.open(true, send) && took().empty());

    gate.refuseNext(true);
    CHECK(press("KeyC", ctrl) == V::Pass && press("KeyV", ctrl) == V::Refused && gate.key("KeyV", true, true, ctrl) == V::Kept && release("KeyV") == V::Kept);
    CHECK(press("KeyV", ctrl) == V::Pass);
    gate.refuseNext(true);
    gate.refuseNext(false);
    CHECK(press("KeyV", ctrl) == V::Pass);
    gate.close();
    for (int i = 0; i < 100; ++i) { press("KeyV", ctrl); release("KeyV"); }
    CHECK(gate.open(true, send) && std::count(sent.begin(), sent.end(), '+') == 8 + 1); // and the modifier
    took();
    gate.close();
    press("KeyV", ctrl);
    gate.reset();
    CHECK(!gate.open(true, send) && press("KeyV", ctrl) == V::Pass);
}

// Two clipboards that hold no one's real text, and a window thread that runs when the test says so.
struct TwoClipboards {
    struct Local final : LocalClipboard {
        std::mutex mutex;
        std::string text;
        Content content = Content::Text;
        uint32_t number = 7;
        int reads = 0, writes = 0;
        void copy(std::string t, Content c = Content::Text) { std::lock_guard lock(mutex); text = std::move(t); content = c; ++number; }
        uint32_t sequence() override { std::lock_guard lock(mutex); return number; }
        Content read(std::string& t) override { std::lock_guard lock(mutex); ++reads; if (content == Content::Text) t = text; return content; }
        bool write(const std::string& t) override { std::lock_guard lock(mutex); ++writes; text = t; content = Content::Text; number += 2; return true; }
    };
    struct Remote final : RemoteClipboard {
        std::atomic<int> answer = 200, gets = 0, puts = 0;
        std::string text;
        int get(std::string& t) override { ++gets; if (answer == 200) t = text; return answer; }
        int put(const std::string& t) override { ++puts; if (answer == 200) text = t; return answer; }
    };
    using Problem = ClipboardLink::Problem;
    std::mutex mutex;
    std::vector<std::function<void()>> window;
    Local* local = new Local;
    std::shared_ptr<Remote> remote = std::make_shared<Remote>();
    std::string events;
    ClipboardLink link{std::unique_ptr<LocalClipboard>(local),
                       [this](std::function<void()> f) { std::lock_guard lock(mutex); window.push_back(std::move(f)); },
                       {[this] { events += "wait "; },
                        [this](Problem p) { events += p == Problem::None ? "go " : p == Problem::NotSent ? "notsent " : p == Problem::TooLarge ? "large " : p == Problem::Failed ? "failed " : "refused "; },
                        [this] { events += "newer "; }}};
    // What the worker had to do is done, and the window knows.
    std::string settle() {
        for (int quiet = 0; quiet < 3;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            std::vector<std::function<void()>> now;
            { std::lock_guard lock(mutex); now.swap(window); }
            quiet = now.empty() ? quiet + 1 : 0;
            for (auto& f : now) f();
        }
        std::string s;
        s.swap(events);
        return s;
    }
};

void clipboardsFollowEachOther() {
    using C = LocalClipboard::Content;
    TwoClipboards t;
    t.local->text = "from before";
    t.link.connect(t.remote, true);
    CHECK(t.settle().empty() && t.local->reads == 0); // not until the window is in front
    t.link.setFront(true, 1000);
    CHECK(t.settle() == "wait go " && t.remote->text == "from before" && t.remote->puts == 1);
    t.link.localChanged(); // Windows says so once more
    t.link.setFront(true, 1100);
    CHECK(t.settle().empty() && t.local->reads == 1);

    // Copied over there: written here, and not sent back.
    t.link.remoteChanged("over there", 2000);
    CHECK(t.settle() == "newer " && t.local->text == "over there" && t.local->writes == 1);
    t.link.localChanged();
    CHECK(t.settle().empty() && t.remote->puts == 1);
    t.link.remoteChanged("over there", 2000); // the same again changes nothing here
    CHECK(t.settle() == "newer " && t.local->writes == 1);
    t.remote->text = "a long one";
    t.link.remoteChanged(std::nullopt, 2000);
    CHECK(t.settle() == "newer " && t.local->text == "a long one" && t.remote->gets == 1);
    t.remote->text.clear(); // a picture, or a secret
    t.link.remoteChanged(std::nullopt, 2000);
    CHECK(t.settle() == "newer " && t.local->text == "a long one" && t.local->writes == 2);
    t.local->copy("a long one"); // was on both, but is no longer over there
    t.link.localChanged();
    CHECK(t.settle() == "wait go " && t.remote->text == "a long one" && t.remote->puts == 2);

    // In another program: nothing is read, sent or fetched.
    t.link.setFront(false, 10000);
    const int reads = t.local->reads, gets = t.remote->gets;
    t.local->copy("private");
    t.link.localChanged();
    t.link.remoteChanged("just before leaving", 10500); // but this was copied while the window was in use
    CHECK(t.settle() == "newer " && t.local->text == "private"); // and what was copied here since is newer
    t.link.remoteChanged("later", 11000);
    t.remote->text = "later";
    CHECK(t.settle().empty() && t.local->reads == reads && t.remote->gets == gets && t.local->text == "private");
    t.link.setFront(true, 20000); // both changed: this PC's wins
    CHECK(t.settle() == "wait go " && t.remote->text == "private" && t.local->text == "private");
    t.link.setFront(false, 21000);
    t.link.remoteChanged("in between", 21100);
    CHECK(t.settle() == "newer " && t.local->text == "in between");
    t.link.remoteChanged("much later", 30000);
    t.link.remoteChanged("even later", 31000);
    t.remote->text = "even later";
    t.link.setFront(true, 32000); // only the remote one changed: asked for once
    CHECK(t.settle() == "newer " && t.local->text == "even later" && t.remote->gets == gets + 1);

    // What must not or cannot be sent.
    const int puts = t.remote->puts;
    t.local->copy("a password", C::NotSent);
    t.link.localChanged();
    CHECK(t.settle() == "wait notsent " && t.remote->puts == puts);
    t.local->copy("", C::TooLarge);
    t.link.localChanged();
    CHECK(t.settle() == "wait large " && t.remote->puts == puts);

    // Switched off, and on again.
    t.link.setOn(false);
    t.local->copy("while off");
    t.link.localChanged();
    t.link.remoteChanged("while off, over there", 33000);
    CHECK(t.settle().empty() && t.local->text == "while off" && t.remote->puts == puts);
    t.link.setOn(true);
    CHECK(t.settle() == "wait go " && t.remote->text == "while off");

    // The host cannot be reached for a moment. The next look tries again, unless something newer was copied over there.
    t.remote->answer = 0;
    t.local->copy("try again");
    t.link.localChanged();
    CHECK(t.settle() == "wait failed ");
    t.remote->answer = 200;
    t.link.localChanged();
    CHECK(t.settle() == "wait go " && t.remote->text == "try again");
    t.remote->answer = 500;
    t.local->copy("lost");
    t.link.localChanged();
    CHECK(t.settle() == "wait failed ");
    t.link.remoteChanged("newer", 34000);
    CHECK(t.settle() == "newer " && t.local->text == "newer");

    // The connection comes back by itself: what both have is not sent again. A new one starts over.
    t.remote->answer = 200;
    const int before = t.remote->puts;
    t.link.connect(nullptr, false);
    t.link.localChanged();
    t.link.connect(t.remote, false);
    CHECK(t.settle().empty() && t.remote->puts == before);
    t.link.connect(nullptr, false);
    t.link.connect(t.remote, true);
    CHECK(t.settle() == "wait go " && t.remote->puts == before + 1);

    // The host does not allow it: said once, and not asked again until the next connection.
    t.remote->answer = 403;
    t.local->copy("no");
    t.link.localChanged();
    CHECK(t.settle() == "wait refused " && t.link.refused());
    t.local->copy("no, really");
    t.link.localChanged();
    t.link.remoteChanged(std::nullopt, 35000);
    CHECK(t.settle().empty());
    t.link.connect(t.remote, true);
    t.link.connect(nullptr, false); // before it could answer
    CHECK(!t.link.refused() && t.settle() == "wait ");
}

void settingsAreKept() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("optiremote-test-" + std::to_string(std::random_device{}()));
    const fs::path file = root / "new folder" / "viewer-settings.json";
    const Settings usual;
    CHECK(usual.sound && usual.remoteSpeaker && usual.clipboard && !usual.dataSaver && !usual.actualSize && usual.codec == Settings::Video::Auto);
    CHECK(loadSettings(file) == usual && loadSettings({}) == usual && !saveSettings({}, usual));
    for (const auto codec : {Settings::Video::H264, Settings::Video::H265, Settings::Video::Auto})
        for (int bits = 0; bits < 32; ++bits) {
            const Settings s{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0, (bits & 16) != 0, codec};
            CHECK(saveSettings(file, s) && loadSettings(file) == s);
        }
    auto write = [&](const std::string& text) { FILE* f = nullptr; CHECK(!_wfopen_s(&f, file.c_str(), L"wb")); fwrite(text.data(), 1, text.size(), f); fclose(f); };
    for (const char* broken : {"", "{", "[]", "{\"sound\":\"no\",\"codec\":\"AV1\"}", "\xff\xfe"}) { write(broken); CHECK(loadSettings(file) == usual); }
    write("{\"sound\":false,\"unknown\":[1,2]}"); // older and newer versions leave out or add things
    CHECK(loadSettings(file) == (Settings{.sound = false}));
    CHECK(!fs::exists(root / "new folder" / "viewer-settings.json.tmp"));
    fs::remove_all(root);
}

void actualSize() {
    CHECK(placedAt(1000, 1200, 50) == 100 && placedAt(1200, 1200, 5) == 0 && scrollLimit(1000, 1200) == 0);
    CHECK(placedAt(3840, 1920, 0) == 0 && placedAt(3840, 1920, 500) == -500 && placedAt(3840, 1920, 5000) == -1920 && placedAt(3840, 1920, -3) == 0);
    CHECK(scrollStep(960, 1920, 48) == 0 && scrollStep(48, 1920, 48) == 0 && scrollStep(1920 - 49, 1920, 48) == 0);
    CHECK(scrollStep(47, 1920, 48) == -1 && scrollStep(1920 - 48, 1920, 48) == 1 && scrollStep(0, 1920, 48) == -24 && scrollStep(1919, 1920, 48) == 24);
    CHECK(scrollStep(-1, 1920, 48) == 0 && scrollStep(1920, 1920, 48) == 0 && scrollStep(5, 0, 48) == 0 && scrollStep(1, 4, 48) == 0);
    // Every pixel can be reached, and the point under the pointer is the one meant.
    for (const int video : {1921, 2560, 3840}) {
        int scroll = 0;
        for (int i = 0; i < 1000; ++i) scroll = std::clamp(scroll + scrollStep(1919, 1920, 48), 0, scrollLimit(video, 1920));
        const int left = placedAt(video, 1920, scroll);
        CHECK(left + video == 1920);
        const wire::Point p = wire::toPoint(1919, 0, left, 0, left + video, 1080);
        CHECK(int(double(p.x) * (video - 1) / 65535 + 0.5) == video - 1);
    }
}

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
    waking();
    connectWindow();
    frameRates();
    labels();
    sidewaysMonitors();
    pacing();
    bitstreams();
    updateMoments();
    menuShortcut();
    pastesWaitForTheClipboard();
    clipboardsFollowEachOther();
    settingsAreKept();
    actualSize();
    std::puts("test_viewer_core passed");
}
