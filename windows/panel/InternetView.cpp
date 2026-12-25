#include "InternetView.h"
#include "InternetWords.h"
#include "I18n.h"
#include <algorithm>
#include <array>
#include <ctime>

namespace panel {
namespace {
std::wstring fill(std::string_view language, Say what, std::wstring_view token, std::wstring_view value) {
    return tv::i18n::format(say(language, what), token, value);
}
std::wstring clock(int64_t at, const wchar_t* shape) {
    const auto t = time_t(at);
    std::tm local{};
    wchar_t text[32]{};
    if (localtime_s(&local, &t) == 0) std::wcsftime(text, std::size(text), shape, &local);
    return text;
}
std::wstring providerTitle(std::string_view provider) { return provider == "cloudflare" ? L"Cloudflare" : L"DuckDNS"; }

std::wstring problemText(std::string_view lang, const Internet& now, const InternetProblem& p) {
    const auto detail = tv::i18n::toWide(p.detail);
    struct Known { std::string_view code; Say what; };
    static constexpr Known known[] = {
        {"password-needed", Say::PasswordNeeded}, {"password-recheck", Say::PasswordRecheck}, {"token-unreadable", Say::TokenUnreadable},
        {"zone-not-found", Say::ZoneNotFound}, {"record-conflict", Say::RecordConflictFmt}, {"no-public-address", Say::NoPublicAddress},
        {"server-unreachable", Say::AcmeUnreachable}, {"acme-refused", Say::AcmeRefusedFmt}, {"acme-rate-limited", Say::AcmeRateLimited},
        {"proof-rejected", Say::ProofRejected}, {"proof-not-visible", Say::ProofNotVisible}, {"key-store", Say::KeyStore},
        {"save-failed", Say::SaveFailed}, {"certificate-unusable", Say::CertificateUnusable}, {"port-busy", Say::PortBusyFmt},
        {"firewall", Say::FirewallFailed},
    };
    std::wstring text;
    if (p.code == "provider-unreachable") text = fill(lang, Say::ProviderUnreachableFmt, L"{provider}", providerTitle(now.provider));
    else if (p.code == "token-rejected") text = say(lang, now.provider == "cloudflare" ? Say::TokenRejectedCloudflare : Say::TokenRejectedDuckDns);
    else {
        const auto it = std::find_if(std::begin(known), std::end(known), [&](const Known& k) { return k.code == p.code; });
        text = it != std::end(known) ? fill(lang, it->what, L"{detail}", detail)
                                     : fill(lang, Say::UnknownFmt, L"{detail}", tv::i18n::toWide(p.code));
    }
    // The address is tried again every few minutes; only a wait worth knowing about is shown.
    if (p.area == "certificate" && p.retryAt > 0)
        text = tv::i18n::format(fill(lang, Say::RetryAtFmt, L"{time}", clock(p.retryAt, L"%m-%d %H:%M")), L"{text}", text);
    return text;
}
} // namespace

std::wstring say(std::string_view language, Say what) {
    if (size_t(what) >= size_t(Say::Count)) return {};
    size_t in = 0;   // English for a language nobody has written
    for (size_t i = 0; i < std::size(kWordLanguages); ++i) if (language == kWordLanguages[i]) in = i;
    return tv::i18n::toWide(kWords[size_t(what)].in[in]);
}

Internet readInternet(tv::JsonVal v) {
    Internet out;
    if (!v.isObject() || !v["enabled"].isBool()) return out;
    out.supported = true;
    out.enabled = v.boolean("enabled");
    out.state = v.str("state", "off");
    out.step = v.str("step");
    out.provider = v.str("provider", "duckdns");
    out.domain = v.str("domain");
    out.tokenSet = v.boolean("tokenSet");
    out.outsidePort = v.i32("outsidePort", 443);
    out.insidePort = v.i32("insidePort", 7445);
    out.firstUdpPort = v.i32("firstUdpPort", 7446);
    out.lastUdpPort = v.i32("lastUdpPort", 7449);
    out.url = v.str("url");
    out.insideAddress = v.str("insideAddress");
    out.address = v.str("address");
    out.addressCheckedAt = v.i64("addressCheckedAt");
    out.termsAccepted = v.boolean("termsAccepted");
    out.certificateExpiresAt = v.i64("certificateExpiresAt");
    out.certificateRenewsAt = v.i64("certificateRenewsAt");
    out.passwordSet = v.boolean("passwordSet");
    out.passwordChecked = v.boolean("passwordChecked");
    out.minPasswordLength = v.i32("minPasswordLength", 12);
    out.sessions = v.i32("sessions", 0);
    out.loginsHeldUp = v.boolean("loginsHeldUp");
    out.notice = v.str("notice");
    v["problems"].forEachArray([&](tv::JsonVal p) {
        if (p.isObject()) out.problems.push_back({p.str("area"), p.str("code"), p.str("detail"), p.i64("retryAt")});
    });
    v["logins"].forEachArray([&](tv::JsonVal l) {
        if (l.isObject()) out.logins.push_back({l.i64("at"), l.boolean("ok"), l.str("from")});
    });
    return out;
}

InternetText describe(const Internet& now, std::string_view lang) {
    InternetText out;
    if (!now.supported) out.subtitle = say(lang, Say::Unsupported);
    else if (!now.enabled) out.subtitle = say(lang, Say::SubtitleOff);
    else if (now.state == "on")
        out.subtitle = now.sessions > 0 ? fill(lang, Say::SubtitleConnectedFmt, L"{n}", std::to_wstring(now.sessions)) : say(lang, Say::SubtitleOpen);
    else if (now.state == "attention") out.subtitle = say(lang, Say::SubtitleAttention);
    else out.subtitle = say(lang, now.step == "certificate" ? Say::SubtitleCertificate : Say::SubtitleAddress);
    if (!now.enabled) return out;

    auto addTrouble = [&](const std::wstring& text) {
        if (!out.trouble.empty()) out.trouble += L'\n';
        out.trouble += text;
    };
    for (const auto& p : now.problems) addTrouble(problemText(lang, now, p));
    if (now.loginsHeldUp) addTrouble(say(lang, Say::LoginsHeldUp));
    if (now.notice == "record-replaced") addTrouble(say(lang, Say::RecordReplaced));

    out.certificate = now.certificateExpiresAt > 0
        ? fill(lang, Say::CertificateFmt, L"{date}", clock(now.certificateExpiresAt, L"%Y-%m-%d")) : say(lang, Say::CertificateNone);
    out.homeAddress = now.address.empty() || now.addressCheckedAt <= 0 ? say(lang, Say::HomeAddressNone)
        : tv::i18n::format(fill(lang, Say::HomeAddressFmt, L"{ip}", tv::i18n::toWide(now.address)), L"{time}", clock(now.addressCheckedAt, L"%H:%M"));

    const auto pc = now.insideAddress.empty() ? say(lang, Say::NoInsideAddress) : tv::i18n::toWide(now.insideAddress);
    const auto video = std::to_wstring(now.firstUdpPort) + L"-" + std::to_wstring(now.lastUdpPort);
    out.ports = {{say(lang, Say::PortKind), say(lang, Say::PortOutside), say(lang, Say::PortInside), say(lang, Say::PortPc)},
                 {L"TCP", std::to_wstring(now.outsidePort), std::to_wstring(now.insidePort), pc},
                 {L"UDP", video, video, pc}};

    constexpr size_t kShown = 3;
    for (size_t i = 0; i < now.logins.size() && i < kShown; ++i) {
        const auto& l = now.logins[i];
        if (i) out.logins += L'\n';
        out.logins += tv::i18n::format(fill(lang, l.ok ? Say::LoginOkFmt : Say::LoginFailedFmt, L"{time}", clock(l.at, L"%m-%d %H:%M")),
                                       L"{from}", tv::i18n::toWide(l.from));
    }
    if (out.logins.empty()) out.logins = say(lang, Say::LoginsNone);
    return out;
}

std::wstring refusalText(std::string_view lang, std::string_view code, std::string_view error, int minPasswordLength) {
    struct Known { std::string_view code; Say what; };
    static constexpr Known known[] = {
        {"domain-invalid", Say::BadDomain}, {"token-invalid", Say::BadToken}, {"token-missing", Say::TokenMissing},
        {"terms", Say::TermsMissing}, {"port-invalid", Say::BadPort}, {"port-taken", Say::PortTaken},
        {"password-needed", Say::PasswordShortFmt}, {"password-short", Say::PasswordShortFmt}, {"password-wrong", Say::PasswordWrong},
        {"password-recheck", Say::PasswordAsk}, {"password-invalid", Say::PasswordInvalid},
        {"password-domain", Say::PasswordDomain}, {"password-common", Say::PasswordCommon},
        {"password-sequence", Say::PasswordSequence}, {"password-repeats", Say::PasswordRepeats},
        {"unreachable", Say::HostUnavailable},
    };
    for (const auto& k : known)
        if (k.code == code) return fill(lang, k.what, L"{n}", std::to_wstring(minPasswordLength));
    return fill(lang, Say::SaveRefusedFmt, L"{detail}", tv::i18n::toWide(error.empty() ? code : error));
}
} // namespace panel
