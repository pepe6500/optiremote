#include <winsock2.h>
#include "InternetAccess.h"
#include "Firewall.h"
#include "SettingsStore.h"
#include "../share/ShareRoutes.h"
#include <algorithm>
#include <ctime>
#include <tuple>

namespace tv::internet {
using host_detail::Req;
using host_detail::Res;
namespace {
constexpr int64_t kDay = 24 * 60 * 60;
constexpr int64_t kAddressEvery = 5 * 60;
constexpr size_t kAttemptsPerHour = 4;   // Let's Encrypt allows five failed proofs an hour

bool validPort(int64_t port, int64_t lowest) { return port >= lowest && port <= 65535; }

void writeProblem(MutJsonVal list, const char* area, const Problem& problem, int64_t retryAt = 0) {
    if (!problem) return;
    auto row = list.pushObj();
    row.set("area", area).set("code", problem.code);
    if (!problem.detail.empty()) row.set("detail", problem.detail);
    if (retryAt) row.set("retryAt", retryAt);
}
} // namespace

AccessSettings AccessSettings::read(JsonVal root) {
    AccessSettings s;
    const auto v = root["internetAccess"];
    if (!v.isObject()) return s;
    s.enabled = v.boolean("enabled");
    s.provider = parseProvider(v.str("provider")).value_or(ProviderKind::DuckDns);
    s.domain = cleanDomain(v.str("domain"), s.provider);
    s.sealedToken = v.str("token");
    if (const auto p = v.i64("outsidePort"); validPort(p, 1)) s.outsidePort = uint16_t(p);
    if (const auto p = v.i64("insidePort"); validPort(p, 1024)) s.insidePort = uint16_t(p);
    if (const auto p = v.i64("firstUdpPort"); validPort(p, 1024) && validPort(p + kUdpPorts - 1, 1024)) s.firstUdpPort = uint16_t(p);
    s.termsAccepted = v.boolean("termsAccepted");
    s.checkedPassword = v.str("checkedPassword");
    s.accountUrl = v.str("accountUrl");
    s.certificate = v.str("certificate");
    s.keySlot = v.i32("keySlot") ? 1 : 0;
    s.record = {v.str("zone"), v.str("record")};
    s.address = v.str("address");
    s.failures = std::clamp(v.i32("failures"), 0, 100);
    s.nextAttempt = v.i64("nextAttempt");
    v["attempts"].forEachArray([&](JsonVal at) { if (s.attempts.size() < 8) s.attempts.push_back(at.i64()); });
    v["devices"].forEachArray([&](JsonVal d) {
        if (d.str("hash").size() == 64) s.devices.push_back({d.str("hash"), d.i64("since"), d.i64("used")});
    });
    if (s.domain.empty() || s.sealedToken.empty()) s.enabled = false;
    return s;
}
void AccessSettings::write(MutJsonVal root) const {
    auto v = root.addObj("internetAccess");
    v.set("enabled", enabled).set("provider", providerName(provider)).set("domain", domain).set("token", sealedToken)
        .set("outsidePort", outsidePort).set("insidePort", insidePort).set("firstUdpPort", firstUdpPort)
        .set("termsAccepted", termsAccepted).set("checkedPassword", checkedPassword).set("accountUrl", accountUrl)
        .set("certificate", certificate).set("keySlot", keySlot).set("zone", record.zone).set("record", record.record)
        .set("address", address).set("failures", failures).set("nextAttempt", nextAttempt);
    auto list = v.addArr("attempts");
    for (int64_t at : attempts) list.push(at);
    auto marks = v.addArr("devices");
    for (const auto& d : devices) marks.pushObj().set("hash", d.hash).set("since", d.since).set("used", d.used);
}

AccessDeps depsForThisPc() {
    AccessDeps d;
    d.load = settings::read;
    d.update = settings::update;
    d.fetch = fetchWeb;
    d.lookup = lookupTxt;
    d.now = [] { return int64_t(std::time(nullptr)); };
    d.firewall = [] { return ensureFirewallRules() || requestElevatedFirewallSync(); };
    d.shareIntermediates = shareIntermediates;
    return d;
}

void forgetInternetAccess(const AccessDeps& deps) {
    if (deps.load().root()["internetAccess"].isObject())
        deps.update([](MutJsonVal root) { AccessSettings{}.write(root); }, nullptr);
    for (const wchar_t* which : {L"account", L"certificate A", L"certificate B"}) SigningKey::remove(deps.keyPrefix + L" " + which);
    if (deps.shareIntermediates) deps.shareIntermediates({});
}

Access::Access(host_detail::HostState& state, AccessDeps deps) : state_(state), deps_(std::move(deps)), gate_(state) {
    settings_ = AccessSettings::read(deps_.load().root());
    gate_.setOutsideAddress(settings_.address);
    gate_.setDevices(settings_.devices);
    gate_.devicesChanged = [this] { commit([this](AccessSettings& s) { s.devices = gate_.devices(); }); };
    state_.passwordObjection = [this](std::string_view password) -> std::string {
        std::lock_guard lock(mutex_);
        if (!settings_.enabled) return {};
        if (password.empty()) return "Turn off internet access before removing the password.";
        const std::string weakness = passwordWeakness(password, settings_.domain);
        if (weakness == "password-short") return "Internet access is on. Use at least 12 characters.";
        if (weakness == "password-domain") return "Internet access is on. Do not use the name of the address in the password.";
        if (!weakness.empty())
            return "Internet access is on. This password is easy to guess: common words, rows such as 1234 and repeats count little.";
        return {};
    };
    state_.internetUrl = [this] {
        std::lock_guard lock(mutex_);
        return settings_.enabled && listening_ ? "https://" + settings_.hostHeader() : std::string{};
    };
    state_.passwordReplaced = [this](const std::string& verifier, std::string_view password) {
        gate_.signOutEveryone();
        gate_.forgetFailures();
        gate_.setDevices({});
        commit([&](AccessSettings& s) {
            s.checkedPassword = passwordWeakness(password, s.domain).empty() ? toHex(sha256(verifier)) : std::string{};
            s.devices.clear();
        });
    };
}
Access::~Access() {
    stop();
    state_.internetUrl = {};
    state_.passwordObjection = {};
    state_.passwordReplaced = {};
}

void Access::start() { worker_ = std::thread([this] { run(); }); }
void Access::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
    closeListener();
}

