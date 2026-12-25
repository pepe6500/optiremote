// Keeping the loudspeakers quiet during a session and giving them back, with pretended devices. Nothing here mutes or
// unmutes anything real; the last test only asks Windows about the default device.
#include "rtc/Speaker.h"
#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>

using namespace tv;
using namespace std::chrono_literals;

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        if (!(cond)) {                                                                               \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
            std::exit(1);                                                                            \
        }                                                                                            \
    } while (0)

namespace {

struct Room {
    struct Device { bool muted = false, there = true, playing = false, stuck = false; };
    std::mutex mutex;
    std::map<std::string, Device> devices{{"desk", {}}, {"headset", {}}};
    std::string current = "desk";
    std::vector<std::string> record; // what the next start of the host would read
    bool writable = true;
    int changes = 0;
};

class Pretended final : public SpeakerDevices {
public:
    explicit Pretended(Room& room) : room_(room) {}
    std::string current() override { std::lock_guard lock(room_.mutex); return room_.current; }
    std::optional<bool> muted(const std::string& id) override {
        std::lock_guard lock(room_.mutex);
        const auto at = room_.devices.find(id);
        return at != room_.devices.end() && at->second.there ? std::optional(at->second.muted) : std::nullopt;
    }
    bool setMuted(const std::string& id, bool on) override {
        std::lock_guard lock(room_.mutex);
        auto& d = room_.devices.at(id);
        if (!d.there || d.stuck) return false;
        // Whatever happens next, the host must know that it has to give this one back.
        if (on) CHECK(std::find(room_.record.begin(), room_.record.end(), id) != room_.record.end());
        ++room_.changes;
        d.muted = on;
        return true;
    }
    bool playing(const std::string& id) override { std::lock_guard lock(room_.mutex); return room_.devices.at(id).playing; }

private:
    Room& room_;
};

SpeakerKeeper::Record recordIn(Room& room) {
    return [&room](const std::vector<std::string>& ids) { std::lock_guard lock(room.mutex); if (room.writable) room.record = ids; return room.writable; };
}

struct Scene {
    Room room;
    Pretended devices{room};
    SpeakerKeeper keeper;
    SpeakerKeeper::Time now{1h};
    explicit Scene(std::vector<std::string> left = {}) : keeper(devices, left, recordIn(room)) { room.record = left; }
    bool step(SpeakerNeed need, std::chrono::milliseconds later = 250ms) { now += later; return keeper.step(need, now); }
    Room::Device& desk() { return room.devices["desk"]; }
    Room::Device& headset() { return room.devices["headset"]; }
};

constexpr SpeakerNeed kQuiet{.quiet = true}, kNobody{}, kLoud{.atOnce = true};

void asItWasBefore() {
    Scene s;
    CHECK(!s.step(kNobody) && s.room.changes == 0 && !s.keeper.owing());
    CHECK(!s.step(kQuiet) && s.desk().muted && !s.headset().muted && s.room.record == std::vector<std::string>{"desk"});
    s.step(kQuiet, 1h);
    CHECK(s.room.changes == 1);
    s.step(kLoud); // switched on again: at once
    CHECK(!s.desk().muted && s.room.record.empty() && !s.keeper.owing() && !s.keeper.quiet());

    s.desk().muted = true; // it was muted anyway, and stays so
    s.step(kQuiet);
    s.step(kLoud);
    CHECK(s.desk().muted && s.room.changes == 2 && s.room.record.empty());
}

void connectionsThatComeBack() {
    Scene s;
    s.step(kQuiet);
    for (int i = 0; i < 5; ++i) { // gone for four seconds each time: the loudspeakers do not sound in between
        for (int k = 0; k < 16; ++k) { s.step(kNobody); CHECK(s.desk().muted); }
        s.step(kQuiet);
    }
    CHECK(s.room.changes == 1);
    s.step(kNobody, 4900ms);
    CHECK(s.desk().muted);
    s.step(kNobody, 200ms); // it does not come back
    CHECK(!s.desk().muted && s.room.record.empty() && !s.keeper.quiet());
}

void someoneAtThePcDecides() {
    Scene s;
    s.step(kQuiet);
    s.desk().muted = false;
    for (int i = 0; i < 10; ++i) { s.step(kQuiet); CHECK(!s.desk().muted && s.room.record.empty()); }
    s.desk().muted = true; // and mutes it again: theirs now
    s.step(kQuiet);
    s.step(kLoud);
    CHECK(s.desk().muted && s.room.changes == 1);
    s.desk().muted = false;
    s.step(kQuiet); // asked for anew
    CHECK(s.desk().muted);
    s.step(kNobody);
    s.desk().muted = false; // while waiting for the connection to come back
    s.step(kNobody);
    s.step(kQuiet);
    CHECK(!s.desk().muted);
}

void anotherDevice() {
    Scene s;
    s.step(kQuiet);
    s.room.current = "headset";
    s.step(kQuiet);
    CHECK(!s.desk().muted && s.headset().muted && s.room.record == std::vector<std::string>{"headset"});
    s.headset().there = false; // unplugged
    s.room.current = "desk";
    s.step(kQuiet);
    CHECK(s.desk().muted && s.keeper.owing());
    s.step(kLoud);
    CHECK(!s.desk().muted && s.keeper.owing() && s.room.record == std::vector<std::string>{"headset"}); // still owed
    s.headset().there = true;
    s.step(kNobody);
    CHECK(!s.headset().muted && !s.keeper.owing() && s.room.record.empty());

    s.step(kQuiet); // none at all for a while
    s.desk().there = false;
    s.room.current.clear();
    CHECK(!s.step(kQuiet));
    s.desk().there = true;
    s.room.current = "desk";
    s.step(kQuiet);
    CHECK(s.desk().muted);
    s.step(kNobody);
    s.room.current = "headset"; // nobody is connected: the new one is left alone, and the old one given back
    s.step(kNobody);
    CHECK(!s.headset().muted && !s.desk().muted);
}

void afterACrash() {
    {
        Scene s({"desk"});
        s.desk().muted = true;
        CHECK(s.keeper.owing());
        s.step(kNobody);
        CHECK(!s.desk().muted && s.room.record.empty());
    }
    {
        Scene s({"desk"}); // the connection is back before that: it stays quiet, and is given back afterwards
        s.desk().muted = true;
        s.step(kQuiet);
        CHECK(s.desk().muted && s.room.changes == 0);
        s.step(kLoud);
        CHECK(!s.desk().muted && s.room.record.empty());
    }
    {
        Scene s({"desk", "headset", "gone"}); // unmuted by hand meanwhile, unplugged, and never seen again
        s.headset() = {.muted = true, .there = false};
        s.step(kNobody);
        CHECK(!s.desk().muted && s.room.changes == 0 && s.room.record == (std::vector<std::string>{"headset", "gone"}));
        s.headset().there = true;
        s.step(kNobody);
        CHECK(!s.headset().muted && s.room.record == std::vector<std::string>{"gone"});
    }
    Scene s; // the host ends in the ordinary way
    s.step(kQuiet);
    s.keeper.giveBackAll();
    CHECK(!s.desk().muted && s.room.record.empty());
}

void devicesThatMuteTheRecordingToo() {
    constexpr SpeakerNeed deaf{.quiet = true, .sending = true}, hears{.quiet = true, .sending = true, .heard = true};
    Scene s;
    for (int i = 0; i < 1000; ++i) CHECK(!s.step(deaf)); // nothing plays: that proves nothing
    CHECK(s.desk().muted);
    s.desk().playing = true;
    int steps = 0;
    while (!s.step(deaf)) CHECK(++steps < 20);
    CHECK(steps == SpeakerKeeper::kDeafSteps - 1 && !s.desk().muted && s.room.record.empty());
    CHECK(s.step(deaf) && !s.desk().muted); // and is not tried again
    s.step(kLoud);
    CHECK(s.step(deaf) && !s.desk().muted);
    s.room.current = "headset"; // another device may do better
    s.headset().playing = true;
    for (int i = 0; i < 3; ++i) CHECK(!s.step(deaf));
    CHECK(!s.step(hears));
    for (int i = 0; i < 100; ++i) CHECK(!s.step(deaf)); // once is enough: a quiet moment is no failure later
    CHECK(s.headset().muted);

    Scene off; // no sound is sent, so there is none to lose
    off.desk().playing = true;
    for (int i = 0; i < 100; ++i) CHECK(!off.step(kQuiet));
    CHECK(off.desk().muted);

    Scene stuck; // it cannot be unmuted right away, but is not forgotten
    stuck.desk().playing = true;
    stuck.step(deaf);
    stuck.desk().stuck = true;
    for (int i = 0; i < 20; ++i) stuck.step(deaf);
    CHECK(stuck.desk().muted && stuck.keeper.owing());
    stuck.desk().stuck = false;
    CHECK(stuck.step(deaf) && !stuck.desk().muted && !stuck.keeper.owing());
}

void whatCannotBeDone() {
    Scene s;
    s.room.writable = false; // no record, no muting
    CHECK(s.step(kQuiet) && !s.desk().muted && s.room.changes == 0);
    s.step(kLoud);
    s.room.writable = true;
    CHECK(!s.step(kQuiet) && s.desk().muted);
    Scene stuck;
    stuck.desk().stuck = true;
    CHECK(stuck.step(kQuiet) && !stuck.desk().muted && stuck.room.record.empty());
}

template <class Done>
void until(Done done) {
    for (int i = 0; i < 500; ++i) { if (done()) return; std::this_thread::sleep_for(20ms); }
    CHECK(!"it never happened");
}

void onItsThread() {
    Room room;
    auto quiet = [&](const char* id) { std::lock_guard lock(room.mutex); return room.devices[id].muted; };
    auto make = [&] { return std::unique_ptr<SpeakerDevices>(new Pretended(room)); };
    auto wish = std::make_shared<SpeakerWish>();
    wish->quiet = true;
    {
        Speaker nothing; // not started, as in the tests of other things
        nothing.changed(wish);
        CHECK(!nothing.available());
    }
    {
        Speaker speaker;
        speaker.start(make, {}, recordIn(room));
        CHECK(speaker.available());
        speaker.changed(wish);
        until([&] { return quiet("desk"); });
        wish->quiet = false;
        speaker.changed(wish);
        until([&] { return !quiet("desk"); });
        wish->quiet = true;
        speaker.changed(wish);
        until([&] { return quiet("desk"); });
        auto second = std::make_shared<SpeakerWish>(); // the connection comes back as another session
        second->quiet = true;
        speaker.changed(second);
        wish.reset();
        std::this_thread::sleep_for(600ms);
        CHECK(quiet("desk"));
        second->sending = true;
        { std::lock_guard lock(room.mutex); room.devices["desk"].playing = true; }
        until([&] { return second->refused.load(); });
        CHECK(!quiet("desk"));
        second->refused = false;
        std::this_thread::sleep_for(600ms);
        CHECK(!second->refused); // said once
        { std::lock_guard lock(room.mutex); room.current = "headset"; }
        until([&] { return quiet("headset"); });
    } // the host ends
    CHECK(!quiet("headset") && room.record.empty());
    room.devices["desk"].muted = true;
    room.record = {"desk"};
    Speaker next;
    next.start(make, room.record, recordIn(room));
    until([&] { return !quiet("desk"); }); // without anyone asking
}

void realDeviceIsOnlyRead() {
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    {
        const auto devices = windowsSpeakers();
        const std::string id = devices->current();
        if (id.empty()) std::puts("this PC has no output device");
        else {
            CHECK(devices->muted(id).has_value() && id.find('?') == std::string::npos);
            devices->playing(id);
        }
        CHECK(!devices->muted("no such device") && !devices->playing("no such device"));
    }
    CoUninitialize();
}

} // namespace

int main() {
    asItWasBefore();
    connectionsThatComeBack();
    someoneAtThePcDecides();
    anotherDevice();
    afterACrash();
    devicesThatMuteTheRecordingToo();
    whatCannotBeDone();
    onItsThread();
    realDeviceIsOnlyRead();
    std::puts("test_speaker passed");
}
