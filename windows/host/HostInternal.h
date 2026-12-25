#pragma once
#include "DirectNetwork.h"
#include "rtc/Session.h"
#include "Tailnet.h"
#include "transfer/Transfer.h"
#include "updater/Updater.h"
#include "TailHTTP.h"
#include "SmallContainers.h"
#include "PasswordAuth.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace tv::internet { class Gate; }
namespace tv::host_detail {
using Req = http::Request;
using Res = http::Response;
struct Active { std::string owner, hostIP, clientId; bool direct = false; std::shared_ptr<Session> session; bool internet = false; };
using SessionMap = tv::FlatMap<std::string, Active>;
struct AuthFailures {
    tv::FlatMap<std::string, std::vector<std::chrono::steady_clock::time_point>> byPeer;
    void clear() {
        byPeer.clear();
    }
};
struct HostState {
    bool test = false;
    bool physicalModes = false;
    int port = 0;
    std::string localHost;
    std::string localKey;
    std::wstring web;
    std::mutex mutex;
    std::mutex displayModeMutex;
    Tailnet net;
    DirectConfig directCfg;
    std::string directError;
    std::string lastSessionError;
    std::string lastSessionErrorCode;
    uint64_t lastSessionErrorAtMs = 0;
    std::string lastVddInstallError;
    AuthFailures authFailures;
    // Remote password (Tailscale mode). Guarded by `mutex`, except the KDF itself.
    std::string passwordVerifier;
    pwa_sessions_t passwordSessions{};
    AuthFailures passwordFailures;
    std::mutex passwordKdfMutex;
    // Set while internet access is looked after. The first returns why this password (empty: none) will not do.
    std::function<std::string(std::string_view password)> passwordObjection;
    std::function<void(const std::string& verifier, std::string_view password)> passwordReplaced;
    Rtc rtc;
    Transfer transfer;
    updater::RemoteManager updaterMgr;
    SessionMap sessions;
    bool restorePending = false;
    std::optional<std::chrono::steady_clock::time_point> idleSince;
    std::function<bool(const Req&)> local;
    std::function<bool(int, int)> tailscaleProxyVerifier;
    std::function<std::vector<Display>()> available;

    explicit HostState(std::wstring transferDir = {}) : transfer(std::move(transferDir)) {}
};
struct ProgressiveDiscovery {
    std::mutex mu;
    std::condition_variable cv;
    bool running = false;
    bool finished = false;
    std::vector<TailnetPeer> partial;
    std::thread worker;
};
struct PeerNetworkInfo {
    std::string peerId;
    std::string networkPath;
};
inline PeerNetworkInfo lookupPeerNetworkInfo(const std::vector<TailnetPeer>& peers, std::string_view owner) {
    PeerNetworkInfo out;
    for (const auto& peer : peers) {
        for (const auto& ip : peer.ips) {
            if (ip == owner) {
                out.peerId = peer.id;
                if (!peer.curAddr.empty()) out.networkPath = "direct";
                else if (!peer.relay.empty()) out.networkPath = "relay:" + peer.relay;
                return out;
            }
        }
    }
    return out;
}
inline void recordSessionDiagLocked(HostState& state, const SessionDiag& d) {
    if (!d.error.empty()) {
        state.lastSessionError = d.error;
        state.lastSessionErrorCode = d.errorCode;
        state.lastSessionErrorAtMs = GetTickCount64();
    } else if (d.connectedAtMs > state.lastSessionErrorAtMs) {
        state.lastSessionError.clear();
        state.lastSessionErrorCode.clear();
    }
}
void reply(Res& res, const MutJsonDoc& body, int status = 200);
void replyEmpty(Res& res, int status = 200);
void replyError(Res& res, std::string_view msg, int status = 400);
void writeUpdateStatus(MutJsonVal out, const updater::RemoteSnapshot& s);
JsonDoc parseBody(const std::string& text);
std::string peerIP(const Req& req);
std::string directPeerIP(const Req& req);
bool isDirectCookieValid(const Req& req, const std::string& token);
void registerTailnetAuth(http::Server& server, HostState& state);
// True for this PC itself, or for a tailnet device that has entered the remote password.
bool passwordSatisfied(HostState& state, const Req& r);
bool passwordSatisfiedLocked(HostState& state, const Req& r);
void registerPasswordRoutes(http::Server& server, HostState& state, bool persist);
std::string loadPasswordVerifier();
bool savePasswordVerifier(const std::string& verifier, std::string* err = nullptr);
// Puts a new verifier (empty: none) in place and signs out everyone who used the old password.
bool replacePassword(HostState& state, const std::string& verifier, std::string_view password, bool persist, std::string* err);
void registerDirectAuth(http::Server& srv, HostState& state);
void expireAuthFailures(HostState& state);
// `gate` is set on the internet listener only. There it decides whose request it is, in place of codes and addresses.
void registerSessionRoutes(http::Server& srv, bool isDirect, HostState& state, const internet::Gate* gate = nullptr);
void registerCommonRoutes(http::Server& srv, bool isDirect, HostState& state, const internet::Gate* gate = nullptr);
// Takes out the sessions that are over, for the caller to let go of without the mutex. An internet session is over
// when `keepsSignIn` says so for its owner. Empty: nobody is asked.
std::vector<std::shared_ptr<Session>> takeEndedSessionsLocked(HostState& state, const std::function<bool(const std::string& owner)>& keepsSignIn);
void registerPeersRoute(http::Server& server, HostState& state, ProgressiveDiscovery& progDisc,
                        std::atomic<bool>& quitting, std::function<void()> onLocalRequest = {});
} // namespace tv::host_detail