bool Access::commit(const std::function<void(AccessSettings&)>& change, std::string* error) {
    std::lock_guard lock(mutex_);
    AccessSettings next = settings_;
    change(next);
    if (!deps_.update([&](MutJsonVal root) { next.write(root); }, error)) return false;
    settings_ = std::move(next);
    return true;
}
bool Access::current(uint64_t generation) const {
    std::lock_guard lock(mutex_);
    return generation == generation_ && !stopping_;
}
bool Access::pause(int seconds, uint64_t generation) {
    std::unique_lock lock(mutex_);
    return !wake_.wait_for(lock, std::chrono::seconds(seconds), [&] { return stopping_ || generation != generation_; });
}

void Access::run() {
    while (!stopping_) {
        uint64_t generation;
        {
            std::lock_guard lock(mutex_);
            generation = generation_;
        }
        const int64_t due = work();
        const int64_t wait = std::clamp<int64_t>(due - deps_.now(), 1, 3600);
        {
            std::lock_guard lock(mutex_);
            step_.clear();
        }
        pause(int(wait), generation);
    }
}

// One round: the address behind the name, then the certificate, then the listener. Returns when to look again.
int64_t Access::work() {
    AccessSettings s;
    uint64_t generation;
    bool addressIsDue, fullCheck;
    const int64_t now = deps_.now();
    {
        std::lock_guard lock(mutex_);
        s = settings_;
        generation = generation_;
        addressIsDue = addressDue_ <= now;
        fullCheck = fullCheckDue_ <= now;
    }
    if (!s.enabled) return now + 3600;

    std::string verifier;
    {
        std::lock_guard lock(state_.mutex);
        verifier = state_.passwordVerifier;
    }
    const bool passwordOk = !verifier.empty() && toHex(sha256(verifier)) == s.checkedPassword;
    {
        std::lock_guard lock(mutex_);
        passwordProblem_ = passwordOk ? Problem{} : Problem{verifier.empty() ? "password-needed" : "password-recheck"};
    }
    if (!passwordOk) {
        // It was changed while this program was not looking. Nobody gets in until its length is known again.
        closeDoor();
        forgetDevices();
        return now + 60;
    }
    std::string token;
    if (!unseal(s.sealedToken, token)) {
        std::lock_guard lock(mutex_);
        addressProblem_ = {"token-unreadable"};
        return now + 3600;
    }
    auto provider = makeProvider(s.provider, s.domain, token,
                                 [this](const WebCall& call) { return deps_.fetch(call, [this] { return stopping_.load(); }); },
                                 deps_.lookup, s.record);
    SecureZeroMemory(token.data(), token.size());

    if (addressIsDue) {
        if (fullCheck && s.provider == ProviderKind::Cloudflare) s.address.clear();
        followAddress(s, *provider, generation);
    }
    bool canProve;
    {
        std::lock_guard lock(mutex_);
        const auto& code = addressProblem_.code;
        canProve = code != "token-rejected" && code != "zone-not-found" && code != "provider-unreachable";
    }

    bool usable = false;
    for (int round = 0; round < 2; ++round) {
        {
            std::lock_guard lock(mutex_);
            s = settings_;
        }
        if (!s.enabled || !current(generation)) return now;
        CertificateFacts facts;
        const auto chain = readPemChain(s.certificate);
        usable = !chain.empty() && readCertificate(chain.front(), facts) && facts.covers(s.domain) &&
                 facts.notAfter > deps_.now() && SigningKey::open(certificateKey(s.keySlot));
        const int64_t renewAt = usable ? facts.notAfter - std::min(30 * kDay, (facts.notAfter - facts.notBefore) / 3) : 0;
        {
            std::lock_guard lock(mutex_);
            notAfter_ = usable ? facts.notAfter : 0;
            renewAt_ = renewAt;
        }
        if (round || !canProve || deps_.now() < std::max(renewAt, s.nextAttempt)) break;
        // The old certificate keeps serving while a new one is fetched.
        if (usable) openListener(s, generation);
        renewCertificate(s, *provider, generation);
    }
    if (!current(generation)) return now;
    bool open = false;
    if (usable) open = openListener(s, generation);
    else closeDoor();

    std::lock_guard lock(mutex_);
    int64_t due = addressDue_;
    if (canProve) due = std::min(due, std::max(renewAt_, settings_.nextAttempt));
    if (usable && !open) due = std::min(due, now + 30);
    return due;
}

