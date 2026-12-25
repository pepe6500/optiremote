#pragma once
#include "updater/SignedUpdate.h"

namespace viewer {

struct UpdateResult {
    enum Kind {
        Nothing,     // up to date, or there was no way to find out
        Ready,       // exe is the new version now; this process still runs the old one
        CannotWrite, // there is a new version, but not for this folder
        Refused,     // not signed by us
        Damaged,     // signed, but the file did not arrive whole
        Cancelled,
    } kind = Nothing;
    std::string version;
};

// Looks for a newer viewer and puts it in the place of exe, which may be running. Blocks, so it needs a thread of its
// own. Once cancel() is true it stops at the next step and leaves exe alone. Several may do this at the same time.
// found is called on that thread as soon as a newer version is known to exist, before it is fetched.
UpdateResult updateViewer(const std::wstring& exe, const tv::update::Cancel& cancel,
                          const std::function<void(const std::string& version)>& found = {});

// Deletes the viewer that an update has replaced. True if it did, so once after each update.
bool removeReplacedViewer(const std::wstring& exe);

// Gives the open file the name of exe, which is kept under another name. If that fails, exe is what it was.
bool swapViewer(HANDLE fresh, const std::wstring& exe);

} // namespace viewer
