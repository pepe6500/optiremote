#pragma once
#include "TailHTTP.h"
#include <memory>
#include <string>
#include <vector>

// The server side of TLS 1.2 and 1.3, done by Windows itself (Schannel), so Windows Update keeps it patched.
namespace tv::internet {

// A certificate and its private key, ready for new connections. A connection keeps the identity it
// started with, so putting another one in place does not disturb the ones already open.
class TlsIdentity {
public:
    struct State;
    // `chain` is DER, the server's own certificate first.
    static std::shared_ptr<TlsIdentity> create(const std::vector<std::string>& chain, const std::wstring& keyName,
                                               std::string& error);
    explicit TlsIdentity(std::unique_ptr<State> state);
    ~TlsIdentity();
    State& state() const { return *state_; }

private:
    std::unique_ptr<State> state_;
};

// Null when the other side did not finish the handshake in time or asked for something older than TLS 1.2.
std::unique_ptr<http::Tunnel> acceptTls(SOCKET socket, DWORD budgetMs, std::shared_ptr<TlsIdentity> identity);

// Schannel only sends intermediate certificates it finds in the Windows "Intermediate Certification
// Authorities" list. They are no trust anchors: a self-signed certificate is refused here.
// `chain` replaces the ones added before; an empty one takes them away.
bool shareIntermediates(const std::vector<std::string>& chain);

} // namespace tv::internet
