// The viewer changes its own exe only for a whole release of ours, and has the old one back if that fails.
#include "../../windows/tests/UpdateFixture.h"
#include "../windows/Update.h"
#include <vector>

using namespace fixture;
using viewer::UpdateResult;

namespace {

std::string read(const std::wstring& path) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string data(GetFileSize(h, nullptr), '\0');
    DWORD got = 0;
    CHECK(ReadFile(h, data.data(), DWORD(data.size()), &got, nullptr) && got == data.size());
    CloseHandle(h);
    return data;
}

std::wstring self() {
    wchar_t path[MAX_PATH];
    CHECK(GetModuleFileNameW(nullptr, path, MAX_PATH));
    return path;
}

// This program under another name and with a version, to stand in for a viewer.
void makeViewer(const std::wstring& path, int major, int minor, int patch) {
    struct { WORD size = sizeof(*this), valueSize = sizeof(VS_FIXEDFILEINFO), type = 0; wchar_t name[17] = L"VS_VERSION_INFO"; VS_FIXEDFILEINFO info{}; } resource;
    resource.info.dwSignature = VS_FFI_SIGNATURE;
    resource.info.dwStrucVersion = VS_FFI_STRUCVERSION;
    resource.info.dwFileVersionMS = MAKELONG(minor, major);
    resource.info.dwFileVersionLS = MAKELONG(0, patch);
    CHECK(offsetof(decltype(resource), info) == 40 && CopyFileW(self().c_str(), path.c_str(), TRUE));
    bool done = false;
    for (int i = 0; i < 20 && !done; ++i) { // a virus scanner may be looking at the new file
        if (i) Sleep(250);
        const HANDLE h = BeginUpdateResourceW(path.c_str(), FALSE);
        done = h && UpdateResourceW(h, RT_VERSION, MAKEINTRESOURCEW(VS_VERSION_INFO), 0, &resource, sizeof(resource)) && EndUpdateResourceW(h, FALSE);
    }
    CHECK(done);
}

PROCESS_INFORMATION run(const std::wstring& program, const std::wstring& arguments, const std::wstring& folder) {
    std::wstring command = L"\"" + program + L"\" " + arguments;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, folder.c_str(), &si, &pi));
    CloseHandle(pi.hThread);
    return pi;
}
DWORD end(const PROCESS_INFORMATION& pi) {
    DWORD code = 1;
    CHECK(WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess, &code));
    CloseHandle(pi.hProcess);
    return code;
}

std::string zipOf(const std::wstring& folder, const std::wstring& name) {
    wchar_t system[MAX_PATH];
    GetSystemDirectoryW(system, MAX_PATH);
    CHECK(end(run(fs::join(system, L"tar.exe"), L"-a -cf package.zip " + name, folder)) == 0);
    const std::wstring zip = fs::join(folder, L"package.zip");
    const std::string data = read(zip);
    CHECK(!data.empty() && DeleteFileW(zip.c_str()));
    return data;
}

struct Place { // a folder with a viewer 1.0.0 in it
    std::wstring folder, exe = fs::join(folder, L"my viewer.exe");
    std::string before;
    explicit Place(const std::wstring& at) : folder(at) {
        CHECK(CreateDirectoryW(folder.c_str(), nullptr));
        makeViewer(exe, 1, 0, 0);
        before = read(exe);
    }
    int files() const {
        WIN32_FIND_DATAW found;
        const HANDLE h = FindFirstFileW(fs::join(folder, L"*").c_str(), &found);
        int count = 0;
        do count += !(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY); while (FindNextFileW(h, &found));
        FindClose(h);
        return count;
    }
    bool untouched() const { return files() == 1 && read(exe) == before; }
};

constexpr const char* kFile = update::kViewerZip;
UpdateResult::Kind tryUpdate(const Place& place, const update::Cancel& cancel = nullptr) { return viewer::updateViewer(place.exe, cancel).kind; }

void testRefusals(const std::wstring& root, const std::string& good) {
    auto& w = world();
    const Place place(fs::join(root, L"refusals"));
    const std::string path = World::path("1.0.1");

    w.server.remove("/latest/update.json");
    CHECK(tryUpdate(place) == UpdateResult::Nothing && place.untouched());
    for (const char* version : {"0.9.9", "1.0.0"}) {
        w.release(version, kFile, good);
        CHECK(tryUpdate(place) == UpdateResult::Nothing && place.untouched() && w.server.asked(World::path(version)) == 0);
    }
    const std::string text = w.manifest("1.0.1", kFile, w.prefix + "v1.0.1/file", hashOf(good), static_cast<long long>(good.size()));
    w.release("1.0.1", kFile, good);
    w.publish(text, Key().sign(text));
    CHECK(tryUpdate(place) == UpdateResult::Refused && place.untouched());
    w.server.remove("/latest/update.json.sig");
    CHECK(tryUpdate(place) == UpdateResult::Refused && place.untouched() && w.server.asked(path) == 0);

    w.release("1.0.1", kFile, good);
    std::string changed = good;
    changed[changed.size() / 2] ^= 1;
    w.server.set(path, {200, changed});
    CHECK(tryUpdate(place) == UpdateResult::Damaged && place.untouched());
    w.server.set(path, {200, good.substr(0, good.size() / 2), static_cast<long long>(good.size())});
    CHECK(tryUpdate(place) == UpdateResult::Damaged && place.untouched());
    w.server.set(path, {200, good});
    const int asked = w.server.asked(path);
    CHECK(tryUpdate(place, [&] { return w.server.asked(path) > asked; }) == UpdateResult::Cancelled && place.untouched());

    // Signed by us, but not what it says it is.
    w.release("1.0.2", kFile, good);
    CHECK(tryUpdate(place) == UpdateResult::Damaged && place.untouched());
    w.release("1.0.1", kFile, "not a zip");
    CHECK(tryUpdate(place) == UpdateResult::Damaged && place.untouched());
}

