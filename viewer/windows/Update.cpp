#include "Update.h"
#include "../core/UpdatePolicy.h"
#include "ProtectedFs.h"
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <vector>
#include <wrl/client.h>

namespace viewer {
namespace {

namespace fs = tv::fs;
namespace update = tv::update;
using update::Failure;

constexpr wchar_t kProgram[] = L"OptiRemoteViewer.exe"; // its name in the zip, whatever this one is called
constexpr wchar_t kReplaced[] = L".update-old";
constexpr size_t kNonce = 16; // hex digits

// Only names that swapViewer makes; anything else beside exe is not ours to delete.
std::vector<std::wstring> replacedFiles(const std::wstring& exe) {
    const std::wstring folder = fs::parentPath(exe), base = exe.substr(exe.find_last_of(L"\\/") + 1) + kReplaced;
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW((exe + kReplaced + L"*").c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return files;
    do {
        const std::wstring_view name = found.cFileName;
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || name.size() < base.size() ||
            _wcsnicmp(name.data(), base.c_str(), base.size()) != 0) continue;
        const std::wstring_view rest = name.substr(base.size());
        if (rest.empty() || (rest.size() == kNonce + 1 && rest[0] == L'-' && rest.find_first_not_of(L"0123456789abcdef", 1) == rest.npos))
            files.push_back(fs::join(folder, std::wstring(name)));
    } while (FindNextFileW(search, &found));
    FindClose(search);
    return files;
}

bool renameOpenFile(HANDLE file, const std::wstring& to) {
    const size_t bytes = to.size() * sizeof(wchar_t);
    std::vector<uint8_t> buffer(sizeof(FILE_RENAME_INFO) + bytes);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    info->FileNameLength = DWORD(bytes);
    memcpy(info->FileName, to.c_str(), bytes);
    return SetFileInformationByHandle(file, FileRenameInfo, info, DWORD(buffer.size())) != FALSE;
}

bool copyInto(HANDLE to, HANDLE from) {
    std::vector<uint8_t> buffer(64 * 1024);
    DWORD got = 0, put = 0;
    if (!SetFilePointerEx(from, {}, nullptr, FILE_BEGIN)) return false;
    for (;;) {
        if (!ReadFile(from, buffer.data(), DWORD(buffer.size()), &got, nullptr)) return false;
        if (!got) return FlushFileBuffers(to) != FALSE;
        if (!WriteFile(to, buffer.data(), got, &put, nullptr) || put != got) return false;
    }
}

struct Folder {
    DWORD error = 0;
    std::wstring path = fs::createProtectedStagingDir(L"OptiRemoteViewerUpdate", false, &error);
    ~Folder() { if (!path.empty()) fs::removeAll(path); }
};

bool lowOnSpace(const std::wstring& folder, uint64_t needed) {
    ULARGE_INTEGER free{};
    return GetDiskFreeSpaceExW(folder.c_str(), &free, nullptr, nullptr) && free.QuadPart < needed;
}

UpdateResult failed(const std::string& version, DWORD error) { return {kindOfError(error), version, error}; }

// Downloads the release into folder, checks it, and leaves program open on the exe in it. beside is where it will go.
// Returns Ready if all is well.
UpdateResult fetchProgram(const Folder& folder, const update::Release& release, const std::wstring& beside,
                          update::LockedFile& program, const update::Cancel& cancel) {
    if (folder.path.empty()) return {UpdateResult::NoTemp, release.version, folder.error};
    update::LockedFile zip;
    const Failure failure = update::download(release.package, fs::join(folder.path, L"viewer.zip"), zip, nullptr, cancel);
    if (failure == Failure::Cancelled) return {UpdateResult::Cancelled};
    if (failure == Failure::Untrusted) return {UpdateResult::Refused};
    bool whole = failure == Failure::None;
    if (whole) {
        const std::wstring unpacked = fs::join(fs::join(folder.path, L"new"), kProgram);
        whole = update::unzip(folder.path, L"viewer.zip", L"new", kProgram) && program.open(unpacked) &&
                update::fileVersion(unpacked) == release.version; // or the next start would fetch it again
    }
    zip.close();
    if (whole) return {UpdateResult::Ready, release.version};
    // Neither the download nor tar says so itself.
    const uint64_t needed = release.package.size * 4 + (1 << 20);
    if (lowOnSpace(folder.path, needed) || lowOnSpace(beside, needed)) return {UpdateResult::NoSpace, release.version, ERROR_DISK_FULL};
    return {UpdateResult::Damaged};
}

// The file that is going to be an exe. While it is open no other viewer can open it, so only one at a time gets past.
HANDLE createNew(const std::wstring& exe) {
    return CreateFileW((exe + L".update-new").c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
}
void discard(HANDLE fresh) {
    FILE_DISPOSITION_INFO gone{TRUE};
    SetFileInformationByHandle(fresh, FileDispositionInfo, &gone, sizeof(gone));
}

bool makeFolders(const std::wstring& folder) {
    if (fs::isDirectory(folder)) return true;
    const std::wstring parent = fs::parentPath(folder);
    if (parent.empty() || parent == folder || !makeFolders(parent)) return false;
    return CreateDirectoryW(folder.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

// Whether this process is refused that kind of access. Anything but a plain refusal counts as allowed.
bool refused(const std::wstring& path, DWORD access) {
    const HANDLE h = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_ACCESS_DENIED;
    CloseHandle(h);
    return false;
}

std::wstring knownFolder(const KNOWNFOLDERID& id) {
    PWSTR path = nullptr;
    const std::wstring folder = SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path)) ? std::wstring(path) : std::wstring();
    CoTaskMemFree(path);
    return folder;
}

std::wstring environment(const wchar_t* name) {
    wchar_t value[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(name, value, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(value) : std::wstring();
}

} // namespace

UpdateResult::Kind kindOfError(unsigned long error) {
    switch (error) {
    case ERROR_ACCESS_DENIED:
    case ERROR_WRITE_PROTECT:
    case ERROR_FILE_NOT_FOUND: // what a folder under controlled folder access may answer
    case ERROR_PATH_NOT_FOUND: return UpdateResult::CannotWrite;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
    case ERROR_USER_MAPPED_FILE: return UpdateResult::InUse;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
    case ERROR_DISK_QUOTA_EXCEEDED: return UpdateResult::NoSpace;
    case ERROR_INVALID_FUNCTION:
    case ERROR_NOT_SAME_DEVICE:
    case ERROR_NOT_SUPPORTED:
    case ERROR_INVALID_PARAMETER: return UpdateResult::CannotReplace;
    default: return UpdateResult::Failed;
    }
}

bool hasReplacedViewer(const std::wstring& exe) { return !replacedFiles(exe).empty(); }

bool removeReplacedViewer(const std::wstring& exe) {
    bool removed = false;
    for (const std::wstring& file : replacedFiles(exe)) removed |= DeleteFileW(file.c_str()) != FALSE;
    return removed;
}

bool swapViewer(HANDLE fresh, const std::wstring& exe) {
    removeReplacedViewer(exe);
    std::wstring old = exe + kReplaced;
    // A viewer that was left open still runs from the name an earlier update gave it. Take another.
    if (GetFileAttributesW(old.c_str()) != INVALID_FILE_ATTRIBUTES) old += L"-" + fs::randomHexNonce(kNonce / 2);
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_WRITE_THROUGH)) return false;
    if (renameOpenFile(fresh, exe)) return true;
    const DWORD error = GetLastError();
    for (int i = 0; i < 50 && !MoveFileExW(old.c_str(), exe.c_str(), MOVEFILE_WRITE_THROUGH); ++i) Sleep(100); // a virus scanner may hold it
    SetLastError(error);
    return false;
}

UpdateResult updateViewer(const std::wstring& exe, const update::Cancel& cancel, const std::function<void(const std::string&)>& found) {
    update::Release release;
    const Failure failure = update::fetchRelease(update::kViewerZip, release, cancel);
    if (failure == Failure::Cancelled) return {UpdateResult::Cancelled};
    if (failure == Failure::Untrusted) return {UpdateResult::Refused};
    if (failure != Failure::None || !update::isNewerVersion(release.version, update::fileVersion(exe))) return {};
    if (found) found(release.version);

    const HANDLE fresh = createNew(exe); // next to exe
    if (fresh == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION) return {UpdateResult::Nothing, release.version}; // another viewer is at it
        return failed(release.version, error);
    }
    // The version again, because another viewer may have been faster.
    UpdateResult result;
    if (update::isNewerVersion(release.version, update::fileVersion(exe))) {
        const Folder folder;
        update::LockedFile program;
        result = fetchProgram(folder, release, fs::parentPath(exe), program, cancel);
        if (result.kind == UpdateResult::Ready && cancel && cancel()) result = {UpdateResult::Cancelled};
        if (result.kind == UpdateResult::Ready && !(copyInto(fresh, program.handle()) && swapViewer(fresh, exe)))
            result = failed(release.version, GetLastError());
    }
    if (result.kind != UpdateResult::Ready) discard(fresh);
    CloseHandle(fresh);
    return result;
}

UpdateResult installViewer(const std::wstring& target, const std::string& current, const update::Cancel& cancel) {
    update::Release release;
    const Failure failure = update::fetchRelease(update::kViewerZip, release, cancel);
    if (failure == Failure::Cancelled) return {UpdateResult::Cancelled};
    if (failure == Failure::Untrusted) return {UpdateResult::Refused};
    if (failure != Failure::None || !update::isNewerVersion(release.version, current)) return {};

    const std::wstring into = fs::parentPath(target);
    // Before anything is made, so that nothing is made at the other end of a link either.
    if (into.empty() || fs::isPathOrAncestorReparsePoint(target)) return {UpdateResult::Failed, release.version, ERROR_REPARSE_POINT_ENCOUNTERED};
    if (!makeFolders(into)) return failed(release.version, GetLastError());
    if (fs::isPathOrAncestorReparsePoint(target)) return {UpdateResult::Failed, release.version, ERROR_REPARSE_POINT_ENCOUNTERED};

    const Folder folder;
    update::LockedFile program;
    UpdateResult result = fetchProgram(folder, release, into, program, cancel);
    if (result.kind != UpdateResult::Ready) return result;
    result.sha256 = update::sha256(program.handle());
    {
        update::LockedFile there;
        if (there.open(target) && update::sha256(there.handle()) == result.sha256) return result; // it is there already
    }
    const HANDLE fresh = createNew(target);
    if (fresh == INVALID_HANDLE_VALUE) return failed(release.version, GetLastError());
    const bool exists = GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!(copyInto(fresh, program.handle()) && (exists ? swapViewer(fresh, target) : renameOpenFile(fresh, target)))) {
        result = failed(release.version, GetLastError());
        discard(fresh);
    }
    CloseHandle(fresh);
    return result;
}

