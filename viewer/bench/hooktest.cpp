// 키보드 훅을 실제로 걸어 단축키가 이 PC에서 사라지고 보낼 곳으로 가는지 확인한다.
//   hooktest [--now]
// 마지막 입력 후 45초가 지났을 때만 시작하고, 우리 창이 맨 앞일 때만 직접 만든 키를 넣는다. 사용자의 입력이
// 들어오거나 키 하나라도 이 PC에 새면 바로 끝낸다. 받은 키는 기대한 값과 비교만 하고 남기지 않는다.
#include "../windows/Input.h"
#include "Quiet.h"
#include <cstdio>
#include <string>
#include <vector>

using namespace viewer;
using namespace viewer::keys;

namespace {

struct Recorder final : InputSender {
    std::string log;
    int attention = 0;
    std::mutex mutex;
    bool send(const wire::Message& m, bool) override {
        std::lock_guard lock(mutex);
        if (m.size > 4 && (m.bytes[0] == 5 || m.bytes[0] == 6))
            log += (m.bytes[0] == 5 ? "+" : "-") + std::string(reinterpret_cast<const char*>(&m.bytes[4]), m.bytes[3]) + " ";
        return true;
    }
    void secureAttention() override { std::lock_guard lock(mutex); ++attention; }
    std::string take() { std::lock_guard lock(mutex); return std::exchange(log, {}); }
};

HWND window, other, before;
int toggles, failures;
DWORD ownInput;
bool userBack;
Recorder sink;
Input input;

LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (h == window) {
        if (m == Input::kToggleFullscreen) { ++toggles; return 0; }
        if (m == WM_CLOSE) { std::puts("  Alt+F4가 우리 창에 왔다"); ++failures; return 0; }
        if ((m == WM_KEYDOWN || m == WM_KEYUP || m == WM_SYSKEYDOWN || m == WM_SYSKEYUP) && input.keyMessage(m, w, l)) return 0;
        if (m == WM_ACTIVATE) { input.focusChanged(LOWORD(w) != WA_INACTIVE); return 0; }
        if (m == WM_INPUT) { // 직접 넣은 입력에는 장치가 없다. 무엇을 눌렀는지는 읽지 않는다.
            RAWINPUTHEADER header{};
            UINT size = sizeof(header);
            if (GetRawInputData(HRAWINPUT(l), RID_HEADER, &header, &size, sizeof(header)) == sizeof(header) && header.hDevice) userBack = true;
        }
    }
    return DefWindowProcW(h, m, w, l);
}

[[noreturn]] void finish(const char* why) {
    input.capture(false);
    input.setSender(nullptr);
    if (before && IsWindow(before)) SetForegroundWindow(before);
    DestroyWindow(other);
    DestroyWindow(window);
    std::printf("%s: 실패 %d\n", why, failures);
    std::fflush(stdout);
    ExitProcess(failures ? 1 : std::string(why) == "끝" ? 0 : 4);
}

void pump(DWORD ms, bool beat = true) {
    for (const DWORD end = GetTickCount() + ms; int(end - GetTickCount()) > 0; Sleep(2)) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        if (beat && input.capturing()) input.capture(true);
        if (userBack || int(lastInput() - ownInput) > 40) finish("사용자의 입력이 들어와 중단");
    }
}

void inject(Key k, bool down) {
    if (GetForegroundWindow() != window) { ++failures; finish("우리 창이 맨 앞이 아니라 중단"); }
    INPUT i{};
    i.type = INPUT_KEYBOARD;
    i.ki.wScan = WORD(k & 0xFF);
    i.ki.dwFlags = KEYEVENTF_SCANCODE | (k & 0x100 ? KEYEVENTF_EXTENDEDKEY : 0) | (down ? 0 : KEYEVENTF_KEYUP);
    ownInput = GetTickCount();
    SendInput(1, &i, sizeof(i));
    ownInput = GetTickCount();
    pump(12);
}

void check(bool ok, const char* what) {
    std::printf("  %-34s %s\n", what, ok ? "통과" : "실패");
    if (!ok) ++failures;
}

// 이 PC가 눌린 것으로 아는 보조키가 있으면 훅을 지나 샜다는 뜻이다.
bool leaked() {
    for (int vk : {VK_LWIN, VK_RWIN, VK_MENU, VK_CONTROL, VK_SHIFT, VK_TAB, VK_ESCAPE, VK_F20}) if (GetAsyncKeyState(vk) & 0x8000) return true;
    return false;
}

void combination(const char* name, std::vector<Key> keys) {
    sink.take();
    std::string want;
    for (Key k : keys) want += "+" + std::string(keyName(k)) + " ";
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) want += "-" + std::string(keyName(*it)) + " ";
    for (Key k : keys) inject(k, true);
    const bool leak = leaked();
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) inject(*it, false);
    pump(60);
    const bool front = GetForegroundWindow() == window;
    const std::string got = sink.take(); // 우리가 넣은 키뿐이다. 다른 입력이 오면 pump()가 먼저 끝낸다.
    check(got == want && !leak && front, name);
    if (got != want) std::printf("    보낸 것이 다름: %s\n", got.c_str());
    if (leak) std::puts("    이 PC에 눌린 키가 남음");
    if (!front) std::puts("    앞 창이 바뀜");
    if (leak || !front) finish("키가 이 PC에 새어 중단");
}

} // namespace

