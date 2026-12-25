#pragma once
// A stand-in for everything internet access talks to: Let's Encrypt, DuckDNS, Cloudflare and DNS.
// Nothing here leaves the process, and no certificate goes into a Windows certificate store.
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS
#include <winsock2.h>
#include <ws2tcpip.h>
#include "HostInternal.h"
#include "internet/InternetAccess.h"
#include <winternl.h>
#include <security.h>
#include <schannel.h>
#include <bcrypt.h>
#include <ncrypt.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__);     \
            std::fflush(stderr);                                                       \
            std::_Exit(1);                                                             \
        }                                                                              \
    } while (0)

namespace fixture {
using namespace tv;
using namespace tv::internet;

inline std::wstring keyPrefix() { return L"OptiRemoteTest " + std::to_wstring(GetCurrentProcessId()); }
inline BYTE* raw(std::string& s) { return reinterpret_cast<BYTE*>(s.data()); }
inline std::string fromUrl64(std::string text) {
    for (auto& c : text) c = c == '-' ? '+' : c == '_' ? '/' : c;
    while (text.size() % 4) text += '=';
    std::string out;
    fromBase64(text, out);
    return out;
}

// A run that failed a check ended without tidying up. Removes the keys of test processes that are gone.
inline void removeKeysOfEndedRuns() {
    NCRYPT_PROV_HANDLE provider = 0;
    if (NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) return;
    std::vector<std::wstring> stale;
    NCryptKeyName* key = nullptr;
    void* place = nullptr;
    const std::wstring start = L"OptiRemoteTest ";
    while (NCryptEnumKeys(provider, nullptr, &key, &place, NCRYPT_SILENT_FLAG) == ERROR_SUCCESS) {
        const std::wstring name = key->pszName;
        NCryptFreeBuffer(key);
        if (!name.starts_with(start)) continue;
        const DWORD owner = std::wcstoul(name.c_str() + start.size(), nullptr, 10);
        if (HANDLE process = owner ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, owner) : nullptr) {
            DWORD exitCode = 0;
            const bool running = GetExitCodeProcess(process, &exitCode) && exitCode == STILL_ACTIVE;
            CloseHandle(process);
            if (running) continue;
        }
        stale.push_back(name);
    }
    if (place) NCryptFreeBuffer(place);
    NCryptFreeObject(provider);
    for (const auto& name : stale) SigningKey::remove(name);
}

