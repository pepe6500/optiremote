#pragma once
#include "../core/Address.h"
#include <windows.h>
#include <winhttp.h>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace viewer {

struct RemoteDisplay {
    std::string id, name;
    int width = 0, height = 0;
    double refreshRate = 0;
    bool primary = false;
};

struct RemoteStatus {
    std::string name;
    bool h265 = false;
    std::vector<RemoteDisplay> displays;
};

// Talks to a host's HTTP API exactly as its web page does, so every check the host makes on a browser applies here.
// What the host returns after a login stays in this object's memory and is gone with it. Calls block.
class HostClient {
public:
    explicit HostClient(Address address);
    const Address& address() const { return address_; }

    enum class Result { Ok, NeedCode, NeedPassword, PasswordNotSet, Wrong, Limited, Refused, Unreachable };
    // detail: what the host or Windows said, for the person to read. Never contains what was typed.
    Result status(RemoteStatus& out, std::string& detail);
    // secret is wiped before this returns.
    Result login(Result needed, std::wstring& secret, std::string& detail);
    Result offer(const std::string& json, std::string& sessionId, std::string& sdp, std::string& detail);
    void end(const std::string& sessionId);

    // The mark an internet host gives a device that has signed in with the password, 64 hex digits. It is no sign-in:
    // shown with the next password, it keeps other people's wrong guesses from holding this device up.
    const std::string& deviceMark() const { return deviceMark_; }
    void showDeviceMark(std::string mark) { if (deviceMark_.empty()) deviceMark_ = std::move(mark); }

private:
    struct Close {
        void operator()(void* h) const { WinHttpCloseHandle(h); }
    };
    using Handle = std::unique_ptr<void, Close>;
    struct Reply {
        int status = 0;
        int retryAfter = 0;
        std::string body;
        std::string error;
        std::string deviceMark;
    };
    Reply request(const wchar_t* method, const std::string& path, const std::string* body, const std::string& cookie = {});
    Result failure(const Reply& reply, std::string& detail) const;

    Address address_;
    Handle session_, connection_;
    std::string deviceMark_;
    bool markReceived_ = false; // WinHTTP has it among its own cookies then
};

std::string narrow(std::wstring_view s);
std::wstring widen(std::string_view s);
// Quotes and escapes text for a JSON document.
std::string jsonString(std::string_view text);

} // namespace viewer