bool Access::followAddress(const AccessSettings& s, DnsProvider& provider, uint64_t generation) {
    {
        std::lock_guard lock(mutex_);
        step_ = "address";
    }
    const AddressCheck check = provider.follow(s.address);
    if (!current(generation)) return false;
    const int64_t now = deps_.now();
    if (!check.problem) {
        gate_.setOutsideAddress(check.address);
        bool same;
        {
            std::lock_guard lock(mutex_);
            same = settings_.address == check.address && settings_.record.record == s.record.record &&
                   settings_.record.zone == s.record.zone;
        }
        if (!same) commit([&](AccessSettings& next) {
            next.address = check.address;
            next.record = s.record;
        });
    }
    std::lock_guard lock(mutex_);
    addressProblem_ = check.problem;
    addressChecked_ = now;
    if (check.replaced) notice_ = "record-replaced";
    if (!check.problem && s.address.empty()) fullCheckDue_ = now + kDay;
    const auto& code = check.problem.code;
    const bool needsPerson = code == "token-rejected" || code == "zone-not-found" || code == "record-conflict";
    addressDue_ = now + (needsPerson ? 6 * kAddressEvery : kAddressEvery);
    return !check.problem;
}

Problem Access::showProof(const AccessSettings& s, DnsProvider& provider, const std::string& text, uint64_t generation) {
    if (auto problem = provider.publish(text)) return problem;
    const std::string name = "_acme-challenge." + s.domain;
    bool reached = false;
    for (int waited = 0; waited < deps_.dnsWaitSeconds; waited += deps_.dnsPollSeconds) {
        const auto answer = deps_.lookup(name);
        reached |= answer.reached;
        if (containsValue(answer.values, text)) return {};
        // Some networks keep DNS questions to themselves. Then all that is left is to give it time.
        if (!reached && waited >= deps_.dnsBlindSeconds) return {};
        if (!pause(deps_.dnsPollSeconds, generation)) return {"stopped"};
    }
    // Asking for the check now would only use up one of the few failures Let's Encrypt allows.
    return {"proof-not-visible"};
}

