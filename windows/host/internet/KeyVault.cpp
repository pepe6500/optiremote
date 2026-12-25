#include "KeyVault.h"
#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <ncrypt.h>
#include <wincrypt.h>
#include <utility>

namespace tv::internet {
namespace {
BYTE* bytesOf(std::string_view s) { return reinterpret_cast<BYTE*>(const_cast<char*>(s.data())); }

NCRYPT_PROV_HANDLE openProvider() {
    NCRYPT_PROV_HANDLE provider = 0;
    return NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) == ERROR_SUCCESS ? provider : 0;
}

bool encode(LPCSTR type, const void* value, std::string& out) {
    DWORD size = 0;
    if (!CryptEncodeObjectEx(X509_ASN_ENCODING, type, value, 0, nullptr, nullptr, &size)) return false;
    out.resize(size);
    if (!CryptEncodeObjectEx(X509_ASN_ENCODING, type, value, 0, nullptr, out.data(), &size)) return false;
    out.resize(size);
    return true;
}

int64_t unixTime(const FILETIME& t) {
    ULARGE_INTEGER v{{t.dwLowDateTime, t.dwHighDateTime}};
    return static_cast<int64_t>(v.QuadPart / 10'000'000ull) - 11'644'473'600ll;
}
} // namespace

std::string base64(std::string_view bytes) {
    if (bytes.empty()) return {};
    DWORD size = 0;
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (!CryptBinaryToStringA(bytesOf(bytes), DWORD(bytes.size()), flags, nullptr, &size)) return {};
    std::string out(size, '\0');
    if (!CryptBinaryToStringA(bytesOf(bytes), DWORD(bytes.size()), flags, out.data(), &size)) return {};
    out.resize(size);
    return out;
}

std::string base64Url(std::string_view bytes) {
    std::string out = base64(bytes);
    while (!out.empty() && out.back() == '=') out.pop_back();
    for (auto& c : out) c = c == '+' ? '-' : c == '/' ? '_' : c;
    return out;
}

bool fromBase64(std::string_view text, std::string& bytes) {
    bytes.clear();
    if (text.empty()) return false;
    DWORD size = 0;
    if (!CryptStringToBinaryA(text.data(), DWORD(text.size()), CRYPT_STRING_BASE64, nullptr, &size, nullptr, nullptr))
        return false;
    bytes.resize(size);
    if (!CryptStringToBinaryA(text.data(), DWORD(text.size()), CRYPT_STRING_BASE64,
                              reinterpret_cast<BYTE*>(bytes.data()), &size, nullptr, nullptr)) return false;
    bytes.resize(size);
    return true;
}

std::string sha256(std::string_view bytes) {
    std::string out(32, '\0');
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytesOf(bytes), ULONG(bytes.size()),
                   reinterpret_cast<PUCHAR>(out.data()), ULONG(out.size())) != 0) return {};
    return out;
}

