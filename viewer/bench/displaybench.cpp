// 디코딩과 표시에 걸리는 시간을 잰다. 화면은 읽지 않고, 만든 무늬를 제품의 인코더(media.lib)로 인코딩해 쓴다.
//   displaybench gen    <hevc|h264> <파일> [프레임 수] [폭 높이] [fps] [비트레이트] [scroll|busy]
//   displaybench check  <hevc|h264> <파일> [scroll|busy]      디코딩 결과를 원본 무늬와 비교한다(PSNR)
//   displaybench decode <hevc|h264> <파일> <fps> <프레임 수>   창 없이 GPU 디코딩 시간을 잰다
//   displaybench show   <hevc|h264> <파일> <fps> <초> <latest|latest-tear|now|now-tear> <full|window> [이름=값]...
//     latest: Pacer.h의 규칙대로 표시한다(제품이 쓰는 방식). now: 받는 대로 표시 명령을 넣는다
//     합성되는 조건을 가릴 때 하나씩 바꾼다. 괄호 안이 기본값이다.
//     front=1 창을 앞 창으로 만든다(0)   top=0 맨 위 창으로 두지 않는다(1)   mon=2 주 모니터가 아닌 모니터(1)
//     exclude=1 캡처에서 뺀다(0)   capture=1 같은 모니터를 데스크톱 복제로, 2 제품의 호스트가 쓰는 방식(WGC)으로 잡는다.
//     3 WGC로 다른 모니터를 잡는다. 그림은 읽지 않는다(0)
//     hint=1 제품의 안내 창과 같은 창을 위에 둔다(0)
//     hint=<초> 이만큼 지나면 안내 창을 없앤다. 1이면 끝까지 둔다   turn=0 세워 둔 모니터에서도 미리 돌려 그리지 않는다(1)
//     label=1 제품처럼 안내 문구를 영상 안에 그린다(0)
//     leave=<초> 이만큼 지나면 원래 앞 창으로 돌려놓고 계속 표시한다(0, 안 함)
//   displaybench corners <모니터 1|2> <full|window>             그림과 안내 문구가 제자리에 똑바로 나오는지 화면의 점 몇 개로 본다
//   displaybench idle   <최대 대기 초>                         마지막 입력 후 45초가 지날 때까지 기다린다
// show는 마지막 입력 후 45초가 지나지 않았으면 창을 띄우지 않고, 20초를 넘기지 않으며, 입력이 들어오면 바로 닫는다.
// 창은 포커스를 받지 않는다(WS_EX_NOACTIVATE).
#include <windows.h>
#include <d3d11_4.h>
#include <timeapi.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../windows/Decoder.h"
#include "../windows/Presenter.h"
#include "../core/Pacer.h"
#include "Above.h"
#include "Quiet.h"
#include "media/Desktop.h"
#include "media/Encoder.h"
using namespace viewer;

static double nowMs() {
    static const double f = [] { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return double(v.QuadPart); }();
    LARGE_INTEGER q; QueryPerformanceCounter(&q);
    return double(q.QuadPart) * 1000.0 / f;
}
static double qpcMs(LARGE_INTEGER q) {
    static const double f = [] { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return double(v.QuadPart); }();
    return double(q.QuadPart) * 1000.0 / f;
}
[[noreturn]] static void die(const char* what, long code) { std::printf("실패 %s 0x%lx\n", what, code); std::fflush(stdout); std::exit(1); }
#define HR(x) do { HRESULT h_ = (x); if (FAILED(h_)) die(#x, h_); } while (0)

struct Pct { double p50, p95, min, max; size_t n; };
static Pct pct(std::vector<double> v) {
    if (v.empty()) return {};
    std::sort(v.begin(), v.end());
    return {v[v.size() / 2], v[std::min(v.size() - 1, size_t(double(v.size()) * .95))], v.front(), v.back(), v.size()};
}
static void line(const char* name, const std::vector<double>& v) {
    const Pct p = pct(v);
    std::printf("  %-46s 중앙값 %6.2f  p95 %6.2f  최소 %6.2f  최대 %6.2f  n=%zu\n", name, p.p50, p.p95, p.min, p.max, p.n);
}

struct Gpu {
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; ComPtr<ID3D11DeviceContext4> ctx4; ComPtr<ID3D11Device5> dev5;
    Gpu() {
        HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx));
        HR(ctx.As(&ctx4)); HR(dev.As(&dev5));
        ComPtr<ID3D11Multithread> mt; HR(ctx.As(&mt)); mt->SetMultithreadProtected(TRUE);
    }
};

