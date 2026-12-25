// What the panel says about internet access.
#include "InternetView.h"
#include "I18n.h"
#include <cstdio>
#include <cstdlib>
#include <set>

using namespace panel;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__);     \
            std::_Exit(1);                                                             \
        }                                                                              \
    } while (0)

namespace {
bool has(const std::wstring& text, std::wstring_view part) { return text.find(part) != std::wstring::npos; }
bool finished(const std::wstring& text) { return !text.empty() && !has(text, L"{") && !has(text, L"}"); }
Internet from(const char* json) {
    const auto doc = tv::JsonDoc::parse(json);
    CHECK(doc);
    return readInternet(doc.root());
}
constexpr const char* kOn = R"({"enabled":true,"state":"on","step":"","provider":"duckdns","domain":"desk.duckdns.org",
  "tokenSet":true,"outsidePort":8443,"insidePort":7445,"firstUdpPort":7446,"lastUdpPort":7449,
  "url":"https://desk.duckdns.org:8443","insideAddress":"192.0.2.7","address":"198.51.100.4","addressCheckedAt":1767225600,
  "termsAccepted":true,"certificateExpiresAt":1774915200,"certificateRenewsAt":1772323200,"passwordSet":true,"passwordChecked":true,
  "minPasswordLength":12,"sessions":0,"loginsHeldUp":false,"problems":[],
  "logins":[{"at":1767225600,"ok":true,"from":"203.0.113.x"},{"at":1767225500,"ok":false,"from":"203.0.113.x"},
            {"at":1767225400,"ok":false,"from":"203.0.113.x"},{"at":1767225300,"ok":false,"from":"198.51.100.x"}]})";
constexpr const char* kLanguages[] = {"en", "zh-Hans", "zh-Hant", "ja", "ko", "de", "fr", "es", "pt"};
} // namespace

int main() {
    for (int i = 0; i < int(Say::Count); ++i) {
        const auto en = say("en", Say(i));
        CHECK(!en.empty() && say("xx", Say(i)) == en);
        for (const char* language : kLanguages) {
            const auto text = say(language, Say(i));
            CHECK(!text.empty() && !has(text, L"\uFFFD"));
            // Every language has to fill in the same values.
            for (const wchar_t* token : {L"{n}", L"{date}", L"{ip}", L"{time}", L"{detail}", L"{provider}", L"{from}", L"{text}"})
                CHECK(has(en, token) == has(text, token));
        }
    }
    // Whatever language the panel can be set to has words of its own here.
    for (const auto& option : tv::i18n::allOptions()) {
        const auto code = tv::i18n::resolveLanguage(option.code);
        CHECK(std::find(std::begin(kLanguages), std::end(kLanguages), code) != std::end(kLanguages));
        CHECK(code == "en" || say(code, Say::SubtitleOff) != say("en", Say::SubtitleOff));
    }

    // --- A host that does not know the feature, and one that has it off -----------------------------------------------
    CHECK(!from("{}").supported && !from(R"({"error":"Not found"})").supported);
    CHECK(describe(from("{}"), "en").subtitle == say("en", Say::Unsupported));
    const auto off = from(R"({"enabled":false,"state":"off","provider":"cloudflare","domain":"","url":"","problems":[],"logins":[]})");
    CHECK(off.supported && !off.enabled && !off.ready());
    CHECK(describe(off, "ko").subtitle == say("ko", Say::SubtitleOff) && describe(off, "ko").ports.empty());

    // --- On -----------------------------------------------------------------------------------------------------------
    auto on = from(kOn);
    CHECK(on.enabled && on.ready() && on.logins.size() == 4);
    for (const char* language : kLanguages) {
        const auto text = describe(on, language);
        CHECK(text.subtitle == say(language, Say::SubtitleOpen) && text.trouble.empty());
        CHECK(finished(text.certificate) && has(text.certificate, L"2026-0"));
        CHECK(finished(text.homeAddress) && has(text.homeAddress, L"198.51.100.4"));
        CHECK(text.ports.size() == 3);
        CHECK(text.ports[1].kind == L"TCP" && text.ports[1].outside == L"8443" && text.ports[1].inside == L"7445");
        CHECK(text.ports[2].kind == L"UDP" && text.ports[2].outside == L"7446-7449" && text.ports[2].inside == L"7446-7449");
        CHECK(text.ports[1].pc == L"192.0.2.7" && text.ports[2].pc == L"192.0.2.7");
        CHECK(finished(text.logins) && std::count(text.logins.begin(), text.logins.end(), L'\n') == 2);   // The latest three
        CHECK(!has(text.logins, L"198.51.100.x"));
    }
    on.sessions = 2;
    CHECK(has(describe(on, "en").subtitle, L"2"));
    on.logins.clear();
    CHECK(describe(on, "en").logins == say("en", Say::LoginsNone));

    // --- Getting ready and in trouble -----------------------------------------------------------------------------------
    on.state = "preparing";
    on.step = "certificate";
    CHECK(describe(on, "en").subtitle == say("en", Say::SubtitleCertificate));
    on.step = "address";
    CHECK(describe(on, "en").subtitle == say("en", Say::SubtitleAddress));
    on.state = "attention";
    for (const char* language : kLanguages) {
        std::set<std::wstring> seen;
        for (const char* provider : {"duckdns", "cloudflare"}) {
            for (const char* code : {"password-needed", "password-recheck", "token-unreadable", "provider-unreachable", "token-rejected",
                                     "zone-not-found", "record-conflict", "no-public-address", "server-unreachable", "acme-refused",
                                     "acme-rate-limited", "proof-rejected", "proof-not-visible", "key-store", "save-failed",
                                     "certificate-unusable", "port-busy", "firewall"}) {
                on.provider = provider;
                on.problems = {{"address", code, "detail 7", 0}};
                const auto text = describe(on, language).trouble;
                CHECK(finished(text) && !has(text, tv::i18n::toWide(code)));   // In words, not as a bare code
                seen.insert(text);
            }
        }
        CHECK(seen.size() == 20);   // One each, and two of them name the provider
        on.problems = {{"certificate", "acme-rate-limited", "", 1767225600}, {"listener", "something-new", "", 0}};
        on.loginsHeldUp = true;
        on.notice = "record-replaced";
        const auto all = describe(on, language).trouble;
        CHECK(finished(all) && std::count(all.begin(), all.end(), L'\n') == 3);
        CHECK(has(all, L"something-new") && has(all, L":"));   // The time of the next try
        on.loginsHeldUp = false;
        on.notice.clear();
    }

    // --- Refused changes -------------------------------------------------------------------------------------------------
    for (const char* language : kLanguages) {
        std::set<std::wstring> reasons;
        for (const char* code : {"domain-invalid", "token-missing", "token-invalid", "terms", "port-invalid", "port-taken", "password-needed",
                                 "password-short", "password-domain", "password-common", "password-sequence", "password-repeats",
                                 "password-wrong", "password-recheck", "password-invalid", "unreachable"}) {
            const auto text = refusalText(language, code, "raw error", 12);
            CHECK(finished(text) && !has(text, L"raw error"));
            if (std::string_view(code).starts_with("password-")) reasons.insert(text);
        }
        for (const char* weak : {"password-short", "password-domain", "password-common", "password-sequence", "password-repeats"})
            CHECK(reasons.erase(refusalText(language, weak, "", 12)) == 1);   // Each says what is wrong with it
        CHECK(has(refusalText(language, "password-short", "", 12), L"12"));
        CHECK(has(refusalText(language, "save-failed", "disk full", 12), L"disk full"));
    }
    std::puts("internet view: ok");
    return 0;
}
