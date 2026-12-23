// 인코더 지연 비교. 같은 D3D11 장치와 같은 BGRA 그림으로 (1) 지금 제품이 쓰는 Media Foundation 인코더와
// (2) NVENC를 직접 부르는 방법을 잰다. 색 변환 명령부터 비트스트림을 손에 쥘 때까지의 시간이다.
// 사용: encbench <mf|nv> <h264|hevc> <프리셋 1..7> <fps> <프레임 수> <static|scroll> [폭 높이]
// 비트스트림은 버린다. 화면은 읽지 않고 만든 무늬만 쓴다.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <timeapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "media/Encoder.h"
#include "nvEncodeAPI.h"
using Microsoft::WRL::ComPtr;

static double nowMs() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return v; }();
    LARGE_INTEGER q; QueryPerformanceCounter(&q);
    return double(q.QuadPart) * 1000.0 / double(f.QuadPart);
}
static void waitUntil(double t) {
    while (true) {
        const double left = t - nowMs();
        if (left <= 0) return;
        if (left > 2.5) Sleep(1); else YieldProcessor();
    }
}
[[noreturn]] static void die(const char* what, long code) { std::printf("실패 %s 0x%lx\n", what, code); std::exit(1); }
#define HR(x) do { HRESULT h_ = (x); if (FAILED(h_)) die(#x, h_); } while (0)
#define NV(x) do { NVENCSTATUS s_ = (x); if (s_ != NV_ENC_SUCCESS) die(#x, s_); } while (0)

struct Nvenc {
    NV_ENCODE_API_FUNCTION_LIST f{NV_ENCODE_API_FUNCTION_LIST_VER};
    void* enc = nullptr;
    NV_ENC_REGISTERED_PTR reg = nullptr;
    NV_ENC_OUTPUT_PTR out = nullptr;
    HANDLE event = nullptr;
    int w, h; NV_ENC_BUFFER_FORMAT fmt;
    void open(ID3D11Device* dev, ID3D11Texture2D* input, bool hevc, int preset, int w_, int h_, int fps, int bitrate) {
        w = w_; h = h_; fmt = NV_ENC_BUFFER_FORMAT_NV12;
        HMODULE m = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) die("nvEncodeAPI64.dll", GetLastError());
        auto create = reinterpret_cast<NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*)>(GetProcAddress(m, "NvEncodeAPICreateInstance"));
        NV(create(&f));
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS o{NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER};
        o.device = dev; o.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX; o.apiVersion = NVENCAPI_VERSION;
        NV(f.nvEncOpenEncodeSessionEx(&o, &enc));
        static const GUID presets[] = {NV_ENC_PRESET_P1_GUID, NV_ENC_PRESET_P2_GUID, NV_ENC_PRESET_P3_GUID, NV_ENC_PRESET_P4_GUID, NV_ENC_PRESET_P5_GUID, NV_ENC_PRESET_P6_GUID, NV_ENC_PRESET_P7_GUID};
        const GUID codec = hevc ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
        NV_ENC_PRESET_CONFIG pc{NV_ENC_PRESET_CONFIG_VER}; pc.presetCfg.version = NV_ENC_CONFIG_VER;
        NV(f.nvEncGetEncodePresetConfigEx(enc, codec, presets[preset - 1], NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &pc));
        NV_ENC_CONFIG c = pc.presetCfg;
        c.gopLength = NVENC_INFINITE_GOPLENGTH; c.frameIntervalP = 1;
        c.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        c.rcParams.averageBitRate = c.rcParams.maxBitRate = bitrate;
        c.rcParams.vbvBufferSize = c.rcParams.vbvInitialDelay = bitrate / fps * 4;
        c.rcParams.zeroReorderDelay = 1;
        if (hevc) c.encodeCodecConfig.hevcConfig.idrPeriod = NVENC_INFINITE_GOPLENGTH; else c.encodeCodecConfig.h264Config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        NV_ENC_INITIALIZE_PARAMS ip{NV_ENC_INITIALIZE_PARAMS_VER};
        ip.encodeGUID = codec; ip.presetGUID = presets[preset - 1]; ip.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        ip.encodeWidth = ip.darWidth = w; ip.encodeHeight = ip.darHeight = h; ip.frameRateNum = fps; ip.frameRateDen = 1;
        ip.enablePTD = 1; ip.enableEncodeAsync = 1; ip.encodeConfig = &c;
        NV(f.nvEncInitializeEncoder(enc, &ip));
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        NV_ENC_EVENT_PARAMS ep{NV_ENC_EVENT_PARAMS_VER}; ep.completionEvent = event;
        NV(f.nvEncRegisterAsyncEvent(enc, &ep));
        NV_ENC_REGISTER_RESOURCE rr{NV_ENC_REGISTER_RESOURCE_VER};
        rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX; rr.width = w; rr.height = h; rr.resourceToRegister = input; rr.bufferFormat = fmt; rr.bufferUsage = NV_ENC_INPUT_IMAGE;
        NV(f.nvEncRegisterResource(enc, &rr)); reg = rr.registeredResource;
        NV_ENC_CREATE_BITSTREAM_BUFFER bb{NV_ENC_CREATE_BITSTREAM_BUFFER_VER};
        NV(f.nvEncCreateBitstreamBuffer(enc, &bb)); out = bb.bitstreamBuffer;
    }
    size_t encode(int i) {
        NV_ENC_MAP_INPUT_RESOURCE mr{NV_ENC_MAP_INPUT_RESOURCE_VER}; mr.registeredResource = reg;
        NV(f.nvEncMapInputResource(enc, &mr));
        NV_ENC_PIC_PARAMS p{NV_ENC_PIC_PARAMS_VER};
        p.inputBuffer = mr.mappedResource; p.bufferFmt = fmt; p.inputWidth = w; p.inputHeight = h; p.outputBitstream = out; p.completionEvent = event;
        p.pictureStruct = NV_ENC_PIC_STRUCT_FRAME; p.inputTimeStamp = i; p.frameIdx = i;
        NV(f.nvEncEncodePicture(enc, &p));
        WaitForSingleObject(event, 1000);
        NV_ENC_LOCK_BITSTREAM lb{NV_ENC_LOCK_BITSTREAM_VER}; lb.outputBitstream = out;
        NV(f.nvEncLockBitstream(enc, &lb));
        const size_t n = lb.bitstreamSizeInBytes;
        f.nvEncUnlockBitstream(enc, out);
        f.nvEncUnmapInputResource(enc, mr.mappedResource);
        return n;
    }
};