// 글자처럼 가는 획이 많은 무늬 위에서 960x540 영역이 프레임마다 바뀐다(tests/latency의 motion과 같은 크기).
// scroll은 옆으로 조금씩 밀려 움직임 벡터만으로 풀리고, busy는 매번 다른 그림이라 비트레이트를 다 쓴다.
struct Pattern {
    bool busy;
    ComPtr<ID3D11Texture2D> strip, screen, nv12;
    ComPtr<ID3D11VideoContext> vc; ComPtr<ID3D11VideoProcessorEnumerator> en; ComPtr<ID3D11VideoProcessor> vp;
    ComPtr<ID3D11VideoProcessorInputView> in; ComPtr<ID3D11VideoProcessorOutputView> out;
    Gpu& g;
    Pattern(Gpu& gpu, int w, int h, bool busy_) : busy(busy_), g(gpu) {
        const int sw = w + 512;
        std::vector<uint32_t> px(size_t(sw) * h);
        for (int y = 0; y < h; ++y) for (int x = 0; x < sw; ++x) {
            const uint32_t v = ((uint32_t(x) * 2654435761u) ^ (uint32_t(y >> 3) * (busy ? 2246822519u : 40503u))) >> 24;
            const uint32_t c = (((x >> 2) & 3) == 0 && ((y >> 1) & 7) < 5) ? v : 235u;
            px[size_t(y) * sw + x] = 0xff000000u | c | (c << 8) | (c << 16);
        }
        D3D11_TEXTURE2D_DESC td{UINT(sw), UINT(h), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_SUBRESOURCE_DATA init{px.data(), UINT(sw * 4), 0};
        HR(g.dev->CreateTexture2D(&td, &init, &strip));
        td.Width = w; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        HR(g.dev->CreateTexture2D(&td, nullptr, &screen));
        td.Format = DXGI_FORMAT_NV12; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        HR(g.dev->CreateTexture2D(&td, nullptr, &nv12));
        ComPtr<ID3D11VideoDevice> vd; HR(g.dev.As(&vd)); HR(g.ctx.As(&vc));
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, UINT(w), UINT(h), {60, 1}, UINT(w), UINT(h), D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
        HR(vd->CreateVideoProcessorEnumerator(&cd, &en)); HR(vd->CreateVideoProcessor(en.Get(), 0, &vp));
        ComPtr<ID3D11VideoContext1> vc1; HR(vc.As(&vc1));
        vc1->VideoProcessorSetStreamColorSpace1(vp.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        vc1->VideoProcessorSetOutputColorSpace1(vp.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{0, D3D11_VPIV_DIMENSION_TEXTURE2D, {0, 0}}; D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{D3D11_VPOV_DIMENSION_TEXTURE2D};
        HR(vd->CreateVideoProcessorInputView(screen.Get(), en.Get(), &iv, &in)); HR(vd->CreateVideoProcessorOutputView(nv12.Get(), en.Get(), &ov, &out));
        const D3D11_BOX all{0, 0, 0, UINT(w), UINT(h), 1};
        g.ctx->CopySubresourceRegion(screen.Get(), 0, 0, 0, 0, strip.Get(), 0, &all);
    }
    ID3D11Texture2D* frame(int i) {
        const UINT x = UINT(busy ? (i * 173) % 509 : (i * 7) % 512), y = UINT(busy ? (i * 97) % 499 : 0);
        const D3D11_BOX b{x, y, 0, x + 960, y + 540, 1};
        g.ctx->CopySubresourceRegion(screen.Get(), 0, 40, 144, 0, strip.Get(), 0, &b);
        D3D11_VIDEO_PROCESSOR_STREAM s{}; s.Enable = TRUE; s.pInputSurface = in.Get();
        HR(vc->VideoProcessorBlt(vp.Get(), out.Get(), 0, 1, &s));
        return nv12.Get();
    }
};

struct Clip { uint32_t width = 0, height = 0; std::vector<std::vector<uint8_t>> frames; };
static Clip load(const char* path) {
    Clip c; FILE* f = nullptr;
    if (fopen_s(&f, path, "rb")) die("파일 열기", 0);
    uint32_t head[2];
    if (fread(head, 4, 2, f) != 2) die("파일 머리", 0);
    c.width = head[0]; c.height = head[1];
    for (uint32_t n; fread(&n, 4, 1, f) == 1 && n < (64u << 20);) { std::vector<uint8_t> b(n); if (fread(b.data(), 1, n, f) != n) break; c.frames.push_back(std::move(b)); }
    fclose(f);
    if (c.frames.empty()) die("프레임 없음", 0);
    return c;
}

static int gen(Codec codec, const char* path, int count, int w, int h, int fps, int bitrate, bool busy) {
    Gpu g; Pattern pattern(g, w, h, busy);
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb")) die("파일 쓰기", 0);
    const uint32_t head[2] = {uint32_t(w), uint32_t(h)}; fwrite(head, 4, 2, f);
    tv::Encoder enc; std::string err; std::mutex m; std::condition_variable cv; int got = 0; size_t total = 0;
    if (!enc.open(g.dev.Get(), codec == Codec::Hevc ? "hevc_mf" : "h264_mf", w, h, fps, bitrate, nullptr, &err)) { std::printf("인코더: %s\n", err.c_str()); return 1; }
    enc.setPacketCallback([&](const tv::EncodedPacket& p) {
        std::lock_guard lk(m); const uint32_t n = uint32_t(p.size); fwrite(&n, 4, 1, f); fwrite(p.data, 1, p.size, f); total += p.size; ++got; cv.notify_all();
    });
    for (int i = 0; i < count; ++i) {
        if (!enc.encode(pattern.frame(i), int64_t(i) * 90000 / fps, i == 0, &err)) { std::printf("인코더: %s\n", err.c_str()); return 1; }
        std::unique_lock lk(m);
        if (!cv.wait_for(lk, std::chrono::seconds(2), [&] { return got > i; })) { std::printf("인코더가 %d번째 프레임을 내지 않음\n", i); return 1; }
    }
    { std::lock_guard lk(m); fclose(f); }
    std::printf("%s 프레임 %d개, 평균 %zu바이트 (%s)\n", path, got, total / size_t(got), enc.friendlyName().c_str());
    std::fflush(stdout);
    ExitProcess(0);
}

static std::vector<uint8_t> readNv12(Gpu& g, ID3D11Texture2D* tex, UINT slice, int w, int h) {
    D3D11_TEXTURE2D_DESC td; tex->GetDesc(&td);
    td.ArraySize = 1; td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st; HR(g.dev->CreateTexture2D(&td, nullptr, &st));
    g.ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, tex, slice, nullptr);
    D3D11_MAPPED_SUBRESOURCE map; HR(g.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &map));
    std::vector<uint8_t> out(size_t(w) * h * 3 / 2);
    auto* src = static_cast<const uint8_t*>(map.pData);
    for (int y = 0; y < h; ++y) std::memcpy(&out[size_t(y) * w], src + size_t(y) * map.RowPitch, size_t(w));
    for (int y = 0; y < h / 2; ++y) std::memcpy(&out[size_t(h + y) * w], src + size_t(td.Height + y) * map.RowPitch, size_t(w));
    g.ctx->Unmap(st.Get(), 0);
    return out;
}

static int check(Codec codec, const char* path, bool busy) {
    Gpu g; const Clip clip = load(path); const int w = int(clip.width), h = int(clip.height);
    Pattern pattern(g, w, h, busy); Decoder dec(g.dev.Get(), codec);
    std::vector<double> luma, chroma;
    for (size_t i = 0; i < clip.frames.size(); ++i) {
        ID3D11Texture2D* want = pattern.frame(int(i));
        DecodedFrame f; const auto r = dec.decode(clip.frames[i].data(), clip.frames[i].size(), f);
        if (r != Decoder::Result::Frame) { std::printf("%zu번째 프레임 디코딩 실패(%d) %s\n", i, int(r), dec.error().c_str()); return 1; }
        if (f.width != w || f.height != h) { std::printf("크기가 다름 %dx%d\n", f.width, f.height); return 1; }
        if (i % 10 && i + 1 != clip.frames.size()) continue;
        const auto a = readNv12(g, want, 0, w, h), b = readNv12(g, f.texture, f.slice, w, h);
        double e[2]{};
        const size_t split = size_t(w) * h;
        for (size_t k = 0; k < a.size(); ++k) { const double d = double(a[k]) - b[k]; e[k >= split] += d * d; }
        auto psnr = [](double sum, size_t n) { return sum == 0 ? 99.0 : 10 * std::log10(255.0 * 255.0 * double(n) / sum); };
        luma.push_back(psnr(e[0], split)); chroma.push_back(psnr(e[1], split / 2));
    }
    std::printf("%s: %zu개 모두 디코딩\n", path, clip.frames.size());
    line("밝기 PSNR (dB)", luma); line("색 PSNR (dB)", chroma);
    // 참조 프레임을 잘못 넘기면 뒤로 갈수록 그림이 깨진다. 마지막까지 화질이 유지되는지가 판정 기준이다.
    const bool ok = pct(luma).min > 28 && pct(chroma).min > 28;
    std::printf("%s\n", ok ? "통과" : "실패");
    return ok ? 0 : 1;
}

// 비트스트림을 넘긴 때부터 GPU가 그 그림을 다 풀어 다음 명령이 읽을 수 있을 때까지를 잰다.
// 그림을 읽는 작은 복사 뒤에 펜스를 걸고, 디코딩 없이 같은 복사만 한 시간도 함께 재서 뺄 수 있게 한다.
static int decodeTime(Codec codec, const char* path, double fps, int count) {
    Gpu g; const Clip clip = load(path); Decoder dec(g.dev.Get(), codec);
    ComPtr<ID3D11Fence> fence; HR(g.dev5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    D3D11_TEXTURE2D_DESC td{16, 16, 1, 1, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ComPtr<ID3D11Texture2D> probe; HR(g.dev->CreateTexture2D(&td, nullptr, &probe));
    UINT64 v = 0; DecodedFrame f;
    auto finish = [&] {
        const D3D11_BOX b{0, 0, 0, 16, 16, 1};
        g.ctx->CopySubresourceRegion(probe.Get(), 0, 0, 0, 0, f.texture, f.slice, &b);
        HR(fence->SetEventOnCompletion(++v, ev)); HR(g.ctx4->Signal(fence.Get(), v)); g.ctx->Flush();
        WaitForSingleObject(ev, 1000);
        return nowMs();
    };
    std::vector<double> total, submit, base;
    double next = nowMs() + 20;
    for (int i = 0; i < count; ++i) {
        for (double left; (left = next - nowMs()) > 0;) if (left > 2.5) Sleep(1); else YieldProcessor();
        next += 1000.0 / fps;
        const auto& au = clip.frames[size_t(i) % clip.frames.size()];
        const double t0 = nowMs();
        if (dec.decode(au.data(), au.size(), f) != Decoder::Result::Frame) { std::printf("디코딩 실패 %s\n", dec.error().c_str()); return 1; }
        const double t1 = nowMs(), t2 = finish();
        const double t3 = nowMs(), t4 = finish();
        if (i >= 75) { submit.push_back(t1 - t0); total.push_back(t2 - t0); base.push_back(t4 - t3); }
    }
    std::printf("디코딩 %s %ux%u %.1ffps\n", codec == Codec::Hevc ? "HEVC" : "H.264", clip.width, clip.height, fps);
    line("디코딩 명령을 넣는 CPU 시간", submit);
    line("넘긴 때부터 GPU가 다 풀 때까지", total);
    line("그중 재는 데 든 시간(복사와 펜스만)", base);
    return 0;
}

struct Shown { double arrive = 0, submitted = 0, drawn = 0, display = 0; UINT present = 0; };

struct Options {
    int front = 0, top = 1, mon = 1, exclude = 0, capture = 0, hint = 0, label = 0, leave = 0, turn = 1;
    std::string text;
    bool set(const std::string& a) {
        const size_t eq = a.find('=');
        const std::string k = a.substr(0, eq), v = eq == std::string::npos ? "" : a.substr(eq + 1);
        struct { const char* name; int* to; } const all[] = {{"front", &front}, {"top", &top}, {"mon", &mon}, {"exclude", &exclude}, {"capture", &capture},
            {"hint", &hint}, {"label", &label}, {"leave", &leave}, {"turn", &turn}};
        text += " " + a;
        for (const auto& o : all) if (k == o.name) { *o.to = atoi(v.c_str()); return true; }
        return false;
    }
};

static HMONITOR monitorAt(int index) {
    if (index <= 1) return MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    HMONITOR found = nullptr;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM out) -> BOOL {
        MONITORINFO i{sizeof(i)}; GetMonitorInfoW(m, &i);
        if (i.dwFlags & MONITORINFOF_PRIMARY) return TRUE;
        *reinterpret_cast<HMONITOR*>(out) = m; return FALSE;
    }, LPARAM(&found));
    return found;
}

// 모니터를 잡기만 하고 그림은 읽지 않는다.
static void captureLoop(HMONITOR monitor, std::atomic_bool& stop, std::atomic<int>& frames) {
    ComPtr<IDXGIFactory1> factory; ComPtr<IDXGIAdapter1> adapter; ComPtr<IDXGIOutput> output; ComPtr<IDXGIOutput1> chosen;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
    for (UINT a = 0; !chosen && factory->EnumAdapters1(a, &adapter) == S_OK; ++a)
        for (UINT o = 0; !chosen && adapter->EnumOutputs(o, &output) == S_OK; ++o) {
            DXGI_OUTPUT_DESC d{}; output->GetDesc(&d);
            if (d.Monitor == monitor) output.As(&chosen);
        }
    ComPtr<ID3D11Device> dev; ComPtr<IDXGIOutputDuplication> dup;
    if (!chosen || FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr))) return;
    while (!stop) {
        if (!dup && FAILED(chosen->DuplicateOutput(dev.Get(), &dup))) { Sleep(50); continue; }
        DXGI_OUTDUPL_FRAME_INFO info{}; ComPtr<IDXGIResource> r;
        const HRESULT hr = dup->AcquireNextFrame(50, &info, &r);
        if (hr == S_OK) { if (info.LastPresentTime.QuadPart) ++frames; dup->ReleaseFrame(); }
        else if (hr != DXGI_ERROR_WAIT_TIMEOUT) dup.Reset();
    }
}