int main(int argc, char**) {
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 1 || !quiet()) { std::puts("사용 중이거나 화면이 꺼져 있어 시작하지 않음"); return 3; }
    WNDCLASSW c{};
    c.lpfnWndProc = proc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.hbrBackground = HBRUSH(GetStockObject(BLACK_BRUSH));
    c.lpszClassName = L"OptiRemoteHookTest";
    RegisterClassW(&c);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
    const RECT r = mi.rcMonitor;
    other = CreateWindowW(c.lpszClassName, L"OptiRemote hook test 2", WS_POPUP, r.left, r.top, 200, 200, nullptr, nullptr, c.hInstance, nullptr);
    window = CreateWindowW(c.lpszClassName, L"OptiRemote hook test", WS_POPUP, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, c.hInstance, nullptr);
    // 마우스만 등록한다. 키보드까지 등록하면 같은 프로그램의 저수준 훅이 불리지 않는다. 키보드는 마지막 입력 시각으로 안다.
    const RAWINPUTDEVICE mouse{1, 2, RIDEV_INPUTSINK, window};
    if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse))) return 2;
    ownInput = lastInput();
    before = GetForegroundWindow();
    const DWORD front = GetWindowThreadProcessId(before, nullptr), me = GetCurrentThreadId();
    input.attach(window);
    const bool attached = front && front != me && AttachThreadInput(me, front, TRUE);
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
    if (attached) AttachThreadInput(me, front, FALSE);
    pump(100);
    if (GetForegroundWindow() != window) finish("앞으로 나오지 못해 중단");
    input.setSender(&sink);
    input.focusChanged(true);
    input.capture(true);
    check(input.capturing(), "훅 걸기");
    if (failures) finish("중단");

    constexpr Key F20 = 0x6B, D = 0x20, X = 0x2D;
    combination("F20 (아무 일도 없는 키)", {F20}); // 이것이 새면 여기서 멈추고 단축키는 넣지 않는다
    combination("Alt", {AltLeft});
    combination("Alt+Tab", {AltLeft, Tab});
    combination("Alt+Shift+Tab", {AltLeft, ShiftLeft, Tab});
    combination("Alt+Esc", {AltLeft, keys::Escape});
    combination("Alt+Space", {AltLeft, Space});
    combination("Alt+F4", {AltLeft, F4});
    combination("Ctrl+Esc", {ControlLeft, keys::Escape});
    combination("Ctrl+Shift+Esc", {ControlLeft, ShiftLeft, keys::Escape});
    combination("Ctrl+Alt+Tab", {ControlLeft, AltLeft, Tab});
    combination("Win", {MetaLeft});
    combination("오른쪽 Win", {MetaRight});
    combination("Win+D", {MetaLeft, D});
    combination("Win+Tab", {MetaLeft, Tab});
    combination("Win+X", {MetaLeft, X});
    combination("오른쪽 Alt", {AltRight});
    combination("오른쪽 Shift", {ShiftRight});
    combination("PrintScreen", {0x137});

    sink.take();
    for (Key k : {ControlLeft, AltLeft, End}) inject(k, true);
    for (Key k : {End, AltLeft, ControlLeft}) inject(k, false);
    check(sink.attention == 1 && sink.take().find("End") == std::string::npos, "Ctrl+Alt+End");

    inject(F20, true);
    sink.take();
    pump(DWORD(KeyboardHook::kUnresponsiveMs) + 500, false); // 창의 스레드가 멈춘 것처럼 신호를 끊는다
    check(!input.capturing() && sink.take() == "-F20 ", "창이 멈추면 훅이 풀리고 키를 뗌");
    inject(F20, false);

    input.capture(true);
    inject(AltLeft, true);
    sink.take();
    SetForegroundWindow(other);
    ShowWindow(other, SW_SHOWNOACTIVATE);
    pump(400);
    check(!input.capturing() && sink.take() == "-AltLeft ", "포커스를 잃으면 풀리고 키를 뗌");
    SetForegroundWindow(window);
    pump(100);
    inject(AltLeft, false);

    input.focusChanged(true);
    input.capture(true);
    inject(AltLeft, true);
    sink.take();
    input.setSender(nullptr);
    check(sink.take() == "-AltLeft ", "접속이 끊기면 키를 뗌");
    inject(AltLeft, false);
    input.capture(false);
    input.setSender(&sink);
    input.focusChanged(true);
    input.capture(true);

    sink.take();
    for (Key k : {ControlLeft, AltLeft, ShiftLeft, F}) inject(k, true);
    pump(250, false);
    const std::string log = sink.take();
    check(toggles == 1 && !input.capturing() && log.find("KeyF") == std::string::npos && log.find("-AltLeft") != std::string::npos, "Ctrl+Alt+Shift+F로 나가기");
    for (Key k : {F, ShiftLeft, AltLeft, ControlLeft}) inject(k, false);
    check(sink.take().empty() && !leaked(), "나간 뒤 남은 키 없음");
    finish("끝");
}
