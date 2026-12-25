#include "Pairing.h"
#include "HostInternal.h"
#include "SettingsStore.h"
#include "share/Share.h"
#include <algorithm>
#include <bcrypt.h>
#include <ctime>

namespace tv::pairing {
namespace {
constexpr const char* kDevices = "directDevices";
constexpr const char* kOldCode = "directOldCode";
constexpr std::string_view kOldViewer = "OptiRemote Viewer";

std::string hex(const uint8_t* bytes, size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out += digits[bytes[i] >> 4];
        out += digits[bytes[i] & 15];
    }
    return out;
}

bool isHash(std::string_view s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

// "...; SM-S911N Build/UP1A...": the model of an Android phone, where the app says it.
std::string androidModel(std::string_view agent) {
    const size_t end = agent.find(" Build/");
    if (end == std::string_view::npos) return {};
    const size_t start = agent.rfind("; ", end);
    return start == std::string_view::npos ? std::string{} : std::string(agent.substr(start + 2, end - start - 2));
}
} // namespace

bool readBook(JsonVal root, Book& out) {
    out = {};
    auto list = root[kDevices];
    if (!list.isArray()) return false;
    list.forEachArray([&](JsonVal v) {
        Device d{v.str("id"), v.str("keyHash"), share::cleanGuestName(v.str("name")), v.i64("firstSeen"), v.i64("lastSeen")};
        d.storedSeen = d.lastSeen;
        d.byOldCode = v.boolean("byOldCode", false);
        if (!d.id.empty() && isHash(d.keyHash) && out.devices.size() < kMaxDevices) out.devices.push_back(std::move(d));
    });
    if (auto old = root[kOldCode]; old.isObject()) {
        out.oldCode = old.str("code");
        out.oldCodeUntil = old.i64("until");
    }
    return true;
}

void writeBook(MutJsonVal root, const Book& book) {
    auto list = root.addArr(kDevices);
    for (const Device& d : book.devices) {
        auto item = list.pushObj();
        item.set("id", d.id).set("keyHash", d.keyHash).set("name", d.name)
            .set("firstSeen", d.firstSeen).set("lastSeen", d.lastSeen);
        if (d.byOldCode) item.set("byOldCode", true);
    }
    if (book.oldCode.empty()) root.erase(kOldCode);
    else root.addObj(kOldCode).set("code", book.oldCode).set("until", book.oldCodeUntil);
}

std::string newKey() {
    uint8_t bytes[32]{};
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    std::string out = hex(bytes, sizeof(bytes));
    SecureZeroMemory(bytes, sizeof(bytes));
    return out;
}

std::string hashKey(std::string_view key) {
    uint8_t digest[32]{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())),
                   static_cast<ULONG>(key.size()), digest, sizeof(digest)) != 0) {
        return {};
    }
    return hex(digest, sizeof(digest));
}

std::string deviceName(std::string_view sent, std::string_view agent) {
    if (auto name = share::cleanGuestName(sent); !name.empty()) return name;
    const auto has = [&](std::string_view part) { return agent.find(part) != std::string_view::npos; };
    if (agent.starts_with("OptiRemoteViewer")) return std::string(kOldViewer);
    // The Android app signs in on its own and then shows the page in a WebView.
    if (agent.starts_with("Dalvik/") || has("; wv)")) {
        const auto model = share::cleanGuestName(androidModel(agent));
        return model.empty() ? "Android app" : "Android app \xC2\xB7 " + model;
    }
    struct Known { std::string_view part, name; };
    // The first match counts: most of them also claim to be Chrome or Safari.
    static constexpr Known browsers[] = {
        {"KAKAOTALK", "KakaoTalk"}, {"NAVER(", "Naver"}, {"Whale/", "Whale"}, {"SamsungBrowser/", "Samsung Internet"},
        {"Edg", "Edge"}, {"OPR/", "Opera"}, {"Firefox/", "Firefox"}, {"FxiOS/", "Firefox"},
        {"CriOS/", "Chrome"}, {"Chrome/", "Chrome"}, {"Safari/", "Safari"},
    };
    static constexpr Known systems[] = {
        {"iPhone", "iPhone"}, {"iPad", "iPad"}, {"Android", "Android"}, {"Windows", "Windows"},
        {"Macintosh", "Mac"}, {"CrOS", "ChromeOS"}, {"Linux", "Linux"},
    };
    std::string out = "Browser";
    for (const auto& b : browsers) if (has(b.part)) { out = b.name; break; }
    for (const auto& s : systems) if (has(s.part)) { out.append(" \xC2\xB7 ").append(s.name); break; }
    return out;
}