std::string toHex(std::string_view bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (unsigned char c : bytes) {
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}

std::string randomHex() {
    char bytes[32];
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(bytes), sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    return toHex({bytes, sizeof(bytes)});
}

std::string seal(std::string_view secret) {
    if (secret.empty()) return {};
    DATA_BLOB in{DWORD(secret.size()), bytesOf(secret)}, out{};
    if (!CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string text = base64({reinterpret_cast<char*>(out.pbData), out.cbData});
    LocalFree(out.pbData);
    return text;
}

bool unseal(std::string_view sealed, std::string& secret) {
    secret.clear();
    std::string raw;
    if (!fromBase64(sealed, raw)) return false;
    DATA_BLOB in{DWORD(raw.size()), bytesOf(raw)}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    secret.assign(reinterpret_cast<char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return true;
}

SigningKey::SigningKey(SigningKey&& other) noexcept : key_(std::exchange(other.key_, 0)) {}
SigningKey& SigningKey::operator=(SigningKey&& other) noexcept {
    if (this != &other) {
        if (key_) NCryptFreeObject(key_);
        key_ = std::exchange(other.key_, 0);
    }
    return *this;
}
SigningKey::~SigningKey() { if (key_) NCryptFreeObject(key_); }

SigningKey SigningKey::open(const std::wstring& name) {
    SigningKey out;
    auto provider = openProvider();
    if (!provider) return out;
    NCRYPT_KEY_HANDLE key = 0;
    if (NCryptOpenKey(provider, &key, name.c_str(), 0, NCRYPT_SILENT_FLAG) == ERROR_SUCCESS) out.key_ = key;
    NCryptFreeObject(provider);
    return out;
}

SigningKey SigningKey::create(const std::wstring& name, Kind kind) {
    SigningKey out;
    auto provider = openProvider();
    if (!provider) return out;
    NCRYPT_KEY_HANDLE key = 0;
    const bool rsa = kind == Kind::Rsa2048;
    if (NCryptCreatePersistedKey(provider, &key, rsa ? NCRYPT_RSA_ALGORITHM : NCRYPT_ECDSA_P256_ALGORITHM,
                                 name.c_str(), 0, NCRYPT_OVERWRITE_KEY_FLAG) == ERROR_SUCCESS) {
        DWORD bits = 2048;
        DWORD exportable = 0;
        const bool ok =
            (!rsa || NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, reinterpret_cast<PBYTE>(&bits), sizeof(bits), 0) ==
                         ERROR_SUCCESS) &&
            NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, reinterpret_cast<PBYTE>(&exportable),
                              sizeof(exportable), NCRYPT_PERSIST_FLAG) == ERROR_SUCCESS &&
            NCryptFinalizeKey(key, NCRYPT_SILENT_FLAG) == ERROR_SUCCESS;
        if (ok) out.key_ = key;
        else NCryptFreeObject(key);
    }
    NCryptFreeObject(provider);
    return out;
}

void SigningKey::remove(const std::wstring& name) {
    auto key = open(name);
    if (!key) return;
    // NCryptDeleteKey frees the handle when it succeeds.
    if (NCryptDeleteKey(key.key_, NCRYPT_SILENT_FLAG) == ERROR_SUCCESS) key.key_ = 0;
}

std::string SigningKey::publicJwk() const {
    BYTE blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64];
    DWORD size = 0;
    if (!key_ || NCryptExportKey(key_, 0, BCRYPT_ECCPUBLIC_BLOB, nullptr, blob, sizeof(blob), &size, 0) != ERROR_SUCCESS ||
        size != sizeof(blob)) return {};
    const char* xy = reinterpret_cast<const char*>(blob + sizeof(BCRYPT_ECCKEY_BLOB));
    // RFC 7638 hashes exactly this text, so the member order and the lack of spaces matter.
    return "{\"crv\":\"P-256\",\"kty\":\"EC\",\"x\":\"" + base64Url({xy, 32}) + "\",\"y\":\"" + base64Url({xy + 32, 32}) + "\"}";
}

std::string SigningKey::signEs256(std::string_view text) const {
    std::string digest = sha256(text), signature(64, '\0');
    DWORD size = 0;
    if (!key_ || digest.empty() ||
        NCryptSignHash(key_, nullptr, bytesOf(digest), DWORD(digest.size()), reinterpret_cast<PBYTE>(signature.data()),
                       DWORD(signature.size()), &size, NCRYPT_SILENT_FLAG) != ERROR_SUCCESS || size != 64) return {};
    return signature;
}