void Access::renewCertificate(const AccessSettings& s, DnsProvider& provider, uint64_t generation) {
    const int64_t now = deps_.now();
    std::vector<int64_t> attempts = s.attempts;
    std::erase_if(attempts, [&](int64_t at) { return at > now || now - at >= 3600; });
    if (attempts.size() >= kAttemptsPerHour) {
        commit([&](AccessSettings& next) { next.nextAttempt = attempts.front() + 3600; });
        return;
    }
    attempts.push_back(now);
    if (!commit([&](AccessSettings& next) { next.attempts = attempts; })) return;
    {
        std::lock_guard lock(mutex_);
        step_ = "certificate";
    }

    std::string accountUrl = s.accountUrl, pem;
    SigningKey account = SigningKey::open(keyName(L"account"));
    if (!account) {
        account = SigningKey::create(keyName(L"account"), SigningKey::Kind::P256);
        accountUrl.clear();
    }
    const int slot = s.certificate.empty() ? s.keySlot : 1 - s.keySlot;
    const std::wstring name = certificateKey(slot);
    // RSA, because its chain ends at the root every phone knows. The one for ECDSA ends at a younger root.
    const SigningKey key = SigningKey::create(name, SigningKey::Kind::Rsa2048);
    DnsProof proof;
    proof.publish = [&](const std::string& text) { return showProof(s, provider, text, generation); };
    proof.withdraw = [&](const std::string& text) { provider.withdraw(text); };
    AcmeClient client([this](const WebCall& call) { return deps_.fetch(call, [this] { return stopping_.load(); }); },
                      [&](int seconds) { return pause(seconds, generation); }, deps_.directory, account);
    Problem problem = client.issue(s.domain, key.certificateRequest(s.domain), proof, accountUrl, pem);
    if (!problem) {
        const auto chain = readPemChain(pem);
        CertificateFacts facts;
        std::string why;
        if (chain.empty() || !readCertificate(chain.front(), facts) || !facts.covers(s.domain) ||
            !TlsIdentity::create(chain, name, why)) problem = {"acme-refused", why.empty() ? "The certificate does not fit" : why};
    }
    if (!current(generation) || problem.code == "stopped") {
        commit([&](AccessSettings& next) { next.accountUrl = accountUrl; });
        return;
    }
    const bool offline = problem.code == "server-unreachable" || problem.code == "provider-unreachable";
    commit([&](AccessSettings& next) {
        next.accountUrl = accountUrl;
        if (!problem) {
            next.certificate = pem;
            next.keySlot = slot;
            next.failures = 0;
            // With a wrong clock even a new certificate can look due. One a day keeps that from running into limits.
            next.nextAttempt = deps_.now() + kDay;
            return;
        }
        if (!offline) next.failures = std::min(next.failures + 1, 100);
        const int64_t wait = offline ? 900 : std::min<int64_t>(kDay, 900ll << std::min(next.failures - 1, 7));
        next.nextAttempt = deps_.now() + std::max<int64_t>(wait, std::min<int64_t>(problem.waitSeconds, 7 * kDay));
    });
    std::lock_guard lock(mutex_);
    certificateProblem_ = problem;
}

