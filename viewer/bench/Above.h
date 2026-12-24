#pragma once
// 이 창보다 위에 있으면서 겹치는 창을 센다. 프로그램 이름과 창 종류만 적고 제목은 읽지 않는다.
#include <windows.h>
#include <dwmapi.h>
#include <string>

inline std::string above(HWND window) {
    RECT mine{}, theirs{}, both{};
    GetWindowRect(window, &mine);
    std::string out;
    for (HWND h = GetWindow(window, GW_HWNDPREV); h; h = GetWindow(h, GW_HWNDPREV)) {
        DWORD cloaked = 0;
        DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        if (!IsWindowVisible(h) || IsIconic(h) || cloaked || !GetWindowRect(h, &theirs) || !IntersectRect(&both, &mine, &theirs)) continue;
        char kind[128]{};
        GetClassNameA(h, kind, sizeof(kind));
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        char name[MAX_PATH] = "?";
        if (const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            DWORD n = sizeof(name);
            if (!QueryFullProcessImageNameA(p, 0, name, &n)) strcpy_s(name, "?");
            CloseHandle(p);
        }
        const char* slash = strrchr(name, '\\');
        out += std::string(out.empty() ? "" : ", ") + (slash ? slash + 1 : name) + "/" + kind + " " + std::to_string(both.right - both.left) + "x" + std::to_string(both.bottom - both.top);
    }
    return out.empty() ? "없음" : out;
}
