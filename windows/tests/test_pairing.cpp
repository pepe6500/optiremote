// Who may use Direct Network: the code that lets in one device, once, the key each device keeps,
// the list of them, and what happens to devices from before there were keys.
#include "RawHttp.h"
#include "HostInternal.h"
#include "SettingsStore.h"
#include <atomic>
#include <thread>

using namespace tv;
using namespace tv::host_detail;
using namespace rawhttp;

namespace {
constexpr int64_t kDay = 24 * 3600;
const std::string kOld = "A3K9M7";
const std::string kPhone = "Mozilla/5.0 (Linux; Android 14) AppleWebKit/537.36 Chrome/140.0 Mobile Safari/537.36";

// What the settings hold when the program starts.
void settingsWith(const std::string& code) {
    CHECK(settings::update([&](MutJsonVal root) {
        root.erase("directDevices");
        root.erase("directOldCode");
        root.addObj("directNetwork").set("enabled", true).set("port", 7444).set("token", code);
    }));
}
std::string settingsText() { return settings::read().dump(); }

struct Fixture {
    HostState state;
    std::atomic<int64_t> now{1'800'000'000};
    http::Server localSrv, directSrv;
    int localPort = 0, directPort = 0;
    std::thread localThread, directThread;

    // `stored`: as the program does it, with the settings. Otherwise nothing is kept.
    explicit Fixture(bool stored = true, int64_t at = 1'800'000'000) : now(at) {
        state.test = true;
        state.localKey = "local-test-key";
        state.net.ip = "127.0.0.1";
        state.web = L".";
        state.directCfg.enabled = true;
        state.directCfg.token = stored ? settings::read().root()["directNetwork"].str("token") : kOld;
        state.pairing.now = [this] { return now.load(); };
        state.available = [] {
            Display d{};
            d.id = "screen-1";
            d.name = L"screen-1";
            d.primary = true;
            d.bounds = RECT{0, 0, 1280, 720};
            return std::vector<Display>{d};
        };
        if (stored) loadPairing(state);
        localPort = localSrv.bind_to_any_port("127.0.0.1");
        directPort = directSrv.bind_to_any_port("127.0.0.1");
        CHECK(localPort > 0 && directPort > 0);
        state.port = localPort;
        state.localHost = "127.0.0.1:" + std::to_string(localPort);
        state.local = [this](const Req& r) { return r.get_header_value("X-TailRemote-Local") == state.localKey; };
        registerTailnetAuth(localSrv, state);
        registerCommonRoutes(localSrv, false, state);
        registerPairingRoutes(localSrv, state);
        registerDirectAuth(directSrv, state);
        registerCommonRoutes(directSrv, true, state);
        localThread = std::thread([this] { localSrv.listen_after_bind(); });
        directThread = std::thread([this] { directSrv.listen_after_bind(); });
    }
    ~Fixture() {
        localSrv.stop();
        directSrv.stop();
        localThread.join();
        directThread.join();
    }

    Reply local(const std::string& method, const std::string& path, const std::string& body = {}) {
        return send(localPort, method, path, state.localHost,
                    {{"Origin", "http://" + state.localHost}, {"X-TailRemote-Local", state.localKey}}, body);
    }
    Reply visit(const std::string& method, const std::string& path, const std::string& key = {}, const std::string& body = {},
                const std::string& agent = kPhone) {
        const std::string host = "127.0.0.1:" + std::to_string(directPort);
        Headers h{{"Origin", "http://" + host}, {"User-Agent", agent}};
        if (!key.empty()) h.push_back({"Cookie", "tr_direct=" + key});
        return send(directPort, method, path, host, h, body);
    }
    Reply enter(const std::string& code, const std::string& device = {}, const std::string& agent = kPhone, const std::string& key = {}) {
        return visit("POST", "/api/auth", key, "{\"token\":\"" + code + "\"" + (device.empty() ? "" : ",\"device\":\"" + device + "\"") + "}", agent);
    }
    std::string pair(const std::string& device = {}) {
        const auto r = enter(code(), device);
        CHECK(r.status == 200);
        const auto key = r.cookie("tr_direct");
        CHECK(key.size() == 64 && works(key));
        return key;
    }
    bool works(const std::string& key) {
        const int status = visit("GET", "/api/device", key).status;
        forgiveGuesses();
        CHECK(status == 200 || status == 401);
        return status == 200;
    }
    std::string code() {
        std::lock_guard lock(state.mutex);
        return state.directCfg.token;
    }
    pairing::Book book() {
        std::lock_guard lock(state.mutex);
        return state.pairing.book;
    }
    std::string idOf(const std::string& key) {
        for (const auto& d : book().devices) if (d.keyHash == pairing::hashKey(key)) return d.id;
        return {};
    }
    void forgiveGuesses() {
        std::lock_guard lock(state.mutex);
        state.authFailures = {};
    }
    std::weak_ptr<Session> connect(const std::string& id, const std::string& key) {
        const auto device = idOf(key);
        CHECK(!device.empty());
        auto s = std::make_shared<Session>(state.rtc, state.available().front(), 30, 5000000, false);
        std::lock_guard lock(state.mutex);
        state.sessions.emplace(id, Active{"127.0.0.1", "127.0.0.1", "client-" + id, true, s, {}, device});
        return s;
    }
    bool remove(const std::string& body) { return local("POST", "/api/direct/devices/remove", body).status == 200; }
};

void aCodeWorksOnce() {
    settingsWith("");
    Fixture f;
    const auto code = f.code();
    CHECK(code.size() == 6 && f.book().oldCode.empty());
    const auto first = f.enter(code);
    const auto line = first.cookieLine("tr_direct"), key = first.cookie("tr_direct");
    CHECK(first.status == 200 && key.size() == 64 && !first.has(key));
    CHECK(line.find("; HttpOnly") != std::string::npos && line.find("Max-Age=31536000") != std::string::npos);
    CHECK(f.works(key));
    const auto next = f.code();
    CHECK(next.size() == 6 && next != code);
    CHECK(f.local("GET", "/api/status").has(next)); // the window shows it

    const auto again = f.enter(code);
    CHECK(again.status == 401 && again.code() == "code-wrong" && again.cookieLine("tr_direct").empty());
    CHECK(!f.works(code) && !f.works(next)); // a code is not a key
    CHECK(f.code() == next); // and stays until it is used
    CHECK(f.enter(" " + next + " ").status == 200);
    CHECK(f.works(key) && f.book().devices.size() == 2);
    f.forgiveGuesses();

    // The same browser once more: it has a key, so the code is left for another device.
    const auto left = f.code();
    CHECK(f.enter(left, {}, kPhone, key).cookie("tr_direct") == key);
    CHECK(f.code() == left && f.book().devices.size() == 2);
}

void oneOfManyWins() {
    settingsWith("");
    Fixture f;
    for (int round = 0; round < 5; ++round) {
        const auto code = f.code();
        std::atomic<int> in{0}, out{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i)
            threads.emplace_back([&] {
                const int status = f.enter(code).status;
                if (status == 200) ++in;
                else if (status == 401) ++out;
            });
        for (auto& t : threads) t.join();
        CHECK(in == 1 && out == 3);
        f.forgiveGuesses();
    }
    CHECK(f.book().devices.size() == 5);
}

void openingALinkUsesNothing() {
    settingsWith("");
    Fixture f;
    const auto code = f.code();
    for (int i = 0; i < 3; ++i) {
        for (const char* method : {"GET", "HEAD"}) {
            for (const auto& path : {"/t/" + code, "/T/" + code, "/?token=" + code}) {
                const auto r = f.visit(method, path);
                CHECK(r.status == 302 && r.header("Location") == "/#code=" + code && r.header("Set-Cookie").empty());
            }
        }
        // Not a word about whether a code is right, and nothing of the visitor's comes back in the address.
        CHECK(f.visit("GET", "/t/WRONG1").header("Location") == "/#code=WRONG1");
        for (const char* odd : {"/t/%0d%0aX:1", "/t/%22%3E", "/?token=//example.com"}) {
            const auto to = f.visit("GET", odd).header("Location");
            CHECK(to.empty() || (to.starts_with("/") && !to.starts_with("//") && to.find_first_of("<>\"") == std::string::npos));
        }
    }
    CHECK(f.code() == code && f.book().devices.empty());
    const auto page = f.visit("GET", "/");
    CHECK(page.header("Set-Cookie").empty());

    const auto key = f.pair(); // none of this counted as a guess
    const auto next = f.code();
    CHECK(f.visit("GET", "/t/" + next, key).header("Location") == "/"); // already in: the code is not needed
    CHECK(f.code() == next);
}

void codesComeAndGoDevicesStay() {
    settingsWith("");
    std::string key, code;
    {
        Fixture f;
        key = f.pair("Laptop");
        const auto session = f.connect("aaaa", key);
        const auto before = f.code();
        CHECK(resetCode(f.state, nullptr) && f.code() != before);
        CHECK(f.enter(before).status == 401);
        f.pair("Tablet");
        CHECK(f.works(key) && !session.expired());
        code = f.code();
    }
    // Only what is needed to know a key again is on disk.
    const auto text = settingsText();
    CHECK(text.find(key) == std::string::npos && text.find(pairing::hashKey(key)) != std::string::npos);
    Fixture f(true, 1'800'000'000 + 5 * kDay); // the program was started again
    CHECK(f.code() == code && f.works(key) && f.book().devices.size() == 2 && f.book().oldCode.empty());
    CHECK(f.book().devices[0].name == "Laptop" && f.book().devices[0].firstSeen == 1'800'000'000);
}

void aYearWithoutUse() {
    settingsWith("");
    std::string used, idle;
    {
        Fixture f;
        used = f.pair();
        idle = f.pair();
        f.now += 200 * kDay;
        // Opening the page starts the year over, for the browser too.
        const auto page = f.visit("GET", "/", used);
        CHECK(page.cookie("tr_direct") == used && page.cookieLine("tr_direct").find("Max-Age=31536000") != std::string::npos);
        CHECK(f.visit("GET", "/api/status", used).cookieLine("tr_direct").empty());
        tickPairing(f.state);
        f.now += 200 * kDay;
        CHECK(!f.works(idle) && f.works(used));
        // Using it is enough to stay, without opening the page.
        const auto session = f.connect("aaaa", used);
        f.now += 100 * kDay;
        tickPairing(f.state);
        f.now += 300 * kDay;
        CHECK(f.works(used));
        tickPairing(f.state, true);
    }
    Fixture f(true, 1'800'000'000 + 801 * kDay);
    CHECK(f.works(used) && !f.works(idle) && f.book().devices.size() == 1);
}

void removingADevice() {
    settingsWith("");
    Fixture f;
    const auto phone = f.pair("Phone"), laptop = f.pair("Laptop"), tablet = f.pair("Tablet");
    const auto phoneSession = f.connect("aaaa", phone), laptopSession = f.connect("bbbb", laptop);
    const auto list = f.local("GET", "/api/direct/devices");
    CHECK(list.status == 200 && list.has("Phone") && list.has("Laptop") && list.has("\"connected\":true") && list.has("\"connected\":false"));
    for (const auto& key : {phone, laptop, tablet}) CHECK(!list.has(key) && !list.has(pairing::hashKey(key)));
    CHECK(list.body.find("keyHash") == std::string::npos);

    for (const char* bad : {"{}", "", "{\"id\":\"\"}", "{\"all\":false}", "{\"id\":\"x\",\"all\":true}"})
        CHECK(f.local("POST", "/api/direct/devices/remove", bad).status == 400);
    CHECK(f.local("POST", "/api/direct/devices/remove", "{\"id\":\"nobody\"}").status == 404);
    // Not from anywhere but this PC's window, signed in or not.
    CHECK(f.visit("GET", "/api/direct/devices", phone).status == 403);
    CHECK(f.visit("POST", "/api/direct/devices/remove", phone, "{\"all\":true}").status == 403);
    CHECK(send(f.localPort, "GET", "/api/direct/devices", f.state.localHost).status == 403);
    CHECK(f.book().devices.size() == 3);

    const auto code = f.code();
    CHECK(f.remove("{\"id\":\"" + f.idOf(phone) + "\"}"));
    CHECK(phoneSession.expired() && !laptopSession.expired()); // at once, not at its next request
    const auto gone = f.visit("GET", "/api/status", phone);
    CHECK(gone.status == 401 && gone.cookieLine("tr_direct").find("Max-Age=0") != std::string::npos);
    CHECK(f.works(laptop) && f.works(tablet) && f.code() == code);
    CHECK(settingsText().find(pairing::hashKey(phone)) == std::string::npos);

    CHECK(f.remove("{\"all\":true}"));
    CHECK(laptopSession.expired() && !f.works(laptop) && !f.works(tablet) && f.book().devices.empty());
    CHECK(f.enter(f.code()).status == 200); // a new code lets them back in
}

void fromBeforeKeys() {
    settingsWith(kOld);
    std::string browser, app, code;
    const std::string viewer = "OptiRemoteViewer";
    {
        Fixture f; // the first start of the new version
        code = f.code();
        CHECK(code.size() == 6 && code != kOld);
        // A browser: its page is the first thing it asks for.
        const auto page = f.visit("GET", "/", kOld);
        browser = page.cookie("tr_direct");
        CHECK(browser.size() == 64 && f.works(browser));
        // A viewer or page that goes on without a page load.
        const auto status = f.visit("GET", "/api/status", kOld);
        app = status.cookie("tr_direct");
        CHECK(status.status == 200 && app.size() == 64 && app != browser);
        // Everything else works too, and does not hand out keys by the dozen.
        CHECK(f.visit("GET", "/api/device", kOld).status == 200 && f.visit("GET", "/style.css", kOld).cookieLine("tr_direct").empty());
        CHECK(f.book().devices.size() == 2);
        // A viewer up to 0.5.1 types the code it kept, every time.
        for (int i = 0; i < 3; ++i) CHECK(f.enter(kOld, {}, viewer).status == 200);
        CHECK(f.book().devices.size() == 3);
        // Links answer without counting guesses, so they say nothing about the old code.
        CHECK(f.visit("GET", "/t/ABC123", kOld).header("Location") == "/#code=ABC123");
        // The old code adds nobody by hand.
        CHECK(f.enter(kOld).status == 401);
        CHECK(f.code() == code);
    }
    CHECK(settingsText().find(kOld) != std::string::npos);
    {
        Fixture f(true, 1'800'000'000 + 29 * kDay);
        CHECK(f.code() == code && f.works(kOld) && f.works(browser) && f.enter(kOld, {}, viewer).status == 200);
        f.now += 2 * kDay; // 30 days are over
        CHECK(!f.works(kOld) && f.enter(kOld, {}, viewer).status == 401);
        f.forgiveGuesses();
        CHECK(f.works(browser) && f.works(app)); // those with a key do not notice
    }

    settingsWith(kOld);
    {
        Fixture f;
        CHECK(f.works(kOld) && resetCode(f.state, nullptr) && !f.works(kOld));
    }
    settingsWith(kOld);
    {
        Fixture f;
        const auto key = f.visit("GET", "/", kOld).cookie("tr_direct");
        CHECK(f.works(key) && f.remove("{\"all\":true}") && !f.works(kOld) && !f.works(key));
    }
    settingsWith(kOld);
    {
        Fixture f; // the moment a guest takes over
        std::lock_guard changing(f.state.pairing.changing);
        CHECK(removeCodeHeld(f.state, nullptr) && f.code().empty() && !f.works(kOld));
        CHECK(settingsText().find(kOld) == std::string::npos);
    }
}

// A browser that takes no cookies, or someone who read the old code, asks for the first page again and again.
void theOldCodePushesNobodyOut() {
    settingsWith(kOld);
    const std::string viewer = "OptiRemoteViewer";
    std::vector<std::string> owners, others;
    {
        Fixture f;
        for (int i = 0; i < 8; ++i, ++f.now) owners.push_back(f.pair("Owner " + std::to_string(i)));
        const auto mine = f.visit("GET", "/", kOld).cookie("tr_direct"); // the owner's own phone, by the old code
        CHECK(mine.size() == 64);
        owners.push_back(mine);
        for (int i = 0; i < 60; ++i, ++f.now) {
            const auto page = f.visit("GET", i % 2 ? "/" : "/api/status", kOld);
            CHECK(i % 2 || page.status == 200);
            if (const auto key = page.cookie("tr_direct"); !key.empty()) others.push_back(key);
        }
        CHECK(others.size() == pairing::kOldCodeDevices - 1 && f.book().devices.size() == 8 + pairing::kOldCodeDevices);
        for (const auto& key : owners) CHECK(f.works(key));
        CHECK(f.works(kOld)); // whoever still holds it goes on
        const auto before = settingsText();
        CHECK(f.visit("GET", "/api/status", kOld).status == 200 && settingsText() == before);
        // So does a viewer that types it, and what it gets is no new key.
        const auto typed = f.enter(kOld, {}, viewer);
        CHECK(typed.status == 200 && typed.cookie("tr_direct") == kOld && f.book().devices.size() == 8 + pairing::kOldCodeDevices);
    }
    {
        Fixture f; // still counted after a restart
        CHECK(f.visit("GET", "/", kOld).cookie("tr_direct").empty());
        // The owner clears one of them: one more may come.
        CHECK(f.remove("{\"id\":\"" + f.idOf(others[0]) + "\"}"));
        CHECK(f.visit("GET", "/", kOld).cookie("tr_direct").size() == 64 && f.visit("GET", "/", kOld).cookie("tr_direct").empty());
    }
    // A full list has no room for the old code, though nobody came by it. The code the PC shows still makes room.
    settingsWith(kOld);
    Fixture f;
    owners.clear();
    for (size_t i = 0; i < pairing::kMaxDevices; ++i, ++f.now) owners.push_back(f.pair("Owner " + std::to_string(i)));
    CHECK(f.visit("GET", "/", kOld).cookie("tr_direct").empty() && f.enter(kOld, {}, viewer).status == 200);
    for (const auto& key : owners) CHECK(f.works(key));
    f.pair("One more");
    CHECK(f.book().devices.size() == pairing::kMaxDevices);
}

void nothingCountsUntilItIsStored() {
    settingsWith("");
    Fixture f;
    const auto key = f.pair();
    const auto session = f.connect("aaaa", key);
    const auto code = f.code();
    const auto store = std::exchange(f.state.pairing.store, [](const std::string&, const pairing::Book&, std::string* err) {
        if (err) *err = "disk full";
        return false;
    });
    const auto failed = f.enter(code);
    CHECK(failed.status == 500 && failed.cookieLine("tr_direct").empty() && f.book().devices.size() == 1);
    CHECK(f.code() == code);
    CHECK(f.local("POST", "/api/direct/devices/remove", "{\"all\":true}").status == 500);
    CHECK(f.works(key) && !session.expired());
    std::string err;
    CHECK(!resetCode(f.state, &err) && err == "disk full" && f.code() == code);
    {
        std::lock_guard lock(f.state.mutex);
        f.state.pairing.book.oldCode = kOld;
        f.state.pairing.book.oldCodeUntil = f.now + kDay;
    }
    // Whoever has the old code can go on meanwhile, only without a key.
    const auto page = f.visit("GET", "/", kOld);
    CHECK(page.cookieLine("tr_direct").empty() && f.works(kOld));
    f.state.pairing.store = store;
    CHECK(f.enter(code).status == 200);
}

void roomForTwenty() {
    settingsWith("");
    Fixture f;
    const auto inUse = f.pair("In use");
    const auto session = f.connect("aaaa", inUse);
    std::vector<std::string> keys;
    for (size_t i = 0; i < pairing::kMaxDevices; ++i) {
        ++f.now;
        keys.push_back(f.pair("Device " + std::to_string(i)));
    }
    CHECK(f.book().devices.size() == pairing::kMaxDevices);
    CHECK(f.works(inUse) && !session.expired()); // the oldest, but connected
    CHECK(!f.works(keys[0]) && f.works(keys[1]) && f.works(keys.back()));
    ++f.now;
    CHECK(f.works(keys[1])); // used later than the others now
    ++f.now;
    f.pair("One more");
    CHECK(f.works(keys[1]) && !f.works(keys[2]) && f.book().devices.size() == pairing::kMaxDevices);
}

void guessesAreLimited() {
    settingsWith("");
    Fixture f;
    const auto key = f.pair();
    for (int i = 0; i < 2; ++i) CHECK(f.enter("WRONG1").status == 401);
    for (int i = 0; i < 2; ++i) CHECK(f.visit("GET", "/api/status", std::string(64, 'a')).status == 401);
    const auto last = f.visit("GET", "/api/status", "WRONG1");
    CHECK(last.status == 429 && !last.header("Retry-After").empty());
    CHECK(f.enter(f.code()).status == 429);
    // A device from the same address goes on: nobody finds its key by trying.
    CHECK(f.visit("GET", "/api/status", key).status == 200 && f.visit("GET", "/", key).cookie("tr_direct") == key);
    CHECK(f.enter(f.code(), {}, kPhone, key).status == 429); // but may not try codes either
    CHECK(f.works(std::string()) == false && f.works(key));
}

// More addresses than are remembered one by one, each staying below its own limit.
void guessesFromManyAddresses() {
    settingsWith(kOld);
    Fixture f;
    const auto key = f.pair();
    const auto from = [](int i) {
        Req r;
        r.method = "GET";
        r.path = "/api/status";
        r.remote_addr = "192.0." + std::to_string(i / 250) + "." + std::to_string(i % 250);
        return r;
    };
    int address = 0;
    const auto type = [&](const std::string& code) {
        std::string got;
        int wait = 0;
        const auto result = pairDevice(f.state, from(++address), code, {}, got, wait);
        CHECK((result == PairResult::Limited) == (wait > 0) && wait <= 60);
        return result;
    };
    const auto show = [&](const std::string& cookie) { return checkDevice(f.state, from(++address), cookie, from(address).remote_addr); };

    int tried = 0;
    for (int i = 0; i < 1000; ++i) tried += type("WRONG1") == PairResult::Wrong;
    CHECK(tried == pairing::kWrongCodesPerMinute);
    CHECK(type(f.code()) == PairResult::Limited && f.code().size() == 6); // the right one as well, or it would tell
    CHECK(show(kOld).retryAfter > 0);
    CHECK(show(key).known && f.visit("GET", "/api/status", key).status == 200);
    f.forgiveGuesses();

    // The old code can be tried as a cookie, too.
    tried = 0;
    for (int i = 0; i < 1000; ++i) tried += show("WRONG1").wrong;
    CHECK(tried == pairing::kWrongCodesPerMinute && show(kOld).retryAfter > 0 && type(f.code()) == PairResult::Limited);
    f.forgiveGuesses();
    // Keys that are no longer in the list are not guesses at a code.
    for (int i = 0; i < 1000; ++i) CHECK(show(std::string(64, 'a')).wrong);
    CHECK(show(kOld).known);

    // Whoever goes on for minutes starts over with a new code. The devices do not notice.
    const auto before = f.code();
    int more = 0;
    for (; f.code() == before && more < 1000; ++more) {
        if (more % 50 == 0) f.forgiveGuesses();
        CHECK(type("WRONG1") == PairResult::Wrong);
    }
    CHECK(more == pairing::kWrongTriesPerCode - pairing::kWrongCodesPerMinute);
    const auto after = f.code();
    f.forgiveGuesses();
    CHECK(after.size() == 6 && settingsText().find(after) != std::string::npos);
    CHECK(type(before) == PairResult::Wrong && f.code() == after && show(key).known && type(after) == PairResult::Ok);
}

// Someone who opens connections and says nothing keeps nobody else out.
void oneAddressLeavesRoom() {
    settingsWith("");
    Fixture f;
    const auto key = f.pair();
    const std::string ask = "GET /api/device HTTP/1.1\r\nHost: pc\r\n\r\n";
    std::vector<SOCKET> held;
    for (const char* from : {"127.0.0.2", "127.0.0.3", "127.0.0.4"}) for (int i = 0; i < 100; ++i) {
        const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in own{}, to{};
        own.sin_family = to.sin_family = AF_INET;
        inet_pton(AF_INET, from, &own.sin_addr);
        to.sin_port = htons(static_cast<uint16_t>(f.directPort));
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(s, reinterpret_cast<sockaddr*>(&own), sizeof(own)) == 0);
        CHECK(connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0);
        held.push_back(s);
        // More than a browser opens at once, from an address that is not the first to come.
        if (i < 12) CHECK(::send(s, ask.data(), int(ask.size()), 0) == int(ask.size()));
    }
    size_t answered = 0;
    for (size_t i = 0; i < held.size(); i += 100) for (size_t k = i; k < i + 12; ++k) {
        char first[16];
        DWORD ms = 10000;
        setsockopt(held[k], SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
        answered += recv(held[k], first, sizeof(first), 0) > 0;
    }
    CHECK(answered == 36);
    CHECK(f.visit("GET", "/api/device", key).status == 200);
    const std::string host = "127.0.0.1:" + std::to_string(f.directPort);
    CHECK(send(f.directPort, "GET", "/api/device", host, {{"Cookie", "tr_direct=" + key}}, {}, "127.0.0.4").status == 0); // it has its share
    for (const SOCKET s : held) closesocket(s);
}

void whatADeviceSees() {
    settingsWith("");
    Fixture f;
    const auto key = f.pair();
    const auto mine = f.visit("GET", "/api/status", key), window = f.local("GET", "/api/status");
    CHECK(mine.status == 200 && window.status == 200);
    CHECK(!mine.has(f.code()) && !mine.has(key) && !mine.has(pairing::hashKey(key)) && !mine.has("deviceCount"));
    CHECK(window.has(f.code()) && window.has("\"deviceCount\":1") && !window.has(key) && !window.has(pairing::hashKey(key)));
    // A page that is signed in starts with its status in it. One that is not learns nothing.
    CHECK(!f.visit("GET", "/", key).has(f.code()) && !f.visit("GET", "/").has(f.code()));
}

void namesTheOwnerKnows() {
    using pairing::deviceName;
    CHECK(deviceName("LAPTOP-7", "OptiRemoteViewer") == "LAPTOP-7");
    CHECK(deviceName("", "OptiRemoteViewer") == "OptiRemote Viewer");
    CHECK(deviceName("", "Dalvik/2.1.0 (Linux; U; Android 14; SM-S911N Build/UP1A.231005.007)") == "Android app \xC2\xB7 SM-S911N");
    CHECK(deviceName("", kPhone) == "Chrome \xC2\xB7 Android");
    CHECK(deviceName("", "Mozilla/5.0 (iPhone; CPU iPhone OS 18_0 like Mac OS X) AppleWebKit/605.1.15 Version/18.0 Mobile/15E148 Safari/604.1") == "Safari \xC2\xB7 iPhone");
    CHECK(deviceName("", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/140.0.0.0 Safari/537.36 Edg/140.0.0.0") == "Edge \xC2\xB7 Windows");
    CHECK(deviceName("", "") == "Browser");
    const auto odd = deviceName("a\r\nb\x01" + std::string(500, 'x'), "");
    CHECK(odd.find_first_of("\r\n\x01") == std::string::npos && odd.size() < 200);
}

void aBrokenListIsReadSafely() {
    pairing::Book book;
    const std::string hash(64, 'a');
    std::string many = "{\"directDevices\":[1,{},{\"id\":\"a\"},{\"id\":\"b\",\"keyHash\":\"short\"},{\"id\":\"\",\"keyHash\":\"" + hash + "\"}";
    for (int i = 0; i < 40; ++i) many += ",{\"id\":\"d" + std::to_string(i) + "\",\"keyHash\":\"" + hash + "\",\"lastSeen\":5}";
    CHECK(pairing::readBook(JsonDoc::parse(many + "],\"directOldCode\":7}").root(), book));
    CHECK(book.devices.size() == pairing::kMaxDevices && book.devices[0].id == "d0" && book.oldCode.empty());
    CHECK(!pairing::readBook(JsonDoc::parse("{\"directDevices\":{}}").root(), book) && book.devices.empty());
}
} // namespace

int main() {
    // Nothing below may read or change the settings of an OptiRemote installed on this PC.
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(ARRAYSIZE(temp), temp);
    settings::useFolderForTest(std::wstring(temp) + L"optiremote-share-test-pairing-" + std::to_wstring(GetCurrentProcessId()));
    aCodeWorksOnce();
    oneOfManyWins();
    openingALinkUsesNothing();
    codesComeAndGoDevicesStay();
    aYearWithoutUse();
    removingADevice();
    fromBeforeKeys();
    theOldCodePushesNobodyOut();
    nothingCountsUntilItIsStored();
    roomForTwenty();
    guessesAreLimited();
    guessesFromManyAddresses();
    oneAddressLeavesRoom();
    whatADeviceSees();
    namesTheOwnerKnows();
    aBrokenListIsReadSafely();
    std::puts("test_pairing: PASS");
    return 0;
}
