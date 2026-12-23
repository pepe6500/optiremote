// 디코딩과 표시에 걸리는 시간을 잰다. 화면은 읽지 않고, 만든 무늬를 제품의 인코더(media.lib)로 인코딩해 쓴다.
//   displaybench gen    <hevc|h264> <파일> [프레임 수] [폭 높이] [fps] [비트레이트] [scroll|busy]
//   displaybench check  <hevc|h264> <파일> [scroll|busy]      디코딩 결과를 원본 무늬와 비교한다(PSNR)
//   displaybench decode <hevc|h264> <파일> <fps> <프레임 수>   창 없이 GPU 디코딩 시간을 잰다
//   displaybench show   <hevc|h264> <파일> <fps> <초> <latest|latest-tear|now|now-tear> <full|window>
//     latest: Pacer.h의 규칙대로 표시한다(제품이 쓰는 방식). now: 받는 대로 표시 명령을 넣는다
//   displaybench idle   <최대 대기 초>                         마지막 입력 후 45초가 지날 때까지 기다린다
// show는 마지막 입력 후 45초가 지나지 않았으면 창을 띄우지 않고, 20초를 넘기지 않으며, 입력이 들어오면 바로 닫는다.
// 창은 포커스를 받지 않는다(WS_EX_NOACTIVATE).
#include <windows.h>
#include <d3d11_4.h>
#include <powrprof.h>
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
static DWORD idleMs() {
    LASTINPUTINFO l{sizeof(l)}; GetLastInputInfo(&l);
    return GetTickCount() - l.dwTime;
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

static int show(Codec codec, const char* path, double fps, double seconds, bool latest, bool tear, bool full) {
    const DWORD idle = idleMs();
    if (idle < 45000) { std::printf("마지막 입력 후 %.0f초라 창을 띄우지 않음\n", idle / 1000.0); return 3; }
    seconds = std::min(seconds, 20.0);
    Gpu g; const Clip clip = load(path); Decoder dec(g.dev.Get(), codec);
    MONITORINFO mi{sizeof(mi)}; GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
    RECT r = mi.rcMonitor;
    if (!full) InflateRect(&r, -(r.right - r.left) / 8, -(r.bottom - r.top) / 8);
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"OptiRemoteDisplayBench"; wc.hbrBackground = HBRUSH(GetStockObject(BLACK_BRUSH));
    RegisterClassW(&wc);
    const HWND before = GetForegroundWindow();
    LASTINPUTINFO start{sizeof(start)}; GetLastInputInfo(&start);
    HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    Presenter p; std::string err;
    if (!p.open(g.dev.Get(), hwnd, &err)) { std::printf("%s\n", err.c_str()); return 1; }
    ComPtr<ID3D11Fence> fence; HR(g.dev5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    struct Mark { Gpu* g; ID3D11Fence* fence; UINT64 v; } mark{&g, fence.Get(), 0};
    p.beforePresentContext = &mark;
    p.beforePresent = [](void* c) { auto* k = static_cast<Mark*>(c); k->g->ctx4->Signal(k->fence, ++k->v); };
    std::vector<Shown> all; all.reserve(size_t(fps * seconds) + 16);
    std::vector<double> drawn(all.capacity() + 1);
    std::atomic<UINT64> submitted{0}; std::atomic_bool stop{false};
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::thread gpuDone([&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        for (UINT64 v = 1; v < drawn.size(); ++v) {
            while (submitted.load() < v) { if (stop) return; WaitForSingleObject(wake, 50); }
            fence->SetEventOnCompletion(v, nullptr);
            drawn[size_t(v)] = nowMs();
        }
    });
    struct Stat { UINT present, refresh, sync; double qpc; int mode; };
    std::vector<Stat> stats; UINT lastPresent = 0; Pacer pacer;
    ComPtr<IDXGISwapChainMedia> media; p.swapChain()->QueryInterface(IID_PPV_ARGS(&media));
    auto poll = [&] {
        DXGI_FRAME_STATISTICS_MEDIA s{};
        if (!media || FAILED(media->GetFrameStatisticsMedia(&s)) || s.PresentCount == lastPresent) return;
        lastPresent = s.PresentCount;
        if (!stats.empty() && s.SyncRefreshCount != stats.front().sync) pacer.setRefresh(qpcMs(s.SyncQPCTime), (qpcMs(s.SyncQPCTime) - stats.front().qpc) / double(s.SyncRefreshCount - stats.front().sync));
        stats.push_back({s.PresentCount, s.PresentRefreshCount, s.SyncRefreshCount, qpcMs(s.SyncQPCTime), int(s.CompositionMode)});
    };
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    bool aborted = false, failed = false;
    const double t0 = nowMs() + 100, end = t0 + seconds * 1000;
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
    for (int i = 0; !aborted && !failed; ++i) {
        const double at = t0 + i * 1000.0 / fps;
        if (at > end) break;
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
    for (int i = 0; i < 40 && !aborted; ++i) { Sleep(1); poll(); }
    ShowWindow(hwnd, SW_HIDE);
    stop = true; SetEvent(wake); gpuDone.join();
    DestroyWindow(hwnd);
    const HWND after = GetForegroundWindow();

    // 화면 주기는 통계의 새로 고침 번호와 시각으로 구한다.
    double period = 0;
    if (stats.size() > 2 && stats.back().sync != stats.front().sync) period = (stats.back().qpc - stats.front().qpc) / double(stats.back().sync - stats.front().sync);
    for (const Stat& s : stats) for (Shown& f : all) if (f.present == s.present) f.display = s.qpc - double(int(s.sync - s.refresh)) * period;
    std::vector<double> submit, gpu, shownAll, mid, midVsync, afterDraw;
    size_t unseen = 0;
    DEVMODEW dm{}; dm.dmSize = sizeof(dm); EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm);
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
    std::printf("  앞 창 유지: %s\n", before == after ? "예" : "아니오");
    return aborted ? 4 : 0;
}

// 화면이 꺼져 있으면 표시 통계가 나오지 않는다.
static bool displayOn() {
    DWORD state = 0;
    DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS params{[](void* out, ULONG type, void* data) -> ULONG {
        if (type == PBT_POWERSETTINGCHANGE) *static_cast<DWORD*>(out) = *reinterpret_cast<DWORD*>(static_cast<POWERBROADCAST_SETTING*>(data)->Data);
        return 0;
    }, &state};
    HPOWERNOTIFY handle = nullptr;
    if (PowerSettingRegisterNotification(&GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_CALLBACK, &params, &handle) != ERROR_SUCCESS) return false;
    PowerSettingUnregisterNotification(handle); // 등록하면 지금 상태를 바로 한 번 알려 주고, 해제는 그 호출이 끝나기를 기다린다
    return state == 1;
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);
    HR(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "idle" && argc == 3) {
        for (const double end = nowMs() + atof(argv[2]) * 1000; nowMs() < end; Sleep(500)) if (idleMs() >= 45000 && displayOn()) return 0;
        return 3;
    }
    if (argc < 4) { std::printf("사용법은 displaybench.cpp의 머리말을 본다\n"); return 2; }
    const Codec codec = std::string(argv[2]) == "h264" ? Codec::H264 : Codec::Hevc;
    auto num = [&](int i, double d) { return argc > i ? atof(argv[i]) : d; };
    if (cmd == "gen") return gen(codec, argv[3], int(num(4, 600)), int(num(5, 2560)), int(num(6, 1440)), int(num(7, 75)), int(num(8, 16588800)), argc > 9 && std::string(argv[9]) == "busy");
    if (cmd == "check") return check(codec, argv[3], argc > 4 && std::string(argv[4]) == "busy");
    if (cmd == "decode") return decodeTime(codec, argv[3], num(4, 75), int(num(5, 900)));
    if (cmd == "show" && argc >= 8) {
        const std::string m = argv[6];
        return show(codec, argv[3], num(4, 74.5), num(5, 15), m.starts_with("latest"), m.ends_with("tear"), std::string(argv[7]) == "full");
    }
    return 2;
}
