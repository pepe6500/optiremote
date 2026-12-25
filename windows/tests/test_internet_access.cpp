// Internet access from end to end against stand-ins: the address behind the name, the certificate, the
// listener and the settings. Nothing leaves this PC and nothing is written to the program's own settings.
#include "InternetFixture.h"
#include "InternetView.h"
#include "Firewall.h"
#include "I18n.h"
#include "SettingsStore.h"
#include "share/ShareRoutes.h"
#include <random>

using namespace fixture;
using namespace tv::host_detail;

namespace {
constexpr const char* kPassword = "correct horse battery";
constexpr const char* kName = "myhome.duckdns.org";
constexpr DWORD kTls12 = SP_PROT_TLS1_2_CLIENT, kTls13 = SP_PROT_TLS1_3_CLIENT;

std::string sized(std::string_view head, const std::string& body) {
    return std::string(head) + char(body.size() >> 8) + char(body.size() & 0xFF) + body;
}
// The greeting of a client whose newest version is TLS 1.`minor - 1`, without the record around it. Written out by
// hand, because Windows itself may refuse to speak the old versions and ciphers.
std::string greeting(char minor, const std::vector<uint16_t>& ciphers, size_t padding = 0) {
    std::string hello("\x03", 1), offered;
    hello += minor;
    hello += std::string(32, 'r') + std::string("\0", 1);                                 // random, no session
    for (uint16_t c : ciphers) offered += {char(c >> 8), char(c & 0xFF)};
    hello += sized({}, offered) + std::string("\x01\0", 2);                              // no compression
    hello += sized({}, std::string("\0\x0a\0\x06\0\x04\0\x1d\0\x17"                   // x25519, P-256
                                   "\0\x0b\0\x02\x01\0"
                                   "\0\x0d\0\x06\0\x04\x08\x04\x04\x01", 26)             // RSA with SHA-256
                           + (padding ? sized(std::string_view("\0\x15", 2), std::string(padding, '\0')) : std::string()));
    return sized(std::string_view("\x01\0", 2), hello);
}
// True when the server agrees to talk.
bool agreesToTalk(int port, char minor, const std::vector<uint16_t>& ciphers = {0xC02F, 0xC030, 0xC013, 0xC014, 0x002F}) {
    const std::string record = sized("\x16\x03\x01", greeting(minor, ciphers));
    const SOCKET s = connectLocal(port);
    CHECK(s != INVALID_SOCKET && send(s, record.data(), int(record.size()), 0) == int(record.size()));
    char answer[6]{};
    const int got = recv(s, answer, sizeof(answer), MSG_WAITALL);
    closesocket(s);
    return got == sizeof(answer) && answer[0] == 0x16 && answer[5] == 0x02;
}

void names() {
    using enum ProviderKind;
    CHECK(cleanDomain("MyHome", DuckDns) == kName && cleanDomain(" https://MyHome.DuckDNS.org/ ", DuckDns) == kName);
    CHECK(cleanDomain("PC.Example.com", Cloudflare) == "pc.example.com" && cleanDomain("example.com", Cloudflare) == "example.com");
    for (const char* bad : {"", "a.b.duckdns.org", "example.com", "my_home", "-a", "a..duckdns.org", "a&token=x", "a/b", "\xed\x95\x9c.duckdns.org"})
        CHECK(cleanDomain(bad, DuckDns).empty());
    for (const char* bad : {"example", "192.0.2.1", "a b.example.com:80", "exa mple.com/x", ".example.com", "*.example.com"})
        CHECK(cleanDomain(bad, Cloudflare).empty());
    CHECK(isPublicIPv4("8.8.8.8") && !isPublicIPv4("100.64.0.1") && !isPublicIPv4("192.168.0.2") && !isPublicIPv4("10.1.1.1") &&
          !isPublicIPv4("172.20.0.1") && !isPublicIPv4("127.0.0.1") && !isPublicIPv4("0.0.0.0") && !isPublicIPv4("2001:db8::1") && !isPublicIPv4("x"));
}

void settingsFile() {
    AccessSettings s;
    s.enabled = true;
    s.provider = ProviderKind::Cloudflare;
    s.domain = "pc.example.com";
    s.sealedToken = "c2VhbGVk";
    s.outsidePort = 8443;
    s.insidePort = 7555;
    s.firstUdpPort = 9000;
    s.termsAccepted = true;
    s.checkedPassword = "ab";
    s.accountUrl = "https://acme.test/account/1";
    s.certificate = "PEM\nPEM";
    s.keySlot = 1;
    s.record = {"z1", "r1"};
    s.address = "8.8.4.4";
    s.failures = 3;
    s.nextAttempt = 1'900'000'000;
    s.attempts = {1, 2};
    s.devices = {{std::string(64, 'a'), 5, 6}, {std::string(64, 'b'), 7, 8}};
    auto doc = MutJsonDoc::parseObjectOrEmpty(R"({"passwordVerifier":"keep","directNetwork":{"enabled":false}})");
    s.write(doc.root());
    const auto text = JsonDoc::parse(doc.dump());
    CHECK(text.root().str("passwordVerifier") == "keep" && text["directNetwork"].isObject());
    const auto back = AccessSettings::read(text.root());
    CHECK(back.enabled && back.provider == s.provider && back.domain == s.domain && back.sealedToken == s.sealedToken &&
          back.outsidePort == 8443 && back.insidePort == 7555 && back.firstUdpPort == 9000 && back.termsAccepted &&
          back.checkedPassword == "ab" && back.accountUrl == s.accountUrl && back.certificate == s.certificate && back.keySlot == 1 &&
          back.record.zone == "z1" && back.record.record == "r1" && back.address == s.address && back.failures == 3 &&
          back.nextAttempt == s.nextAttempt && back.attempts == s.attempts);
    CHECK(back.devices.size() == 2 && back.devices[1].hash == s.devices[1].hash && back.devices[1].since == 7 && back.devices[1].used == 8);
    CHECK(back.hostHeader() == "pc.example.com:8443");

    const auto empty = AccessSettings::read(JsonDoc::parse("{}").root());
    CHECK(!empty.enabled && empty.outsidePort == 443 && empty.insidePort == 7445 && empty.firstUdpPort == 7446);
    const auto odd = AccessSettings::read(JsonDoc::parse(
        R"({"internetAccess":{"enabled":true,"domain":"bad_name","token":"x","insidePort":80,"outsidePort":70000,"firstUdpPort":65534,"devices":[{"hash":"x"},7]}})").root());
    CHECK(odd.devices.empty() && !odd.enabled && odd.insidePort == 7445 && odd.outsidePort == 443 && odd.firstUdpPort == 7446);

    // The Windows Firewall gets a rule for the inside port only while this is on.
    auto port = [](const char* json) { return internetAccessPort(JsonDoc::parse(json).root()); };
    CHECK(port("{}") == 0 && port(R"({"internetAccess":{"enabled":false,"insidePort":7445}})") == 0);
    CHECK(port(R"({"internetAccess":{"enabled":true,"insidePort":7445}})") == 7445 && port(R"({"internetAccess":{"enabled":true,"insidePort":17581}})") == 0);
    CHECK(isOwnedFirewallRuleName(L"OptiRemote Internet (TCP)"));
}

void duckDns() {
    World world;
    RecordMemory memory;
    auto fetch = [&](const WebCall& c) { return world.fetch(c); };
    auto lookup = [&](const std::string& n) { return world.lookup(n); };
    auto duck = makeProvider(ProviderKind::DuckDns, kName, "good-token", fetch, lookup, memory);
    auto check = duck->follow({});
    CHECK(!check.problem && check.address == "8.8.4.4" && check.changed && check.replaced);
    CHECK(world.calls.back().url == "https://www.duckdns.org/update?domains=myhome&token=good-token&ip=&verbose=true");
    check = duck->follow("8.8.4.4");
    CHECK(!check.problem && !check.changed && !check.replaced);
    world.homeAddress = "8.8.4.5";
    check = duck->follow("8.8.4.4");
    CHECK(check.address == "8.8.4.5" && check.changed && !check.replaced);
    world.homeAddress = "100.64.3.4";
    CHECK(duck->follow("8.8.4.5").problem.code == "no-public-address");

    // Text that someone else put there comes back after the proof is done.
    world.duckText = "v=spf1 -all";
    CHECK(!duck->publish("proof") && world.duckText == "proof");
    duck->withdraw("proof");
    CHECK(world.duckText == "v%3Dspf1%20-all");
    world.duckText.clear();
    CHECK(!duck->publish("proof"));
    duck->withdraw("proof");
    CHECK(world.duckText.empty());

    auto wrong = makeProvider(ProviderKind::DuckDns, kName, "bad&ip=1.1.1.1", fetch, lookup, memory);
    CHECK(wrong->follow({}).problem.code == "token-rejected");
    CHECK(world.calls.back().url.find("bad%26ip%3D1.1.1.1") != std::string::npos);
    world.offline = true;
    CHECK(duck->follow({}).problem.code == "provider-unreachable");
}

void cloudflare() {
    World world;
    RecordMemory memory;
    auto fetch = [&](const WebCall& c) { return world.fetch(c); };
    const auto lookup = [](const std::string&) { return TxtAnswer{}; };
    world.records.push_back({"mail", "MX", "pc.example.com", "mail.example.com"});
    auto cf = makeProvider(ProviderKind::Cloudflare, "pc.example.com", "good-token", fetch, lookup, memory);
    auto check = cf->follow({});
    CHECK(!check.problem && check.address == "8.8.4.4" && check.changed && memory.zone == "z1" && memory.record == "r1");
    CHECK(world.records.size() == 2 && world.records[1].type == "A" && !world.records[1].proxied && world.log == "create A;");
    const auto before = world.callsTo("api.cloudflare.com");
    CHECK(!cf->follow("8.8.4.4").problem && world.callsTo("api.cloudflare.com") == before);   // Nothing changed, nothing asked
    world.homeAddress = "8.8.4.5";
    check = cf->follow("8.8.4.4");
    CHECK(check.changed && world.records.size() == 2 && world.records[1].content == "8.8.4.5" && world.log == "create A;patch;");
    world.records[1].proxied = true;
    CHECK(!cf->follow({}).problem && !world.records[1].proxied);

    CHECK(!cf->publish("proof") && world.txt["_acme-challenge.pc.example.com"].size() == 1);
    world.records.push_back({"theirs", "TXT", "_acme-challenge.pc.example.com", "other"});
    cf->withdraw("proof");
    CHECK(world.records.size() == 3 && world.records[2].id == "theirs");

    // Records that were there before stay as they are, and the person is told.
    for (const World::Record& theirs : {World::Record{"t", "A", "pc.example.com", "192.0.2.9"}, World::Record{"t", "CNAME", "pc.example.com", "www.example.com"},
                                        World::Record{"t", "AAAA", "pc.example.com", "2001:db8::1"}, World::Record{"t", "A", "pc.example.com", "8.8.4.5", true}}) {
        World other;
        other.homeAddress = "8.8.4.5";
        other.records = {theirs};
        RecordMemory fresh;
        auto p = makeProvider(ProviderKind::Cloudflare, "pc.example.com", "good-token", [&](const WebCall& c) { return other.fetch(c); }, lookup, fresh);
        const auto result = p->follow({});
        CHECK(result.problem.code == "record-conflict" && other.log.empty() && fresh.record.empty());
    }
    {
        // The right value already, but not ours: used as it is, never taken over.
        World other;
        other.records = {{"t", "A", "pc.example.com", "8.8.4.4"}};
        RecordMemory fresh;
        auto p = makeProvider(ProviderKind::Cloudflare, "pc.example.com", "good-token", [&](const WebCall& c) { return other.fetch(c); }, lookup, fresh);
        CHECK(!p->follow({}).problem && other.log.empty() && fresh.record.empty());
        other.homeAddress = "8.8.4.9";
        CHECK(p->follow("8.8.4.4").problem.code == "record-conflict" && other.records[0].content == "8.8.4.4");
    }
    RecordMemory none;
    CHECK(makeProvider(ProviderKind::Cloudflare, "pc.example.org", "good-token", fetch, lookup, none)->follow({}).problem.code == "zone-not-found");
    CHECK(makeProvider(ProviderKind::Cloudflare, "pc.example.com", "nope", fetch, lookup, none)->follow({}).problem.code == "token-rejected");
}

void acme() {
    World world;
    const auto account = SigningKey::create(keyPrefix() + L" account", SigningKey::Kind::P256);
    const auto key = SigningKey::create(keyPrefix() + L" certificate A", SigningKey::Kind::Rsa2048);
    CHECK(account && key);
    BYTE blob[2048];
    DWORD size = 0;
    CHECK(NCryptExportKey(key.handle(), 0, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr, blob, sizeof(blob), &size, NCRYPT_SILENT_FLAG) != ERROR_SUCCESS);
    CHECK(NCryptExportKey(account.handle(), 0, BCRYPT_ECCPRIVATE_BLOB, nullptr, blob, sizeof(blob), &size, NCRYPT_SILENT_FLAG) != ERROR_SUCCESS);

    int withdrawn = 0;
    DnsProof proof;
    proof.publish = [&](const std::string& text) { world.txt["_acme-challenge.pc.example.com"] = {text}; return Problem{}; };
    proof.withdraw = [&](const std::string&) { world.txt.clear(); ++withdrawn; };
    const std::string request = key.certificateRequest("pc.example.com");
    std::string url, pem;
    auto issue = [&](const std::string& csr) {
        AcmeClient client([&](const WebCall& c) { return world.fetch(c); }, [](int) { return true; }, "https://acme.test/directory", account);
        return client.issue("pc.example.com", csr, proof, url, pem);
    };
    world.badNonces = 9;                                                 // Asked again each time, with a new one
    CHECK(!issue(request) && withdrawn == 1 && world.accounts == 1 && url == "https://acme.test/account/1");
    const auto chain = readPemChain(pem);
    CertificateFacts facts;
    CHECK(chain.size() == 2 && readCertificate(chain[0], facts) && facts.covers("pc.example.com") && !facts.covers("example.com"));
    CHECK(facts.notAfter - facts.notBefore == world.certificateLifetime);
    CHECK(!issue(request) && world.accounts == 1);                       // The same account again
    url = "https://acme.test/account/77";
    CHECK(!issue(request) && url == "https://acme.test/account/2");      // The server forgot it: a new one, once

    world.rejectProof = true;
    auto problem = issue(request);
    CHECK(problem.code == "proof-rejected" && problem.detail == "Incorrect TXT record found" && withdrawn == 4 && pem.empty());
    world.rejectProof = false;
    world.rateLimitSeconds = 7200;
    problem = issue(request);
    CHECK(problem.code == "acme-rate-limited" && problem.waitSeconds == 7200);
    world.rateLimitSeconds = 0;
    world.caOffline = true;
    CHECK(issue(request).code == "server-unreachable");
    world.caOffline = false;
    world.badNonces = 1000;                                              // But not for ever
    CHECK(issue(request).code == "server-unreachable" && world.badNonces == 990);
    world.badNonces = 0;
    std::string damaged = request;
    damaged[damaged.size() - 5] ^= 1;
    CHECK(issue(damaged).code == "acme-refused");
    CHECK(readPemChain(pem + "-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n").empty());

    std::string secret;
    const std::string sealed = seal("the token");
    CHECK(!sealed.empty() && sealed.find("token") == std::string::npos && unseal(sealed, secret) && secret == "the token");
    CHECK(!unseal(base64("not sealed"), secret) && !unseal("", secret));
    // From RFC 7638 and RFC 4648.
    CHECK(base64Url(sha256("abc")) == "ungWv48Bz-pBQUDeXa4iI7ADYaOWF3qctBD_YfIAFa0" && base64("ab") == "YWI=");
}

// The program around it: the panel's own door with the internet listener behind it.
struct Pc {
    World world;
    MemoryStore store;
    std::atomic<int64_t> clockAhead{0};
    std::atomic<int> firewallCalls{0};
    HostState state;
    std::unique_ptr<http::Server> server;
    std::thread serving;
    std::unique_ptr<Access> access;
    int panelPort = 0;
    int port = freePort();

