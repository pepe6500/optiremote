#pragma once
#include "../core/Address.h"
#include <windows.h>
#include <winhttp.h>
#include <atomic>
#include <map>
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
    bool speaker = false; // it can silence its own loudspeakers during a session
    std::vector<RemoteDisplay> displays;
};

// Talks to a host's HTTP API exactly as its web page does, so every check the host makes on a browser applies here.
// What the host returns after a login stays in this object's memory; only key() is meant to be kept. Calls block, one
// at a time.
class HostClient {
public:
    explicit HostClient(Address address);
    const Address& address() const { return address_; }

    // Paused: the host adds no new devices right now, because someone else is using it for a while.
    enum class Result { Ok, NeedCode, NeedPassword, PasswordNotSet, Wrong, Limited, Paused, Refused, Unreachable };
    // detail: what the host or Windows said, for the person to read. Never contains what was typed.
    Result status(RemoteStatus& out, std::string& detail);
    // secret is wiped before this returns.
    Result login(Result needed, std::wstring& secret, std::string& detail);
    Result offer(const std::string& json, std::string& sessionId, std::string& sdp, std::string& detail);
    void end(const std::string& sessionId);

    // Another one that is signed in as this one is now, for use at the same time. Gives up sooner.
    std::unique_ptr<HostClient> another() const;
    // For a session that goes on meanwhile. These return the HTTP status, 0 if the host was not reached.
    int offerSound(const std::string& sessionId, const std::string& sdp, std::string& answer);
    int changeStream(const std::string& sessionId, const std::string& json);
    int setSpeaker(const std::string& sessionId, bool on);
    // The host takes no more than this, in UTF-8.
    static constexpr size_t kMaxClipboard = 2 * 1024 * 1024;
    int clipboard(std::string& text);
    int setClipboard(const std::string& text);

    // What this computer shows a LAN mode host instead of a code: the host's cookie. Empty if there is none. A host up
    // to 0.5.1 hands out the code itself, and a newer one exchanges that for a key.
    const std::string& key() const;
    void setKey(std::string key);
    // The mark an internet host gives a device that has signed in with the password, 64 hex digits. It is no sign-in:
    // shown with the next password, it keeps other people's wrong guesses from holding this device up.
    const std::string& deviceMark() const;
    void showDeviceMark(std::string mark);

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
    };
    Reply request(const wchar_t* method, const std::string& path, const std::string* body);
    Result failure(const Reply& reply, std::string& detail) const;

    void keepCookies(HINTERNET request);
    const std::string& cookie(const char* name) const;

    Address address_;
    Handle session_, connection_;
    std::map<std::string, std::string> cookies_;
};

std::string narrow(std::wstring_view s);
std::wstring widen(std::string_view s);
// Quotes and escapes text for a JSON document.
std::string jsonString(std::string_view text);

} // namespace viewer
