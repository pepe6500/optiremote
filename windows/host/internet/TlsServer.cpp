#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS
#include "TlsServer.h"
#include <winternl.h>
#include <security.h>
#include <schannel.h>
#include <wincrypt.h>
#include <algorithm>
#include <cstring>

namespace tv::internet {
namespace {
constexpr size_t kMaxHandshakeBytes = 64 * 1024;
constexpr size_t kMaxRecordBytes = 5 + 16384 + 2048;
constexpr wchar_t kOwnMark[] = L"OptiRemote internet access";

const BYTE* bytesOf(const std::string& s) { return reinterpret_cast<const BYTE*>(s.data()); }

bool waitedRecv(SOCKET socket, std::vector<char>& into, ULONGLONG deadline) {
    const ULONGLONG now = GetTickCount64();
    if (now >= deadline) return false;
    DWORD ms = DWORD(std::min<ULONGLONG>(30000, deadline - now));
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
    const size_t had = into.size();
    into.resize(had + 16384);
    const int n = recv(socket, into.data() + had, 16384, 0);
    into.resize(had + (n > 0 ? size_t(n) : 0));
    return n > 0;
}

bool sendAll(SOCKET socket, const char* data, size_t size, ULONGLONG deadline) {
    while (size) {
        if (deadline) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) return false;
            DWORD ms = DWORD(std::min<ULONGLONG>(30000, deadline - now));
            setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
        }
        const int n = send(socket, data, int(std::min<size_t>(size, 65536)), 0);
        if (n <= 0) return false;
        data += n;
        size -= size_t(n);
    }
    return true;
}
} // namespace

struct TlsIdentity::State {
    HCERTSTORE store = nullptr;
    PCCERT_CONTEXT certificate = nullptr;
    CredHandle credentials{};
    bool ready = false;
    ~State() {
        if (ready) FreeCredentialsHandle(&credentials);
        if (certificate) CertFreeCertificateContext(certificate);
        if (store) CertCloseStore(store, 0);
    }
};
TlsIdentity::TlsIdentity(std::unique_ptr<State> state) : state_(std::move(state)) {}
TlsIdentity::~TlsIdentity() = default;

std::shared_ptr<TlsIdentity> TlsIdentity::create(const std::vector<std::string>& chain, const std::wstring& keyName,
                                                 std::string& error) {
    auto fail = [&](const char* what) {
        error = std::string(what) + " (" + std::to_string(GetLastError()) + ")";
        return nullptr;
    };
    if (chain.empty()) return fail("No certificate");
    auto s = std::make_unique<State>();
    s->store = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
    if (!s->store || !CertAddEncodedCertificateToStore(s->store, X509_ASN_ENCODING, bytesOf(chain.front()),
                                                       DWORD(chain.front().size()), CERT_STORE_ADD_ALWAYS,
                                                       &s->certificate)) return fail("Unreadable certificate");
    CRYPT_KEY_PROV_INFO key{};
    key.pwszContainerName = const_cast<LPWSTR>(keyName.c_str());
    key.pwszProvName = const_cast<LPWSTR>(MS_KEY_STORAGE_PROVIDER);
    key.dwFlags = CRYPT_SILENT;
    if (!CertSetCertificateContextProperty(s->certificate, CERT_KEY_PROV_INFO_PROP_ID, 0, &key))
        return fail("Could not attach the private key");
    HCRYPTPROV_OR_NCRYPT_KEY_HANDLE handle = 0;
    DWORD spec = 0;
    BOOL release = FALSE;
    if (!CryptAcquireCertificatePrivateKey(s->certificate,
                                           CRYPT_ACQUIRE_ONLY_NCRYPT_KEY_FLAG | CRYPT_ACQUIRE_COMPARE_KEY_FLAG |
                                               CRYPT_ACQUIRE_SILENT_FLAG,
                                           nullptr, &handle, &spec, &release))
        return fail("The private key does not belong to the certificate");
    if (release) NCryptFreeObject(handle);

    // In TLS 1.2 only ECDHE with AES-GCM stays. A recorded RSA key exchange could be read later with the private key,
    // and CBC has had one padding attack after another. TLS 1.3 has neither.
    auto named = [](const wchar_t* text) {
        const auto bytes = USHORT(wcslen(text) * sizeof(wchar_t));
        return UNICODE_STRING{bytes, USHORT(bytes + sizeof(wchar_t)), const_cast<wchar_t*>(text)};
    };
    UNICODE_STRING cbc = named(BCRYPT_CHAIN_MODE_CBC);
    CRYPTO_SETTINGS off[] = {
        {TlsParametersCngAlgUsageKeyExchange, named(BCRYPT_RSA_ALGORITHM)},
        {TlsParametersCngAlgUsageKeyExchange, named(BCRYPT_DH_ALGORITHM)},
        {TlsParametersCngAlgUsageCipher, named(BCRYPT_AES_ALGORITHM), 1, &cbc},
        {TlsParametersCngAlgUsageCipher, named(BCRYPT_3DES_ALGORITHM)},
        {TlsParametersCngAlgUsageCipher, named(BCRYPT_RC4_ALGORITHM)},
    };
    TLS_PARAMETERS versions{};
    versions.grbitDisabledProtocols = ~DWORD(SP_PROT_TLS1_2_SERVER | SP_PROT_TLS1_3_SERVER);
    versions.cDisabledCrypto = ARRAYSIZE(off);
    versions.pDisabledCrypto = off;
    SCH_CREDENTIALS wanted{};
    wanted.dwVersion = SCH_CREDENTIALS_VERSION;
    wanted.cCreds = 1;
    wanted.paCred = &s->certificate;
    wanted.dwFlags = SCH_USE_STRONG_CRYPTO | SCH_CRED_NO_SYSTEM_MAPPER;
    wanted.cTlsParameters = 1;
    wanted.pTlsParameters = &versions;
    TimeStamp expiry;
    // Windows 10 before 1809 does not know SCH_CREDENTIALS. Its older form cannot turn CBC off, so it is not used.
    const SECURITY_STATUS status = AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_INBOUND,
                                                       nullptr, &wanted, nullptr, nullptr, &s->credentials, &expiry);
    if (status != SEC_E_OK) {
        SetLastError(DWORD(status));
        return fail("Windows did not accept the certificate");
    }
    s->ready = true;
    return std::make_shared<TlsIdentity>(std::move(s));
}