    Pc() {
        state.localKey = settings::generateLocalKey();
        state.web = i18n::toWide(TV_WEB_DIR);
        state.available = [] { return std::vector<Display>{}; };
        state.local = [this](const Req& r) {
            return r.get_header_value("Host") == state.localHost && constantTimeEqual(r.get_header_value(settings::kLocalKeyHeader), state.localKey);
        };
        begin();
    }
    ~Pc() { end(); }
    // Starting and stopping the program, with the settings kept in between.
    void begin() {
        auto deps = depsFor(world, store);
        deps.now = [this] { return int64_t(std::time(nullptr)) + clockAhead; };
        deps.firewall = [this] { ++firewallCalls; return true; };
        access = std::make_unique<Access>(state, deps);
        server = std::make_unique<http::Server>();
        registerTailnetAuth(*server, state);
        registerPasswordRoutes(*server, state, false);
        registerShareRoutes(*server, state);
        access->registerRoutes(*server);
        panelPort = server->bind_to_any_port("127.0.0.1");
        state.localHost = "127.0.0.1:" + std::to_string(panelPort);
        serving = std::thread([this] { server->listen_after_bind(); });
        access->start();
    }
    void end() {
        if (!access) return;
        access->stop();
        server->stop();
        serving.join();
        access.reset();
    }
    Reply panel(const std::string& body = {}, const char* path = "/api/internet", const std::string& key = {}) {
        Ask a{body.empty() ? "GET" : "POST", path, body,
              {{"Host", state.localHost}, {settings::kLocalKeyHeader, key.empty() ? state.localKey : key}, {"Origin", "http://" + state.localHost}}};
        SOCKET s = connectLocal(panelPort);
        const std::string text = a.text();
        send(s, text.data(), int(text.size()), 0);
        std::string got;
        Reply out;
        char buffer[8192];
        for (int n; !takeReply(got, out) && (n = recv(s, buffer, sizeof(buffer), 0)) > 0;) got.append(buffer, size_t(n));
        closesocket(s);
        return out;
    }
    JsonDoc status() { return JsonDoc::parse(panel().body); }
    std::string state_() { return status().root().str("state"); }
    std::string problem(const char* area) {
        std::string code;
        const auto doc = status();
        doc["problems"].forEachArray([&](JsonVal p) { if (p.str("area") == area) code = p.str("code"); });
        return code;
    }
    template <class Fn> bool within(int seconds, Fn done) {
        const auto until = GetTickCount64() + uint64_t(seconds) * 1000;
        while (GetTickCount64() < until) {
            if (done()) return true;
            Sleep(50);
        }
        std::fprintf(stderr, "status: %s\n", panel().body.c_str());
        return false;
    }
    std::string ports() { return R"("insidePort":)" + std::to_string(port); }
    std::string turnOn(const std::string& extra = R"("password":"correct horse battery")") {
        return R"({"enabled":true,"provider":"duckdns","domain":"myhome","token":"good-token","acceptTerms":true,)" + ports() + "," + extra + "}";
    }
    // Windows takes two seconds to report a closed port. An open one on this PC answers at once.
    bool reachable() {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        u_long quick = 1;
        ioctlsocket(s, FIONBIO, &quick);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(u_short(port));
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to));
        WSAPOLLFD p{s, POLLWRNORM, 0};
        const bool open = WSAPoll(&p, 1, 300) > 0 && (p.revents & POLLWRNORM) && !(p.revents & (POLLERR | POLLHUP));
        closesocket(s);
        return open;
    }
};
Ask get(const std::string& path, const std::string& cookie = {}) {
    Ask a{"GET", path, {}, {{"Host", kName}}};
    if (!cookie.empty()) a.headers.push_back({"Cookie", cookie});
    return a;
}
Ask signIn(const std::string& password, const std::string& mark = {}) {
    Ask a{"POST", "/api/auth/password", R"({"password":")" + password + "\"}", {{"Host", kName}, {"Origin", std::string("https://") + kName}}};
    if (!mark.empty()) a.headers.push_back({"Cookie", mark});
    return a;
}
void setPassword(HostState& state, const char* password) {
    char verifier[PWA_VERIFIER_CAP];
    CHECK(pwa_make_verifier(password, strlen(password), verifier));
    std::lock_guard lock(state.mutex);
    state.passwordVerifier = verifier;
}

