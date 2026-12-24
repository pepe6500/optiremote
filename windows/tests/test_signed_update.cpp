// Only a release signed with our key gets in, only a newer one, only from our repository, and only whole.
#include "UpdateFixture.h"
#include "updater/Updater.h"

// The values that ship, under another name because this program has its own trust().
#define trust shippedTrust
#include "updater/UpdateTrust.cpp"
#undef trust

using namespace fixture;
using update::Failure;

namespace {

constexpr const char* kFile = update::kHostZip;

template <size_t N> std::string bytes(const char (&hex)[N]) {
    std::string out;
    for (size_t i = 0; i + 1 < N; i += 2) out += char(std::strtoul(std::string(hex + i, 2).c_str(), nullptr, 16));
    return out;
}

bool opens(const std::string& manifest, const std::string& signature) {
    update::Release out;
    return update::openManifest(manifest, signature, world().trust, kFile, out);
}
bool opensSigned(const std::string& manifest) { return opens(manifest, world().key.sign(manifest)); }

void testSignature() {
    auto& w = world();
    const std::string good = w.manifest("1.2.3", kFile, w.prefix + "v1.2.3/file", hashOf("x"), 1);
    const std::string signature = w.key.sign(good);
    update::Release release;
    CHECK(update::openManifest(good, signature, w.trust, kFile, release));
    CHECK(release.version == "1.2.3" && release.notes == "what changed" && release.package.size == 1);
    CHECK(release.package.url == w.prefix + "v1.2.3/file" && release.package.sha256 == hashOf("x"));

    for (size_t i = 0; i < good.size(); ++i) {
        std::string changed = good;
        changed[i] ^= 1;
        CHECK(!opens(changed, signature));
    }
    CHECK(!opens(good + "\n", signature));
    for (size_t i = 0; i < signature.size(); ++i) {
        std::string changed = signature;
        changed[i] ^= 1;
        CHECK(!opens(good, changed));
    }
    CHECK(!opens(good, "") && !opens(good, signature.substr(1)) && !opens(good, signature + "0") && !opens(good, std::string(64, '\0')));
    CHECK(!opens(good, Key().sign(good)));
    // A viewer package is not a host package.
    CHECK(!update::openManifest(good, signature, w.trust, update::kViewerZip, release));

    // Signed by Windows PowerShell with ECDsaCng, like scripts/sign-update.ps1 does it.
    const std::string raw = bytes("e5678d7c230a69a1b73b13bb2f6a78905f59fdadfce6c80db56a92a48a105915"
                                  "8ed01b3d6ae61f378175d84c2d104e9f829ab5218eea019f43b3ca354bc67865");
    const std::string made = bytes("065788443e23612fd2fbd4f8e55cb421fbf85e4b116e7975ddb97f4f806f5482"
                                   "d533aa3971055c5ec5a2f7a5e38f4f84f1242598e6e4b537a773094eb279922e");
    update::PublicKey key{};
    std::copy(raw.begin(), raw.end(), key.begin());
    CHECK(update::signatureMatches(R"({"version":"1.2.3"})", made, key));
    CHECK(!update::signatureMatches(R"({"version":"1.2.4"})", made, key));
}

void testSignedButWrong() {
    auto& w = world();
    const std::string url = w.prefix + "v1.2.3/file", hash = hashOf("x");
    CHECK(opensSigned(w.manifest("1.2.3", kFile, url, hash, 64 * 1024 * 1024)));
    for (const long long size : {0LL, -1LL, 64LL * 1024 * 1024 + 1, 1LL << 40}) CHECK(!opensSigned(w.manifest("1.2.3", kFile, url, hash, size)));
    for (const char* version : {"", "1.2", "1.2.3.4", "1.2.3-beta", "v1.2.3", "1..3", "../../x", "1.2.99999"}) CHECK(!opensSigned(w.manifest(version, kFile, url, hash, 1)));
    CHECK(!opensSigned(w.manifest("1.2.3", kFile, url, hash.substr(1), 1)) && !opensSigned(w.manifest("1.2.3", kFile, url, "", 1)));
    CHECK(!opensSigned(w.manifest("1.2.3", kFile, "http://127.0.0.1:1/other/file", hash, 1)));
    for (const char* text : {"", "{}", "[]", "not json", "{\"version\":\"1.2.3\"}"}) CHECK(!opensSigned(text));
}

void testVersions() {
    CHECK(update::isNewerVersion("0.5.1", "0.5.0") && update::isNewerVersion("0.10.0", "0.9.9") && update::isNewerVersion("1.0.0", "0.99.99"));
    CHECK(!update::isNewerVersion("0.5.0", "0.5.0") && !update::isNewerVersion("0.4.9", "0.5.0") && !update::isNewerVersion("0.9.9", "0.10.0"));
    CHECK(!update::isNewerVersion("0.5.1", "") && !update::isNewerVersion("", "0.5.0") && !update::isNewerVersion("9", "0.5.0"));
}

void testShippedTrust() {
    const auto& shipped = update::shippedTrust();
    const std::string base = "https://github.com/pepe6500/optiremote/releases/";
    CHECK(!shipped.plainHttp && shipped.downloadPrefix == base + "download/");
    CHECK(std::wstring(shipped.manifestUrl) == L"https://github.com/pepe6500/optiremote/releases/latest/download/update.json");
    // Windows only takes the key if it is a point on the curve.
    struct { BCRYPT_ECCKEY_BLOB header; update::PublicKey point; } blob{{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32}, shipped.key};
    BCRYPT_KEY_HANDLE key = nullptr;
    CHECK(BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, PUCHAR(&blob), sizeof(blob), 0) == 0);
    BCryptDestroyKey(key);

