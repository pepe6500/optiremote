#include "SignedUpdate.h"
#include "HttpClient.h"
#include "Json.h"
#include "WinFs.h"
#include <bcrypt.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace tv::update {
namespace {

constexpr size_t kMaxManifest = 64 * 1024, kSignatureSize = 64;
constexpr uint64_t kMaxPackage = 64ULL * 1024 * 1024;
constexpr wchar_t kAgent[] = L"OptiRemote-Updater";

bool sha256(std::string_view data, uint8_t (&digest)[32]) {
    return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                      static_cast<ULONG>(data.size()), digest, sizeof(digest)) == 0;
}

bool parseVersion(std::string_view text, std::array<int, 3>& out) {
    size_t at = 0;
    for (size_t part = 0; part < out.size(); ++part) {
        if (part && (at == text.size() || text[at++] != '.')) return false;
        const size_t start = at;
        int value = 0;
        while (at < text.size() && text[at] >= '0' && text[at] <= '9' && at - start < 5) value = value * 10 + (text[at++] - '0');
        if (at == start || value > 0xFFFF) return false;
        out[part] = value;
    }
    return at == text.size();
}

bool isSha256(std::string_view s) {
    return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::wstring widen(std::string_view ascii) { return std::wstring(ascii.begin(), ascii.end()); }

} // namespace

bool signatureMatches(std::string_view data, std::string_view signature, const PublicKey& key) {
    uint8_t digest[32];
    if (signature.size() != kSignatureSize || !sha256(data, digest)) return false;

    struct { BCRYPT_ECCKEY_BLOB header; PublicKey point; } blob{{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32}, key};
    static_assert(sizeof(blob) == sizeof(BCRYPT_ECCKEY_BLOB) + 64);
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_KEY_HANDLE imported = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) == 0) {
        ok = BCryptImportKeyPair(algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &imported, reinterpret_cast<PUCHAR>(&blob), sizeof(blob), 0) == 0 &&
             BCryptVerifySignature(imported, nullptr, digest, sizeof(digest), reinterpret_cast<PUCHAR>(const_cast<char*>(signature.data())),
                                   static_cast<ULONG>(signature.size()), 0) == 0;
        if (imported) BCryptDestroyKey(imported);
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    return ok;
}

bool isAllowedUrl(std::string_view url, const Trust& trust) {
    if (!url.starts_with(trust.plainHttp ? "http://127.0.0.1:" : "https://") || !url.starts_with(trust.downloadPrefix)) return false;
    const std::string_view rest = url.substr(trust.downloadPrefix.size());
    return !rest.empty() && url.size() < 1024 && rest.find("..") == rest.npos && std::all_of(rest.begin(), rest.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-' || c == '_' || c == '/';
    });
}

bool isNewerVersion(std::string_view candidate, std::string_view current) {
    std::array<int, 3> a{}, b{};
    return parseVersion(candidate, a) && parseVersion(current, b) && a > b;
}

bool openManifest(std::string_view manifest, std::string_view signature, const Trust& trust, const char* file, Release& out) {
    if (!signatureMatches(manifest, signature, trust.key)) return false;
    const auto doc = JsonDoc::parse(manifest);
    const auto entry = doc["files"][file];
    Release release;
    release.version = doc.root().str("version");
    release.notes = doc.root().str("notes");
    release.package.url = entry.str("url");
    release.package.sha256 = entry.str("sha256");
    const int64_t size = entry.i64("size");
    std::array<int, 3> version{};
    if (!parseVersion(release.version, version) || !isAllowedUrl(release.package.url, trust) || !isSha256(release.package.sha256) ||
        size <= 0 || uint64_t(size) > kMaxPackage) return false;
    release.package.size = uint64_t(size);
    out = std::move(release);
    return true;
}