std::wstring installedViewerPath() {
    const std::wstring local = environment(L"LOCALAPPDATA");
    return local.empty() ? local : fs::join(fs::join(fs::join(local, L"Programs"), L"OptiRemote"), kProgram);
}

std::wstring startMenuFolder() { return knownFolder(FOLDERID_Programs); }
std::wstring desktopFolder() { return knownFolder(FOLDERID_Desktop); } // which may be in OneDrive

bool makeShortcut(const std::wstring& link, const std::wstring& target) {
    if (!makeFolders(fs::parentPath(link))) return false;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool made = false;
    {
        Microsoft::WRL::ComPtr<IShellLinkW> shortcut;
        Microsoft::WRL::ComPtr<IPersistFile> file;
        made = SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shortcut))) &&
               SUCCEEDED(shortcut->SetPath(target.c_str())) && SUCCEEDED(shortcut->SetWorkingDirectory(fs::parentPath(target).c_str())) &&
               SUCCEEDED(shortcut.As(&file)) && SUCCEEDED(file->Save(link.c_str(), TRUE));
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return made;
}

bool mayElevate(const std::wstring& exe) {
    // A drive letter, so neither a network share nor anything else that only looks like a path.
    if (fs::isCurrentProcessElevated() || exe.size() < 4 || exe[1] != L':' || GetDriveTypeW(exe.substr(0, 3).c_str()) != DRIVE_FIXED ||
        fs::isPathOrAncestorReparsePoint(exe)) return false;
    for (const DWORD access : {DWORD(FILE_WRITE_DATA), DWORD(DELETE), DWORD(WRITE_DAC)})
        if (!refused(exe, access)) return false;
    std::wstring folder = fs::parentPath(exe);
    for (const DWORD access : {DWORD(FILE_ADD_FILE), DWORD(FILE_ADD_SUBDIRECTORY), DWORD(FILE_DELETE_CHILD)})
        if (!refused(folder, access)) return false;
    while (folder.size() > 3) { // none of them can be renamed away and replaced
        if (!refused(folder, DELETE) || !refused(folder, WRITE_DAC)) return false;
        const std::wstring up = fs::parentPath(folder);
        if (up.empty() || up == folder) break;
        folder = up;
    }
    return true;
}