    CHECK(update::isAllowedUrl(base + "download/v0.5.1/OptiRemote-0.5.1-windows-x64-setup.exe", shipped));
    for (const char* url : {
             "http://github.com/pepe6500/optiremote/releases/download/v0.5.1/a.exe",
             "https://github.com/someone/optiremote/releases/download/v0.5.1/a.exe",
             "https://github.com/pepe6500/optiremote-x/releases/download/v0.5.1/a.exe",
             "https://github.com/pepe6500/optiremote/releases/latest/download/a.exe",
             "https://github.com/pepe6500/optiremote/releases/download/",
             "https://github.com/pepe6500/optiremote/releases/download/../../../../someone/x/releases/download/v1/a.exe",
             "https://github.com/pepe6500/optiremote/releases/download/%2e%2e/a.exe",
             "https://github.com/pepe6500/optiremote/releases/download/v1/a.exe?x=1",
             "https://github.com/pepe6500/optiremote/releases/download/v1\\a.exe",
             "https://github.com.example.com/pepe6500/optiremote/releases/download/v1/a.exe",
             "https://user@github.com/pepe6500/optiremote/releases/download/v1/a.exe",
             "HTTPS://github.com/pepe6500/optiremote/releases/download/v1/a.exe",
             "http://127.0.0.1:80/a.exe",
             "file:///C:/a.exe",
             "",
         }) CHECK(!update::isAllowedUrl(url, shipped));
}

void testFetch() {
    auto& w = world();
    update::Release release;
    w.server.remove("/latest/update.json");
    CHECK(update::fetchRelease(kFile, release) == Failure::Unreachable);

    w.release("1.2.3", kFile, "x");
    CHECK(update::fetchRelease(kFile, release) == Failure::None && release.version == "1.2.3");
    CHECK(update::fetchRelease(kFile, release, [] { return true; }) == Failure::Cancelled);

    const std::string text = w.manifest("1.2.3", kFile, w.prefix + "v1.2.3/file", hashOf("x"), 1);
    w.publish(text, Key().sign(text));
    CHECK(update::fetchRelease(kFile, release) == Failure::Untrusted);
    w.server.remove("/latest/update.json.sig");
    CHECK(update::fetchRelease(kFile, release) == Failure::Untrusted);

    const std::string big = text + std::string(64 * 1024, ' ');
    w.publish(big, w.key.sign(big));
    CHECK(update::fetchRelease(kFile, release) != Failure::None);

    // A release that comes out after the manifest was read and before its signature was.
    w.release("1.2.3", kFile, "x");
    Reply slow{200, text};
    slow.beforeBody = [&] { w.release("1.2.4", kFile, "y"); };
    w.server.set("/latest/update.json", slow);
    CHECK(update::fetchRelease(kFile, release) == Failure::None && release.version == "1.2.4");
}

bool canWrite(const std::wstring& path) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return h != INVALID_HANDLE_VALUE;
}