std::string SigningKey::certificateRequest(const std::string& domain) const {
    if (!key_ || domain.empty()) return {};
    std::wstring wide(domain.begin(), domain.end());
    CERT_ALT_NAME_ENTRY entry{};
    entry.dwAltNameChoice = CERT_ALT_NAME_DNS_NAME;
    entry.pwszDNSName = wide.data();
    CERT_ALT_NAME_INFO names{1, &entry};
    std::string encodedNames, encodedExtensions, encodedSubject;
    if (!encode(X509_ALTERNATE_NAME, &names, encodedNames)) return {};
    CERT_EXTENSION extension{const_cast<LPSTR>(szOID_SUBJECT_ALT_NAME2), FALSE,
                             {DWORD(encodedNames.size()), bytesOf(encodedNames)}};
    CERT_EXTENSIONS extensions{1, &extension};
    if (!encode(X509_EXTENSIONS, &extensions, encodedExtensions)) return {};
    CRYPT_ATTR_BLOB value{DWORD(encodedExtensions.size()), bytesOf(encodedExtensions)};
    CRYPT_ATTRIBUTE attribute{const_cast<LPSTR>(szOID_RSA_certExtensions), 1, &value};
    CERT_NAME_INFO noSubject{};
    if (!encode(X509_NAME, &noSubject, encodedSubject)) return {};

    DWORD size = 0;
    if (!CryptExportPublicKeyInfo(key_, 0, X509_ASN_ENCODING, nullptr, &size)) return {};
    std::string publicKey(size, '\0');
    auto* info = reinterpret_cast<CERT_PUBLIC_KEY_INFO*>(publicKey.data());
    if (!CryptExportPublicKeyInfo(key_, 0, X509_ASN_ENCODING, info, &size)) return {};

    CERT_REQUEST_INFO request{};
    request.dwVersion = CERT_REQUEST_V1;
    request.Subject = {DWORD(encodedSubject.size()), bytesOf(encodedSubject)};
    request.SubjectPublicKeyInfo = *info;
    request.cAttribute = 1;
    request.rgAttribute = &attribute;
    CRYPT_ALGORITHM_IDENTIFIER algorithm{};
    algorithm.pszObjId = const_cast<LPSTR>(
        std::string_view(info->Algorithm.pszObjId) == szOID_ECC_PUBLIC_KEY ? szOID_ECDSA_SHA256 : szOID_RSA_SHA256RSA);
    size = 0;
    if (!CryptSignAndEncodeCertificate(key_, 0, X509_ASN_ENCODING, X509_CERT_REQUEST_TO_BE_SIGNED, &request,
                                       &algorithm, nullptr, nullptr, &size)) return {};
    std::string out(size, '\0');
    if (!CryptSignAndEncodeCertificate(key_, 0, X509_ASN_ENCODING, X509_CERT_REQUEST_TO_BE_SIGNED, &request,
                                       &algorithm, nullptr, reinterpret_cast<BYTE*>(out.data()), &size)) return {};
    out.resize(size);
    return out;
}

bool CertificateFacts::covers(std::string_view domain) const {
    for (const auto& name : names) if (name == domain) return true;
    return false;
}

std::vector<std::string> readPemChain(std::string_view pem) {
    constexpr std::string_view begin = "-----BEGIN CERTIFICATE-----", end = "-----END CERTIFICATE-----";
    std::vector<std::string> chain;
    for (size_t at = pem.find(begin); at != pem.npos; at = pem.find(begin, at)) {
        const size_t body = at + begin.size();
        const size_t stop = pem.find(end, body);
        std::string der;
        if (stop == pem.npos || chain.size() >= 8 || !fromBase64(pem.substr(body, stop - body), der)) return {};
        CertificateFacts facts;
        if (!readCertificate(der, facts)) return {};
        chain.push_back(std::move(der));
        at = stop + end.size();
    }
    return chain;
}

bool readCertificate(const std::string& der, CertificateFacts& facts) {
    PCCERT_CONTEXT cert = CertCreateCertificateContext(X509_ASN_ENCODING, bytesOf(der), DWORD(der.size()));
    if (!cert) return false;
    facts = {};
    facts.notBefore = unixTime(cert->pCertInfo->NotBefore);
    facts.notAfter = unixTime(cert->pCertInfo->NotAfter);
    if (auto* found = CertFindExtension(szOID_SUBJECT_ALT_NAME2, cert->pCertInfo->cExtension, cert->pCertInfo->rgExtension)) {
        CERT_ALT_NAME_INFO* names = nullptr;
        DWORD size = 0;
        if (CryptDecodeObjectEx(X509_ASN_ENCODING, X509_ALTERNATE_NAME, found->Value.pbData, found->Value.cbData,
                                CRYPT_DECODE_ALLOC_FLAG, nullptr, &names, &size)) {
            for (DWORD i = 0; i < names->cAltEntry; ++i) {
                if (names->rgAltEntry[i].dwAltNameChoice != CERT_ALT_NAME_DNS_NAME) continue;
                std::string name;
                for (const wchar_t* c = names->rgAltEntry[i].pwszDNSName; *c; ++c)
                    name += *c >= L'A' && *c <= L'Z' ? char(*c + 32) : *c < 128 ? char(*c) : '?';
                facts.names.push_back(std::move(name));
            }
            LocalFree(names);
        }
    }
    CertFreeCertificateContext(cert);
    return true;
}
} // namespace tv::internet