// A root and an intermediate made for this run, signing whatever request they are given.
class Authority {
public:
    Authority() {
        removeKeysOfEndedRuns();
        rootKey_ = SigningKey::create(keyPrefix() + L" root", SigningKey::Kind::P256);
        middleKey_ = SigningKey::create(keyPrefix() + L" middle", SigningKey::Kind::P256);
        CHECK(rootKey_ && middleKey_);
        middle = sign(rootKey_, L"CN=OptiRemote Test Root", L"CN=OptiRemote Test Middle", publicKeyOf(middleKey_), {}, 86400 * 30, true);
    }
    ~Authority() {
        SigningKey::remove(keyPrefix() + L" root");
        SigningKey::remove(keyPrefix() + L" middle");
    }
    // Empty when the request is damaged or does not prove that its sender has the private key.
    std::string issue(std::string request, const std::string& domain, int64_t lifetime) {
        CERT_REQUEST_INFO* info = nullptr;
        DWORD size = 0;
        if (!CryptDecodeObjectEx(X509_ASN_ENCODING, X509_CERT_REQUEST_TO_BE_SIGNED, raw(request), DWORD(request.size()),
                                 CRYPT_DECODE_ALLOC_FLAG, nullptr, &info, &size)) return {};
        CRYPT_DATA_BLOB blob{DWORD(request.size()), raw(request)};
        const bool proven = CryptVerifyCertificateSignatureEx(0, X509_ASN_ENCODING, CRYPT_VERIFY_CERT_SIGN_SUBJECT_BLOB, &blob,
                                                              CRYPT_VERIFY_CERT_SIGN_ISSUER_PUBKEY, &info->SubjectPublicKeyInfo, 0, nullptr);
        std::string out = proven ? sign(middleKey_, L"CN=OptiRemote Test Middle", L"", info->SubjectPublicKeyInfo, domain, lifetime, false) : std::string{};
        LocalFree(info);
        return out;
    }
    static std::string pem(const std::string& der) {
        return "-----BEGIN CERTIFICATE-----\n" + base64(der) + "\n-----END CERTIFICATE-----\n";
    }
    std::string middle;

private:
    static std::string name(const wchar_t* text) {
        DWORD size = 0;
        CertStrToNameW(X509_ASN_ENCODING, text, CERT_X500_NAME_STR, nullptr, nullptr, &size, nullptr);
        std::string out(size, '\0');
        CertStrToNameW(X509_ASN_ENCODING, text, CERT_X500_NAME_STR, nullptr, raw(out), &size, nullptr);
        out.resize(size);
        return out;
    }
    CERT_PUBLIC_KEY_INFO publicKeyOf(const SigningKey& key) {
        DWORD size = 0;
        CryptExportPublicKeyInfo(key.handle(), 0, X509_ASN_ENCODING, nullptr, &size);
        publicKey_.resize(size);
        auto* info = reinterpret_cast<CERT_PUBLIC_KEY_INFO*>(publicKey_.data());
        CHECK(CryptExportPublicKeyInfo(key.handle(), 0, X509_ASN_ENCODING, info, &size));
        return *info;
    }
    std::string sign(const SigningKey& by, const wchar_t* issuer, const wchar_t* subject, CERT_PUBLIC_KEY_INFO key,
                     const std::string& domain, int64_t lifetime, bool authority) {
        std::string issuerName = name(issuer), subjectName = name(subject);
        CERT_INFO cert{};
        cert.dwVersion = CERT_V3;
        BYTE serial = BYTE(++serial_);
        cert.SerialNumber = {1, &serial};
        cert.SignatureAlgorithm.pszObjId = const_cast<LPSTR>(szOID_ECDSA_SHA256);
        cert.Issuer = {DWORD(issuerName.size()), raw(issuerName)};
        cert.Subject = {DWORD(subjectName.size()), raw(subjectName)};
        ULARGE_INTEGER t;
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        t.LowPart = now.dwLowDateTime;
        t.HighPart = now.dwHighDateTime;
        t.QuadPart -= 600'000'0000ull;
        cert.NotBefore = {t.LowPart, t.HighPart};
        t.QuadPart += uint64_t(lifetime) * 10'000'000ull;
        cert.NotAfter = {t.LowPart, t.HighPart};
        cert.SubjectPublicKeyInfo = key;
        CERT_BASIC_CONSTRAINTS2_INFO constraints{authority, FALSE, 0};
        std::wstring wide(domain.begin(), domain.end());
        CERT_ALT_NAME_ENTRY entry{};
        entry.dwAltNameChoice = CERT_ALT_NAME_DNS_NAME;
        entry.pwszDNSName = wide.data();
        CERT_ALT_NAME_INFO names{1, &entry};
        BYTE a[64], b[512];
        DWORD an = sizeof(a), bn = sizeof(b);
        CHECK(CryptEncodeObject(X509_ASN_ENCODING, X509_BASIC_CONSTRAINTS2, &constraints, a, &an));
        CERT_EXTENSION extensions[2] = {{const_cast<LPSTR>(szOID_BASIC_CONSTRAINTS2), TRUE, {an, a}}, {}};
        cert.cExtension = 1;
        if (!domain.empty()) {
            CHECK(CryptEncodeObject(X509_ASN_ENCODING, X509_ALTERNATE_NAME, &names, b, &bn));
            extensions[1] = {const_cast<LPSTR>(szOID_SUBJECT_ALT_NAME2), FALSE, {bn, b}};
            cert.cExtension = 2;
        }
        cert.rgExtension = extensions;
        CRYPT_ALGORITHM_IDENTIFIER algorithm{const_cast<LPSTR>(szOID_ECDSA_SHA256)};
        DWORD size = 0;
        CryptSignAndEncodeCertificate(by.handle(), 0, X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &cert, &algorithm, nullptr, nullptr, &size);
        std::string out(size, '\0');
        CHECK(CryptSignAndEncodeCertificate(by.handle(), 0, X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &cert, &algorithm, nullptr, raw(out), &size));
        out.resize(size);
        return out;
    }
    SigningKey rootKey_, middleKey_;
    std::string publicKey_;
    int serial_ = 0;
};

