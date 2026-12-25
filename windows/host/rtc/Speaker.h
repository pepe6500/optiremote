#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Keeping the loudspeakers of this PC quiet while someone listens from afar, and giving them back as they were.
namespace tv {

// The output devices, by the id Windows gives them. A pretended set in the tests.
class SpeakerDevices {
public:
    virtual ~SpeakerDevices() = default;
    virtual std::string current() = 0; // the default one; empty if there is none
    virtual std::optional<bool> muted(const std::string& id) = 0; // nothing if the device is not there
    virtual bool setMuted(const std::string& id, bool on) = 0;
    // Whether anything plays, however quiet the device is turned.
    virtual bool playing(const std::string& id) = 0;
};
std::unique_ptr<SpeakerDevices> windowsSpeakers(); // on a thread with COM

// What the sessions want and hear, summed up.
struct SpeakerNeed {
    bool quiet = false;   // someone asked for it
    bool atOnce = false;  // if not quiet: that was a choice, not a connection that ended and may come back
    bool sending = false; // sound goes out
    bool heard = false;   // and since the last time some of it was more than silence
};

// Decides what to mute and what to give back. Rules that must hold whatever happens:
// only what this program muted is unmuted, a device is on record before it is muted and until it has been given back,
// and once someone at this PC unmutes a device, it stays that way.
class SpeakerKeeper {
public:
    using Time = std::chrono::steady_clock::time_point;
    static constexpr std::chrono::seconds kGrace{5}; // a connection that comes back in time finds everything quiet still
    static constexpr int kDeafSteps = 8;             // so often must something play that the recording does not have

    // Keeps the list for the next start of the host. False if it could not.
    using Record = std::function<bool(const std::vector<std::string>&)>;
    // left: what a host that ended without giving it back had on record.
    SpeakerKeeper(SpeakerDevices& devices, std::vector<std::string> left, Record record)
        : devices_(devices), ours_(std::move(left)), record_(std::move(record)) {}

    // Call a few times a second while quiet() or owing(). Returns true while this PC cannot do what is wanted: some
    // devices take the recording along when they are muted, and then the sound for the other PC matters more.
    bool step(const SpeakerNeed& need, Time now);
    bool quiet() const { return active_; }
    bool owing() const { return !ours_.empty(); }
    void giveBackAll() { active_ = false; giveBack({}); }

private:
    bool keepQuiet(const SpeakerNeed& need);
    void giveBack(const std::string& except);

    SpeakerDevices& devices_;
    std::vector<std::string> ours_;   // muted by us
    std::vector<std::string> leave_, failed_; // not to be touched until someone asks anew, and those among them that could not be muted
    std::vector<std::string> proven_, unable_; // whether the recording goes on while they are muted
    Record record_;
    bool active_ = false;
    int deaf_ = 0;
    Time lastWanted_{};
};

// One session's side of it. Shared with the thread that looks after the devices, so neither ever waits for the other.
struct SpeakerWish {
    std::atomic_bool quiet{false};
    std::atomic_bool sending{false}, heard{false}; // see SpeakerNeed
    std::atomic_bool refused{false}, told{false};  // it cannot be done, and the session is to tell the other PC so once
};

class Speaker {
public:
    ~Speaker();
    // Until this is called the devices are out of reach, as in the tests of other things.
    void start(std::function<std::unique_ptr<SpeakerDevices>()> make, std::vector<std::string> left, SpeakerKeeper::Record record);
    bool available() const { return started_.load(std::memory_order_acquire); }
    // After a change of wish->quiet. The wish counts for as long as someone else holds it too.
    void changed(const std::shared_ptr<SpeakerWish>& wish);

private:
    void run(std::stop_token stop);
    void launch();

    std::atomic_bool started_{false};
    std::function<std::unique_ptr<SpeakerDevices>()> make_;
    std::vector<std::string> left_;
    SpeakerKeeper::Record record_;
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::vector<std::weak_ptr<SpeakerWish>> wishes_;
    bool news_ = false;
    std::jthread thread_; // from the first wish on, or if something was left
};

} // namespace tv