void testDownload(const std::wstring& folder) {
    auto& w = world();
    const std::string content(300000, 'x'), path = World::path("1.2.3");
    const std::wstring file = fs::join(folder, L"package");
    w.release("1.2.3", kFile, content);
    update::Release release;
    CHECK(update::fetchRelease(kFile, release) == Failure::None);
    const update::Package package = release.package;
    const auto fetch = [&](const update::Package& p, const update::Cancel& cancel = nullptr) {
        update::LockedFile locked;
        const Failure failure = update::download(p, file, locked, nullptr, cancel);
        if (failure != Failure::None) CHECK(locked.handle() == INVALID_HANDLE_VALUE && !fs::exists(file));
        return failure;
    };

    {
        update::LockedFile locked;
        CHECK(update::download(package, file, locked) == Failure::None);
        // From the check on nobody can put something else there.
        CHECK(!canWrite(file) && !DeleteFileW(file.c_str()) && !MoveFileW(file.c_str(), (file + L"2").c_str()));
        CHECK(update::sha256(locked.handle()) == package.sha256);
        locked.close();
        CHECK(canWrite(file) && DeleteFileW(file.c_str()));
    }
    w.server.set(path, {302, "", -1, w.server.origin + "/files"});
    w.server.set("/files", {200, content});
    CHECK(fetch(package) == Failure::None && DeleteFileW(file.c_str()));

    std::string changed = content;
    changed[1000] = 'y';
    w.server.set(path, {200, changed});
    CHECK(fetch(package) == Failure::Damaged);
    w.server.set(path, {200, content + "x"});
    CHECK(fetch(package) == Failure::Damaged);
    w.server.set(path, {200, content.substr(1)});
    CHECK(fetch(package) == Failure::Damaged);
    w.server.set(path, {200, content.substr(0, 100000), 300000}); // the connection ends halfway
    CHECK(fetch(package) == Failure::Damaged);
    w.server.remove(path);
    CHECK(fetch(package) == Failure::Damaged);
    w.server.set(path, {200, content});
    CHECK(fetch(package, [&] { return true; }) == Failure::Cancelled);

    const int asked = w.server.asked(path);
    update::Package other = package;
    other.url = w.server.origin + "/files"; // not under releases/download/
    CHECK(fetch(other) == Failure::Untrusted);
    other = package;
    other.size = 64ULL * 1024 * 1024 + 1;
    CHECK(fetch(other) == Failure::Untrusted && w.server.asked(path) == asked);
}

// The host itself. This program has no version of its own, so it counts as 1.0.0, and it is not installed.
void testHost() {
    using namespace tv::updater;
    auto& w = world();
    CHECK(currentVersion() == "1.0.0" && !isInstalledBuild());
    for (const char* version : {"0.9.9", "1.0.0"}) {
        w.release(version, kFile, "x");
        const CheckResult found = checkForUpdates("ko", true, "");
        CHECK(found.ok && !found.updateAvailable);
    }
    w.release("1.0.1", kFile, "x");
    CheckResult found = checkForUpdates("ko", true, "1.0.1");
    CHECK(found.ok && found.updateAvailable && found.info.version == "1.0.1" && found.info.notes == "what changed");
    CHECK(!checkForUpdates("ko", false, "1.0.1").updateAvailable); // the user chose to skip this one

    w.server.set(World::path("1.0.1"), {200, "y"});
    const ApplyResult damaged = downloadAndApplyUpdate(found.info, "ko", false, 0);
    CHECK(!damaged.ok && !damaged.error.empty());
    found.info.version = "0.9.9";
    const int asked = w.server.asked(World::path("1.0.1"));
    CHECK(!downloadAndApplyUpdate(found.info, "ko", false, 0).ok && w.server.asked(World::path("1.0.1")) == asked);

    const std::string text = w.manifest("1.0.2", kFile, w.prefix + "v1.0.2/file", hashOf("x"), 1);
    w.publish(text, Key().sign(text));
    found = checkForUpdates("ko", true, "");
    CHECK(!found.ok && !found.updateAvailable && !found.error.empty());
}

} // namespace

int main() {
    const std::wstring folder = fs::createProtectedStagingDir(L"optiremote-update-test", false);
    CHECK(!folder.empty());
    // As a service or as an administrator the host only unpacks where others cannot get at the files.
    if (fs::isCurrentProcessElevated()) CHECK(fs::isTrustedServiceDirectory(folder));
    testSignature();
    testSignedButWrong();
    testVersions();
    testShippedTrust();
    testFetch();
    testDownload(folder);
    testHost();
    fs::removeAll(folder);
    std::puts(fs::isCurrentProcessElevated() ? "signed update: all passed (elevated)" : "signed update: all passed (not elevated)");
    return 0;
}