void testWhileRunning(const std::wstring& root, const std::string& good) {
    const Place place(fs::join(root, L"running"));
    world().release("1.0.1", kFile, good);
    const std::wstring name = L"optiremote-update-test-" + std::to_wstring(GetCurrentProcessId());
    const HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
    const PROCESS_INFORMATION old = run(place.exe, L"--wait " + name, root);

    const UpdateResult result = viewer::updateViewer(place.exe, nullptr);
    CHECK(result.kind == UpdateResult::Ready && result.version == "1.0.1");
    CHECK(update::fileVersion(place.exe) == "1.0.1" && place.files() == 2);
    CHECK(WaitForSingleObject(old.hProcess, 0) == WAIT_TIMEOUT); // the old one did not notice
    CHECK(end(run(place.exe, L"--version-is 1.0.1", root)) == 0);  // the next start is the new one
    CHECK(tryUpdate(place) == UpdateResult::Nothing);
    CHECK(!viewer::removeReplacedViewer(place.exe));
    SetEvent(stop);
    CHECK(end(old) == 0);
    bool removed = false;
    for (int i = 0; i < 50 && !(removed = viewer::removeReplacedViewer(place.exe)); ++i) Sleep(100);
    CHECK(removed && !viewer::removeReplacedViewer(place.exe) && place.files() == 1);
    CloseHandle(stop);
}

void testRollback(const std::wstring& root) {
    const Place place(fs::join(root, L"rollback"));
    const std::wstring other = fs::join(root, L"other");
    const HANDLE fresh = CreateFileW(other.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr); // cannot be renamed
    CHECK(fresh != INVALID_HANDLE_VALUE && !viewer::swapViewer(fresh, place.exe) && place.untouched());
    CloseHandle(fresh);
    CHECK(DeleteFileW(other.c_str()));

    // While somebody has the exe open without letting others rename it, nothing happens to it.
    const HANDLE held = CreateFileW(place.exe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE && tryUpdate(place) == UpdateResult::CannotWrite && place.untouched());
    CloseHandle(held);
}

void testReadOnlyFolder(const std::wstring& root, const std::string& good) {
    const Place place(fs::join(root, L"read only"));
    world().release("1.0.3", kFile, good);
    const auto allow = [&](const wchar_t* sddl) {
        PSECURITY_DESCRIPTOR sd = nullptr;
        CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr));
        CHECK(SetFileSecurityW(place.folder.c_str(), DACL_SECURITY_INFORMATION, sd));
        LocalFree(sd);
    };
    allow(L"D:P(A;;0x1200a9;;;WD)"); // read and execute
    const UpdateResult result = viewer::updateViewer(place.exe, nullptr);
    allow(L"D:P(A;;FA;;;WD)");
    CHECK(result.kind == UpdateResult::CannotWrite && result.version == "1.0.3" && place.untouched());
    CHECK(world().server.asked(World::path("1.0.3")) == 0);
}

void testTogether(const std::wstring& root, const std::string& good) {
    const Place place(fs::join(root, L"together"));
    world().release("1.0.1", kFile, good);
    UpdateResult::Kind kinds[4];
    std::vector<std::thread> viewers;
    for (auto& kind : kinds) viewers.emplace_back([&] { kind = tryUpdate(place); });
    for (auto& viewer : viewers) viewer.join();
    int ready = 0;
    for (const auto kind : kinds) {
        CHECK(kind == UpdateResult::Ready || kind == UpdateResult::Nothing);
        ready += kind == UpdateResult::Ready;
    }
    CHECK(ready == 1 && update::fileVersion(place.exe) == "1.0.1");
    CHECK(viewer::removeReplacedViewer(place.exe) && place.files() == 1);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && std::wstring(argv[1]) == L"--wait") {
        const HANDLE stop = OpenEventW(SYNCHRONIZE, FALSE, argv[2]);
        return stop && WaitForSingleObject(stop, 30000) == WAIT_OBJECT_0 ? 0 : 1;
    }
    if (argc == 3 && std::wstring(argv[1]) == L"--version-is") {
        const std::string version = update::fileVersion(self());
        return std::wstring(version.begin(), version.end()) == argv[2] ? 0 : 1;
    }
    const std::wstring root = fs::createProtectedStagingDir(L"optiremote-viewer-update-test", false);
    CHECK(!root.empty());
    const std::wstring program = fs::join(root, L"OptiRemoteViewer.exe");
    makeViewer(program, 1, 0, 1);
    const std::string good = zipOf(root, L"OptiRemoteViewer.exe");
    CHECK(DeleteFileW(program.c_str()));

    testRefusals(root, good);
    testWhileRunning(root, good);
    testRollback(root);
    testReadOnlyFolder(root, good);
    testTogether(root, good);
    fs::removeAll(root);
    std::puts("viewer update: all passed");
    return 0;
}
