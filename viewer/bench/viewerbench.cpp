// 실제 호스트에 접속해 입력부터 표시까지 잰다. tests/latency/run-viewer.mjs가 부른다.
//   viewerbench <http://127.0.0.1:포트> <x> <y> <너비> <높이> <h264|h265> <막대 x> <막대 y> <막대 너비> <막대 수> [중계 포트, 없으면 0] [fps]
// 호스트의 LAN 모드 서버에 6자리 코드로 로그인한다. 코드는 표준 입력의 첫 줄로 받고 출력하지 않는다.
// 창은 포커스를 받지 않고, 호스트가 잡는 주 모니터에 있으면 캡처에서도 빠진다. 입력은 F20 키만 보낸다. 화면은 시험 창의 막대 밝기만 읽고 저장하지 않는다.
// 중계 포트를 주면 UDP가 그리로 간다. 호스트의 포트를 HOST로 알리고, 중계기가 준비됐다는 표준 입력 한 줄을 기다린다.
// 표준 입력: 코드, 그다음 press(F20을 한 번 보낸다), stop. 표준 출력: READY, PRESS, 끝날 때 FRAME 줄들. 시각은 QPC 마이크로초다.
#include "../core/StreamChoice.h"
#include "../windows/Stream.h"
#include "Above.h"
#include "Quiet.h"
#include <timeapi.h>
#include <cstdio>
#include <iostream>
#include <map>

using namespace viewer;

namespace {

int barX, barY, barW, bars;
std::map<UINT, int> numbers; // 표시 번호 → 막대가 뜻하는 수
struct Readback { ComPtr<ID3D11Texture2D> texture; UINT present = 0; bool busy = false; } ring[8];
unsigned nextRead;

void collect(ID3D11DeviceContext* c, bool wait) {
    for (Readback& r : ring) {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!r.busy || FAILED(c->Map(r.texture.Get(), 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) continue;
        const auto* row = static_cast<const uint8_t*>(m.pData);
        auto bit = [&](int i) { return row[i * barW + barW / 2] > 125; };
        int value = 0, parity = 0;
        for (int i = 0; i < 7; ++i) if (bit(i + 2)) { value |= 1 << i; parity ^= 1; }
        numbers[r.present] = bit(0) && !bit(1) && parity == int(bit(9)) ? value : -1;
        c->Unmap(r.texture.Get(), 0);
        r.busy = false;
    }
}

// 막대 줄만 복사해 두고 다음 프레임 때 읽는다. 기다리지 않으므로 표시를 늦추지 않는다.
void shown(ID3D11DeviceContext* c, const DecodedFrame& f, UINT present) {
    collect(c, false);
    Readback& r = ring[nextRead++ % std::size(ring)];
    if (r.busy) return;
    if (!r.texture) {
        ComPtr<ID3D11Device> device;
        c->GetDevice(&device);
        D3D11_TEXTURE2D_DESC d{};
        d.Width = UINT(barW * bars);
        d.Height = 2;
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_NV12;
        d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&d, nullptr, &r.texture))) return;
    }
    const D3D11_BOX box{UINT(f.left + barX), UINT(f.top + barY), 0, UINT(f.left + barX + barW * bars), UINT(f.top + barY + 2), 1};
    c->CopySubresourceRegion(r.texture.Get(), 0, 0, 0, 0, f.texture, f.slice, &box);
    r.present = present;
    r.busy = true;
}

// 시험용 호스트는 127.0.0.1에만 열리지만 LAN 모드의 응답에는 LAN 주소가 적힌다. 후보의 주소를 바꾸고, relay가 있으면
// 포트도 바꾼다. hostPort에는 원래 포트를 적는다.
std::string onLoopback(const std::string& sdp, const char* relay, std::string& hostPort) {
    std::string out;
    for (size_t at = 0; at < sdp.size();) {
        const size_t end = std::min(sdp.find('\n', at), sdp.size() - 1) + 1;
        std::string line = sdp.substr(at, end - at);
        at = end;
        if (line.rfind("a=candidate:", 0) == 0) {
            size_t from = 0;
            for (int i = 0; i < 4 && from != std::string::npos; ++i) from = line.find(' ', from + 1);
            const size_t to = from == std::string::npos ? from : line.find(' ', from + 1);
            const size_t last = to == std::string::npos ? to : line.find(' ', to + 1);
            if (last != std::string::npos) {
                hostPort = line.substr(to + 1, last - to - 1);
                line.replace(from + 1, last - from - 1, "127.0.0.1 " + (relay ? std::string(relay) : hostPort));
            }
        }
        out += line;
    }
    return out;
}

