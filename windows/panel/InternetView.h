#pragma once
#include "Json.h"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// What the host says about internet access, and the words the panel puts it in. No window code here.
namespace panel {

struct InternetProblem {
    std::string area, code, detail;
    int64_t retryAt = 0;
};
struct InternetLogin {
    int64_t at = 0;
    bool ok = false;
    std::string from;
};
struct Internet {
    bool supported = false;   // A host from before this feature does not answer
    bool enabled = false, tokenSet = false, termsAccepted = false, passwordSet = false, passwordChecked = false,
         loginsHeldUp = false;
    std::string state = "off", step, provider = "duckdns", domain, url, insideAddress, address, notice;
    int outsidePort = 443, insidePort = 7445, firstUdpPort = 7446, lastUdpPort = 7449, minPasswordLength = 12, sessions = 0;
    int64_t addressCheckedAt = 0, certificateExpiresAt = 0, certificateRenewsAt = 0;
    std::vector<InternetProblem> problems;
    std::vector<InternetLogin> logins;

    // Everything that turning it on asks for has been given before.
    bool ready() const { return !domain.empty() && tokenSet && termsAccepted && passwordSet && passwordChecked; }
};
Internet readInternet(tv::JsonVal answer);

// The words come in Korean and English; every other language gets English.
enum class Say {
    Title, SubtitleOff, SubtitleAddress, SubtitleCertificate, SubtitleOpen, SubtitleConnectedFmt, SubtitleAttention,
    Unsupported, Tab, Settings, Retry, Copy, SignOutEveryone,
    CertificateFmt, CertificateNone, HomeAddressFmt, HomeAddressNone,
    PortsTitle, PortKind, PortOutside, PortInside, PortPc, PortsHint, NoInsideAddress,
    LoginsTitle, LoginOkFmt, LoginFailedFmt, LoginsNone, LoginsHeldUp, RecordReplaced,
    PasswordNeeded, PasswordRecheck, TokenUnreadable, ProviderUnreachableFmt, TokenRejectedDuckDns, TokenRejectedCloudflare,
    ZoneNotFound, RecordConflictFmt, NoPublicAddress, AcmeUnreachable, AcmeRefusedFmt, AcmeRateLimited, ProofRejected,
    ProofNotVisible, KeyStore, SaveFailed, CertificateUnusable, PortBusyFmt, FirewallFailed, UnknownFmt, RetryAtFmt,
    DialogTitle, DialogIntro, ProviderLabel, ProviderDuckDns, ProviderCloudflare, DomainLabel, TokenLabel, TokenKept,
    TokenHintDuckDns, TokenHintCloudflare, PasswordRetype, PasswordNewFmt, PasswordAgain, PasswordChange,
    PasswordHintRetypeFmt, PasswordHintNew, OutsideLabel, InsideLabel, VideoLabel, Terms, TermsLink, Save, SaveAndOpen,
    Cancel, Saving,
    BadDomain, BadToken, TokenMissing, TermsMissing, BadPort, PortTaken, PasswordShortFmt, PasswordWrong, PasswordInvalid,
    PasswordDomain, PasswordCommon, PasswordSequence, PasswordRepeats, PasswordAsk, PasswordsDiffer, HostUnavailable, SaveRefusedFmt,
    Count
};
std::wstring say(std::string_view language, Say what);

struct InternetPortRow {
    std::wstring kind, outside, inside, pc;
};
struct InternetText {
    std::wstring subtitle, trouble, certificate, homeAddress;
    std::vector<InternetPortRow> ports;   // Heading first, then what to enter in the router
    std::wstring logins;
};
InternetText describe(const Internet& now, std::string_view language);
// Why the host refused a change, from its `code`.
std::wstring refusalText(std::string_view language, std::string_view code, std::string_view error, int minPasswordLength);

} // namespace panel