unsigned long applyUpdate(const std::wstring& exe) {
    const UpdateResult result = updateViewer(exe, nullptr); // elevated, it unpacks in a folder only administrators can write
    return applyExitCode(result.kind, result.error);
}

UpdateResult updateElevated(const std::wstring& exe, HWND owner, const update::Cancel& stop) {
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SHELLEXECUTEINFOW how{sizeof(how)};
    how.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    how.hwnd = owner;
    how.lpVerb = L"runas";
    how.lpFile = exe.c_str();
    how.lpParameters = kApplyArgument;
    how.lpDirectory = system; // nothing is to be loaded from wherever we happen to be
    how.nShow = SW_HIDE;
    UpdateResult result{UpdateResult::Failed};
    if (!ShellExecuteExW(&how)) {
        const DWORD error = GetLastError();
        result = error == ERROR_CANCELLED ? UpdateResult{UpdateResult::Cancelled} : UpdateResult{UpdateResult::Failed, {}, error};
    } else if (how.hProcess) {
        DWORD waited = WAIT_TIMEOUT, code = 0;
        while (!(stop && stop()) && (waited = WaitForSingleObject(how.hProcess, 200)) == WAIT_TIMEOUT) {}
        unsigned kind = 0;
        unsigned long error = 0;
        if (waited != WAIT_OBJECT_0) result = {UpdateResult::Cancelled};
        else if (GetExitCodeProcess(how.hProcess, &code) && readApplyExitCode(code, kind, error) && kind <= UpdateResult::Failed)
            result = {UpdateResult::Kind(kind), {}, error};
        else result.error = code;
        CloseHandle(how.hProcess);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}

std::string newerViewerAt(const std::wstring& path, const std::string& current) {
    update::LockedFile file;
    if (path.empty() || fs::isPathOrAncestorReparsePoint(path) || !file.open(path)) return {};
    const std::string version = update::fileVersion(path);
    return update::isNewerVersion(version, current) ? version : std::string();
}

bool holdViewer(const std::wstring& path, const std::string& sha256, update::LockedFile& program) {
    return !path.empty() && !fs::isPathOrAncestorReparsePoint(path) && program.open(path) &&
           (sha256.empty() || update::sha256(program.handle()) == sha256);
}

} // namespace viewer