class World {
public:
    // What tests turn.
    std::string homeAddress = "8.8.4.4";
    std::string token = "good-token";
    int64_t certificateLifetime = 86400 * 90;
    bool offline = false, caOffline = false, dnsBlind = false, hideTxt = false, rejectProof = false;
    int badNonces = 0;   // How many of the next requests are turned away for their nonce
    int rateLimitSeconds = 0;

    // What tests look at.
    std::mutex mutex;
    std::vector<WebCall> calls;
    std::map<std::string, std::vector<std::string>> txt;
    std::string duckAddress, duckText;
    struct Record { std::string id, type, name, content; bool proxied = false; };
    std::vector<Record> records;
    int issued = 0, accounts = 0, orders = 0, proofsAsked = 0;
    std::string log;

    size_t callsTo(std::string_view part) {
        std::lock_guard lock(mutex);
        size_t n = 0;
        for (const auto& call : calls) n += call.url.find(part) != std::string::npos;
        return n;
    }

    WebReply fetch(const WebCall& call) {
        std::lock_guard lock(mutex);
        calls.push_back(call);
        if (offline) return {0, "The server could not be reached (12029)"};
        if (call.url.starts_with("https://acme.test/")) return caOffline ? WebReply{0, "The server could not be reached (12029)"} : acme(call);
        if (call.url.starts_with("https://www.duckdns.org/")) return duck(call);
        if (call.url == "https://1.1.1.1/cdn-cgi/trace") return answer(200, "fl=1\nip=" + homeAddress + "\nts=1\n");
        if (call.url.starts_with("https://api.cloudflare.com/client/v4/")) return cloudflare(call);
        return answer(404, "");
    }
    TxtAnswer lookup(const std::string& name) {
        std::lock_guard lock(mutex);
        if (dnsBlind) return {};
        TxtAnswer out{true, {}};
        if (hideTxt) return out;
        if (auto it = txt.find(name); it != txt.end()) out.values = it->second;
        if (name.ends_with(".duckdns.org") && !duckText.empty()) out.values.push_back(duckText);
        return out;
    }

    Authority authority;

private:
    static WebReply answer(int status, std::string body) {
        WebReply r;
        r.status = status;
        r.body = std::move(body);
        return r;
    }
    static std::string parameter(const std::string& url, const std::string& name) {
        auto at = url.find("&" + name + "=");
        if (at == url.npos) at = url.find("?" + name + "=");
        if (at == url.npos) return {};
        at += name.size() + 2;
        return url.substr(at, url.find('&', at) - at);
    }
    static bool has(const std::string& url, const std::string& name) { return url.find("&" + name + "=") != url.npos; }

    WebReply duck(const WebCall& call) {
        if (parameter(call.url, "token") != token || parameter(call.url, "domains") != "myhome") return answer(200, "KO");
        if (has(call.url, "txt")) {
            const std::string text = parameter(call.url, "txt");
            duckText = parameter(call.url, "clear") == "true" ? std::string{} : text;
            log += duckText.empty() ? "clear;" : "text;";
            return answer(200, "OK\n" + duckText + "\nUPDATED");
        }
        const bool changed = duckAddress != homeAddress;
        duckAddress = homeAddress;
        return answer(200, "OK\n" + duckAddress + "\n\n" + (changed ? "UPDATED" : "NOCHANGE"));
    }