bool forgetsItsKey(std::string_view name) { return name == kOldViewer; }

void addDevice(Book& book, Device device, const std::function<bool(const std::string&)>& inUse) {
    if (forgetsItsKey(device.name)) {
        std::erase_if(book.devices, [&](const Device& d) { return d.name == device.name && !inUse(d.id); });
    }
    while (book.devices.size() >= kMaxDevices) {
        book.devices.erase(std::min_element(book.devices.begin(), book.devices.end(), [&](const Device& a, const Device& b) {
            const bool aUsed = inUse(a.id), bUsed = inUse(b.id);
            return aUsed != bUsed ? bUsed : a.lastSeen < b.lastSeen;
        }));
    }
    book.devices.push_back(std::move(device));
}

bool storeNewCode(const std::string& code, std::string* err) {
    auto doc = settings::read();
    Book book;
    readBook(doc.root(), book);
    book.oldCode.clear();
    return settings::update([&](MutJsonVal root) {
        root.ensureObj("directNetwork").set("token", code);
        writeBook(root, book);
    }, err);
}
} // namespace tv::pairing

namespace tv::host_detail {
using pairing::Book;
using pairing::Device;
namespace {
// Stands for a request or session that still uses the old code instead of a key.
constexpr const char* kByOldCode = "old-code";

int64_t nowOf(const HostState& state) { return state.pairing.now ? state.pairing.now() : int64_t(std::time(nullptr)); }

bool oldCodeWorks(const Book& book, int64_t now) { return !book.oldCode.empty() && now < book.oldCodeUntil; }

Device* findByCookie(Book& book, const std::string& cookie, int64_t now) {
    if (cookie.size() != 64) return nullptr;
    const std::string hash = pairing::hashKey(cookie);
    for (Device& d : book.devices) {
        if (constantTimeEqual(hash, d.keyHash)) return now - d.lastSeen < pairing::kKeyLifeSeconds ? &d : nullptr;
    }
    return nullptr;
}

// Counted by address alone, whoever has many addresses would have as many guesses as he likes.
int wrongCodesWaitLocked(HostState& state, std::chrono::steady_clock::time_point now) {
    using namespace std::chrono;
    auto& wrong = state.authFailures.codes;
    while (!wrong.empty() && now - wrong.front() >= minutes(1)) wrong.pop_front();
    if (wrong.size() < pairing::kWrongCodesPerMinute) return 0;
    return static_cast<int>(ceil<seconds>(minutes(1) - (now - wrong.front())).count());
}

bool inUseLocked(const HostState& state, const std::string& device) {
    for (const auto& [id, active] : state.sessions) if (active.device == device) return true;
    return false;
}

// The old code can be shown any number of times, so what it adds to the list has an end and pushes nobody out.
bool roomByOldCode(HostState& state, const std::string& name) {
    std::lock_guard lock(state.mutex);
    size_t all = 0, byOldCode = 0;
    for (const Device& d : state.pairing.book.devices) {
        if (pairing::forgetsItsKey(name) && d.name == name && !inUseLocked(state, d.id)) continue;  // addDevice() replaces it
        ++all;
        byOldCode += d.byOldCode;
    }
    return all < pairing::kMaxDevices && byOldCode < pairing::kOldCodeDevices;
}

// Makes a change on a copy, stores it, and only then lets it count. Call with pairing.changing held.
bool change(HostState& state, const std::function<void(std::string& code, Book& book)>& edit, std::string* err) {
    std::string code;
    Book book;
    {
        std::lock_guard lock(state.mutex);
        code = state.directCfg.token;
        book = state.pairing.book;
        edit(code, book);
    }
    for (Device& d : book.devices) d.storedSeen = d.lastSeen;
    if (state.pairing.store && !state.pairing.store(code, book, err)) return false;
    std::vector<std::shared_ptr<Session>> ended;
    {
        std::lock_guard lock(state.mutex);
        for (Device& d : book.devices)
            for (const Device& live : state.pairing.book.devices)
                if (live.id == d.id) d.lastSeen = std::max(d.lastSeen, live.lastSeen);
        if (state.directCfg.token != code) state.pairing.wrongTries = 0;
        state.directCfg.token = std::move(code);
        state.pairing.book = std::move(book);
        // Whoever is no longer in the list is cut off. The old code going away is not such a case.
        for (auto it = state.sessions.begin(); it != state.sessions.end();) {
            const std::string& device = it->second.device;
            if (device.empty() || device == kByOldCode || deviceAliveLocked(state, device)) {
                ++it;
                continue;
            }
            ended.push_back(std::move(it->second.session));
            it = state.sessions.erase(it);
        }
    }
    return true;  // `ended` closes outside the lock
}

std::string otherCode(const std::string& than) {
    std::string code = generateDirectToken();
    while (!code.empty() && code == than) code = generateDirectToken();
    return code;
}

// Adds the caller of `r` to the list. `spendCode`: the code is used up with it. Otherwise it came with the old code.
bool addCaller(HostState& state, const Req& r, const std::string& sentName, bool spendCode, std::string& keyOut) {
    const std::string name = pairing::deviceName(sentName, r.get_header_value("User-Agent"));
    if (!spendCode && !roomByOldCode(state, name)) return false;
    std::string key = pairing::newKey(), id = pairing::newKey(), hash = pairing::hashKey(key);
    if (key.empty() || id.empty() || hash.empty()) return false;
    std::string next;
    if (spendCode) {
        std::string spent;
        {
            std::lock_guard lock(state.mutex);
            spent = state.directCfg.token;
        }
        next = otherCode(spent);
        if (next.empty()) return false;
    }
    const int64_t now = nowOf(state);
    Device device{id.substr(0, 16), hash, name, now, now};
    device.byOldCode = !spendCode;
    const std::string added = device.id;
    const bool ok = change(state, [&](std::string& code, Book& book) {
        if (spendCode) code = next;
        pairing::addDevice(book, std::move(device), [&](const std::string& d) { return inUseLocked(state, d); });
    }, nullptr);
    if (!ok) return false;
    r.device = added;
    keyOut = std::move(key);
    return true;
}
} // namespace

void loadPairing(HostState& state) {
    state.pairing.store = [](const std::string& code, const Book& book, std::string* err) {
        return settings::update([&](MutJsonVal root) {
            root.ensureObj("directNetwork").set("token", code);
            pairing::writeBook(root, book);
        }, err);
    };
    Book book;
    const bool hadKeys = pairing::readBook(settings::read().root(), book);
    const int64_t now = nowOf(state);
    std::erase_if(book.devices, [&](const Device& d) { return now - d.lastSeen >= pairing::kKeyLifeSeconds; });
    if (!oldCodeWorks(book, now)) book.oldCode.clear();
    std::string old;
    {
        std::lock_guard lock(state.mutex);
        if (!hadKeys) old = state.directCfg.token;
        state.pairing.book = std::move(book);
    }
    if (!old.empty()) {
        // Everyone who signed in before this version holds this code. It adds nobody new.
        const std::string next = otherCode(old);
        std::lock_guard changing(state.pairing.changing);
        const auto edit = [&](std::string& code, Book& b) {
            code = next;
            b.oldCode = old;
            b.oldCodeUntil = now + pairing::kOldCodeLifeSeconds;
        };
        if (!change(state, edit, nullptr)) {
            // Not stored: the next start does this again.
            std::lock_guard lock(state.mutex);
            edit(state.directCfg.token, state.pairing.book);
        }
    }
    ensureCode(state);
}

PairResult pairDevice(HostState& state, const Req& r, const std::string& typed, const std::string& sentName,
                      std::string& keyOut, int& retryAfter) {
    const std::string peer = directPeerIP(r), agent = r.get_header_value("User-Agent");
    std::string cookie;
    extractCookie(r, kDirectCookie, cookie);
    // Two devices with the same code come through here one after the other.
    std::lock_guard changing(state.pairing.changing);
    bool byCode = false;
    std::string guessedAt;
    {
        std::lock_guard lock(state.mutex);
        const auto now = std::chrono::steady_clock::now();
        retryAfter = std::max(rateLimitRetryAfterLocked(state.authFailures, peer, now), wrongCodesWaitLocked(state, now));
        if (retryAfter > 0) return PairResult::Limited;
        // Checked before the code, so a guest learns nothing about it here.
        if (state.share.locked() || state.directCfg.token.empty()) {
            retryAfter = state.share.locked() ? 60 : 1;
            return PairResult::Paused;
        }
        byCode = directTokenMatches(typed, state.directCfg.token);
        // Only the viewer keeps an old code to type it again; a person reads the new one in the window.
        const bool byOldCode = !byCode && agent.starts_with("OptiRemoteViewer") &&
                               oldCodeWorks(state.pairing.book, nowOf(state)) &&
                               directTokenMatches(typed, state.pairing.book.oldCode);
        if (!byCode && !byOldCode) {
            recordAuthFailureLocked(state.authFailures, peer, now);
            state.authFailures.codes.push_back(now);
            if (++state.pairing.wrongTries < pairing::kWrongTriesPerCode) return PairResult::Wrong;
            guessedAt = state.directCfg.token;
        }
        // This device has a key already. The code stays for the next one.
        else if (Device* known = findByCookie(state.pairing.book, cookie, nowOf(state))) {
            r.device = known->id;
            keyOut = cookie;
            return PairResult::Ok;
        }
    }
    if (!guessedAt.empty()) {
        // What was ruled out so far is worth nothing with another code.
        const std::string next = otherCode(guessedAt);
        if (!next.empty()) change(state, [&](std::string& code, Book&) { code = next; }, nullptr);
        return PairResult::Wrong;
    }
    if (!addCaller(state, r, sentName, byCode, keyOut)) {
        if (byCode) return PairResult::Failed;
        std::lock_guard lock(state.mutex);
        r.device = kByOldCode;  // Goes on as before keys
        keyOut = state.pairing.book.oldCode;
    }
    std::lock_guard lock(state.mutex);
    clearAuthFailuresLocked(state.authFailures, peer);
    return PairResult::Ok;
}

CookieCheck checkDevice(HostState& state, const Req& r, const std::string& cookie, const std::string& peer) {
    CookieCheck out;
    const bool startPage = r.method == "GET" && isStartPage(r.path);
    {
        std::lock_guard lock(state.mutex);
        // First of all: nobody finds a key by trying, so a device is not held up by what others do.
        if (Device* d = findByCookie(state.pairing.book, cookie, nowOf(state))) {
            d->lastSeen = std::max(d->lastSeen, nowOf(state));
            r.device = d->id;
            out.known = true;
            if (startPage) out.setKey = cookie;
            return out;
        }
        const auto now = std::chrono::steady_clock::now();
        // The key of a removed device is not a guess at the old code.
        const Book& book = state.pairing.book;
        const bool asOldCode = oldCodeWorks(book, nowOf(state)) && cookie.size() == book.oldCode.size();
        out.retryAfter = rateLimitRetryAfterLocked(state.authFailures, peer, now);
        if (asOldCode) out.retryAfter = std::max(out.retryAfter, wrongCodesWaitLocked(state, now));
        if (out.retryAfter > 0) return out;
        if (!asOldCode || !constantTimeEqual(cookie, book.oldCode)) {
            out.wrong = true;
            recordAuthFailureLocked(state.authFailures, peer, now);
            if (asOldCode) state.authFailures.codes.push_back(now);
            out.retryAfter = rateLimitRetryAfterLocked(state.authFailures, peer, now);
            return out;
        }
    }
    out.known = true;
    r.device = kByOldCode;
    // Exchanged where one request comes before all others, so that a page gets one key and not ten.
    if (startPage || (r.method == "GET" && r.path == "/api/status")) {
        std::lock_guard changing(state.pairing.changing);
        // Without room, or if it cannot be stored, the old code still works.
        addCaller(state, r, {}, false, out.setKey);
    }
    return out;
}

bool hasKey(HostState& state, const std::string& cookie) {
    std::lock_guard lock(state.mutex);
    return findByCookie(state.pairing.book, cookie, nowOf(state)) != nullptr;
}

bool deviceAliveLocked(HostState& state, const std::string& device) {
    if (device == kByOldCode) return oldCodeWorks(state.pairing.book, nowOf(state));
    return !device.empty() && std::any_of(state.pairing.book.devices.begin(), state.pairing.book.devices.end(),
                                          [&](const Device& d) { return d.id == device; });
}

bool resetCode(HostState& state, std::string* err) {
    std::lock_guard changing(state.pairing.changing);
    std::string before;
    {
        std::lock_guard lock(state.mutex);
        // Asked for just before the guest was let in.
        if (state.share.locked()) {
            if (err) *err = "This PC is being shared right now.";
            return false;
        }
        before = state.directCfg.token;
    }
    const std::string next = otherCode(before);
    if (next.empty()) {
        if (err) *err = "Failed to generate random token";
        return false;
    }
    return change(state, [&](std::string& code, Book& book) {
        code = next;
        book.oldCode.clear();
    }, err);
}

bool ensureCode(HostState& state, std::string* err) {
    const auto missing = [&] {
        std::lock_guard lock(state.mutex);
        return state.directCfg.enabled && state.directCfg.token.empty() && !state.share.locked();
    };
    if (!missing()) return true;
    std::lock_guard changing(state.pairing.changing);
    if (!missing()) return true;
    const std::string next = generateDirectToken(err);
    return !next.empty() && change(state, [&](std::string& code, Book&) { code = next; }, err);
}

bool removeCodeHeld(HostState& state, std::string* err) {
    return change(state, [](std::string& code, Book& book) {
        code.clear();
        book.oldCode.clear();
    }, err);
}

bool removeDevices(HostState& state, const std::string& id, bool& found, std::string* err) {
    std::lock_guard changing(state.pairing.changing);
    found = false;
    const bool ok = change(state, [&](std::string&, Book& book) {
        found = std::erase_if(book.devices, [&](const Device& d) { return id.empty() || d.id == id; }) > 0 || id.empty();
        if (id.empty()) book.oldCode.clear();
    }, err);
    if (!ok || !id.empty()) return ok;
    std::vector<std::shared_ptr<Session>> ended;
    std::lock_guard lock(state.mutex);
    for (auto it = state.sessions.begin(); it != state.sessions.end();) {
        if (it->second.device != kByOldCode) {
            ++it;
            continue;
        }
        ended.push_back(std::move(it->second.session));
        it = state.sessions.erase(it);
    }
    return true;
}

void tickPairing(HostState& state, bool always) {
    bool store = false;
    {
        std::lock_guard lock(state.mutex);
        const int64_t now = nowOf(state);
        for (Device& d : state.pairing.book.devices) {
            if (inUseLocked(state, d.id)) d.lastSeen = std::max(d.lastSeen, now);
            store |= d.lastSeen - d.storedSeen >= (always ? 1 : pairing::kStoreEverySeconds);
        }
    }
    if (!store) return;
    std::lock_guard changing(state.pairing.changing);
    change(state, [](std::string&, Book&) {}, nullptr);
}

void registerPairingRoutes(http::Server& server, HostState& state) {
    server.Get("/api/direct/devices", [&state](const Req& r, Res& res) {
        if (!state.local(r)) return replyError(res, "Local access required.", 403);
        auto doc = MutJsonDoc::object();
        auto list = doc.root().addArr("devices");
        std::lock_guard lock(state.mutex);
        auto devices = state.pairing.book.devices;
        std::stable_sort(devices.begin(), devices.end(), [](const Device& a, const Device& b) { return a.lastSeen > b.lastSeen; });
        for (const Device& d : devices) {
            list.pushObj().set("id", d.id).set("name", d.name).set("firstSeen", d.firstSeen).set("lastSeen", d.lastSeen)
                          .set("connected", inUseLocked(state, d.id));
        }
        reply(res, doc);
    });
    server.Post("/api/direct/devices/remove", [&state](const Req& r, Res& res) {
        if (!state.local(r)) return replyError(res, "Local access required.", 403);
        auto doc = parseBody(r.body);
        const std::string id = doc ? doc.root().str("id") : std::string{};
        const bool all = doc && doc.root().boolean("all", false);
        if (all == !id.empty()) return replyError(res, "Name one device, or all of them.", 400);
        bool found = false;
        std::string err;
        if (!removeDevices(state, id, found, &err)) {
            return replyError(res, err.empty() ? "Could not save the devices." : err, 500);
        }
        if (!found) return replyError(res, "This device is no longer in the list.", 404);
        replyEmpty(res);
    });
}
} // namespace tv::host_detail
