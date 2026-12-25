#include "Update.h"
#include "ProtectedFs.h"
#include <vector>

namespace viewer {
namespace {

namespace fs = tv::fs;
namespace update = tv::update;
using update::Failure;

constexpr wchar_t kProgram[] = L"OptiRemoteViewer.exe"; // its name in the zip, whatever this one is called
std::wstring replacedName(const std::wstring& exe) { return exe + L".update-old"; }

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
    std::wstring path = fs::createProtectedStagingDir(L"OptiRemoteViewerUpdate", false);
    ~Folder() { if (!path.empty()) fs::removeAll(path); }
};

// Fills the file that is going to be the new exe.
Failure fetchInto(HANDLE fresh, const update::Release& release, const update::Cancel& cancel) {
    const Folder folder;
    if (folder.path.empty()) return Failure::Folder;
    update::LockedFile zip, program;
    const Failure failure = update::download(release.package, fs::join(folder.path, L"viewer.zip"), zip, nullptr, cancel);
    if (failure != Failure::None) return failure;
    const std::wstring unpacked = fs::join(fs::join(folder.path, L"new"), kProgram);
    const bool whole = update::unzip(folder.path, L"viewer.zip", L"new", kProgram) && program.open(unpacked) &&
                       update::fileVersion(unpacked) == release.version; // or the next start would fetch it again
    zip.close();
    if (!whole) return Failure::Damaged;
    if (!copyInto(fresh, program.handle())) return Failure::Folder;
    program.close();
    return cancel && cancel() ? Failure::Cancelled : Failure::None;
}

} // namespace

bool removeReplacedViewer(const std::wstring& exe) { return DeleteFileW(replacedName(exe).c_str()) != FALSE; }

bool swapViewer(HANDLE fresh, const std::wstring& exe) {
    removeReplacedViewer(exe); // still there while a viewer runs from it, and then the next line fails
    const std::wstring old = replacedName(exe);
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_WRITE_THROUGH)) return false;
    if (renameOpenFile(fresh, exe)) return true;
    for (int i = 0; i < 50 && !MoveFileExW(old.c_str(), exe.c_str(), MOVEFILE_WRITE_THROUGH); ++i) Sleep(100); // a virus scanner may hold it
    return false;
}

UpdateResult updateViewer(const std::wstring& exe, const update::Cancel& cancel, const std::function<void(const std::string&)>& found) {
    update::Release release;
    Failure failure = update::fetchRelease(update::kViewerZip, release, cancel);
    if (failure == Failure::Cancelled) return {UpdateResult::Cancelled};
    if (failure == Failure::Untrusted) return {UpdateResult::Refused};
    if (failure != Failure::None || !update::isNewerVersion(release.version, update::fileVersion(exe))) return {};
    if (found) found(release.version);

    // The new file, next to exe. While it is open no other viewer can open it, so only one at a time gets past here.
    const std::wstring path = exe + L".update-new";
    const HANDLE fresh = CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (fresh == INVALID_HANDLE_VALUE) return {GetLastError() == ERROR_SHARING_VIOLATION ? UpdateResult::Nothing : UpdateResult::CannotWrite, release.version};
    // The version again, because another viewer may have been faster.
    const bool needed = update::isNewerVersion(release.version, update::fileVersion(exe));
    bool swapped = false;
    if (needed) {
        failure = fetchInto(fresh, release, cancel);
        swapped = failure == Failure::None && swapViewer(fresh, exe);
    }
    if (!swapped) {
        FILE_DISPOSITION_INFO gone{TRUE};
        SetFileInformationByHandle(fresh, FileDispositionInfo, &gone, sizeof(gone));
    }
    CloseHandle(fresh);
    if (!needed) return {};
    if (swapped) return {UpdateResult::Ready, release.version};
    switch (failure) {
    case Failure::Cancelled: return {UpdateResult::Cancelled};
    case Failure::Untrusted: return {UpdateResult::Refused};
    case Failure::Damaged: return {UpdateResult::Damaged};
    default: return {UpdateResult::CannotWrite, release.version};
    }
}

} // namespace viewer