    WebReply cloudflare(const WebCall& call) {
        bool allowed = false;
        for (const auto& [name, value] : call.headers) allowed |= name == "Authorization" && value == "Bearer " + token;
        if (!allowed) return answer(403, R"({"success":false,"errors":[{"code":9109,"message":"Invalid access token"}]})");
        const std::string path = call.url.substr(37);
        if (path.starts_with("zones?name=")) {
            const bool found = path == "zones?name=example.com";
            return answer(200, std::string(R"({"success":true,"errors":[],"result":[)") + (found ? R"({"id":"z1","name":"example.com"})" : "") + "]}");
        }
        if (!path.starts_with("zones/z1/dns_records")) return answer(404, R"({"success":false,"errors":[{"message":"not found"}]})");
        const std::string id = path.size() > 21 && path[20] == '/' ? path.substr(21) : std::string{};
        auto body = JsonDoc::parse(call.body);
        auto show = [](const Record& r) {
            return R"({"id":")" + r.id + R"(","type":")" + r.type + R"(","name":")" + r.name + R"(","content":")" + r.content +
                   R"(","proxied":)" + (r.proxied ? "true" : "false") + "}";
        };
        if (call.method == "GET") {
            std::string list;
            for (const auto& r : records) if (r.name == parameter(call.url, "name")) list += (list.empty() ? "" : ",") + show(r);
            return answer(200, R"({"success":true,"errors":[],"result":[)" + list + "]}");
        }
        if (call.method == "POST") {
            Record r{"r" + std::to_string(++made_), body.root().str("type"), body.root().str("name"), body.root().str("content"), body.root().boolean("proxied")};
            if (r.type == "TXT") {
                r.content = r.content.substr(1, r.content.size() - 2);
                txt[r.name].push_back(r.content);
            }
            log += "create " + r.type + ";";
            records.push_back(r);
            return answer(200, R"({"success":true,"errors":[],"result":{"id":")" + r.id + "\"}}");
        }
        for (auto it = records.begin(); it != records.end(); ++it) {
            if (it->id != id) continue;
            if (call.method == "DELETE") {
                log += "delete " + it->type + ";";
                if (it->type == "TXT") txt.erase(it->name);
                records.erase(it);
            } else {
                it->content = body.root().str("content");
                it->proxied = body.root().boolean("proxied");
                log += "patch;";
            }
            return answer(200, R"({"success":true,"errors":[],"result":{"id":")" + id + "\"}}");
        }
        return answer(404, R"({"success":false,"errors":[{"message":"Record not found"}]})");
    }

    WebReply acme(const WebCall& call) {
        const std::string path = call.url.substr(17);
        auto refuse = [&](int status, const std::string& type, const std::string& detail) {
            auto r = answer(status, R"({"type":"urn:ietf:params:acme:error:)" + type + R"(","detail":")" + detail + "\"}");
            r.headers["replay-nonce"] = nonce();
            return r;
        };
        if (path == "/directory")
            return answer(200, R"({"newNonce":"https://acme.test/nonce","newAccount":"https://acme.test/account","newOrder":"https://acme.test/order"})");
        if (path == "/nonce") {
            auto r = answer(200, "");
            r.headers["replay-nonce"] = nonce();
            return r;
        }
        // Everything else has to be signed, carry a fresh nonce and name the address it was sent to.
        auto envelope = JsonDoc::parse(call.body);
        const std::string head = envelope.root().str("protected"), payload = envelope.root().str("payload");
        auto header = JsonDoc::parse(fromUrl64(head));
        if (header.root().str("alg") != "ES256" || header.root().str("url") != call.url) return refuse(400, "malformed", "header");
        auto used = std::find(nonces_.begin(), nonces_.end(), header.root().str("nonce"));
        if (used == nonces_.end() || badNonces) { badNonces -= badNonces > 0; return refuse(400, "badNonce", "nonce"); }
        nonces_.erase(used);
        auto jwk = header["jwk"];
        if (jwk.isObject() != (path == "/account")) return refuse(400, "malformed", "jwk or kid");
        if (jwk.isObject()) key_ = fromUrl64(jwk.str("x")) + fromUrl64(jwk.str("y")), jwk_ = R"({"crv":"P-256","kty":"EC","x":")" + jwk.str("x") + R"(","y":")" + jwk.str("y") + "\"}";
        else if (accounts == 0 || header.root().str("kid") != "https://acme.test/account/" + std::to_string(accounts)) return refuse(400, "accountDoesNotExist", "account");
        if (!signedBy(key_, head + "." + payload, fromUrl64(envelope.root().str("signature")))) return refuse(400, "malformed", "signature");
        auto body = JsonDoc::parse(fromUrl64(payload));
        auto good = [&](int status, std::string text, const std::string& location = {}) {
            auto r = answer(status, std::move(text));
            r.headers["replay-nonce"] = nonce();
            if (!location.empty()) r.headers["location"] = location;
            return r;
        };
        if (path == "/account") {
            if (!body.root().boolean("termsOfServiceAgreed")) return refuse(403, "userActionRequired", "terms");
            return good(201, R"({"status":"valid"})", "https://acme.test/account/" + std::to_string(++accounts));
        }
        if (path == "/order") {
            if (rateLimitSeconds) {
                auto r = refuse(429, "rateLimited", "too many certificates");
                r.headers["retry-after"] = std::to_string(rateLimitSeconds);
                return r;
            }
            ++orders;
            body["identifiers"].forEachArray([&](JsonVal i) { domain_ = i.str("value"); });
            state_ = "pending";
            certificate_.clear();
            return good(201, R"({"status":"pending","authorizations":["https://acme.test/authz"],"finalize":"https://acme.test/finalize"})", "https://acme.test/order/1");
        }
        if (path == "/authz") {
            std::string error = state_ == "invalid" ? R"(,"error":{"detail":"Incorrect TXT record found"})" : "";
            return good(200, R"({"status":")" + state_ + R"(","challenges":[{"type":"http-01","url":"https://acme.test/http","token":"no"},{"type":"dns-01","url":"https://acme.test/dns","token":"T0ken-_")" + error + "}]}");
        }
        if (path == "/dns") {
            ++proofsAsked;
            const std::string expected = base64Url(sha256("T0ken-_." + base64Url(sha256(jwk_))));
            std::vector<std::string> seen = txt["_acme-challenge." + domain_];
            if (domain_.ends_with(".duckdns.org")) seen.push_back(duckText);
            state_ = !rejectProof && containsValue(seen, expected) ? "valid" : "invalid";
            return good(200, "{}");
        }
        if (path == "/finalize") {
            if (state_ != "valid") return refuse(403, "orderNotReady", "order");
            certificate_ = authority.issue(fromUrl64(body.root().str("csr")), domain_, certificateLifetime);
            if (certificate_.empty()) return refuse(400, "badCSR", "request");
            return good(200, R"({"status":"processing"})");
        }
        if (path == "/order/1") return good(200, R"({"status":")" + std::string(certificate_.empty() ? "pending" : "valid") + R"(","certificate":"https://acme.test/certificate"})");
        if (path == "/certificate") {
            ++issued;
            return good(200, Authority::pem(certificate_) + Authority::pem(authority.middle));
        }
        return refuse(404, "malformed", "path");
    }
    std::string nonce() {
        nonces_.push_back("nonce-" + std::to_string(++made_));
        return nonces_.back();
    }
    static bool signedBy(const std::string& xy, const std::string& text, std::string signature) {
        if (xy.size() != 64 || signature.size() != 64) return false;
        std::string blob(sizeof(BCRYPT_ECCKEY_BLOB), '\0');
        auto* head = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob.data());
        head->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
        head->cbKey = 32;
        blob += xy;
        BCRYPT_KEY_HANDLE key = nullptr;
        if (BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, raw(blob), ULONG(blob.size()), 0)) return false;
        std::string digest = sha256(text);
        const bool ok = BCryptVerifySignature(key, nullptr, raw(digest), 32, raw(signature), 64, 0) == 0;
        BCryptDestroyKey(key);
        return ok;
    }
    std::vector<std::string> nonces_;
    std::string key_, jwk_, domain_, state_, certificate_;
    int made_ = 0;
};