static void hostCaptureLoop(HMONITOR monitor, std::atomic_bool& stop, std::atomic<int>& frames) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::unique_ptr<tv::Desktop> desktop;
    for (const auto& d : tv::displays()) if (d.monitor == monitor) desktop = tv::Desktop::create(d);
    while (desktop && !stop) {
        const auto r = desktop->captureFrame(50);
        if (r == tv::CaptureResult::Frame) ++frames;
        else if (r != tv::CaptureResult::Timeout) break;
    }
    if (desktop) std::printf("캡처 방식 %s\n", desktop->captureMode());
    desktop.reset();
    CoUninitialize();
}

static int show(Codec codec, const char* path, double fps, double seconds, bool latest, bool tear, bool full, const Options& o) {
    const DWORD idle = idleMs();
    if (idle < 45000) { std::printf("마지막 입력 후 %.0f초라 창을 띄우지 않음\n", idle / 1000.0); return 3; }
    seconds = std::min(seconds, 20.0);
    Gpu g; const Clip clip = load(path); Decoder dec(g.dev.Get(), codec);
    const HMONITOR monitor = monitorAt(o.mon);
    MONITORINFOEXW mi{}; mi.cbSize = sizeof(mi); if (!GetMonitorInfoW(monitor, &mi)) { std::printf("모니터 없음\n"); return 2; }
    RECT r = mi.rcMonitor;
    if (!full) InflateRect(&r, -(r.right - r.left) / 8, -(r.bottom - r.top) / 8);
    DEVMODEW dm{}; dm.dmSize = sizeof(dm); EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"OptiRemoteDisplayBench"; wc.hbrBackground = HBRUSH(GetStockObject(BLACK_BRUSH));
    RegisterClassW(&wc);
    const HWND before = GetForegroundWindow();
    LASTINPUTINFO start{sizeof(start)}; GetLastInputInfo(&start);
    std::atomic_bool stop{false};
    HWND hwnd = CreateWindowExW((o.front ? 0 : WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW) | (o.top ? WS_EX_TOPMOST : 0), wc.lpszClassName, L"", WS_POPUP, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (o.exclude) SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);
    Presenter p(o.turn != 0); std::string err;
    if (!p.open(g.dev.Get(), hwnd, &err)) { std::printf("%s\n", err.c_str()); return 1; }
    ComPtr<ID3D11Fence> fence; HR(g.dev5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    struct Mark { Gpu* g; ID3D11Fence* fence; UINT64 v; } mark{&g, fence.Get(), 0};
    p.beforePresentContext = &mark;
    p.beforePresent = [](void* c) { auto* k = static_cast<Mark*>(c); k->g->ctx4->Signal(k->fence, ++k->v); };
    std::vector<Shown> all; all.reserve(size_t(fps * seconds) + 16);
    std::vector<double> drawn(all.capacity() + 1);
    std::atomic<UINT64> submitted{0};
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::thread gpuDone([&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        for (UINT64 v = 1; v < drawn.size(); ++v) {
            while (submitted.load() < v) { if (stop) return; WaitForSingleObject(wake, 50); }
            fence->SetEventOnCompletion(v, nullptr);
            drawn[size_t(v)] = nowMs();
        }
    });
    std::atomic<int> captured{0};
    std::thread capturing; if (o.capture) capturing = std::thread([&] { (o.capture == 1 ? captureLoop : hostCaptureLoop)(o.capture == 3 ? monitorAt(3 - o.mon) : monitor, stop, captured); });
    struct Stat { UINT present, refresh, sync; double qpc; int mode; };
    std::vector<Stat> stats; UINT lastPresent = 0; HRESULT statsError = S_OK; Pacer pacer;
    ComPtr<IDXGISwapChainMedia> media; p.swapChain()->QueryInterface(IID_PPV_ARGS(&media));
    auto poll = [&] {
        DXGI_FRAME_STATISTICS_MEDIA s{};
        const HRESULT hr = media ? media->GetFrameStatisticsMedia(&s) : E_NOINTERFACE;
        if (FAILED(hr)) { statsError = hr; return; }
        if (s.PresentCount == lastPresent) return;
        lastPresent = s.PresentCount;
        if (!stats.empty() && s.SyncRefreshCount != stats.front().sync) pacer.setRefresh(qpcMs(s.SyncQPCTime), (qpcMs(s.SyncQPCTime) - stats.front().qpc) / double(s.SyncRefreshCount - stats.front().sync));
        stats.push_back({s.PresentCount, s.PresentRefreshCount, s.SyncRefreshCount, qpcMs(s.SyncQPCTime), int(s.CompositionMode)});
    };
    if (o.front) {
        const DWORD other = before ? GetWindowThreadProcessId(before, nullptr) : 0, me = GetCurrentThreadId();
        const bool attached = other && other != me && AttachThreadInput(me, other, TRUE);
        ShowWindow(hwnd, SW_SHOW); SetForegroundWindow(hwnd);
        if (attached) AttachThreadInput(me, other, FALSE);
    } else ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    HWND hintWindow = nullptr;
    if (o.hint) {
        const UINT dpi = GetDpiForWindow(hwnd); const int w = MulDiv(420, int(dpi), 96), h = MulDiv(34, int(dpi), 96);
        hintWindow = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_LAYERED, L"STATIC", L"", WS_POPUP | WS_BORDER,
                                     (r.left + r.right - w) / 2, r.top + h, w, h, hwnd, nullptr, nullptr, nullptr);
        SetLayeredWindowAttributes(hintWindow, 0, 230, LWA_ALPHA); ShowWindow(hintWindow, SW_SHOWNOACTIVATE);
    }
    const bool front = GetForegroundWindow() == hwnd;
    if (!p.resize(&err)) { std::printf("%s\n", err.c_str()); return 1; } // 제품은 창 크기가 바뀔 때 한다
    if (o.label) p.setLabel({std::vector<uint32_t>(420 * 34, 0xfff0f0f0u), 420, 34});
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    bool aborted = false, failed = false;
    FILETIME cpu0[3], cpu1[3]; GetSystemTimes(&cpu0[0], &cpu0[1], &cpu0[2]);
    const double t0 = nowMs() + 1000, end = t0 + seconds * 1000;
    const int warm = int(fps);
    size_t arrived = 0;
    DecodedFrame pending{}; double pendingAt = 0;
    const PresentMode mode = tear ? PresentMode::Tearing : latest ? PresentMode::Queue : PresentMode::Newest;
    auto present = [&] {
        Shown s; s.arrive = pendingAt;
        if (!p.show(pending, mode, &err)) { std::printf("%s\n", err.c_str()); failed = true; return; }
        s.submitted = nowMs();
        p.swapChain()->GetLastPresentCount(&s.present);
        all.push_back(s); submitted.store(all.size()); SetEvent(wake);
        pending.texture = nullptr; pacer.presented();
    };
    std::string over; bool left1 = false;
    for (int i = 0; !aborted && !failed; ++i) {
        const double at = t0 + i * 1000.0 / fps;
        if (at > end) break;
        if (o.leave && !left1 && at > t0 + o.leave * 1000) { left1 = true; if (before && IsWindow(before)) SetForegroundWindow(before); }
        if (o.hint > 1 && hintWindow && at > t0 + o.hint * 1000) { DestroyWindow(hintWindow); hintWindow = nullptr; }
        if (over.empty() && at > t0 + seconds * 900) over = above(hwnd);
        for (double left; !aborted && !failed && (left = at - nowMs()) > 0;) {
            poll();
            MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            LASTINPUTINFO l{sizeof(l)}; GetLastInputInfo(&l);
            if (l.dwTime != start.dwTime) aborted = true;
            if (latest && pacer.waitingForDisplay()) { if (WaitForSingleObject(p.frameLatencyWaitable(), left > 2.5 ? 1 : 0) == WAIT_OBJECT_0) pacer.displayReady(nowMs()); }
            else if (left > 2.5) Sleep(1); else YieldProcessor();
            if (latest && pacer.shouldPresent(nowMs())) present();
        }
        if (aborted || failed) break;
        const auto& au = clip.frames[size_t(i) % clip.frames.size()];
        ++arrived;
        DecodedFrame f;
        if (dec.decode(au.data(), au.size(), f, &pending) != Decoder::Result::Frame) { std::printf("디코딩 실패 %s\n", dec.error().c_str()); break; }
        // 실제로 받은 때가 아니라 받기로 한 때부터 잰다. 앞 일이 밀려 늦어진 시간도 지연이기 때문이다.
        pending = f; pendingAt = at;
        if (latest && pacer.waitingForDisplay() && WaitForSingleObject(p.frameLatencyWaitable(), 0) == WAIT_OBJECT_0) pacer.displayReady(nowMs());
        pacer.frameArrived();
        if (!latest || pacer.shouldPresent(nowMs())) present();
    }
    GetSystemTimes(&cpu1[0], &cpu1[1], &cpu1[2]);
    auto spent = [&](int i) { return double((uint64_t(cpu1[i].dwHighDateTime) << 32 | cpu1[i].dwLowDateTime) - (uint64_t(cpu0[i].dwHighDateTime) << 32 | cpu0[i].dwLowDateTime)); };
    const double cpuUse = 100 * (1 - spent(0) / (std::max)(1.0, spent(1) + spent(2)));
    for (int i = 0; i < 40 && !aborted; ++i) { Sleep(1); poll(); }
    DEVMODEW during{}; during.dmSize = sizeof(during); EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &during);
    const bool frontEnd = GetForegroundWindow() == hwnd;
    CURSORINFO cursor{sizeof(cursor)}; GetCursorInfo(&cursor);
    if (frontEnd && before && IsWindow(before)) SetForegroundWindow(before);
    ShowWindow(hwnd, SW_HIDE);
    stop = true; SetEvent(wake); gpuDone.join(); if (capturing.joinable()) capturing.join();
    if (hintWindow) DestroyWindow(hintWindow);
    DestroyWindow(hwnd);
    const HWND after = GetForegroundWindow();
    DEVMODEW later{}; later.dmSize = sizeof(later); EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &later);
    auto same = [&](const DEVMODEW& m) { return m.dmPelsWidth == dm.dmPelsWidth && m.dmPelsHeight == dm.dmPelsHeight && m.dmDisplayFrequency == dm.dmDisplayFrequency; };

    // 화면 주기는 통계의 새로 고침 번호와 시각으로 구한다.
    double period = 0;
    if (stats.size() > 2 && stats.back().sync != stats.front().sync) period = (stats.back().qpc - stats.front().qpc) / double(stats.back().sync - stats.front().sync);
    for (const Stat& s : stats) for (Shown& f : all) if (f.present == s.present) f.display = s.qpc - double(int(s.sync - s.refresh)) * period;
    std::vector<double> submit, gpu, shownAll, mid, midVsync, afterDraw;
    size_t unseen = 0;
    int modes[4]{}; for (const Stat& s : stats) ++modes[s.mode & 3];
    // 주사선이 화면 가운데를 지나는 때. 보이지 않는 구간은 전체 줄의 약 3%로 잡는다.
    const double middle = period * 0.97 / 2;
    for (size_t i = size_t(warm); i < all.size(); ++i) {
        Shown& s = all[i]; s.drawn = drawn[i + 1];
        submit.push_back(s.submitted - s.arrive);
        if (s.drawn > 0) gpu.push_back(s.drawn - s.arrive);
        if (s.display <= 0) ++unseen;
        else { shownAll.push_back(s.display - s.arrive); midVsync.push_back(s.display + middle - s.arrive); if (s.drawn > 0) afterDraw.push_back(s.display - s.drawn); }
        if (tear && s.drawn > 0 && !stats.empty() && period > 0) {
            // 그린 직후 화면이 바뀌므로, 그 뒤 주사선이 화면 가운데를 처음 지나는 때가 가운데 줄에 보이는 때다.
            double line = std::fmod(stats.back().qpc + middle - s.drawn, period); if (line < 0) line += period;
            mid.push_back(s.drawn + line - s.arrive);
        }
    }
    std::printf("%s %s%s %s %.2ffps  화면 %lux%lu %luHz(실제 %.3fms)  합성 %d, 오버레이 %d, 독립 플립 %d%s\n", codec == Codec::Hevc ? "HEVC" : "H.264",
        latest ? "latest" : "now", tear ? "-tear" : "", full ? "full" : "window", fps, dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayFrequency, period, modes[0], modes[1], modes[2], aborted ? "  (입력이 들어와 중단)" : "");
    line("받은 때부터 표시 명령을 넣기까지", submit);
    line("받은 때부터 GPU가 풀고 그릴 때까지", gpu);
    line("GPU가 그린 뒤 화면 주기 시작까지", afterDraw);
    line("받은 때부터 표시된 화면 주기 시작까지", shownAll);
    if (!tear) line("받은 때부터 화면 가운데 줄까지", midVsync);
    else line("찢어지게 표시할 때 화면 가운데 줄까지(계산)", mid);
    std::printf("  받은 프레임 %zu, 표시 전에 새 프레임으로 바뀐 것 %u, 표시 시각을 못 얻은 것 %zu\n", arrived, pacer.dropped(), unseen);
    std::printf("  그린 뒤 한 주기 넘게 기다린 것 %zu / %zu,  PC 전체 CPU %.0f%%\n", size_t(std::count_if(afterDraw.begin(), afterDraw.end(), [&](double v) { return v > period; })), afterDraw.size(), cpuUse);
    std::printf("  앞 창 유지: %s\n", before == after ? "예" : "아니오");
    std::printf("  조건%s: 앞 창 %d→%d, 돌려 그림 %d, 화면 설정 %s, 캡처된 프레임 %d, 상태가 바뀐 때(ms)", o.text.c_str(), front, frontEnd, p.turn(), same(during) && same(later) ? "그대로" : "바뀜", captured.load());
    for (size_t i = 0, n = 0; i < stats.size() && n < 12; ++i) if (!i || stats[i].mode != stats[i - 1].mode) { std::printf(" %.0f:%s", stats[i].qpc - t0, stats[i].mode == 0 ? "합성" : stats[i].mode == 1 ? "오버레이" : "기타"); ++n; }
    if (statsError != S_OK) std::printf(" (통계 오류 0x%lx)", static_cast<unsigned long>(statsError));
    std::printf("\n  위에 있던 창: %s,  마우스 포인터 %s\n", over.c_str(), !(cursor.flags & CURSOR_SHOWING) ? "안 보임" : PtInRect(&r, cursor.ptScreenPos) ? "창 안" : "창 밖");
    return aborted ? 4 : 0;
}

