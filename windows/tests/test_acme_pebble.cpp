// Gets a certificate from Pebble, the test server of Let's Encrypt. tests/windows/pebble.ps1 starts it and runs this.
//   test_acme_pebble <directory address> <management address of pebble-challtestsrv>
// Pebble's own certificate belongs to no known authority, so the requests here do not check it. The program's own
// fetchWeb has no such switch.
#include "InternetFixture.h"
#include "I18n.h"
#include <winhttp.h>

using namespace tv;
using namespace tv::internet;
using namespace fixture;

namespace {
WebReply looseFetch(const WebCall& call) {
    WebReply reply;
    URL_COMPONENTS parts{sizeof(parts)};
    wchar_t host[256]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = ARRAYSIZE(host);
    parts.dwUrlPathLength = DWORD(-1);
    const std::wstring url = i18n::toWide(call.url);
    CHECK(WinHttpCrackUrl(url.c_str(), 0, 0, &parts));
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    HINTERNET session = WinHttpOpen(L"OptiRemote", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    HINTERNET connection = WinHttpConnect(session, host, parts.nPort, 0);
    HINTERNET request = WinHttpOpenRequest(connection, i18n::toWide(call.method).c_str(), parts.lpszUrlPath, nullptr, nullptr,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
    CHECK(request);
    DWORD loose = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                  SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
    if (secure) CHECK(WinHttpSetOption(request, WINHTTP_OPTION_SECURITY_FLAGS, &loose, sizeof(loose)));
    std::wstring headers;
    for (const auto& [name, value] : call.headers) headers += i18n::toWide(name + ": " + value + "\r\n");
    if (WinHttpSendRequest(request, headers.empty() ? nullptr : headers.c_str(), DWORD(headers.size()), const_cast<char*>(call.body.data()),
                           DWORD(call.body.size()), DWORD(call.body.size()), 0) && WinHttpReceiveResponse(request, nullptr)) {
        DWORD status = 0, size = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
        for (const char* name : {"replay-nonce", "location", "retry-after", "content-type"}) {
            wchar_t value[1024];
            size = sizeof(value);
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, i18n::toWide(name).c_str(), value, &size, nullptr))
                reply.headers[name] = i18n::toUtf8(value);
        }
        char buffer[8192];
        for (DWORD got = 0; WinHttpReadData(request, buffer, sizeof(buffer), &got) && got;) reply.body.append(buffer, got);
        reply.status = int(status);
    } else reply.failure = "no answer";
    for (HINTERNET h : {request, connection, session}) WinHttpCloseHandle(h);
    return reply;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::puts("usage: test_acme_pebble <directory> <challtestsrv management>");
        return 2;
    }
    const std::string domain = "desk.example.com", directory = argv[1], dns = argv[2];
    const auto accountKey = SigningKey::create(keyPrefix() + L" account", SigningKey::Kind::P256);
    const std::wstring keyName = keyPrefix() + L" certificate A";
    const auto key = SigningKey::create(keyName, SigningKey::Kind::Rsa2048);
    CHECK(accountKey && key);
    auto record = [&](const char* how, const std::string& value) {
        auto body = MutJsonDoc::object();
        body.root().set("host", "_acme-challenge." + domain + ".");
        if (!value.empty()) body.root().set("value", value);
        return looseFetch({"POST", dns + how, body.dump(), {{"Content-Type", "application/json"}}}).status == 200;
    };
    int shown = 0, removed = 0;
    bool honest = true;
    DnsProof proof{[&](const std::string& text) {
                       ++shown;
                       return record("/set-txt", honest ? text : "something else") ? Problem{} : Problem{"proof-not-visible"};
                   },
                   [&](const std::string&) { removed += record("/clear-txt", {}); }};
    auto pause = [](int seconds) { Sleep(DWORD(std::min(seconds, 1) * 1000)); return true; };
    std::string account;
    auto issue = [&](std::string& pem) {
        const auto problem = AcmeClient(looseFetch, pause, directory, accountKey).issue(domain, key.certificateRequest(domain), proof, account, pem);
        std::printf("%s %s\n", problem ? problem.code.c_str() : "issued", problem.detail.c_str());
        return problem.code;
    };

    std::string pem, why;
    CHECK(issue(pem).empty());
    const auto chain = readPemChain(pem);
    CertificateFacts facts;
    CHECK(chain.size() >= 2 && readCertificate(chain[0], facts) && facts.covers(domain) && facts.notAfter > facts.notBefore);
    CHECK(TlsIdentity::create(chain, keyName, why));
    CHECK(shown == 1 && removed == 1);

    // The same account again, then one the server does not know.
    const std::string first = account;
    CHECK(!first.empty() && issue(pem).empty() && account == first);
    account = directory.substr(0, directory.rfind('/')) + "/my-account/0123456789abcdef";
    CHECK(issue(pem).empty() && account == first);

    honest = false;
    pem.clear();
    CHECK(issue(pem) == "proof-rejected" && pem.empty() && shown == removed);
    removeKeys();
    std::puts("acme with pebble: ok");
    return 0;
}
