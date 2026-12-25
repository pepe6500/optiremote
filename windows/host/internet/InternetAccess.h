#pragma once
#include "Acme.h"
#include "DnsProvider.h"
#include "HostInternal.h"
#include "InternetGate.h"
#include "TlsServer.h"
#include <condition_variable>
#include <thread>

// Reaching this PC at an ordinary https address, straight through the home router and without Tailscale.
// Looks after the certificate, the address behind the name, and the listener itself.
namespace tv::internet {

inline constexpr uint16_t kUdpPorts = 4;   // One per open session

struct AccessSettings {
    bool enabled = false;
    ProviderKind provider = ProviderKind::DuckDns;
    std::string domain;
    std::string sealedToken;
    uint16_t outsidePort = 443, insidePort = 7445, firstUdpPort = 7446;
    bool termsAccepted = false;
    std::string checkedPassword;   // Hash of the password verifier that was seen to be long enough
    std::string accountUrl;
    std::string certificate;       // PEM, the server's own first
    int keySlot = 0;               // Which of the two private keys belongs to the certificate
    RecordMemory record;
    std::string address;           // What the name was last pointed at
    int failures = 0;              // Failed certificate attempts in a row
    int64_t nextAttempt = 0;
    std::vector<int64_t> attempts; // Within the last hour
    std::vector<KnownDevice> devices;

    static AccessSettings read(JsonVal root);
    void write(MutJsonVal root) const;
    std::string hostHeader() const {
        return outsidePort == 443 ? domain : domain + ":" + std::to_string(outsidePort);
    }
};

// Everything that touches the world outside this process, so that tests can stand in for it.
struct AccessDeps {
    std::function<JsonDoc()> load;
    std::function<bool(const std::function<void(MutJsonVal)>&, std::string*)> update;
    std::function<WebReply(const WebCall&, const std::function<bool()>&)> fetch;
    TxtLookup lookup;
    std::function<int64_t()> now;              // Unix seconds
    std::function<bool()> firewall;            // Brings the Windows Firewall in line with the saved settings
    std::function<bool(const std::vector<std::string>&)> shareIntermediates;
    std::string directory = kLetsEncrypt;
    std::string bindAddress = "0.0.0.0";
    std::wstring keyPrefix = L"OptiRemote internet access";
    int dnsPollSeconds = 5, dnsWaitSeconds = 240, dnsBlindSeconds = 60;
    bool persistPassword = true;
};
AccessDeps depsForThisPc();

// For uninstalling: takes away the private keys of the account this runs as, the intermediate certificates we added,
// and the saved settings with the token in them. What is at the DNS provider stays.
void forgetInternetAccess(const AccessDeps& deps);

class Access {
public:
    Access(host_detail::HostState& state, AccessDeps deps);
    ~Access();
    void registerRoutes(http::Server& localServer);
    void start();
    void stop();
    // False when the sign-in behind a session has run out or was ended.
    bool keepsSignIn(const std::string& callerId) { return gate_.keepsSignIn(callerId); }

private:
    void run();
    int64_t work();
    bool followAddress(const AccessSettings& s, DnsProvider& provider, uint64_t generation);
    void renewCertificate(const AccessSettings& s, DnsProvider& provider, uint64_t generation);
    Problem showProof(const AccessSettings& s, DnsProvider& provider, const std::string& text, uint64_t generation);
    bool openListener(const AccessSettings& s, uint64_t generation);
    void closeListener();
    void endSessions();
    // Closes the listener and sees out everyone who came in through it, a temporary-share guest too.
    void closeDoor();
    void forgetDevices();
    bool pause(int seconds, uint64_t generation);
    bool current(uint64_t generation) const;
    // Changes the settings in memory and on disk. Nothing changes when they cannot be saved.
    bool commit(const std::function<void(AccessSettings&)>& change, std::string* error = nullptr);
    std::wstring keyName(const wchar_t* which) const { return deps_.keyPrefix + L" " + which; }
    std::wstring certificateKey(int slot) const { return keyName(slot ? L"certificate B" : L"certificate A"); }
    void answerStatus(host_detail::Res& res);
    void change(const host_detail::Req& r, host_detail::Res& res);

    host_detail::HostState& state_;
    AccessDeps deps_;
    Gate gate_;

    mutable std::mutex mutex_;       // Guards everything down to wake_. Taken after state_.mutex, never before.
    AccessSettings settings_;
    uint64_t generation_ = 0;        // Goes up when someone changes the settings; work begun before is dropped
    std::string step_, notice_;
    Problem addressProblem_, certificateProblem_, listenerProblem_, passwordProblem_;
    bool firewallFailed_ = false, listening_ = false;
    int64_t addressDue_ = 0, addressChecked_ = 0, fullCheckDue_ = 0, notAfter_ = 0, renewAt_ = 0;
    std::condition_variable wake_;
    std::atomic<bool> stopping_{false};

    std::mutex changeMutex_;         // One settings change at a time
    std::mutex listenerMutex_;       // Guards the listener. Never taken while holding mutex_ or state_.mutex.
    std::unique_ptr<http::Server> server_;
    std::thread serverThread_;
    std::string servedCertificate_;
    std::string servedHost_;
    uint16_t servedPort_ = 0;
    std::mutex identityMutex_;
    std::shared_ptr<TlsIdentity> identity_;
    std::thread worker_;
};

} // namespace tv::internet