// Settings that live in memory. The real file belongs to the program that is installed on this PC.
struct MemoryStore {
    std::mutex mutex;
    std::string text = "{}";
    bool failing = false;
    JsonDoc load() {
        std::lock_guard lock(mutex);
        return JsonDoc::parse(text);
    }
    bool update(const std::function<void(MutJsonVal)>& change, std::string* error) {
        std::lock_guard lock(mutex);
        if (failing) {
            if (error) *error = "The disk is full";
            return false;
        }
        auto doc = MutJsonDoc::parseObjectOrEmpty(text);
        change(doc.root());
        text = doc.dump();
        return true;
    }
    std::string snapshot() {
        std::lock_guard lock(mutex);
        return text;
    }
};

inline AccessDeps depsFor(World& world, MemoryStore& store) {
    AccessDeps d;
    d.load = [&store] { return store.load(); };
    d.update = [&store](const std::function<void(MutJsonVal)>& change, std::string* error) { return store.update(change, error); };
    d.fetch = [&world](const WebCall& call, const std::function<bool()>&) { return world.fetch(call); };
    d.lookup = [&world](const std::string& name) { return world.lookup(name); };
    d.now = [] { return int64_t(std::time(nullptr)); };
    d.firewall = [] { return true; };
    d.directory = "https://acme.test/directory";
    d.bindAddress = "127.0.0.1";
    d.keyPrefix = keyPrefix();
    d.dnsPollSeconds = 1;
    d.dnsWaitSeconds = 3;
    d.dnsBlindSeconds = 1;
    d.persistPassword = false;
    return d;
}
inline void removeKeys() {
    for (const wchar_t* which : {L" account", L" certificate A", L" certificate B"}) SigningKey::remove(keyPrefix() + which);
}