// 네 귀퉁이의 밝기가 다른 그림과 안내 문구를 띄우고, 화면에서 우리 창 안의 점 여섯 개만 읽어 제자리에 똑바로 나오는지 본다.
static int corners(int mon, bool full) {
    if (idleMs() < 45000) { std::printf("사용 중이라 창을 띄우지 않음\n"); return 3; }
    Gpu g; constexpr int W = 1280, H = 720; const uint8_t luma[4] = {60, 110, 160, 210};
    std::vector<uint8_t> px(W * H * 3 / 2, 128);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) px[size_t(y) * W + x] = luma[(y >= H / 2) * 2 + (x >= W / 2)];
    D3D11_TEXTURE2D_DESC td{W, H, 1, 1, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DECODER, 0, 0};
    const D3D11_SUBRESOURCE_DATA init{px.data(), W, 0}; ComPtr<ID3D11Texture2D> tex; HR(g.dev->CreateTexture2D(&td, &init, &tex));
    DecodedFrame f{}; f.texture = tex.Get(); f.width = W; f.height = H;
    MONITORINFO mi{sizeof(mi)}; if (!GetMonitorInfoW(monitorAt(mon), &mi)) return 2;
    RECT r = mi.rcMonitor; if (!full) InflateRect(&r, -(r.right - r.left) / 8, -(r.bottom - r.top) / 8);
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"OptiRemoteDisplayBench"; RegisterClassW(&wc);
    const HWND w = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    Presenter p; std::string err; bool ok = p.open(g.dev.Get(), w, &err);
    ShowWindow(w, SW_SHOWNOACTIVATE);
    p.setLabel({std::vector<uint32_t>(420 * 34, 0xff0000ffu), 420, 34}); // 파랑
    ok = ok && p.resize(&err);
    for (int i = 0; ok && i < 20; ++i) { ok = p.show(f, PresentMode::Queue, &err); Sleep(15); }
    if (!ok) { std::printf("%s\n", err.c_str()); return 1; }
    const RECT v = p.videoRect(); const int vw = v.right - v.left, vh = v.bottom - v.top;
    HDC dc = GetDC(nullptr); int bad = 0, last = -1;
    for (int i = 0; i < 4; ++i) {
        const COLORREF c = GetPixel(dc, r.left + v.left + vw * (i % 2 ? 3 : 1) / 4, r.top + v.top + vh * (i / 2 ? 3 : 1) / 4);
        const int want = (luma[i] - 16) * 255 / 219, got = GetGValue(c); bad += std::abs(got - want) > 6 || got <= last; last = got;
    }
    const COLORREF label = GetPixel(dc, r.left + (r.right - r.left) / 2, r.top + 51), bar = GetPixel(dc, r.left + 2, r.top + 2);
    bad += GetBValue(label) < 200 || GetGValue(label) > 60; bad += v.top > 4 && bar != 0;
    ReleaseDC(nullptr, dc); DestroyWindow(w);
    std::printf("모니터 %d %s: 돌려 그림 %d, 영상 %dx%d, %s\n", mon, full ? "full" : "window", p.turn(), vw, vh, bad ? "실패" : "통과");
    return bad ? 1 : 0;
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);
    HR(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "idle" && argc == 3) {
        for (const double end = nowMs() + atof(argv[2]) * 1000; nowMs() < end; Sleep(500)) if (quiet()) return 0;
        return 3;
    }
    if (cmd == "corners" && argc == 4) return corners(atoi(argv[2]), std::string(argv[3]) == "full");
    if (argc < 4) { std::printf("사용법은 displaybench.cpp의 머리말을 본다\n"); return 2; }
    const Codec codec = std::string(argv[2]) == "h264" ? Codec::H264 : Codec::Hevc;
    auto num = [&](int i, double d) { return argc > i ? atof(argv[i]) : d; };
    if (cmd == "gen") return gen(codec, argv[3], int(num(4, 600)), int(num(5, 2560)), int(num(6, 1440)), int(num(7, 75)), int(num(8, 16588800)), argc > 9 && std::string(argv[9]) == "busy");
    if (cmd == "check") return check(codec, argv[3], argc > 4 && std::string(argv[4]) == "busy");
    if (cmd == "decode") return decodeTime(codec, argv[3], num(4, 75), int(num(5, 900)));
    if (cmd == "show" && argc >= 8) {
        const std::string m = argv[6];
        Options o;
        for (int i = 8; i < argc; ++i) if (!o.set(argv[i])) { std::printf("모르는 조건 %s\n", argv[i]); return 2; }
        return show(codec, argv[3], num(4, 74.5), num(5, 15), m.starts_with("latest"), m.ends_with("tear"), std::string(argv[7]) == "full", o);
    }
    return 2;
}