void turningOn() {
    Pc pc;
    CHECK(pc.state_() == "off" && !pc.reachable());
    auto refused = [&](const std::string& body, const char* code) {
        const auto r = pc.panel(body);
        if (r.code() != code) std::fprintf(stderr, "wanted %s, got %d %s\n", code, r.status, r.body.c_str());
        CHECK(r.status == 400 && r.code() == code);
        CHECK(pc.state_() == "off" && !pc.reachable());
    };
    refused(R"({"enabled":true})", "domain-invalid");
    refused(R"({"domain":"not a name!"})", "domain-invalid");
    refused(R"({"domain":"myhome","enabled":true})", "token-missing");
    refused(R"({"domain":"myhome","token":"good-token","enabled":true})", "terms");
    refused(R"({"insidePort":7443})", "port-taken");
    refused(R"({"insidePort":17581})", "port-taken");
    refused(R"({"insidePort":7444})", "port-taken");
    refused(R"({"insidePort":80})", "port-invalid");
    refused(R"({"firstUdpPort":65534})", "port-invalid");
    refused(R"({"provider":"other"})", "provider-invalid");
    refused(R"({"token":"line\u0001break"})", "token-invalid");
    refused(pc.turnOn(R"("retry":false)"), "password-needed");
    refused(pc.turnOn(R"("newPassword":"eleven char")"), "password-short");
    refused(pc.turnOn(R"("newPassword":"123456789012")"), "password-sequence");
    refused(pc.turnOn(R"("newPassword":"passwordpassword")"), "password-common");
    refused(pc.turnOn(R"("newPassword":"zzzzzzzzzzzzzz")"), "password-repeats");
    refused(pc.turnOn(R"("newPassword":"pears at MyHome 47")"), "password-domain");
    setPassword(pc.state, "passwordpassword");   // Long enough, and still no good
    refused(pc.turnOn(R"("password":"passwordpassword")"), "password-common");
    setPassword(pc.state, "short one");   // Allowed for Tailscale, too short for this
    refused(pc.turnOn(R"("retry":false)"), "password-recheck");
    refused(pc.turnOn(R"("password":"something else")"), "password-wrong");
    refused(pc.turnOn(R"("password":"short one")"), "password-short");
    pc.store.failing = true;
    CHECK(pc.panel(pc.turnOn(R"("newPassword":"a brand new password")")).status == 500 && !pc.reachable());
    pc.store.failing = false;
    CHECK(pc.firewallCalls == 0 && pc.world.calls.empty());

    // Without the key only the panel has, this PC's own programs get nowhere either.
    const std::string wrongKey(64, '1');
    CHECK(pc.panel({}, "/api/internet", wrongKey).status == 403);
    CHECK(pc.panel(pc.turnOn(), "/api/internet", wrongKey).status == 403 && pc.state_() == "off");
}