// KEEP=<us> 이면 다른 D3D11 장치로 작은 복사를 그 간격마다 시켜 GPU 클럭이 내려가지 않게 한다.
static DWORD WINAPI keepAwake(void* us) {
    ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c))) return 1;
    D3D11_TEXTURE2D_DESC td{2560, 1440, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D11Texture2D> a, b;
    if (FAILED(d->CreateTexture2D(&td, nullptr, &a)) || FAILED(d->CreateTexture2D(&td, nullptr, &b))) return 1;
    for (double t = nowMs();; t += double(reinterpret_cast<intptr_t>(us)) / 1000.0) { waitUntil(t); c->CopyResource(a.Get(), b.Get()); c->Flush(); }
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    // encbench keep <us>: 인코딩 없이 GPU 클럭만 붙잡아 둔다(run.mjs --warm). 부모가 끝낸다.
    if (argc == 3 && !strcmp(argv[1], "keep")) { timeBeginPeriod(1); return int(keepAwake(reinterpret_cast<void*>(intptr_t(atoi(argv[2]))))); }
    if (argc < 7) return 2;
    const bool nv = !strcmp(argv[1], "nv"), hevc = !strcmp(argv[2], "hevc"), scroll = !strcmp(argv[6], "scroll");
    const int preset = atoi(argv[3]), fps = atoi(argv[4]), count = atoi(argv[5]);
    const int W = argc > 8 ? atoi(argv[7]) : 2560, H = argc > 8 ? atoi(argv[8]) : 1440, bitrate = 13271040;
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx));
    // 글자처럼 가는 획이 많은 무늬. scroll은 프레임마다 960x540 영역을 옮긴다(run.mjs의 motion과 같은 크기).
    std::vector<uint32_t> px(size_t(W + 512) * H);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W + 512; ++x) {
        const uint32_t v = ((uint32_t(x) * 2654435761u) ^ uint32_t((y >> 3) * 40503)) >> 24;
        const uint32_t g = (((x >> 2) & 3) == 0 && ((y >> 1) & 7) < 5) ? v : 235u;
        px[size_t(y) * (W + 512) + x] = 0xff000000u | g | (g << 8) | (g << 16);
    }
    D3D11_TEXTURE2D_DESC td{UINT(W + 512), UINT(H), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA init{px.data(), UINT((W + 512) * 4), 0};
    ComPtr<ID3D11Texture2D> pattern, screen, nv12;
    HR(dev->CreateTexture2D(&td, &init, &pattern));
    td.Width = W; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HR(dev->CreateTexture2D(&td, nullptr, &screen));
    td.Format = DXGI_FORMAT_NV12; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    HR(dev->CreateTexture2D(&td, nullptr, &nv12));
    ComPtr<ID3D11VideoDevice> vd; ComPtr<ID3D11VideoContext> vc; HR(dev.As(&vd)); HR(ctx.As(&vc));
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, UINT(W), UINT(H), {60, 1}, UINT(W), UINT(H), D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
    ComPtr<ID3D11VideoProcessorEnumerator> en; ComPtr<ID3D11VideoProcessor> vp;
    HR(vd->CreateVideoProcessorEnumerator(&cd, &en)); HR(vd->CreateVideoProcessor(en.Get(), 0, &vp));
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{0, D3D11_VPIV_DIMENSION_TEXTURE2D, {0, 0}}; D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{D3D11_VPOV_DIMENSION_TEXTURE2D};
    ComPtr<ID3D11VideoProcessorInputView> in; ComPtr<ID3D11VideoProcessorOutputView> ovw;
    HR(vd->CreateVideoProcessorInputView(screen.Get(), en.Get(), &iv, &in)); HR(vd->CreateVideoProcessorOutputView(nv12.Get(), en.Get(), &ov, &ovw));
    D3D11_BOX all{0, 0, 0, UINT(W), UINT(H), 1};
    ctx->CopySubresourceRegion(screen.Get(), 0, 0, 0, 0, pattern.Get(), 0, &all);

    std::string err;
    tv::Encoder mf; Nvenc nvenc;
    std::mutex m; std::condition_variable cv; int got = 0; double gotAt = 0; size_t bytes = 0;
    if (nv) nvenc.open(dev.Get(), nv12.Get(), hevc, preset, W, H, fps, bitrate);
    else {
        if (!mf.open(dev.Get(), hevc ? "hevc_mf" : "h264_mf", W, H, fps, bitrate, nullptr, &err)) { std::printf("MF: %s\n", err.c_str()); return 1; }
        mf.setPacketCallback([&](const tv::EncodedPacket& p) { std::lock_guard lk(m); gotAt = nowMs(); bytes += p.size; ++got; cv.notify_all(); });
    }
    if (const char* k = getenv("KEEP")) { CloseHandle(CreateThread(nullptr, 0, keepAwake, reinterpret_cast<void*>(intptr_t(atoi(k))), 0, nullptr)); Sleep(1500); }
    std::vector<double> lat;
    size_t total = 0;
    double next = nowMs() + 5;
    for (int i = 0; i < count; ++i) {
        waitUntil(next); next += 1000.0 / fps;
        if (scroll) { D3D11_BOX b{UINT((i * 7) % 512), 0, 0, UINT((i * 7) % 512 + 960), 540, 1}; ctx->CopySubresourceRegion(screen.Get(), 0, 40, 144, 0, pattern.Get(), 0, &b); }
        else { D3D11_BOX b{UINT(i % 2 * 64), 0, 0, UINT(i % 2 * 64 + 400), 64, 1}; ctx->CopySubresourceRegion(screen.Get(), 0, 40, 40, 0, pattern.Get(), 0, &b); }
        const double t0 = nowMs();
        D3D11_VIDEO_PROCESSOR_STREAM s{}; s.Enable = TRUE; s.pInputSurface = in.Get();
        HR(vc->VideoProcessorBlt(vp.Get(), ovw.Get(), 0, 1, &s));
        double t1;
        if (nv) { total += nvenc.encode(i); t1 = nowMs(); }
        else {
            if (!mf.encode(nv12.Get(), int64_t(i) * 90000 / fps, i == 0, &err)) { std::printf("MF: %s\n", err.c_str()); return 1; }
            std::unique_lock lk(m); cv.wait_for(lk, std::chrono::seconds(1), [&] { return got > i; }); t1 = gotAt;
        }
        if (i >= 30) lat.push_back(t1 - t0);
    }
    if (!nv) total = bytes;
    std::sort(lat.begin(), lat.end());
    std::printf("KEEP=%s ", getenv("KEEP") ? getenv("KEEP") : "-");
    std::printf("%-2s %-4s P%d %3dfps %-6s %dx%d  중앙값 %.2f  p95 %.2f  최소 %.2f ms  n=%zu  평균 %.0f 바이트\n", nv ? "nv" : "mf", argv[2], preset, fps, argv[6], W, H,
        lat[lat.size() / 2], lat[size_t(double(lat.size()) * .95)], lat[0], lat.size(), double(total) / count);
    std::fflush(stdout);
    ExitProcess(0);
}
