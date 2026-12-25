#pragma once
#include "KeyVault.h"
#include "WebRequest.h"
#include <cstdint>
#include <functional>
#include <string>

// Gets a certificate from Let's Encrypt (RFC 8555), proving the domain with a DNS record only (DNS-01).
// Nothing has to be reachable from outside for this, so no port 80.
namespace tv::internet {

inline constexpr const char* kLetsEncrypt = "https://acme-v02.api.letsencrypt.org/directory";

struct Problem {
    std::string code;      // Empty: no problem
    std::string detail;    // Short text from the other side, for the window
    int64_t waitSeconds = 0;   // How long the other side asked to be left alone
    explicit operator bool() const { return !code.empty(); }
};

// Shows and removes the proof in the domain's DNS.
struct DnsProof {
    std::function<Problem(const std::string& text)> publish;   // Returns when the record can be seen
    std::function<void(const std::string& text)> withdraw;
};

class AcmeClient {
public:
    // `pause` waits and returns false when the program is stopping.
    AcmeClient(WebFetch fetch, std::function<bool(int seconds)> pause, std::string directory, const SigningKey& account);

    // `accountUrl` is kept between runs so the same account is used again.
    Problem issue(const std::string& domain, const std::string& certificateRequest, const DnsProof& proof,
                  std::string& accountUrl, std::string& pemChain);

private:
    struct Answer { WebReply web; Problem problem; };
    Answer post(const std::string& url, const std::string& payload, const std::string& accountUrl);
    Problem openAccount(std::string& accountUrl);
    Problem prove(const std::string& authorizationUrl, const DnsProof& proof, const std::string& accountUrl);
    // Asks again until the state is no longer "pending" or "processing".
    Answer settle(const std::string& url, const std::string& accountUrl, std::string& state);

    WebFetch fetch_;
    std::function<bool(int)> pause_;
    std::string directory_;
    const SigningKey& account_;
    std::string jwk_, nonce_, newNonce_, newAccount_, newOrder_;
};

} // namespace tv::internet
