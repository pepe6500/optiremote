#include "PanelShare.h"
#include "DeviceWindow.h"
#include "PanelState.h"
#include "WinFs.h"

namespace panel_ui {
namespace {
constexpr wchar_t kPortProp[] = L"OptiRemote.ApiPort";
constexpr ULONGLONG kLockSettleMs = 5000;
ULONGLONG lockedUntil = 0;
} // namespace

void openShareWindow() {
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring exe = tv::fs::join(tv::fs::parentPath(self), L"TailRemote.exe");
    ShellExecuteW(window, L"open", exe.c_str(), L"--share", nullptr, SW_SHOWNORMAL);
}

void endShareFromPanel() {
    HWND owner = window;
    std::thread([owner] {
        if (auto conn = tv::http::connectDirect(L"127.0.0.1", apiPort()))
            request(conn, L"/api/share/end", "{}");
        PostMessageW(owner, shareEnded, 0, 0);
    }).detach();
}

void lockPanelForShare() {
    lockedUntil = GetTickCount64() + kLockSettleMs;
    closeDevicesWindow();
    if (portWindow && IsWindow(portWindow)) DestroyWindow(portWindow);
    if (vddWindow && IsWindow(vddWindow) && !vddBusy) DestroyWindow(vddWindow);
    if (internetWindow) DestroyWindow(internetWindow);
    model.shareActive = true;
    model.url.clear();
    model.directAddresses.clear();
    model.internet = {};
    peers.clear();
    scrollY = 0;
    render(true);
    UpdateWindow(window);
}

bool lockLetsThrough(bool nextIsLocked) {
    if (nextIsLocked) lockedUntil = 0;
    return GetTickCount64() >= lockedUntil;
}

void markPanelPort(HWND panel) {
    SetPropW(panel, kPortProp, reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(apiPort())));
}

bool lockOpenPanel() {
    for (HWND w = nullptr; (w = FindWindowExW(nullptr, w, mainClass, nullptr)) != nullptr;) {
        if (reinterpret_cast<UINT_PTR>(GetPropW(w, kPortProp)) != apiPort()) continue;
        DWORD_PTR answer = 0;
        if (!SendMessageTimeoutW(w, lockForShare, 0, 0, SMTO_ABORTIFHUNG, 3000, &answer) || answer != kPanelLocked)
            return !IsWindow(w);
    }
    return true;
}

} // namespace panel_ui