bool ready, ended, done;
Stream* current;
LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == Stream::kReady) { ready = true; return 0; }
    if (m == Stream::kEnded) { ended = true; return 0; }
    if (m == WM_SIZE) { if (current) current->resized(); return 0; }
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATEANDEAT;
    if (m == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, m, w, l);
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);
    Address address;
    if (argc < 11 || argc > 13 || !parseAddress(argv[1], address) || !address.loopback()) { std::puts("ERROR 인자"); return 2; }
    if (!quiet()) { std::puts("ERROR 사용 중이거나 화면이 꺼져 있음"); return 3; }
    const int x = atoi(argv[2]), y = atoi(argv[3]), w = atoi(argv[4]), h = atoi(argv[5]);
    const bool h265 = std::string(argv[6]) == "h265";
    barX = atoi(argv[7]) & ~1; barY = atoi(argv[8]) & ~1; barW = atoi(argv[9]); bars = atoi(argv[10]);
    WNDCLASSW c{};
    c.lpfnWndProc = proc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = L"OptiRemoteViewerBench";
    RegisterClassW(&c);
    const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, c.lpszClassName, L"OptiRemote viewer bench", WS_POPUP, x, y, w / 2, h / 2, nullptr, nullptr, c.hInstance, nullptr);
    if (MonitorFromWindow(window, MONITOR_DEFAULTTONULL) == MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY))
        SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE); // 자기 화면이 다시 잡혀 계속 바뀌지 않게 한다
    const bool relayed = argc >= 12 && atoi(argv[11]) > 0;

    HostClient client(address);
    RemoteStatus status;
    std::string detail, sdp, answer, id;
    if (const auto first = client.status(status, detail); first != HostClient::Result::NeedCode) { std::printf("ERROR 로그인 전인데 %d\n", int(first)); return 1; }
    std::string line;
    std::getline(std::cin, line);
    std::wstring code = widen(line);
    SecureZeroMemory(line.data(), line.size());
    if (const auto login = client.login(HostClient::Result::NeedCode, code, detail); login != HostClient::Result::Ok) { std::printf("ERROR 로그인 %d %s\n", int(login), detail.c_str()); return 1; }
    std::puts("LOGIN ok");
    if (client.status(status, detail) != HostClient::Result::Ok || status.displays.empty()) { std::printf("ERROR %s\n", detail.c_str()); return 1; }
    const RemoteDisplay* d = &status.displays[0];
    for (const auto& each : status.displays) if (each.primary) d = &each;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &info);
    EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
    const int fps = argc == 13 ? atoi(argv[12]) : chooseFps(d->refreshRate, mode.dmDisplayFrequency, d->width, d->height);

    Stream stream(window);
    stream.recordTimes(shown);
    if (!stream.createOffer(h265, !h265, sdp, &detail)) { std::printf("ERROR %s\n", detail.c_str()); return 1; }
    const std::string json = "{\"sdp\":" + jsonString(sdp) + ",\"displayID\":" + jsonString(d->id) + ",\"fps\":" + std::to_string(fps) +
                             ",\"audio\":false,\"showCursor\":false,\"clientId\":\"viewer-bench\",\"preferredCodec\":\"" + (h265 ? "H265" : "H264") + "\"}";
    if (client.offer(json, id, answer, detail) != HostClient::Result::Ok) { std::printf("ERROR %s\n", detail.c_str()); return 1; }
    std::string hostPort;
    answer = onLoopback(answer, relayed ? argv[11] : nullptr, hostPort);
    if (relayed) {
        std::printf("HOST %s\n", hostPort.c_str());
        std::fflush(stdout);
        std::getline(std::cin, line);
    }
    if (!stream.connect(answer, &detail)) { std::printf("ERROR %s\n", detail.c_str()); client.end(id); return 1; }
    ShowWindow(window, SW_SHOWNOACTIVATE);
    current = &stream;
    const DWORD thread = GetCurrentThreadId();
    std::thread([thread] {
        for (std::string line; std::getline(std::cin, line);) PostThreadMessageW(thread, line == "press" ? WM_APP + 60 : WM_APP + 61, 0, 0);
        PostThreadMessageW(thread, WM_APP + 61, 0, 0);
    }).detach();
    SetTimer(window, 1, 20000, nullptr);
    SetTimer(window, 2, 5000, nullptr);
    SetTimer(window, 3, 1500, nullptr); // 제품처럼 작은 창으로 뜬 뒤에 정한 크기가 된다
    std::string over = "확인 전";
    bool said = false;
    for (MSG m; !done && !ended && GetMessageW(&m, nullptr, 0, 0) > 0;) {
        DispatchMessageW(&m);
        if (ready && !said) { said = true; std::printf("READY %d %dx%d\n", fps, d->width, d->height); std::fflush(stdout); }
        if (m.message == WM_APP + 60) {
            const uint64_t at = tailrtc_viewer_now_us();
            stream.send(wire::key(true, false, 0, "F20"), false);
            stream.send(wire::key(false, false, 0, "F20"), false);
            std::printf("PRESS %llu\n", static_cast<unsigned long long>(at));
            std::fflush(stdout);
        }
        if (m.message == WM_APP + 61 || (m.message == WM_TIMER && m.hwnd == window && m.wParam == 1)) done = true;
        if (m.message == WM_TIMER && m.hwnd == window && m.wParam == 3) { KillTimer(window, 3); SetWindowPos(window, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE); }
        if (m.message == WM_TIMER && m.hwnd == window && m.wParam == 2) { KillTimer(window, 2); over = above(window); }
    }
    const std::string summary = stream.statistics();
    current = nullptr;
    stream.stop();
    client.end(id);
    DestroyWindow(window);
    size_t composed = 0;
    for (const FrameTimes& t : stream.times()) composed += t.composed;
    std::printf("STATS %s, composed %zu%s\n", summary.c_str(), composed, ended ? " (끊김)" : "");
    std::printf("ABOVE %s\n", over.c_str());
    for (const FrameTimes& t : stream.times()) {
        const auto n = numbers.find(t.present);
        std::printf("FRAME %u %d %llu %llu %llu %llu %llu\n", t.rtp, n == numbers.end() ? -9 : n->second, static_cast<unsigned long long>(t.firstPacket),
                    static_cast<unsigned long long>(t.lastPacket), static_cast<unsigned long long>(t.decoded), static_cast<unsigned long long>(t.presented),
                    static_cast<unsigned long long>(t.displayed));
    }
    std::puts("END");
}
