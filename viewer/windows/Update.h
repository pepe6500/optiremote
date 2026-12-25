#pragma once
#include "updater/SignedUpdate.h"

namespace viewer {

struct UpdateResult {
    enum Kind {
        Nothing,       // up to date, or there was no way to find out
        Ready,         // the new version is in place; this process still runs the old one
        CannotWrite,   // there is a new version, but not for this folder
        Refused,       // not signed by us
        Damaged,       // signed, but the file did not arrive whole
        Cancelled,
        CannotReplace, // the drive cannot give a file another's name
        InUse,         // another program holds a file that has to move
        NoSpace,       // a disk is full
        NoTemp,        // no temporary folder to unpack in
        Failed,        // something else; error says what
    } kind = Nothing;
    std::string version;
    unsigned long error = 0; // the Windows error behind a failure, 0 if there is none
    std::string sha256;      // of the file installViewer has put in place
};

// Looks for a newer viewer and puts it in the place of exe, which may be running. Blocks, so it needs a thread of its
// own. Once cancel() is true it stops at the next step and leaves exe alone. Several may do this at the same time.
// found is called on that thread as soon as a newer version is known to exist, before it is fetched.
UpdateResult updateViewer(const std::wstring& exe, const tv::update::Cancel& cancel,
                          const std::function<void(const std::string& version)>& found = {});

// For a viewer whose own folder cannot be written to: puts the newest release, if it is newer than current, at target
// and makes the folders for it. Never through a link. Ready means target is the signed release.
UpdateResult installViewer(const std::wstring& target, const std::string& current, const tv::update::Cancel& cancel);

// Whether to offer to update exe with administrator rights: only where this user cannot change exe, its folder or a
// folder above it, on a fixed drive and not through a link. Elsewhere another program could put its own file there
// and have it run with those rights.
bool mayElevate(const std::wstring& exe);
// What the elevated process does: updateViewer on its own file, answering with an exit code.
unsigned long applyUpdate(const std::wstring& exe);
// Starts exe that way, which shows Windows' consent prompt, and waits until it ends or stop() is true. Cancelled if the
// user said no.
UpdateResult updateElevated(const std::wstring& exe, HWND owner, const tv::update::Cancel& stop);

// Where such a viewer goes, below %LOCALAPPDATA%, and the user's own Start menu and desktop. Empty if not known.
std::wstring installedViewerPath();
std::wstring startMenuFolder();
std::wstring desktopFolder();
// The name of the shortcut in both. The same every time, so that there is never a second one.
inline constexpr wchar_t kShortcutName[] = L"OptiRemote.lnk";
bool makeShortcut(const std::wstring& link, const std::wstring& target);
// The version of the viewer at path if it is a plain file, reached without a link, and newer than current.
std::string newerViewerAt(const std::wstring& path, const std::string& current);

// Opens the viewer at path so that it cannot be changed until program is closed: only for a plain file, reached without a
// link, with this SHA-256 if one is given. For what is about to be run.
bool holdViewer(const std::wstring& path, const std::string& sha256, tv::update::LockedFile& program);

// What a Windows error that stopped an update means.
UpdateResult::Kind kindOfError(unsigned long error);

// The files updates have left beside exe: exe.update-old, and exe.update-old-<16 hex digits> where that one was held.
bool hasReplacedViewer(const std::wstring& exe);
// Deletes those that nothing runs from any more. True if it deleted one, so once after each update.
bool removeReplacedViewer(const std::wstring& exe);

// Gives the open file the name of exe, which is kept under another name. If that fails, exe is what it was and
// GetLastError() says why.
bool swapViewer(HANDLE fresh, const std::wstring& exe);

} // namespace viewer