void running() {
    Pc pc;
    setPassword(pc.state, kPassword);
    const auto on = pc.panel(pc.turnOn());
    CHECK(on.status == 200 && pc.firewallCalls == 1);
    CHECK(pc.within(20, [&] { return pc.state_() == "on"; }));
    auto status = pc.status();
    CHECK(status.root().str("url") == "https://myhome.duckdns.org" && status.root().str("address") == "8.8.4.4");
    CHECK(status.root().boolean("tokenSet") && status.root().boolean("passwordChecked") && status.root().str("notice") == "record-replaced");
    CHECK(status.root().i64("certificateExpiresAt") > std::time(nullptr) + 86400 * 80);
    CHECK(status.root().i64("certificateExpiresAt") - status.root().i64("certificateRenewsAt") == 86400 * 30);
    CHECK(pc.world.duckText.empty() && pc.world.issued == 1);
    {
        const auto seen = panel::readInternet(status.root());   // The window reads the same answer
        CHECK(seen.supported && seen.enabled && seen.ready() && seen.state == "on" && seen.problems.empty() && seen.domain == kName);
        CHECK(seen.insidePort == pc.port && seen.lastUdpPort - seen.firstUdpPort + 1 == kUdpPorts);
        CHECK(panel::describe(seen, "ko").trouble == panel::say("ko", panel::Say::RecordReplaced));
    }

    // Secrets stay out of the file and out of the panel's answer.
    for (const std::string& text : {pc.store.snapshot(), pc.panel().body}) {
        CHECK(text.find("good-token") == std::string::npos && text.find(kPassword) == std::string::npos);
        CHECK(text.find("PRIVATE KEY") == std::string::npos);
    }
    CHECK(pc.panel().body.find("BEGIN CERTIFICATE") == std::string::npos && pc.panel().body.find("sealed") == std::string::npos);

    std::string cookie, mark;
    for (DWORD version : {kTls12, kTls13}) {
        TlsClient c(pc.port, version);
        if (!c.connected && version == kTls13) { std::puts("TLS 1.3 is not available here"); continue; }
        CHECK(c.connected && c.protocol == version);
        CHECK(c.ask(get("/")).status == 200 && c.ask(get("/api/status")).status == 401);
        const auto in = c.ask(signIn(kPassword));
        CHECK(in.status == 200);
        cookie = in.cookie();
        mark = in.mark();
        const auto inside = c.ask(get("/api/status", cookie));
        CHECK(inside.status == 200 && inside.header("content-type") == "application/json");
        CHECK(c.ask(get("/app.js")).body.size() > 1000);
    }
    CHECK(agreesToTalk(pc.port, 3) && !agreesToTalk(pc.port, 2) && !agreesToTalk(pc.port, 1));
    // TLS 1.2 with a fresh key for every connection and AES-GCM, and nothing else.
    for (uint16_t good : {0xC02F, 0xC030}) CHECK(agreesToTalk(pc.port, 3, {good}));
    for (uint16_t bad : {0xC013, 0xC014, 0xC027, 0xC028,           // ECDHE with CBC
                         0x009C, 0x009D, 0x002F, 0x0035, 0x003C, 0x003D, 0x000A, 0x0005,   // RSA key exchange
                         0x009E, 0x009F, 0x0033, 0x0039})          // DHE
        if (agreesToTalk(pc.port, 3, {bad})) {
            std::fprintf(stderr, "cipher %04x is still accepted\n", bad);
            CHECK(false);
        }
    {
        // Greetings and keys cut into hundreds and thousands of records. Whether they are understood is up to Windows
        // (11 does, Server 2025 does not). Either way it costs that one connection and nothing else.
        auto crumbs = [](const std::string& text, size_t size) {
            std::string out;
            for (size_t at = 0; at < text.size(); at += size) out += sized("\x16\x03\x03", text.substr(at, size));
            return out;
        };
        const std::string hello = crumbs(greeting(3, {0xC02F}, 9000), 16);
        const std::string key = crumbs(std::string("\x10\0\x23\x28", 4) + std::string(9000, 'k'), 1);
        for (const std::string& all : {hello, hello + key, key}) {
            const SOCKET s = connectLocal(pc.port);
            send(s, all.data(), int(all.size()), 0);
            shutdown(s, SD_SEND);
            char buffer[4096];
            int n, total = 0;
            while ((n = recv(s, buffer, sizeof(buffer), 0)) > 0) total += n;
            CHECK(total < 65536);
            closesocket(s);
        }
        CHECK(TlsClient(pc.port).ask(get("/")).status == 200);
    }
    CHECK(TlsClient(pc.port).ask({"GET", "/", {}, {{"Host", kName}, {"X", std::string(17000, 'a')}}}).status == 431);
    CHECK(TlsClient(pc.port).ask({"GET", "/", {}, {{"Host", "127.0.0.1"}}}).status == 403);
    status = pc.status();
    int shown = 0;
    status["logins"].forEachArray([&](JsonVal l) { shown += l.boolean("ok") && l.str("from") == "127.0.0.*"; });
    CHECK(shown >= 1);

    // Not TLS at all, or almost: closed, and the next visitor is served.
    std::mt19937 dice(7);
    std::string hello("\x16\x03\x01\x00\x60\x01\x00\x00\x5c\x03\x03", 11);
    for (int i = 0; i < 200; ++i) {
        std::string bytes = i % 4 ? hello : std::string("GET / HTTP/1.1\r\nHost: myhome.duckdns.org\r\n\r\n");
        while (bytes.size() < 101) bytes += char(dice());
        if (i % 4 == 2) bytes[dice() % 11] = char(dice());
        // From several addresses, because one of them alone may not connect this often.
        SOCKET s = connectLocal(pc.port, ("127.0.6." + std::to_string(1 + i % 25)).c_str());
        CHECK(s != INVALID_SOCKET && send(s, bytes.data(), int(bytes.size()), 0) == int(bytes.size()));
        shutdown(s, SD_SEND);
        char buffer[4096];
        int n, total = 0;
        while ((n = recv(s, buffer, sizeof(buffer), 0)) > 0) { total += n; CHECK(memcmp(buffer, "HTTP", 4) != 0 && total < 65536); }
        closesocket(s);
    }
    SOCKET silent = connectLocal(pc.port);   // Says nothing. Checked again further down.
    const uint64_t silentSince = GetTickCount64();
    CHECK(TlsClient(pc.port).ask(get("/")).status == 200);

    // --- A new certificate while someone is connected ----------------------------------------------------------
    TlsClient before(pc.port);
    CHECK(before.ask(get("/api/status", cookie)).status == 200);
    pc.clockAhead = 86400 * 59;
    CHECK(pc.panel(R"({"retry":true})").status == 200);
    CHECK(pc.within(5, [&] { return pc.status().root().str("step").empty(); }) && pc.world.issued == 1);
    pc.clockAhead = 86400 * 61;
    pc.world.certificateLifetime = 86400 * 200;
    CHECK(pc.panel(R"({"retry":true})").status == 200);
    CHECK(pc.within(20, [&] { return pc.world.issued == 2; }));
    CHECK(pc.within(5, [&] { TlsClient now(pc.port); return now.connected && now.certificate != before.certificate; }));
    CHECK(before.ask(get("/api/status", cookie)).status == 200 && TlsClient(pc.port).ask(get("/api/status", cookie)).status == 200);

    // --- The home gets another address ---------------------------------------------------------------------------
    pc.world.homeAddress = "8.8.4.77";
    const auto asked = pc.world.callsTo("duckdns.org");
    pc.clockAhead += 299;
    CHECK(pc.panel(R"({"retry":true})").status == 200);
    CHECK(pc.within(5, [&] { return pc.status().root().str("address") == "8.8.4.77"; }) && pc.world.callsTo("duckdns.org") == asked + 1);

    // --- Restart: everything is still there, and Let's Encrypt is not asked again ----------------------------------
    pc.end();
    CHECK(!pc.reachable());
    pc.begin();
    CHECK(pc.within(5, [&] { return pc.state_() == "on"; }) && pc.world.issued == 2);
    CHECK(TlsClient(pc.port).ask(get("/api/status", cookie)).status == 401);
    CHECK(GetTickCount64() - silentSince < 60000);
    closesocket(silent);

    // --- The password ------------------------------------------------------------------------------------------------
    const auto in = TlsClient(pc.port).ask(signIn(kPassword));
    cookie = in.cookie();
    CHECK(TlsClient(pc.port).ask(get("/api/status", cookie)).status == 200);
    CHECK(pc.panel(R"({"clear":true})", "/api/password").status == 400 && pc.panel(R"({"password":"eleven char"})", "/api/password").status == 400);
    CHECK(pc.panel(R"({"password":"passwordpassword"})", "/api/password").status == 400);
    // Someone at the same address keeps guessing. The mark from before the restart still lets its owner in.
    auto devices = [&] { return AccessSettings::read(pc.store.load().root()).devices; };
    CHECK(mark.size() == strlen("tr_device=") + 64 && !devices().empty());
    CHECK(pc.store.snapshot().find(mark.substr(mark.find('=') + 1)) == std::string::npos);
    int locked = 0;
    for (int i = 0; i < 8; ++i) locked = TlsClient(pc.port).ask(signIn("a wrong guess")).status;
    CHECK(locked == 429 && TlsClient(pc.port).ask(signIn(kPassword)).status == 429);
    CHECK(TlsClient(pc.port).ask(signIn(kPassword, mark)).status == 200);

    // --- Everyone out ------------------------------------------------------------------------------------------------
    CHECK(TlsClient(pc.port).ask(get("/api/status", cookie)).status == 200);
    {
        std::lock_guard lock(pc.state.mutex);
        pc.state.sessions.emplace("tailnet", Active{"100.64.0.9", {}, {}, false, nullptr});
        pc.state.sessions.emplace("lan", Active{"192.0.2.4", {}, {}, true, nullptr});
        pc.state.sessions.emplace("internet", Active{"internet:1", {}, {}, false, nullptr, {}, {}, true});
    }
    CHECK(pc.panel(R"({"signOutEveryone":true})", "/api/internet", std::string(64, '1')).status == 403);
    CHECK(pc.panel(R"({"signOutEveryone":true})").status == 200 && pc.state_() == "on");
    CHECK(TlsClient(pc.port).ask(get("/api/status", cookie)).status == 401);
    {
        std::lock_guard lock(pc.state.mutex);
        CHECK(pc.state.sessions.size() == 2 && !pc.state.sessions.contains("internet"));
        pc.state.sessions.emplace("internet", Active{"internet:1", {}, {}, false, nullptr, {}, {}, true});
    }
    CHECK(!devices().empty() && TlsClient(pc.port).ask(signIn(kPassword, mark)).status == 200);   // Still a known device

    CHECK(pc.panel(R"({"password":"another good password"})", "/api/password").status == 200);
    CHECK(devices().empty());
    {
        std::lock_guard lock(pc.state.mutex);
        CHECK(pc.state.sessions.size() == 1 && pc.state.sessions.contains("lan"));
        pc.state.sessions.emplace("tailnet", Active{"100.64.0.9", {}, {}, false, nullptr});
        pc.state.sessions.emplace("internet", Active{"internet:1", {}, {}, false, nullptr, {}, {}, true});
    }
    CHECK(TlsClient(pc.port).ask(get("/api/auth/password", cookie)).status != 200);
    CHECK(TlsClient(pc.port).ask(signIn(kPassword)).status == 401);
    const auto again = TlsClient(pc.port).ask(signIn("another good password"));
    CHECK(again.status == 200 && pc.state_() == "on");
    pc.state.sessions.erase("tailnet");
    pc.state.sessions.erase("lan");

    // --- Off ------------------------------------------------------------------------------------------------------------
    TlsClient open(pc.port);
    CHECK(open.ask(get("/")).status == 200);
    const int firewall = pc.firewallCalls;
    CHECK(pc.panel(R"({"enabled":false})").status == 200);
    CHECK(!pc.reachable() && open.closed() && pc.state_() == "off" && pc.firewallCalls == firewall + 1);
    {
        std::lock_guard lock(pc.state.mutex);
        CHECK(pc.state.sessions.empty());
    }
    CHECK(pc.panel(R"({"password":"eight ch"})", "/api/password").status == 200);   // The old rule is back

    // --- On again with a password it has not seen --------------------------------------------------------------------------
    CHECK(pc.panel(R"({"enabled":true})").code() == "password-recheck");
    CHECK(pc.panel(R"({"enabled":true,"newPassword":"yet another password"})").status == 200);
    CHECK(pc.within(5, [&] { return pc.state_() == "on"; }) && pc.world.issued == 2);
    // Changed behind its back, for example with the command line while the program was closed.
    pc.end();
    setPassword(pc.state, "short one");
    pc.begin();
    CHECK(pc.within(5, [&] { return pc.problem("password") == "password-recheck"; }) && !pc.reachable());
}

