#pragma once
// 사용자가 쓰는 PC에서 창을 띄우는 시험이 함께 쓰는 확인.
#include <windows.h>
#include <powrprof.h>
#include <atomic>

inline DWORD lastInput() {
    LASTINPUTINFO l{sizeof(l)};
    GetLastInputInfo(&l);
    return l.dwTime;
}
inline DWORD idleMs() { return GetTickCount() - lastInput(); }

// 화면이 꺼져 있으면 표시 통계가 나오지 않는다.
inline bool displayOn() {
    constexpr DWORD unknown = ~0u;
    std::atomic<DWORD> state = unknown;
    DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS params{[](void* out, ULONG type, void* data) -> ULONG {
        if (type == PBT_POWERSETTINGCHANGE) *static_cast<std::atomic<DWORD>*>(out) = *reinterpret_cast<DWORD*>(static_cast<POWERBROADCAST_SETTING*>(data)->Data);
        return 0;
    }, &state};
    HPOWERNOTIFY handle = nullptr;
    if (PowerSettingRegisterNotification(&GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_CALLBACK, &params, &handle) != ERROR_SUCCESS) return false;
    for (int i = 0; i < 100 && state == unknown; ++i) Sleep(5); // 지금 상태는 등록한 뒤에 다른 스레드에서 온다
    PowerSettingUnregisterNotification(handle); // 부르는 중이면 끝나기를 기다린다
    return state == 1;
}
inline bool quiet() { return idleMs() >= 45000 && displayOn(); }
