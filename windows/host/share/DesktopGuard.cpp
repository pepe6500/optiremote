#include "DesktopGuard.h"
#include "../media/DesktopSync.h"
#include <tlhelp32.h>

namespace tv {
namespace {
constexpr uint64_t kSlowProbeMs = 150;

bool usersDesktopHasInput() {
    HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return false;  // the secure desktop refuses ordinary programs
    const std::wstring name = desktopObjectName(input);
    CloseDesktop(input);
    return _wcsicmp(name.c_str(), L"Default") == 0;
}

// The prompt normally has its own desktop, which usersDesktopHasInput() already sees.
// Windows can be set to show it on the user's desktop instead; then only its process tells.
bool administratorPromptRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;
    DWORD own = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &own);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &entry); ok && !found; ok = Process32NextW(snap, &entry)) {
        if (_wcsicmp(entry.szExeFile, L"consent.exe") != 0) continue;
        DWORD session = 0;
        found = !ProcessIdToSessionId(entry.th32ProcessID, &session) || session == own;
    }
    CloseHandle(snap);
    return found;
}
} // namespace

DesktopGuard::DesktopGuard()
    : DesktopGuard({usersDesktopHasInput,
                    [] { return isCurrentProcessSessionLocked() || administratorPromptRunning(); },
                    [] { return static_cast<uint64_t>(GetTickCount64()); }}) {}

DesktopGuard::DesktopGuard(Probe probe) : probe_(std::move(probe)) {}

bool DesktopGuard::open() {
    if (!probe_.usersDesktop()) {
        // Look again before trusting the desktop that comes back.
        nextSlowMs_.store(0, std::memory_order_relaxed);
        prompt_.store(true, std::memory_order_release);
        return false;
    }
    const uint64_t now = probe_.nowMs();
    uint64_t due = nextSlowMs_.load(std::memory_order_relaxed);
    if (now >= due && nextSlowMs_.compare_exchange_strong(due, now + kSlowProbeMs, std::memory_order_relaxed)) {
        prompt_.store(probe_.ownersPrompt(), std::memory_order_release);
    }
    return !prompt_.load(std::memory_order_acquire);
}

} // namespace tv
