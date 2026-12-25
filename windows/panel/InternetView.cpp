#include "InternetView.h"
#include "I18n.h"
#include <algorithm>
#include <array>
#include <ctime>

namespace panel {
namespace {
struct Words {
    Say what;
    const char* en;
    const char* ko;
};
constexpr Words kWords[] = {
    {Say::Title, "Internet access", "인터넷 접속"},
    {Say::SubtitleOff, "Reach this PC at your own web address, without Tailscale", "Tailscale 없이 내 도메인 주소로 접속합니다"},
    {Say::SubtitleAddress, "Getting ready: pointing the address at this home\u2026", "준비 중: 도메인이 이 집을 가리키게 하는 중\u2026"},
    {Say::SubtitleCertificate, "Getting ready: requesting a certificate. This can take a few minutes\u2026",
     "준비 중: 인증서를 받는 중\u2026 몇 분 걸릴 수 있습니다"},
    {Say::SubtitleOpen, "On. The sign-in page is open to the internet", "켜짐. 로그인 화면이 인터넷에 열려 있습니다"},
    {Say::SubtitleConnectedFmt, "On. {n} connected", "켜짐. {n}개 접속 중"},
    {Say::SubtitleAttention, "Needs your attention", "확인이 필요합니다"},
    {Say::Unsupported, "Update the OptiRemote host to use this", "OptiRemote 호스트를 업데이트하면 쓸 수 있습니다"},
    {Say::Tab, "Internet", "인터넷"},
    {Say::Settings, "Settings", "설정"},
    {Say::Retry, "Try again", "다시 시도"},
    {Say::Copy, "Copy address", "주소 복사"},
    {Say::SignOutEveryone, "Sign everyone out", "모두 로그아웃"},
    {Say::CertificateFmt, "Certificate until {date}, renewed automatically", "인증서 {date}까지, 자동으로 갱신"},
    {Say::CertificateNone, "No certificate yet", "인증서가 아직 없습니다"},
    {Say::HomeAddressFmt, "Home address {ip}, checked at {time}", "집 주소 {ip}, {time} 확인"},
    {Say::HomeAddressNone, "The home address is not known yet", "집 주소를 아직 모릅니다"},
    {Say::PortsTitle, "Port forwarding to set in the router", "공유기의 포트 포워딩에 넣을 값"},
    {Say::PortKind, "Type", "종류"},
    {Say::PortOutside, "Outside port", "바깥 포트"},
    {Say::PortInside, "Inside port", "안쪽 포트"},
    {Say::PortPc, "Inside address", "안쪽 주소"},
    {Say::PortsHint, "TCP is for signing in and UDP is for video. Both are needed.",
     "TCP는 로그인, UDP는 영상에 씁니다. 둘 다 넣어야 합니다."},
    {Say::NoInsideAddress, "No network", "네트워크 없음"},
    {Say::LoginsTitle, "Recent sign-ins", "최근 로그인"},
    {Say::LoginOkFmt, "{time}  Signed in  {from}", "{time}  성공  {from}"},
    {Say::LoginFailedFmt, "{time}  Wrong password  {from}", "{time}  실패  {from}"},
    {Say::LoginsNone, "None since OptiRemote started", "OptiRemote를 켠 뒤로 없습니다"},
    {Say::LoginsHeldUp,
     "Many wrong passwords are coming in, so a device that never signed in here gets one try every 10 minutes. "
     "Devices that have, and open connections, are not affected.",
     "틀린 비밀번호가 많이 들어오고 있어서, 로그인한 적 없는 기기는 10분에 한 번만 시도할 수 있습니다. "
     "전에 로그인한 기기와 접속 중인 창은 그대로 쓸 수 있습니다."},
    {Say::RecordReplaced, "The DNS record had been changed elsewhere, so it was pointed back at this home.",
     "DNS 레코드가 다른 곳에서 바뀌어 있어서 이 집의 주소로 되돌렸습니다."},

    {Say::PasswordNeeded, "There is no remote password, so internet access stays closed. Set one in Settings.",
     "원격 비밀번호가 없어서 인터넷 접속을 열지 않았습니다. 설정에서 비밀번호를 정하세요."},
    {Say::PasswordRecheck, "The remote password has changed. Enter it once more in Settings to open internet access again.",
     "원격 비밀번호가 바뀌었습니다. 설정에서 한 번 더 입력하면 다시 열립니다."},
    {Say::TokenUnreadable, "The saved token cannot be read. Enter it again in Settings.",
     "저장된 토큰을 읽을 수 없습니다. 설정에서 토큰을 다시 넣으세요."},
    {Say::ProviderUnreachableFmt, "{provider} cannot be reached. Check the internet connection of this PC.",
     "{provider}에 연결하지 못했습니다. 이 PC의 인터넷 연결을 확인하세요."},
    {Say::TokenRejectedDuckDns, "DuckDNS did not accept the address or the token. Check both in Settings.",
     "DuckDNS가 주소나 토큰을 받아 주지 않았습니다. 설정에서 둘 다 확인하세요."},
    {Say::TokenRejectedCloudflare, "Cloudflare did not accept the token. It needs permission to edit DNS for this domain.",
     "Cloudflare가 토큰을 받아 주지 않았습니다. 이 도메인의 DNS 편집 권한이 있는 토큰이어야 합니다."},
    {Say::ZoneNotFound, "Cloudflare does not show this domain to the token. Check the address and the token's permissions.",
     "이 토큰으로는 Cloudflare에서 도메인이 보이지 않습니다. 주소와 토큰의 권한을 확인하세요."},
    {Say::RecordConflictFmt,
     "This name already has another DNS record ({detail}). It was left alone. Remove it at Cloudflare or use another name.",
     "이 이름에 이미 다른 DNS 레코드가 있습니다({detail}). 건드리지 않았습니다. Cloudflare에서 직접 지우거나 다른 이름을 쓰세요."},
    {Say::NoPublicAddress, "The address of this home could not be found out.", "이 집의 바깥 주소를 알아내지 못했습니다."},
    {Say::AcmeUnreachable, "Let's Encrypt cannot be reached. Check the internet connection of this PC.",
     "Let's Encrypt에 연결하지 못했습니다. 이 PC의 인터넷 연결을 확인하세요."},
    {Say::AcmeRefusedFmt, "Let's Encrypt did not issue a certificate: {detail}", "Let's Encrypt가 인증서를 내주지 않았습니다: {detail}"},
    {Say::AcmeRateLimited, "Let's Encrypt allows no more certificates for now.", "Let's Encrypt의 발급 횟수 제한에 걸렸습니다."},
    {Say::ProofRejected, "Let's Encrypt could not confirm that the address is yours.",
     "Let's Encrypt가 이 주소의 주인을 확인하지 못했습니다."},
    {Say::ProofNotVisible, "The DNS record that proves the address is yours did not show up in time.",
     "주소의 주인임을 보여 줄 DNS 레코드가 제때 나타나지 않았습니다."},
    {Say::KeyStore, "Windows could not create a key for the certificate.", "Windows에서 인증서에 쓸 키를 만들지 못했습니다."},
    {Say::SaveFailed, "The settings could not be saved.", "설정을 저장하지 못했습니다."},
    {Say::CertificateUnusable, "The certificate cannot be used.", "인증서를 쓸 수 없습니다."},
    {Say::PortBusyFmt, "Another program is using inside port {detail}. Choose another one in Settings and in the router.",
     "안쪽 포트({detail})를 다른 프로그램이 쓰고 있습니다. 설정에서 바꾸고 공유기에도 같은 값을 넣으세요."},
    {Say::FirewallFailed, "The Windows Firewall rule could not be set, so connections from outside may be blocked.",
     "Windows 방화벽 규칙을 만들지 못해서 집 밖에서 접속되지 않을 수 있습니다."},
    {Say::UnknownFmt, "Something went wrong ({detail}).", "문제가 생겼습니다({detail})."},
    {Say::RetryAtFmt, "{text} Next try at {time}.", "{text} {time}에 다시 시도합니다."},

    {Say::DialogTitle, "Internet access settings", "인터넷 접속 설정"},
    {Say::DialogIntro,
     "Opens a sign-in page to the whole internet. Anyone who knows the remote password can control this PC, so use a long one.",
     "로그인 화면이 인터넷 전체에 열립니다. 원격 비밀번호를 아는 사람은 이 PC를 조종할 수 있으니 긴 비밀번호를 쓰세요."},
    {Say::ProviderLabel, "Address from", "주소를 만든 곳"},
    {Say::ProviderDuckDns, "DuckDNS (free)", "DuckDNS (무료)"},
    {Say::ProviderCloudflare, "Cloudflare (own domain)", "Cloudflare (내 도메인)"},
    {Say::DomainLabel, "Address", "주소"},
    {Say::TokenLabel, "Token", "토큰"},
    {Say::TokenKept, "Saved. Leave empty to keep it", "저장되어 있음. 그대로 쓰려면 비워 두기"},
    {Say::TokenHintDuckDns, "Shown at the top of duckdns.org after signing in.", "duckdns.org에 로그인하면 위쪽에 나옵니다."},
    {Say::TokenHintCloudflare, "An API token that may only edit DNS for this domain.", "이 도메인의 DNS 편집 권한만 준 API 토큰을 쓰세요."},
    {Say::PasswordRetype, "Current remote password", "지금 쓰는 원격 비밀번호"},
    {Say::PasswordNewFmt, "New remote password ({n} characters or more)", "새 원격 비밀번호 ({n}자 이상)"},
    {Say::PasswordAgain, "Once more", "한 번 더"},
    {Say::PasswordChange, "Set a new remote password", "원격 비밀번호를 새로 정하기"},
    {Say::PasswordHintRetypeFmt, "Asked once to check that it has {n} characters or more and is hard to guess.",
     "{n}자 이상이고 추측하기 어려운지 확인하려고 한 번만 물어봅니다."},
    {Say::PasswordHintNew, "Connections through Tailscale use the same password.", "Tailscale로 접속할 때도 이 비밀번호를 씁니다."},
    {Say::OutsideLabel, "Outside port (TCP)", "바깥 포트(TCP)"},
    {Say::InsideLabel, "Inside port (TCP)", "안쪽 포트(TCP)"},
    {Say::VideoLabel, "Video, 4 ports from (UDP)", "영상 포트 4개의 시작(UDP)"},
    {Say::Terms, "I accept the Let's Encrypt terms of service", "Let's Encrypt 이용 약관에 동의합니다"},
    {Say::TermsLink, "Read them", "약관 보기"},
    {Say::Save, "Save", "저장"},
    {Say::SaveAndOpen, "Save and turn on", "저장하고 켜기"},
    {Say::Cancel, "Cancel", "취소"},
    {Say::Saving, "Saving\u2026", "저장하는 중\u2026"},

    {Say::BadDomain, "Enter an address such as desk.duckdns.org or desk.example.com.", "desk.duckdns.org나 desk.example.com 같은 주소를 넣으세요."},
    {Say::BadToken, "This is not a usable token.", "쓸 수 없는 토큰입니다."},
    {Say::TokenMissing, "Enter the token.", "토큰을 넣으세요."},
    {Say::TermsMissing, "Accept the Let's Encrypt terms to get a certificate.", "인증서를 받으려면 Let's Encrypt 이용 약관에 동의해야 합니다."},
    {Say::BadPort, "Use 1 to 65535 for the outside port and 1024 to 65535 for the others.",
     "바깥 포트는 1~65535, 나머지는 1024~65535 사이의 수를 넣으세요."},
    {Say::PortTaken, "OptiRemote already uses this inside port for something else.", "OptiRemote가 다른 데 쓰고 있는 안쪽 포트입니다."},
    {Say::PasswordShortFmt, "The remote password must have {n} characters or more. Set a new one.",
     "원격 비밀번호는 {n}자 이상이어야 합니다. 새로 정하세요."},
    {Say::PasswordWrong, "The remote password is not correct.", "원격 비밀번호가 맞지 않습니다."},
    {Say::PasswordInvalid, "This password cannot be used.", "쓸 수 없는 비밀번호입니다."},
    {Say::PasswordDomain, "The remote password contains the name of the address, which guessers try first. Set another one.",
     "원격 비밀번호에 주소의 이름이 들어 있습니다. 가장 먼저 시도되는 말이니 다른 비밀번호를 정하세요."},
    {Say::PasswordCommon, "The remote password is mostly common words, which are easy to guess. Add words or characters of your own.",
     "원격 비밀번호가 거의 흔한 단어로 되어 있어 추측하기 쉽습니다. 나만 아는 단어나 글자를 더하세요."},
    {Say::PasswordSequence, "The remote password is mostly rows such as 1234 or qwerty, which are easy to guess. Set another one.",
     "원격 비밀번호가 거의 1234나 qwerty 같은 연속된 글자라 추측하기 쉽습니다. 다른 비밀번호를 정하세요."},
    {Say::PasswordRepeats, "The remote password mostly repeats itself, which is easy to guess. Set another one.",
     "원격 비밀번호가 거의 같은 글자의 반복이라 추측하기 쉽습니다. 다른 비밀번호를 정하세요."},
    {Say::PasswordAsk, "Enter the current remote password.", "지금 쓰는 원격 비밀번호를 넣으세요."},
    {Say::PasswordsDiffer, "The two passwords are not the same.", "두 비밀번호가 서로 다릅니다."},
    {Say::HostUnavailable, "The OptiRemote host did not answer.", "OptiRemote 호스트가 응답하지 않습니다."},
    {Say::SaveRefusedFmt, "The settings could not be saved: {detail}", "설정을 저장하지 못했습니다: {detail}"},
};
constexpr bool inOrder() {
    for (size_t i = 0; i < std::size(kWords); ++i) if (size_t(kWords[i].what) != i) return false;
    return std::size(kWords) == size_t(Say::Count);
}
static_assert(inOrder(), "The words must follow the order of Say");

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
    const auto& words = kWords[size_t(what)];
    return tv::i18n::toWide(language == "ko" ? words.ko : words.en);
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
