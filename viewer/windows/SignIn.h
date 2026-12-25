#pragma once
#include "HostClient.h"

namespace viewer {

// A key or code encrypted by Windows for the current user, as text for a file. It is tied to the address: openSecret()
// gives it back for that scheme, host and port only. Empty if Windows refused.
std::string protectSecret(const Address& address, std::wstring_view secret);
bool openSecret(const Address& address, const std::string& protectedSecret, std::wstring& secret);

// From an earlier login, both from protectSecret().
struct Saved {
    std::string protectedKey;
    std::string protectedCode; // kept by viewers up to 0.5.1; good for one key
};

struct SignIn {
    RemoteStatus status;
    std::string detail;
    std::string protectedKey; // the host gave this computer a new key: worth keeping whatever happens next
    bool keyRejected = false; // the host does not know the key this computer had
    std::string rejectedCode; // the saved code, if the host said it is wrong
};

// Asks the host for its status, with the saved key unless the client has one, and logs in if the host wants that: with
// what was typed, or if nothing was, with the saved code. A saved code is tried once and only where a code is asked
// for, never as a password. A typed password is not put in the result. typed is wiped before this returns.
HostClient::Result signIn(HostClient& client, std::wstring& typed, const Saved& saved, SignIn& out);

} // namespace viewer