// A temporary share while the internet door is open.
void sharing() {
    Pc pc;
    setPassword(pc.state, kPassword);
    auto make = [&] { return pc.panel(R"({"minutes":15})", "/api/share"); };
    CHECK(make().code() == "direct-off" && pc.state.internetUrl().empty());
    CHECK(pc.panel(pc.turnOn()).status == 200);
    CHECK(pc.within(20, [&] { return pc.state_() == "on"; }));
    CHECK(pc.state.internetUrl() == std::string("https://") + kName);

    std::string window, code;
    std::vector<std::string> outside, home;
    auto open = [&](bool direct) {
        {
            std::lock_guard lock(pc.state.mutex);
            pc.state.directCfg.enabled = direct;
        }
        const auto r = make();
        CHECK(r.status == 200);
        const auto doc = JsonDoc::parse(r.body);
        window = doc.root().str("window");
        code.clear();
        for (char c : doc.root().str("code")) if (c != '-') code += c;
        outside.clear();
        home.clear();
        bool first = true;
        doc["links"].forEachArray([&](JsonVal link) {
            CHECK(link.boolean("internet") == first);   // The one that works everywhere comes first
            (first ? outside : home).push_back(link.str("url"));
            first = false;
        });
        CHECK(outside == std::vector<std::string>{std::string("https://") + kName + "/#share=" + code});
        for (const auto& url : home) CHECK(url.starts_with("http://") && url.ends_with("/#share=" + code));
        CHECK(home.empty() || direct);
    };
    auto phase = [&] { return pc.state.share.view(window).phase; };
    auto enter = [&] {
        const Ask request{"POST", "/api/share/request", R"({"code":")" + code + R"(","name":"Ann"})", {{"Host", kName}, {"Origin", std::string("https://") + kName}}};
        const auto r = TlsClient(pc.port).ask(request);
        CHECK(r.status == 200);
        const auto asked = pc.panel({}, ("/api/share?window=" + window).c_str());
        const auto doc = JsonDoc::parse(asked.body);
        CHECK(doc.root().str("via") == "internet" && doc.root().str("guestName") == "Ann");
        CHECK(pc.panel(R"({"window":")" + window + R"(","request":")" + doc.root().str("request") + R"(","allow":true})", "/api/share/decision").status == 200);
        return r.cookie();
    };
    auto off = [&] { CHECK(pc.panel(R"({"enabled":false})").status == 200); };
    auto on = [&] {
        CHECK(pc.panel(R"({"enabled":true})").status == 200);
        CHECK(pc.within(5, [&] { return pc.state_() == "on"; }));
    };

    // --- What the guest at the mouse finds locked -------------------------------------------------------------------
    open(false);
    const std::string ticket = enter();
    TlsClient guest(pc.port);
    CHECK(guest.ask(get("/api/status", ticket)).status == 200);
    const std::string before = pc.store.snapshot();
    for (const char* body : {"", R"({"enabled":false})", R"({"signOutEveryone":true})", R"({"retry":true})", R"({"domain":"other","token":"a"})", R"({"newPassword":"yet another password"})"}) {
        const auto r = pc.panel(body);
        CHECK(r.status == 423 && r.code() == "share-active");
        for (const char* secret : {kName, "duckdns", "logins"}) CHECK(r.body.find(secret) == std::string::npos);
    }
    CHECK(pc.panel(R"({"password":"yet another password"})", "/api/password").status == 423 && pc.panel(R"({"clear":true})", "/api/password").status == 423);
    CHECK(pc.store.snapshot() == before && pc.reachable());
    CHECK(guest.ask(get("/api/status", ticket)).status == 200);
    CHECK(pc.panel("{}", "/api/share/end").status < 300);
    CHECK(guest.ask(get("/api/status", ticket)).status == 401);

    // --- The door closes ------------------------------------------------------------------------------------------------
    open(false);
    off();
    CHECK(phase() == share::Phase::Idle && pc.state.internetUrl().empty());   // Nobody could use this code any more
    on();
    open(true);
    off();
    CHECK(phase() == share::Phase::Waiting);                                    // The home network still can
    CHECK(pc.state.share.end(share::End::Cancelled));
    on();
    open(true);
    {
        // Asking, not yet let in. After that nothing here is locked, so this is when an owner can switch it off.
        const Ask request{"POST", "/api/share/request", R"({"code":")" + code + R"(","name":"Ann"})", {{"Host", kName}, {"Origin", std::string("https://") + kName}}};
        CHECK(TlsClient(pc.port).ask(request).status == 200 && phase() == share::Phase::Requested);
        off();
        CHECK(phase() == share::Phase::Idle);
    }
    // Someone at home who asks meanwhile stays.
    on();
    open(true);
    std::string homeTicket;
    CHECK(pc.state.share.request(code, "Bob", "192.0.2.50", share::Via::Lan, homeTicket) == share::RequestResult::Ok);
    off();
    CHECK(phase() == share::Phase::Requested && pc.state.share.end(share::End::Denied));
    // With a guest in control, a door that closes by itself takes him along.
    on();
    open(true);
    const std::string last = enter();
    CHECK(TlsClient(pc.port).ask(get("/api/status", last)).status == 200 && phase() == share::Phase::Active);
    pc.end();
    setPassword(pc.state, "short one");
    pc.begin();
    CHECK(pc.within(5, [&] { return phase() == share::Phase::Idle; }) && !pc.reachable());
    CHECK(pc.state.share.view().lastEnd == share::End::OwnerEnded && pc.problem("password") == "password-recheck");
}

