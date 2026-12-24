#pragma once
// What the host and the viewer share about updates: which release is ours, and a file of it that is known to be intact.
#include <windows.h>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace tv::update {

using PublicKey = std::array<uint8_t, 64>; // ECDSA P-256: X, then Y

// Where updates come from and whose signature counts. The programs have the one in UpdateTrust.cpp, and no option,
// variable or setting changes it. Only the tests link another in its place.
struct Trust {
    const wchar_t* manifestUrl;      // its signature is at the same address with ".sig" after it
    std::string_view downloadPrefix; // every file is below this
    PublicKey key;
    bool plainHttp;                  // the tests' server on 127.0.0.1 has no certificate
};
const Trust& trust();

inline constexpr char kReleasePage[] = "https://github.com/pepe6500/optiremote/releases/latest";

// The names of the files in update.json. scripts/sign-update.ps1 writes them.
inline constexpr char kHostSetup[] = "windows-x64-setup", kHostZip[] = "windows-x64", kViewerZip[] = "viewer-windows-x64";

struct Package {
    std::string url, sha256; // 64 lowercase digits
    uint64_t size = 0;
};

struct Release {
    std::string version, notes;
    Package package;
};

enum class Failure {
    None,
    Unreachable, // no answer, or no release with an update.json yet
    Untrusted,   // the signature or something it should vouch for is wrong
    Damaged,     // the file did not arrive whole
    Folder,      // no safe place to put it
    Cancelled,
};

using Cancel = std::function<bool()>;

bool signatureMatches(std::string_view data, std::string_view signature, const PublicKey& key);

// HTTPS, our repository, and nothing in the path that could lead out of it.
bool isAllowedUrl(std::string_view url, const Trust& trust);

// Three numbers and nothing else. False for anything it cannot read, so that is never installed.
bool isNewerVersion(std::string_view candidate, std::string_view current);

// Looks at the signature before anything in the manifest. False unless that and everything about the wanted file is right.
bool openManifest(std::string_view manifest, std::string_view signature, const Trust& trust, const char* file, Release& out);

Failure fetchRelease(const char* file, Release& out, const Cancel& cancel = nullptr);

// Open so that nobody can change, rename or delete the file until this is closed: what was checked is what gets used.
class LockedFile {
public:
    LockedFile() = default;
    LockedFile(const LockedFile&) = delete;
    LockedFile& operator=(const LockedFile&) = delete;
    ~LockedFile() { close(); }
    bool open(const std::wstring& path); // false for a folder or a link too
    void close();
    HANDLE handle() const { return handle_; }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

// 64 lowercase digits, or empty if it could not be read.
std::string sha256(HANDLE file);

// Leaves nothing at path unless it returns None.
Failure download(const Package& package, const std::wstring& path, LockedFile& out,
                 const std::function<void(uint64_t done, uint64_t total)>& onProgress = nullptr,
                 const Cancel& cancel = nullptr);

// Unpacks a zip that is in folder, or one file of it, into a folder of that name below. Names only: tar.exe does not
// understand every character a path may have.
bool unzip(const std::wstring& folder, const std::wstring& zip, const std::wstring& into, const std::wstring& only = {});

// "1.2.3" from the version resource, or empty.
std::string fileVersion(const std::wstring& path);

} // namespace tv::update