bool Access::openListener(const AccessSettings& s, uint64_t generation) {
    std::lock_guard serverLock(listenerMutex_);
    // Switching off closes the listener after raising the generation, so it cannot be opened behind its back.
    if (!current(generation)) return false;
    auto report = [&](Problem problem) {
        std::lock_guard lock(mutex_);
        listenerProblem_ = std::move(problem);
        listening_ = !listenerProblem_;
        return listening_;
    };
    if (!server_ || servedCertificate_ != s.certificate) {
        const auto chain = readPemChain(s.certificate);
        std::string why;
        auto next = TlsIdentity::create(chain, certificateKey(s.keySlot), why);
        if (!next) return report({"certificate-unusable", why});
        if (deps_.shareIntermediates) deps_.shareIntermediates(chain);
        std::lock_guard lock(identityMutex_);
        identity_ = std::move(next);
        servedCertificate_ = s.certificate;
    }
    gate_.open(s.hostHeader(), s.firstUdpPort, uint16_t(s.firstUdpPort + kUdpPorts - 1));
    if (server_ && servedPort_ == s.insidePort && servedHost_ == s.hostHeader()) return report({});
    if (server_) server_->stop();
    if (serverThread_.joinable()) serverThread_.join();
    server_ = std::make_unique<http::Server>();
    server_->restrict(gate_.limits());
    server_->encrypt([this](SOCKET socket, DWORD budgetMs) {
        std::shared_ptr<TlsIdentity> identity;
        {
            std::lock_guard lock(identityMutex_);
            identity = identity_;
        }
        return acceptTls(socket, budgetMs, std::move(identity));
    });
    gate_.guard(*server_);
    host_detail::registerCommonRoutes(*server_, true, state_, &gate_);
    if (!server_->bind_to_port(deps_.bindAddress.c_str(), s.insidePort)) {
        server_.reset();
        return report({"port-busy", std::to_string(s.insidePort)});
    }
    servedPort_ = s.insidePort;
    servedHost_ = s.hostHeader();
    serverThread_ = std::thread([server = server_.get()] { server->listen_after_bind(); });
    return report({});
}
void Access::closeListener() {
    std::lock_guard serverLock(listenerMutex_);
    if (server_) server_->stop();
    if (serverThread_.joinable()) serverThread_.join();
    server_.reset();
    std::lock_guard lock(mutex_);
    listening_ = false;
}
void Access::endSessions() {
    std::vector<std::shared_ptr<Session>> closed;
    std::lock_guard lock(state_.mutex);
    for (auto it = state_.sessions.begin(); it != state_.sessions.end();) {
        if (!it->second.internet) { ++it; continue; }
        closed.push_back(std::move(it->second.session));
        it = state_.sessions.erase(it);
    }
}

void Access::closeDoor() {
    closeListener();
    bool homeOpen;
    {
        std::lock_guard lock(state_.mutex);
        homeOpen = state_.directCfg.enabled;
    }
    state_.share.endFrom(share::Via::Internet, share::End::OwnerEnded);
    // A code that only this address could take is worth nothing now.
    if (!homeOpen && state_.share.view().phase == share::Phase::Waiting) state_.share.end(share::End::Cancelled);
    host_detail::dropEndedGuests(state_);   // Tells the guest why, which endSessions() does not
    endSessions();
}

// The marks belong to the password they were given out for.
void Access::forgetDevices() {
    if (gate_.devices().empty()) return;
    gate_.setDevices({});
    commit([](AccessSettings& s) { s.devices.clear(); });
}

void Access::registerRoutes(http::Server& server) {
    server.Get("/api/internet", [this](const Req& r, Res& res) {
        if (!state_.local(r)) return host_detail::replyError(res, "Local access required.", 403);
        answerStatus(res);
    });
    server.Post("/api/internet", [this](const Req& r, Res& res) {
        if (!state_.local(r)) return host_detail::replyError(res, "Local access required.", 403);
        change(r, res);
    });
}