namespace {
class SchannelTunnel : public http::Tunnel {
public:
    SchannelTunnel(SOCKET socket, std::shared_ptr<TlsIdentity> identity)
        : socket_(socket), identity_(std::move(identity)) {}
    ~SchannelTunnel() override { if (open_) DeleteSecurityContext(&context_); }

    bool handshake(DWORD budgetMs) {
        const ULONGLONG deadline = GetTickCount64() + budgetMs;
        size_t taken = 0;
        for (;;) {
            const size_t before = cipher_.size();
            if (!waitedRecv(socket_, cipher_, deadline)) return false;
            taken += cipher_.size() - before;
            if (taken > kMaxHandshakeBytes) return false;
            const SECURITY_STATUS status = step(deadline);
            if (status == SEC_E_OK) break;
            if (status != SEC_I_CONTINUE_NEEDED && status != SEC_E_INCOMPLETE_MESSAGE) return false;
        }
        SecPkgContext_ConnectionInfo info{};
        if (QueryContextAttributesW(&context_, SECPKG_ATTR_CONNECTION_INFO, &info) != SEC_E_OK ||
            QueryContextAttributesW(&context_, SECPKG_ATTR_STREAM_SIZES, &sizes_) != SEC_E_OK) return false;
        modern_ = info.dwProtocol == SP_PROT_TLS1_3_SERVER;
        return modern_ || info.dwProtocol == SP_PROT_TLS1_2_SERVER;
    }

    int read(char* out, int size, DWORD budgetMs) override {
        const ULONGLONG deadline = GetTickCount64() + budgetMs;
        while (plainAt_ == plain_.size()) {
            plain_.clear();
            plainAt_ = 0;
            const SECURITY_STATUS status = cipher_.empty() ? SEC_E_INCOMPLETE_MESSAGE : decrypt(deadline);
            if (status == SEC_E_OK) {
                if (GetTickCount64() >= deadline && plain_.empty()) return 0;
                continue;
            }
            if (status != SEC_E_INCOMPLETE_MESSAGE) return 0;
            if (cipher_.size() > kMaxRecordBytes * 2 || !waitedRecv(socket_, cipher_, deadline)) return 0;
        }
        const size_t n = std::min(size_t(size), plain_.size() - plainAt_);
        memcpy(out, plain_.data() + plainAt_, n);
        plainAt_ += n;
        return int(n);
    }