// Every address in 127.0.0.0/8 is this PC, so one PC can play many visitors.
inline SOCKET connectLocal(int port, const char* from = "127.0.0.1") {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in to{}, own{};
    own.sin_family = AF_INET;
    CHECK(inet_pton(AF_INET, from, &own.sin_addr) == 1);
    CHECK(bind(s, reinterpret_cast<sockaddr*>(&own), sizeof(own)) == 0);
    to.sin_family = AF_INET;
    to.sin_port = htons(u_short(port));
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    DWORD ms = 20000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
    return s;
}
inline int freePort() {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(a);
    CHECK(!bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) && !getsockname(s, reinterpret_cast<sockaddr*>(&a), &size));
    closesocket(s);
    return ntohs(a.sin_port);
}

struct Reply {
    int status = 0;
    std::string head, body;
    std::string header(std::string name) const {
        std::string all = head;
        for (auto* s : {&all, &name}) for (auto& c : *s) c = char(std::tolower(static_cast<unsigned char>(c)));
        const auto at = all.find("\r\n" + name + ":");
        if (at == all.npos) return {};
        const auto from = head.find_first_not_of(' ', at + name.size() + 3);
        return head.substr(from, head.find("\r\n", from) - from);
    }
    std::string cookie() const { return header("set-cookie").substr(0, header("set-cookie").find(';')); }
    // The other cookie: the mark of a device that has signed in.
    std::string mark(bool whole = false) const {
        const auto at = head.find("\r\nSet-Cookie: tr_device=");
        if (at == head.npos) return {};
        const std::string line = head.substr(at + 14, head.find("\r\n", at + 2) - at - 14);
        return whole ? line : line.substr(0, line.find(';'));
    }
    std::string code() const { return JsonDoc::parse(body).root().str("code"); }
};
// Takes one answer out of `text` when it is complete.
inline bool takeReply(std::string& text, Reply& out) {
    const auto end = text.find("\r\n\r\n");
    if (end == text.npos) return false;
    out.head = text.substr(0, end + 2);
    const size_t length = size_t(std::atoll(out.header("content-length").c_str()));
    if (text.size() < end + 4 + length) return false;
    out.status = std::atoi(out.head.c_str() + 9);
    out.body = text.substr(end + 4, length);
    text.erase(0, end + 4 + length);
    return true;
}
struct Ask {
    std::string method = "GET", path = "/", body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string text() const {
        std::string out = method + " " + path + " HTTP/1.1\r\n";
        for (const auto& [name, value] : headers) out += name + ": " + value + "\r\n";
        if (!body.empty()) out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        return out + "\r\n" + body;
    }
};

