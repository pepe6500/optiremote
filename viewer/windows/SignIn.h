#pragma once
#include "HostClient.h"

namespace viewer {

// A code encrypted by Windows for the current user, as text for a file. It is tied to the address: openCode() gives
// it back for that scheme, host and port only. Empty if Windows refused.
std::string protectCode(const Address& address, std::wstring_view code);
bool openCode(const Address& address, const std::string& protectedCode, std::wstring& code);

struct SignIn {
    RemoteStatus status;
    std::string detail;
    std::string protectedCode; // the code that was typed, once the host has accepted it
    std::string rejectedCode;  // the saved code, if the host said it is wrong
};

// Asks the host for its status and logs in if it wants that: with what was typed, or if nothing was, with the saved
// code. A saved code is tried once and only where a code is asked for, never as a password. A typed password is not
// put in the result. typed is wiped before this returns.
HostClient::Result signIn(HostClient& client, std::wstring& typed, const std::string& savedCode, SignIn& out);

} // namespace viewer