void Access::answerStatus(Res& res) {
    int sessions = 0;
    bool passwordSet;
    std::string verifier;
    {
        std::lock_guard lock(state_.mutex);
        for (const auto& [id, active] : state_.sessions) sessions += active.internet;
        verifier = state_.passwordVerifier;
    }
    passwordSet = !verifier.empty();
    const std::string inside = resolveDirectHostIP({}, {});
    const auto logins = gate_.recentLogins();
    const bool heldUp = gate_.allHeldUp();

    auto doc = MutJsonDoc::object();
    auto out = doc.root();
    std::lock_guard lock(mutex_);
    const auto& s = settings_;
    const bool trouble = addressProblem_ || certificateProblem_ || listenerProblem_ || passwordProblem_;
    out.set("enabled", s.enabled)
        .set("state", !s.enabled ? "off" : listening_ ? "on" : trouble ? "attention" : "preparing")
        .set("step", step_).set("provider", providerName(s.provider)).set("domain", s.domain)
        .set("tokenSet", !s.sealedToken.empty()).set("outsidePort", s.outsidePort).set("insidePort", s.insidePort)
        .set("firstUdpPort", s.firstUdpPort).set("lastUdpPort", uint16_t(s.firstUdpPort + kUdpPorts - 1))
        .set("url", s.domain.empty() ? std::string{} : "https://" + s.hostHeader()).set("insideAddress", inside)
        .set("address", s.address).set("addressCheckedAt", addressChecked_).set("termsAccepted", s.termsAccepted)
        .set("certificateExpiresAt", notAfter_).set("certificateRenewsAt", renewAt_)
        .set("passwordSet", passwordSet)
        .set("passwordChecked", passwordSet && toHex(sha256(verifier)) == s.checkedPassword)
        .set("minPasswordLength", int(kMinPasswordChars)).set("sessions", sessions).set("loginsHeldUp", heldUp);
    if (!notice_.empty()) out.set("notice", notice_);
    auto problems = out.addArr("problems");
    if (s.enabled) {
        writeProblem(problems, "password", passwordProblem_);
        writeProblem(problems, "address", addressProblem_, addressDue_);
        writeProblem(problems, "certificate", certificateProblem_, s.nextAttempt);
        writeProblem(problems, "listener", listenerProblem_);
        if (firewallFailed_) writeProblem(problems, "firewall", {"firewall"});
    }
    auto list = out.addArr("logins");
    for (const auto& login : logins) list.pushObj().set("at", login.at).set("ok", login.ok).set("from", login.from);
    host_detail::reply(res, doc);
}