Failure fetchRelease(const char* file, Release& out, const Cancel& cancel) {
    const std::wstring url = trust().manifestUrl;
    constexpr wchar_t kFresh[] = L"Cache-Control: no-cache\r\n";
    // Twice, because a release may come out between the two requests.
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::string manifest, signature, error;
        if (cancel && cancel()) return Failure::Cancelled;
        if (!http::getString(url, manifest, error, kAgent, kFresh, kMaxManifest)) return Failure::Unreachable;
        if (cancel && cancel()) return Failure::Cancelled;
        if (!http::getString(url + L".sig", signature, error, kAgent, kFresh, kMaxManifest)) {
            if (error != "HTTP 404") return Failure::Unreachable;
            signature.clear();
        }
        if (openManifest(manifest, signature, trust(), file, out)) return Failure::None;
    }
    return Failure::Untrusted;
}

bool LockedFile::open(const std::wstring& path) {
    close();
    handle_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                          FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    BY_HANDLE_FILE_INFORMATION info{};
    if (handle_ != INVALID_HANDLE_VALUE &&
        (!GetFileInformationByHandle(handle_, &info) || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))) close();
    return handle_ != INVALID_HANDLE_VALUE;
}

void LockedFile::close() {
    if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    handle_ = INVALID_HANDLE_VALUE;
}

std::string sha256(HANDLE file) {
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!SetFilePointerEx(file, {}, nullptr, FILE_BEGIN) || BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) != 0) return {};
    std::vector<uint8_t> buffer(64 * 1024);
    uint8_t digest[32];
    DWORD got = 0;
    bool ok = true;
    while ((ok = ReadFile(file, buffer.data(), DWORD(buffer.size()), &got, nullptr) != FALSE) && got)
        if (BCryptHashData(hash, buffer.data(), got, 0) != 0) { ok = false; break; }
    ok = ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    BCryptDestroyHash(hash);
    std::string text;
    if (ok) for (uint8_t b : digest) { text += "0123456789abcdef"[b >> 4]; text += "0123456789abcdef"[b & 15]; }
    return text;
}

Failure download(const Package& package, const std::wstring& path, LockedFile& out,
                 const std::function<void(uint64_t, uint64_t)>& onProgress, const Cancel& cancel) {
    if (!isAllowedUrl(package.url, trust()) || !isSha256(package.sha256) || !package.size || package.size > kMaxPackage) return Failure::Untrusted;
    std::string error;
    const bool arrived = http::downloadFile(widen(package.url), path, error, kAgent, package.size, 10000, 15000, onProgress, cancel);
    LARGE_INTEGER size{};
    if (arrived && out.open(path) && GetFileSizeEx(out.handle(), &size) && uint64_t(size.QuadPart) == package.size &&
        sha256(out.handle()) == package.sha256) return Failure::None;
    out.close();
    fs::removePath(path);
    return cancel && cancel() ? Failure::Cancelled : Failure::Damaged;
}

bool unzip(const std::wstring& folder, const std::wstring& zip, const std::wstring& into, const std::wstring& only) {
    wchar_t system[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(system, MAX_PATH);
    if (!n || n >= MAX_PATH || !CreateDirectoryW(fs::join(folder, into).c_str(), nullptr)) return false;
    const std::wstring tar = fs::join(system, L"tar.exe");
    std::wstring command = L"\"" + tar + L"\" -xf \"" + zip + L"\" -C \"" + into + L"\"";
    if (!only.empty()) command += L" \"" + only + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(tar.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, folder.c_str(), &si, &pi)) return false;
    DWORD code = 1;
    const bool ended = WaitForSingleObject(pi.hProcess, 60000) == WAIT_OBJECT_0;
    if (!ended) TerminateProcess(pi.hProcess, 1);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ended && code == 0;
}

std::string fileVersion(const std::wstring& path) {
    DWORD ignored = 0;
    std::vector<uint8_t> info(GetFileVersionInfoSizeW(path.c_str(), &ignored));
    VS_FIXEDFILEINFO* fixed = nullptr;
    UINT size = 0;
    if (info.empty() || !GetFileVersionInfoW(path.c_str(), 0, DWORD(info.size()), info.data()) ||
        !VerQueryValueW(info.data(), L"\\", reinterpret_cast<void**>(&fixed), &size) || !fixed || size < sizeof(*fixed)) return {};
    return std::to_string(HIWORD(fixed->dwFileVersionMS)) + "." + std::to_string(LOWORD(fixed->dwFileVersionMS)) + "." +
           std::to_string(HIWORD(fixed->dwFileVersionLS));
}

} // namespace tv::update