    bool write(const char* data, size_t size, ULONGLONG deadline) override {
        while (size) {
            const size_t n = std::min<size_t>(size, sizes_.cbMaximumMessage);
            record_.resize(sizes_.cbHeader + n + sizes_.cbTrailer);
            memcpy(record_.data() + sizes_.cbHeader, data, n);
            SecBuffer parts[4] = {{sizes_.cbHeader, SECBUFFER_STREAM_HEADER, record_.data()},
                                  {ULONG(n), SECBUFFER_DATA, record_.data() + sizes_.cbHeader},
                                  {sizes_.cbTrailer, SECBUFFER_STREAM_TRAILER, record_.data() + sizes_.cbHeader + n},
                                  {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc message{SECBUFFER_VERSION, 4, parts};
            if (EncryptMessage(&context_, 0, &message, 0) != SEC_E_OK ||
                !sendAll(socket_, record_.data(), parts[0].cbBuffer + parts[1].cbBuffer + parts[2].cbBuffer, deadline))
                return false;
            data += n;
            size -= n;
        }
        return true;
    }

    void finish() override {
        DWORD shutdownToken = SCHANNEL_SHUTDOWN;
        SecBuffer token{sizeof(shutdownToken), SECBUFFER_TOKEN, &shutdownToken};
        SecBufferDesc control{SECBUFFER_VERSION, 1, &token};
        if (ApplyControlToken(&context_, &control) != SEC_E_OK) return;
        cipher_.clear();
        step(GetTickCount64() + 1000);
    }

private:
    // Hands what has arrived to Schannel and sends its answers. A message can end in the middle of what arrived; the
    // rest goes in before waiting for more. In a loop, because a client can cut its messages into thousands of pieces.
    SECURITY_STATUS step(ULONGLONG deadline) {
        for (;;) {
            const size_t before = cipher_.size();
            const SECURITY_STATUS status = stepOnce(deadline);
            if (status != SEC_I_CONTINUE_NEEDED || cipher_.empty()) return status;
            if (cipher_.size() >= before) return SEC_E_INTERNAL_ERROR;
        }
    }
    SECURITY_STATUS stepOnce(ULONGLONG deadline) {
        SecBuffer in[2] = {{ULONG(cipher_.size()), SECBUFFER_TOKEN, cipher_.data()}, {0, SECBUFFER_EMPTY, nullptr}};
        SecBuffer out[2] = {{0, SECBUFFER_TOKEN, nullptr}, {0, SECBUFFER_ALERT, nullptr}};
        SecBufferDesc input{SECBUFFER_VERSION, 2, in}, output{SECBUFFER_VERSION, 2, out};
        constexpr ULONG flags = ASC_REQ_STREAM | ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_CONFIDENTIALITY |
                                ASC_REQ_REPLAY_DETECT | ASC_REQ_SEQUENCE_DETECT | ASC_REQ_EXTENDED_ERROR;
        ULONG got = 0;
        TimeStamp expiry;
        const SECURITY_STATUS status =
            AcceptSecurityContext(&identity_->state().credentials, open_ ? &context_ : nullptr, &input, flags, 0,
                                  &context_, &output, &got, &expiry);
        if (!FAILED(status)) open_ = true;
        bool sent = true;
        for (auto& part : out) {
            if (part.pvBuffer && part.cbBuffer)
                sent = sendAll(socket_, static_cast<char*>(part.pvBuffer), part.cbBuffer, deadline) && sent;
            if (part.pvBuffer) FreeContextBuffer(part.pvBuffer);
        }
        if (status == SEC_E_INCOMPLETE_MESSAGE) return status;
        if (in[1].BufferType == SECBUFFER_EXTRA && in[1].cbBuffer <= cipher_.size())
            cipher_.erase(cipher_.begin(), cipher_.end() - in[1].cbBuffer);
        else
            cipher_.clear();
        return sent ? status : SEC_E_INTERNAL_ERROR;
    }

    SECURITY_STATUS decrypt(ULONGLONG deadline) {
        SecBuffer parts[4] = {{ULONG(cipher_.size()), SECBUFFER_DATA, cipher_.data()},
                              {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}};
        SecBufferDesc message{SECBUFFER_VERSION, 4, parts};
        const SECURITY_STATUS status = DecryptMessage(&context_, &message, 0, nullptr);
        if (status == SEC_E_INCOMPLETE_MESSAGE) return status;
        std::vector<char> rest;
        for (const auto& part : parts) {
            if (part.BufferType == SECBUFFER_DATA && status == SEC_E_OK) {
                const char* data = static_cast<const char*>(part.pvBuffer);
                plain_.assign(data, data + part.cbBuffer);
            } else if (part.BufferType == SECBUFFER_EXTRA) {
                const char* data = static_cast<const char*>(part.pvBuffer);
                rest.assign(data, data + part.cbBuffer);
            }
        }
        cipher_.swap(rest);
        if (status != SEC_I_RENEGOTIATE) return status;
        // TLS 1.3 reports key updates this way. In TLS 1.2 it is the other side asking to start over.
        if (!modern_ || cipher_.empty()) return SEC_E_UNSUPPORTED_FUNCTION;
        const SECURITY_STATUS next = step(deadline);
        return next == SEC_E_INCOMPLETE_MESSAGE || next == SEC_I_CONTINUE_NEEDED ? SEC_E_INCOMPLETE_MESSAGE : next;
    }

    SOCKET socket_;
    std::shared_ptr<TlsIdentity> identity_;
    CtxtHandle context_{};
    SecPkgContext_StreamSizes sizes_{};
    std::vector<char> cipher_, plain_, record_;
    size_t plainAt_ = 0;
    bool open_ = false;
    bool modern_ = false;
};
} // namespace

std::unique_ptr<http::Tunnel> acceptTls(SOCKET socket, DWORD budgetMs, std::shared_ptr<TlsIdentity> identity) {
    if (!identity) return nullptr;
    auto tunnel = std::make_unique<SchannelTunnel>(socket, std::move(identity));
    if (!tunnel->handshake(budgetMs)) return nullptr;
    return tunnel;
}

namespace {
bool putIntermediates(HCERTSTORE store, const std::vector<std::string>& chain) {
    std::vector<PCCERT_CONTEXT> old;
    for (PCCERT_CONTEXT it = nullptr; (it = CertEnumCertificatesInStore(store, it));) {
        wchar_t name[64]{};
        DWORD size = sizeof(name);
        if (CertGetCertificateContextProperty(it, CERT_FRIENDLY_NAME_PROP_ID, name, &size) && !wcscmp(name, kOwnMark))
            old.push_back(CertDuplicateCertificateContext(it));
    }
    bool ok = true;
    for (size_t i = 1; i < chain.size(); ++i) {
        PCCERT_CONTEXT cert = CertCreateCertificateContext(X509_ASN_ENCODING, bytesOf(chain[i]), DWORD(chain[i].size()));
        if (!cert) { ok = false; continue; }
        const bool selfSigned = CertCompareCertificateName(X509_ASN_ENCODING, &cert->pCertInfo->Issuer, &cert->pCertInfo->Subject);
        const auto same = std::find_if(old.begin(), old.end(), [&](PCCERT_CONTEXT o) {
            return o->cbCertEncoded == cert->cbCertEncoded && !memcmp(o->pbCertEncoded, cert->pbCertEncoded, o->cbCertEncoded);
        });
        if (same != old.end()) {
            CertFreeCertificateContext(*same);
            old.erase(same);
        } else if (!selfSigned) {
            CRYPT_DATA_BLOB mark{sizeof(kOwnMark), reinterpret_cast<BYTE*>(const_cast<wchar_t*>(kOwnMark))};
            // Setting the mark first keeps certificates that were already there unmarked, so they are never removed.
            CertSetCertificateContextProperty(cert, CERT_FRIENDLY_NAME_PROP_ID, 0, &mark);
            if (!CertAddCertificateContextToStore(store, cert, CERT_STORE_ADD_NEW, nullptr) &&
                GetLastError() != DWORD(CRYPT_E_EXISTS)) ok = false;
        }
        CertFreeCertificateContext(cert);
    }
    for (auto* cert : old) ok = CertDeleteCertificateFromStore(cert) && ok;
    CertCloseStore(store, 0);
    return ok;
}
} // namespace

bool shareIntermediates(const std::vector<std::string>& chain) {
    // A service writes to the computer's list. Without administrator rights the account's own list has to do.
    bool opened = false, ok = true;
    for (DWORD where : {CERT_SYSTEM_STORE_LOCAL_MACHINE, CERT_SYSTEM_STORE_CURRENT_USER}) {
        const HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, where, L"CA");
        if (!store) continue;
        opened = true;
        ok = putIntermediates(store, chain) && ok;
        if (!chain.empty()) break;
    }
    return opened && ok;
}
} // namespace tv::internet