void trouble() {
    Pc pc;
    setPassword(pc.state, kPassword);
    pc.world.rejectProof = true;
    CHECK(pc.panel(pc.turnOn()).status == 200);
    CHECK(pc.within(20, [&] { return pc.problem("certificate") == "proof-rejected"; }));
    CHECK(pc.state_() == "attention" && !pc.reachable());
    auto saved = [&] { return AccessSettings::read(pc.store.load().root()); };
    CHECK(saved().failures == 1 && saved().nextAttempt >= std::time(nullptr) + 890 && pc.world.proofsAsked == 1);
    // Waits longer each time, also across a restart.
    pc.end();
    pc.begin();
    CHECK(pc.within(5, [&] { return pc.status().root().i64("addressCheckedAt") > 0; }));
    Sleep(300);
    CHECK(pc.world.proofsAsked == 1);
    pc.clockAhead += 1000;
    pc.panel(R"({"enabled":true})");
    CHECK(pc.within(20, [&] { return pc.world.proofsAsked == 2 && saved().failures == 2; }));
    CHECK(saved().nextAttempt >= std::time(nullptr) + pc.clockAhead + 1790);
    // Pressing "try again" over and over stays below what Let's Encrypt allows in an hour.
    for (int i = 0; i < 6; ++i) {
        pc.panel(R"({"retry":true})");
        CHECK(pc.within(20, [&] { return pc.status().root().str("step").empty(); }));
        Sleep(100);
    }
    CHECK(pc.world.proofsAsked == 4);
    pc.world.rejectProof = false;

    // Told to stay away: "try again" does not get around that.
    pc.clockAhead += 4000;
    pc.world.rateLimitSeconds = 86400;
    pc.panel(R"({"retry":true})");
    CHECK(pc.within(20, [&] { return pc.problem("certificate") == "acme-rate-limited"; }));
    const int orders = pc.world.orders;
    pc.world.rateLimitSeconds = 0;
    pc.panel(R"({"retry":true})");
    Sleep(500);
    CHECK(pc.world.orders == orders && saved().nextAttempt > std::time(nullptr) + 86000);

    // The record does not show up: nobody is asked to check it.
    pc.clockAhead += 90000;
    pc.world.hideTxt = true;
    const int proofs = pc.world.proofsAsked;
    pc.panel(R"({"retry":true})");
    CHECK(pc.within(20, [&] { return pc.problem("certificate") == "proof-not-visible"; }) && pc.world.proofsAsked == proofs);
    pc.world.hideTxt = false;

    // DNS cannot be asked from here: it waits a little and goes on.
    pc.clockAhead += 90000;
    pc.world.dnsBlind = true;
    BOOL taken = TRUE;
    SOCKET squatter = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    setsockopt(squatter, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&taken), sizeof(taken));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(u_short(pc.port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(squatter, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
    pc.panel(R"({"retry":true})");
    CHECK(pc.within(20, [&] { return pc.problem("listener") == "port-busy"; }) && pc.world.issued == 1);
    closesocket(squatter);
    pc.panel(R"({"retry":true})");
    CHECK(pc.within(5, [&] { return pc.state_() == "on"; }));

    // A token that stops working is said so, and the listener keeps serving with the certificate it has.
    pc.world.token = "changed-at-duckdns";
    pc.panel(R"({"retry":true})");
    CHECK(pc.within(5, [&] { return pc.problem("address") == "token-rejected"; }) && pc.state_() == "on");
    // Another name closes the door until it has a certificate of its own.
    pc.world.caOffline = true;
    // The saved hash cannot tell whether the password contains the new name, so it has to be typed again.
    const std::string move = R"({"provider":"cloudflare","domain":"pc.example.com","token":"changed-at-duckdns")";
    CHECK(pc.panel(move + "}").code() == "password-recheck" && pc.state_() == "on" && saved().domain == kName);
    CHECK(TlsClient(pc.port).ask(signIn(kPassword)).status == 200 && saved().devices.size() == 1);
    CHECK(pc.panel(move + R"(,"password":"correct horse battery"})").status == 200 && saved().devices.empty());
    CHECK(!pc.reachable());
    CHECK(pc.within(20, [&] { return pc.problem("certificate") == "server-unreachable"; }) && !pc.reachable());
    CHECK(saved().record.record == "" ? false : pc.world.records.size() == 1);

    // --- Uninstalled --------------------------------------------------------------------------------------------------
    pc.end();
    const std::wstring theirs = keyPrefix() + L" of someone else";
    CHECK(SigningKey::create(theirs, SigningKey::Kind::P256));
    CHECK(SigningKey::open(keyPrefix() + L" account") && SigningKey::open(keyPrefix() + L" certificate A"));
    CHECK(pc.store.snapshot().find("sealed") == std::string::npos && !saved().sealedToken.empty() && !saved().accountUrl.empty());
    auto deps = depsFor(pc.world, pc.store);
    int shared = 0;
    deps.shareIntermediates = [&](const std::vector<std::string>& chain) { shared += chain.empty() ? 1 : 100; return true; };
    const auto calls = pc.world.calls.size();
    forgetInternetAccess(deps);
    CHECK(!SigningKey::open(keyPrefix() + L" account") && !SigningKey::open(keyPrefix() + L" certificate A") &&
          !SigningKey::open(keyPrefix() + L" certificate B"));
    CHECK(SigningKey::open(theirs) && shared == 1);
    CHECK(!saved().enabled && saved().domain.empty() && saved().sealedToken.empty() && saved().accountUrl.empty() && saved().certificate.empty());
    CHECK(pc.world.calls.size() == calls && pc.world.records.size() == 1);   // The provider is not asked for anything
    SigningKey::remove(theirs);
}

// Writes to the list of intermediate certificates in Windows, so it only runs where the PC is thrown away afterwards.
void intermediates() {
    char on[4]{};
    if (!GetEnvironmentVariableA("OPTIREMOTE_CERT_STORE_TESTS", on, sizeof(on))) {
        std::puts("intermediate certificates: only checked in CI");
        return;
    }
    Authority authority;
    const auto key = SigningKey::create(keyPrefix() + L" certificate A", SigningKey::Kind::Rsa2048);
    const std::vector<std::string> chain{authority.issue(key.certificateRequest(kName), kName, 86400), authority.middle};
    std::string why;
    auto count = [&] {
        auto identity = TlsIdentity::create(chain, keyPrefix() + L" certificate A", why);
        CHECK(identity);
        http::Server server;
        server.encrypt([&](SOCKET s, DWORD ms) { return acceptTls(s, ms, identity); });
        const int port = server.bind_to_any_port("127.0.0.1");
        std::thread t([&] { server.listen_after_bind(); });
        const int sent = TlsClient(port).certificatesSent;
        server.stop();
        t.join();
        return sent;
    };
    CHECK(count() == 1);
    CHECK(shareIntermediates(chain) && count() == 2);
    CHECK(shareIntermediates(chain) && count() == 2);
    // One that somebody else put there stays.
    HCERTSTORE machine = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE, L"CA");
    CHECK(machine);
    Authority other;
    std::string theirs = other.middle;
    PCCERT_CONTEXT kept = nullptr;
    CHECK(CertAddEncodedCertificateToStore(machine, X509_ASN_ENCODING, raw(theirs), DWORD(theirs.size()), CERT_STORE_ADD_NEW, &kept));
    CHECK(shareIntermediates({}));
    int left = 0;
    HCERTSTORE after = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE | CERT_STORE_READONLY_FLAG, L"CA");
    for (PCCERT_CONTEXT it = nullptr; (it = CertFindCertificateInStore(after, X509_ASN_ENCODING, 0, CERT_FIND_SUBJECT_STR_W, L"OptiRemote Test Middle", it));) {
        CHECK(it->cbCertEncoded == theirs.size() && !memcmp(it->pbCertEncoded, theirs.data(), theirs.size()));
        ++left;
    }
    CertCloseStore(after, 0);
    CHECK(left == 1 && CertDeleteCertificateFromStore(kept));
    CertCloseStore(machine, 0);
    std::puts("intermediate certificates: sent by Windows, and gone again");
}
} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    WSADATA wsa;
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    names();
    settingsFile();
    duckDns();
    cloudflare();
    acme();
    removeKeys();
    turningOn();
    running();
    sharing();
    removeKeys();
    trouble();
    removeKeys();
    intermediates();
    removeKeys();
    std::puts("internet access: ok");
    return 0;
}
