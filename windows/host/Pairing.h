#pragma once
#include "TailHTTP.h"
#include "json/Json.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// Who may use Direct Network. The six-character code lets in one new device, once, and is then
// replaced. That device keeps a key of its own, so a new code never signs anyone out. This PC
// stores only the hash of a key, a name and two times.
namespace tv::pairing {

inline constexpr size_t kMaxDevices = 20;
inline constexpr int64_t kKeyLifeSeconds = 365LL * 24 * 3600;      // since the last use
inline constexpr int64_t kOldCodeLifeSeconds = 30LL * 24 * 3600;
inline constexpr size_t kOldCodeDevices = 10;  // in the list at a time that got their key for the old code
// Guesses at a code, whatever addresses they come from: so many a minute, and after so many there is a new code.
inline constexpr size_t kWrongCodesPerMinute = 60, kWrongTriesPerCode = 300;
// How far a stored "last seen" may lag behind.
inline constexpr int64_t kStoreEverySeconds = 3600;

struct Device {
    std::string id;       // names it in the list; says nothing about the key
    std::string keyHash;  // SHA-256 of the key, 64 lowercase digits
    std::string name;
    int64_t firstSeen = 0, lastSeen = 0;  // seconds since 1970
    int64_t storedSeen = 0;               // the lastSeen on disk
    bool byOldCode = false;               // got its key for the old code
};

struct Book {
    std::vector<Device> devices;
    // Up to 0.5.1 every device held the code itself. Devices that still show that code get a key
    // for it, until this time.
    std::string oldCode;
    int64_t oldCodeUntil = 0;
};

// False when these settings were written before devices had keys.
bool readBook(JsonVal root, Book& out);
void writeBook(MutJsonVal root, const Book& book);
std::string newKey();  // 256 random bits as 64 digits; empty if Windows gave none
std::string hashKey(std::string_view key);
// Something the owner recognizes: the name the viewer sent, or the kind of browser and system.
std::string deviceName(std::string_view sent, std::string_view userAgent);
// A viewer up to 0.5.1. It keeps the code instead of the key, so it signs in anew every time.
bool forgetsItsKey(std::string_view name);
// Adds a device and makes room for it: `inUse` devices go last.
void addDevice(Book& book, Device device, const std::function<bool(const std::string&)>& inUse);

// For the command line while the host is not running: a new code, as from the reset button.
bool storeNewCode(const std::string& code, std::string* err = nullptr);

struct State {
    // One change of the code or the list at a time, writing to disk included.
    // Taken before HostState::mutex, never while holding it.
    std::mutex changing;
    Book book;  // guarded by HostState::mutex, like the code in directCfg.token
    size_t wrongTries = 0;  // at the code there is now; guarded by HostState::mutex
    // Empty: nothing is stored.
    std::function<bool(const std::string& code, const Book& book, std::string* err)> store;
    std::function<int64_t()> now;
};

} // namespace tv::pairing

namespace tv::host_detail {
struct HostState;

// Reads the devices. The first time after an update from 0.5.1 or older, the code becomes the old code.
void loadPairing(HostState& state);

enum class PairResult { Ok, Wrong, Limited, Paused, Failed };
// A new device with a code. `keyOut` is what it has to show from now on.
PairResult pairDevice(HostState& state, const http::Request& r, const std::string& code, const std::string& sentName,
                      std::string& keyOut, int& retryAfter);

struct CookieCheck {
    bool known = false, wrong = false;  // neither: not looked at, too many attempts
    int retryAfter = 0;
    std::string setKey;  // for a new cookie: an old code was exchanged, or the time starts over
};
// The caller of a request on the direct listener, by its cookie. Sets r.device when known.
CookieCheck checkDevice(HostState& state, const http::Request& r, const std::string& cookie, const std::string& peer);
// Whether this is the key of a device. A wrong one is not counted as an attempt, so it must not
// answer for an old code: that one is short enough to find by trying.
bool hasKey(HostState& state, const std::string& cookie);
// Whether the device behind a request may still use this PC. Call with state.mutex held.
bool deviceAliveLocked(HostState& state, const std::string& device);

// The reset button: a new code, and the old one is worth nothing any more. Nobody is signed out.
// Not while a guest is in control.
bool resetCode(HostState& state, std::string* err);
// A new code when there is none, except while a guest is in control.
bool ensureCode(HostState& state, std::string* err = nullptr);
// No code at all: nobody can be added until ensureCode(). Call with state.pairing.changing held.
bool removeCodeHeld(HostState& state, std::string* err);
// One device, or every one with an empty id. Their sessions end at once.
bool removeDevices(HostState& state, const std::string& id, bool& found, std::string* err);

// Keeps "last seen" up to date and on disk. `always`: at the end of the program.
void tickPairing(HostState& state, bool always = false);
// For this PC's own window.
void registerPairingRoutes(http::Server& server, HostState& state);
} // namespace tv::host_detail