// A TLS client that takes any certificate. It is part of the tests only.
class TlsClient {
public:
    TlsClient(int port, DWORD protocols = 0) {
        socket_ = connectLocal(port);
        if (socket_ == INVALID_SOCKET) return;
        TLS_PARAMETERS versions{};
        versions.grbitDisabledProtocols = protocols ? ~protocols : 0;
        SCH_CREDENTIALS wanted{};
        wanted.dwVersion = SCH_CREDENTIALS_VERSION;
        wanted.dwFlags = SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
        wanted.cTlsParameters = 1;
        wanted.pTlsParameters = &versions;
        TimeStamp t;
        CHECK(AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr, &wanted,
                                        nullptr, nullptr, &credentials_, &t) == SEC_E_OK);
        haveCredentials_ = true;
        connected = handshake();
        if (!connected) return;
        QueryContextAttributesW(&context_, SECPKG_ATTR_STREAM_SIZES, &sizes_);
        SecPkgContext_ConnectionInfo info{};
        QueryContextAttributesW(&context_, SECPKG_ATTR_CONNECTION_INFO, &info);
        protocol = info.dwProtocol;
        PCCERT_CONTEXT cert = nullptr;
        if (QueryContextAttributesW(&context_, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &cert) == SEC_E_OK && cert) {
            certificate.assign(reinterpret_cast<char*>(cert->pbCertEncoded), cert->cbCertEncoded);
            for (PCCERT_CONTEXT it = nullptr; (it = CertEnumCertificatesInStore(cert->hCertStore, it));) ++certificatesSent;
            CertFreeCertificateContext(cert);
        }
    }
    ~TlsClient() {
        if (open_) DeleteSecurityContext(&context_);
        if (haveCredentials_) FreeCredentialsHandle(&credentials_);
        if (socket_ != INVALID_SOCKET) closesocket(socket_);
    }
    bool write(const std::string& text) {
        for (size_t at = 0; at < text.size();) {
            const size_t n = std::min<size_t>(text.size() - at, sizes_.cbMaximumMessage);
            std::string record(sizes_.cbHeader, '\0');
            record.append(text, at, n);
            record.resize(record.size() + sizes_.cbTrailer);
            SecBuffer parts[4] = {{sizes_.cbHeader, SECBUFFER_STREAM_HEADER, record.data()},
                                  {ULONG(n), SECBUFFER_DATA, record.data() + sizes_.cbHeader},
                                  {sizes_.cbTrailer, SECBUFFER_STREAM_TRAILER, record.data() + sizes_.cbHeader + n},
                                  {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc message{SECBUFFER_VERSION, 4, parts};
            if (EncryptMessage(&context_, 0, &message, 0) != SEC_E_OK) return false;
            const int size = int(parts[0].cbBuffer + parts[1].cbBuffer + parts[2].cbBuffer);
            if (send(socket_, record.data(), size, 0) != size) return false;
            at += n;
        }
        return true;
    }
    Reply ask(const Ask& what) {
        Reply out;
        if (!connected || !write(what.text())) return out;
        while (!takeReply(plain_, out)) if (!readMore()) return {};
        return out;
    }
    bool closed() { return !readMore(); }

    bool connected = false;
    DWORD protocol = 0;
    std::string certificate;
    int certificatesSent = 0;

private:
    bool readMore() {
        for (;;) {
            if (!cipher_.empty()) {
                SecBuffer parts[4] = {{ULONG(cipher_.size()), SECBUFFER_DATA, cipher_.data()}, {0, SECBUFFER_EMPTY, nullptr},
                                      {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}};
                SecBufferDesc message{SECBUFFER_VERSION, 4, parts};
                SECURITY_STATUS status = DecryptMessage(&context_, &message, 0, nullptr);
                if (status != SEC_E_INCOMPLETE_MESSAGE) {
                    if (status != SEC_E_OK && status != SEC_I_RENEGOTIATE) return false;
                    std::string rest;
                    size_t got = 0;
                    for (auto& p : parts) {
                        if (p.BufferType == SECBUFFER_DATA && status == SEC_E_OK) plain_.append(static_cast<char*>(p.pvBuffer), got = p.cbBuffer);
                        if (p.BufferType == SECBUFFER_EXTRA) rest.assign(static_cast<char*>(p.pvBuffer), p.cbBuffer);
                    }
                    cipher_ = rest;
                    // Session tickets arrive after a TLS 1.3 handshake and go back into it.
                    if (status == SEC_I_RENEGOTIATE && !step()) return false;
                    if (got) return true;
                    continue;
                }
            }
            char buffer[16384];
            const int n = recv(socket_, buffer, sizeof(buffer), 0);
            if (n <= 0) return false;
            cipher_.append(buffer, size_t(n));
        }
    }
    bool handshake() {
        if (!step()) return false;
        while (!done_) {
            char buffer[16384];
            const int n = recv(socket_, buffer, sizeof(buffer), 0);
            if (n <= 0) return false;
            cipher_.append(buffer, size_t(n));
            if (!step()) return false;
        }
        return true;
    }
    bool step() {
        SecBuffer in[2] = {{ULONG(cipher_.size()), SECBUFFER_TOKEN, cipher_.data()}, {0, SECBUFFER_EMPTY, nullptr}};
        SecBuffer out[1] = {{0, SECBUFFER_TOKEN, nullptr}};
        SecBufferDesc input{SECBUFFER_VERSION, 2, in}, output{SECBUFFER_VERSION, 1, out};
        ULONG got = 0;
        TimeStamp t;
        const SECURITY_STATUS status = InitializeSecurityContextW(
            &credentials_, open_ ? &context_ : nullptr, const_cast<LPWSTR>(L"myhome.duckdns.org"),
            ISC_REQ_STREAM | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_CONFIDENTIALITY | ISC_REQ_MANUAL_CRED_VALIDATION, 0, 0,
            open_ ? &input : nullptr, 0, &context_, &output, &got, &t);
        if (!FAILED(status)) open_ = true;
        if (out[0].pvBuffer) {
            if (out[0].cbBuffer) send(socket_, static_cast<char*>(out[0].pvBuffer), int(out[0].cbBuffer), 0);
            FreeContextBuffer(out[0].pvBuffer);
        }
        if (status == SEC_E_INCOMPLETE_MESSAGE) return true;
        cipher_ = in[1].BufferType == SECBUFFER_EXTRA ? cipher_.substr(cipher_.size() - in[1].cbBuffer) : std::string{};
        if (status == SEC_E_OK) done_ = true;
        if (status == SEC_I_CONTINUE_NEEDED && !cipher_.empty()) return step();
        return status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED;
    }
    SOCKET socket_ = INVALID_SOCKET;
    CredHandle credentials_{};
    CtxtHandle context_{};
    SecPkgContext_StreamSizes sizes_{};
    std::string cipher_, plain_;
    bool haveCredentials_ = false, open_ = false, done_ = false;
};
} // namespace fixture