void Access::change(const Req& r, Res& res) {
    std::lock_guard one(changeMutex_);
    auto refuse = [&](const char* code, std::string_view message, int status = 400) {
        auto doc = MutJsonDoc::object();
        doc.root().set("error", message).set("code", code);
        host_detail::reply(res, doc, status);
    };
    const auto doc = host_detail::parseBody(r.body);
    if (!doc || !doc.isObject()) return refuse("bad-request", "Expected a JSON object");
    const auto body = doc.root();
    if (body.boolean("signOutEveryone")) {
        gate_.signOutEveryone();
        endSessions();
        return answerStatus(res);
    }
    AccessSettings before;
    {
        std::lock_guard lock(mutex_);
        before = settings_;
    }
    AccessSettings next = before;

    if (body.contains("provider")) {
        const auto kind = parseProvider(body.str("provider"));
        if (!kind) return refuse("provider-invalid", "Unknown DNS provider");
        next.provider = *kind;
    }
    if (body.contains("domain") || next.provider != before.provider) {
        next.domain = cleanDomain(body.contains("domain") ? body.str("domain") : before.domain, next.provider);
        if (next.domain.empty() && !body.str("domain").empty()) return refuse("domain-invalid", "This is not a usable address");
    }
    if (body.contains("token")) {
        std::string token = body.str("token");
        std::erase_if(token, [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; });
        const bool clean = std::all_of(token.begin(), token.end(), [](char c) { return c > 32 && c < 127; });
        if (token.size() > 200 || !clean) return refuse("token-invalid", "This is not a usable token");
        next.sealedToken = seal(token);
        if (!token.empty() && next.sealedToken.empty()) return refuse("save-failed", "Windows could not protect the token", 500);
        SecureZeroMemory(token.data(), token.size());
    } else if (next.provider != before.provider) next.sealedToken.clear();
    for (auto [key, value, lowest] : {std::tuple{"outsidePort", &next.outsidePort, 1},
                                      std::tuple{"insidePort", &next.insidePort, 1024},
                                      std::tuple{"firstUdpPort", &next.firstUdpPort, 1024}}) {
        if (!body.contains(key)) continue;
        const bool range = value == &next.firstUdpPort;
        if (!body[key].isInt() || !validPort(body.i64(key), lowest) ||
            (range && !validPort(body.i64(key) + kUdpPorts - 1, lowest))) return refuse("port-invalid", "Use a port number up to 65535");
        *value = uint16_t(body.i64(key));
    }
    {
        std::lock_guard lock(state_.mutex);
        if (!isValidDirectPort(next.insidePort) || next.insidePort == state_.directCfg.port)
            return refuse("port-taken", "OptiRemote already uses this port for something else");
    }
    if (body.boolean("acceptTerms")) next.termsAccepted = true;
    if (body["enabled"].isBool()) next.enabled = body.boolean("enabled");

    if (next.enabled) {
        if (next.domain.empty()) return refuse("domain-invalid", "Enter the address first");
        if (next.sealedToken.empty()) return refuse("token-missing", "Enter the token first");
        if (!next.termsAccepted) return refuse("terms", "Accept the Let's Encrypt terms first");
        std::string verifier;
        {
            std::lock_guard lock(state_.mutex);
            verifier = state_.passwordVerifier;
        }
        std::string typed = body.str("password"), fresh = body.str("newPassword");
        auto tooWeak = [&](const std::string& password) {
            const std::string weakness = passwordWeakness(password, next.domain);
            if (weakness == "password-short") refuse("password-short", "Use at least 12 characters.");
            else if (!weakness.empty()) refuse(weakness.c_str(), "This password is easy to guess");
            return !weakness.empty();
        };
        if (!fresh.empty()) {
            char made[PWA_VERIFIER_CAP];
            if (tooWeak(fresh)) return;
            if (!pwa_password_acceptable(fresh.data(), fresh.size()) || !pwa_make_verifier(fresh.data(), fresh.size(), made))
                return refuse("password-invalid", "This password cannot be used");
            std::string error;
            if (!host_detail::replacePassword(state_, made, fresh, deps_.persistPassword, &error)) return refuse("save-failed", error, 500);
            next.checkedPassword = toHex(sha256(made));
        } else if (verifier.empty()) {
            return refuse("password-needed", "Set a remote password first");
        } else if (!typed.empty()) {
            if (!pwa_verify(verifier.c_str(), typed.data(), typed.size())) return refuse("password-wrong", "Incorrect password.");
            if (tooWeak(typed)) return;
            next.checkedPassword = toHex(sha256(verifier));
        } else if (toHex(sha256(verifier)) != next.checkedPassword || next.domain != before.domain) {
            // Whether it contains the name of a new address can only be told from the password itself.
            return refuse("password-recheck", "Enter the remote password once more");
        }
        pwa_wipe(typed.data(), typed.size());
        pwa_wipe(fresh.data(), fresh.size());
    }

    const bool otherName = next.domain != before.domain || next.provider != before.provider || next.sealedToken != before.sealedToken;
    const bool retry = body.boolean("retry");
    std::string error;
    const bool saved = commit([&](AccessSettings& s) {
        s.enabled = next.enabled;
        s.provider = next.provider;
        s.domain = next.domain;
        s.sealedToken = next.sealedToken;
        s.outsidePort = next.outsidePort;
        s.insidePort = next.insidePort;
        s.firstUdpPort = next.firstUdpPort;
        s.termsAccepted = next.termsAccepted;
        s.checkedPassword = next.checkedPassword;
        if (otherName) {
            s.record = {};
            s.address.clear();
            s.failures = 0;
        }
        if ((retry || otherName) && certificateProblem_.code != "acme-rate-limited") s.nextAttempt = 0;
    }, &error);
    if (!saved) return refuse("save-failed", error.empty() ? "Could not save the settings" : error, 500);
    {
        std::lock_guard lock(mutex_);
        ++generation_;
        addressDue_ = fullCheckDue_ = 0;
        notice_.clear();
        if (otherName) addressProblem_ = {};
        if (certificateProblem_.code != "acme-rate-limited") certificateProblem_ = {};
        listenerProblem_ = passwordProblem_ = {};
        if (next.enabled) step_ = "address";
    }
    if (before.enabled && (!next.enabled || otherName)) {
        closeDoor();
        gate_.signOutEveryone();
    }
    if (next.domain != before.domain) forgetDevices();   // Their cookie belongs to the old name
    if (next.enabled != before.enabled || (next.enabled && next.insidePort != before.insidePort)) {
        const bool ok = deps_.firewall();
        std::lock_guard lock(mutex_);
        firewallFailed_ = !ok;
    }
    wake_.notify_all();
    answerStatus(res);
}
} // namespace tv::internet
