#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Keys and secrets for internet access. Private keys are created inside the Windows key store of the
// account this program runs as and cannot be read out; everything else is sealed with DPAPI for it.
namespace tv::internet {

std::string base64(std::string_view bytes);
std::string base64Url(std::string_view bytes);
bool fromBase64(std::string_view text, std::string& bytes);
std::string sha256(std::string_view bytes);
std::string toHex(std::string_view bytes);
// 256 random bits as 64 hex digits. Empty when Windows has none to give.
std::string randomHex();

// Sealed text is base64. Only the same Windows account can open it.
std::string seal(std::string_view secret);
bool unseal(std::string_view sealed, std::string& secret);

class SigningKey {
public:
    enum class Kind { P256, Rsa2048 };
    SigningKey() = default;
    SigningKey(SigningKey&& other) noexcept;
    SigningKey& operator=(SigningKey&& other) noexcept;
    SigningKey(const SigningKey&) = delete;
    SigningKey& operator=(const SigningKey&) = delete;
    ~SigningKey();

    static SigningKey open(const std::wstring& name);
    // Replaces a key of the same name.
    static SigningKey create(const std::wstring& name, Kind kind);
    static void remove(const std::wstring& name);

    explicit operator bool() const { return key_ != 0; }
    uintptr_t handle() const { return key_; }

    // For P-256 keys: the public half as a JSON Web Key, and an ES256 signature over `text`.
    std::string publicJwk() const;
    std::string signEs256(std::string_view text) const;

    // A certificate request (DER) for one host name.
    std::string certificateRequest(const std::string& domain) const;

private:
    uintptr_t key_ = 0;
};

struct CertificateFacts {
    int64_t notBefore = 0;   // Unix seconds
    int64_t notAfter = 0;
    std::vector<std::string> names;
    bool covers(std::string_view domain) const;
};
// Splits a PEM chain into DER certificates, the server's own first. Empty when any part is unreadable.
std::vector<std::string> readPemChain(std::string_view pem);
bool readCertificate(const std::string& der, CertificateFacts& facts);

} // namespace tv::internet
