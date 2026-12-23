// 인코더 지연과 화질 비교. 같은 D3D11 장치와 같은 BGRA 그림으로 제품의 Encoder(Media Foundation 등)와
// NVENC를 직접 부르는 방법을 잰다. 재는 구간은 색 변환 명령부터 비트스트림을 손에 쥘 때까지다.
// 화면은 읽지 않고 만든 무늬만 쓴다. 창도 입력도 없다.
//
// 사용: encbench 이름=값 ...
//   enc=mf|nv|product  product는 제품의 직접 호출 인코더(hevc_nvenc, h264_nvenc)
//    codec=h264|hevc  preset=1..7  size=2560x1440  bitrate=<bps>  fps=60  frames=210
//   pattern=static|scroll|page|photo|settle  (static과 scroll은 처음 측정과 같은 크기의 움직임)
//   interval=<ms>[-<ms>]  한 장마다 쉬는 시간. 없으면 1000/fps
//   rc=product|cbr4  product는 Media Foundation 경로가 실제로 쓰는 설정과 같은 뜻(VBR, 최소 QP 20, 버퍼 2초)
//   aq=0|1  pass=0|1|2  copy=0|1(제품처럼 풀 텍스처로 복사)  split=1(색 변환이 끝나는 시각을 따로 잰다)
//   tune=ull|ll  kf=<lowDelayKeyFrameScale>  iqp=<처음 QP>  minqp=<최소 QP>  vbv=<버퍼 ms>  delay=<처음 채움 %>  max=<최대 비트레이트 %>
//   refs=<HEVC 참조 수>  cu=<HEVC 최소 CU: 0 자동, 1 8, 2 16, 3 32>  dump=1(프리셋 기본값)
//   adapt=1  slack=<QP>  여유가 있으면 P1, 없으면 preset으로 그때그때 바꾼다
//   step=<bps>  절반이 지나면 비트레이트를 바꾼다(mf, product)
//   hdr=1  HEVC Main10(P010). 색은 SDR 그대로이고 비트 깊이와 경로만 시험한다
//   profile=high|main|baseline  제품 인코더(mf, product)의 H.264 프로필
//   level=<레벨: H.264는 31, HEVC는 93 같은 값, 0은 자동>
//   headers=1  프리셋마다 VPS/SPS/PPS가 같은지만 보고 끝낸다
//   still=<멈춘 화면에서 비트레이트를 올리는 한도 %>
//   gpu=1  클럭과 전력을 0.1초마다 읽어 측정 구간의 값을 찍는다: 그래픽/비디오/메모리 클럭, P상태, 인코더 사용률, 평균 전력(W). 시작 전 값도 찍는다
//   load=product  색 변환을 제품처럼 전체 화면 복사 + 셰이더 두 번으로 한다(기본은 비디오 프로세서)
//   bg=<횟수>  bghz=75  다른 창이 그리는 부하를 흉내 낸다(따로 만든 장치에서 1024x1024 셰이더를 이만큼)
//   boost=1  NVIDIA Reflex의 Boost를 켠다(이 프로세스만). 2는 따로 만든 장치에, 3은 거기에 저지연 모드 없이
//   input=1  프레임마다 원격 입력이 온 것으로 알린다. enc=product가 제품처럼 스스로 Boost를 켠다
//   boostlead=<ms>  인코딩하기 이만큼 전에 켜고 끝나면 끈다   fill=<횟수>  fillhz=75  클럭을 붙잡을 셰이더 부하
//   qvs=<0~100>  enc=mf의 QualityVsSpeed(제품은 50)
//   sizes=1(프레임마다 바이트 수)  qps=1(프레임마다 평균 QP, enc=nv만)  out=<비트스트림>  ref=<NV12 원본>  csv=1(한 줄 CSV)
// encbench keep <us>: 인코딩 없이 GPU 클럭만 붙잡는다(run.mjs --warm). 부모가 끝낸다.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <timeapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "media/Encoder.h"
#include "media/GpuBoost.h"
#include "nvEncodeAPI.h"
#include "gpuload.h"
#include <codecapi.h>
#include <strmif.h>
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
[[noreturn]] static void die(const char* what, long code) { std::printf("실패 %s 0x%lx\n", what, code); std::fflush(stdout); ExitProcess(1); }
#define HR(x) do { HRESULT h_ = (x); if (FAILED(h_)) die(#x, h_); } while (0)
#define NV(x) do { NVENCSTATUS s_ = (x); if (s_ != NV_ENC_SUCCESS) die(#x, s_); } while (0)

namespace tv { struct EncoderTestAccess { static ICodecAPI* codec(Encoder& e) { return e.codecApi_.Get(); } }; }

struct Options {
    std::map<std::string, std::string> v;
    std::string str(const char* k, const char* d) const { auto i = v.find(k); return i == v.end() ? d : i->second; }
    int num(const char* k, int d) const { auto i = v.find(k); return i == v.end() ? d : atoi(i->second.c_str()); }
};

struct Nvenc {
    NV_ENCODE_API_FUNCTION_LIST f{NV_ENCODE_API_FUNCTION_LIST_VER};
    void* enc = nullptr;
    NV_ENC_REGISTERED_PTR reg = nullptr;
    NV_ENC_OUTPUT_PTR out = nullptr;
    HANDLE event = nullptr;
    int w = 0, h = 0, fps = 60, bitrate = 0, applied = 0;
    NV_ENC_CONFIG cfg{};
    NV_ENC_INITIALIZE_PARAMS ip{NV_ENC_INITIALIZE_PARAMS_VER};
    NV_ENC_BUFFER_FORMAT format = NV_ENC_BUFFER_FORMAT_NV12;
    bool product = true, adapt = false, fast = false; int fastQp = 20, slowQp = 20, slack = 1, switches = 0, extraIdr = 0; double switchMs = 0;
    uint32_t lastQp = 51;
    std::vector<uint32_t> qps;
    int vbvMs = 2000, delayPct = 100, maxPct = 100;

    void rate(int bps) {
        cfg.rcParams.averageBitRate = uint32_t(bps); cfg.rcParams.maxBitRate = uint32_t(int64_t(bps) * maxPct / 100);
        const uint32_t vbv = product ? uint32_t(int64_t(bitrate) * vbvMs / 1000) : uint32_t(bps / fps * 4);
        cfg.rcParams.vbvBufferSize = vbv; cfg.rcParams.vbvInitialDelay = uint32_t(int64_t(vbv) * delayPct / 100);
        applied = bps;
    }
    void open(ID3D11Device* dev, ID3D11Texture2D* input, bool hevc, const Options& o, int w_, int h_, int fps_, int bitrate_) {
        w = w_; h = h_; fps = fps_; bitrate = bitrate_; product = o.str("rc", "product") == "product"; vbvMs = o.num("vbv", 2000); delayPct = o.num("delay", 100); maxPct = o.num("max", 100);
        HMODULE m = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) die("nvEncodeAPI64.dll", long(GetLastError()));
        auto create = reinterpret_cast<NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*)>(GetProcAddress(m, "NvEncodeAPICreateInstance"));
        NV(create(&f));
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS s{NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER};
        s.device = dev; s.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX; s.apiVersion = NVENCAPI_VERSION;
        NV(f.nvEncOpenEncodeSessionEx(&s, &enc));
        static const GUID presets[] = {NV_ENC_PRESET_P1_GUID, NV_ENC_PRESET_P2_GUID, NV_ENC_PRESET_P3_GUID, NV_ENC_PRESET_P4_GUID, NV_ENC_PRESET_P5_GUID, NV_ENC_PRESET_P6_GUID, NV_ENC_PRESET_P7_GUID};
        const GUID codec = hevc ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID, preset = presets[o.num("preset", 1) - 1];
        const auto tuning = o.str("tune", "ull") == "ll" ? NV_ENC_TUNING_INFO_LOW_LATENCY : NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        NV_ENC_PRESET_CONFIG pc{NV_ENC_PRESET_CONFIG_VER}; pc.presetCfg.version = NV_ENC_CONFIG_VER;
        NV(f.nvEncGetEncodePresetConfigEx(enc, codec, preset, tuning, &pc));
        cfg = pc.presetCfg;
        if (o.num("dump", 0))
            std::printf("프리셋 기본값: rc=%d aq=%d pass=%d gop=%u cu=%d-%d dpb=%u ref=%d slice=%u | h264 t8x8=%d cabac=%d ref=%d dpb=%u\n", int(cfg.rcParams.rateControlMode), int(cfg.rcParams.enableAQ), int(cfg.rcParams.multiPass), cfg.gopLength,
                int(cfg.encodeCodecConfig.hevcConfig.minCUSize), int(cfg.encodeCodecConfig.hevcConfig.maxCUSize), cfg.encodeCodecConfig.hevcConfig.maxNumRefFramesInDPB, int(cfg.encodeCodecConfig.hevcConfig.numRefL0), cfg.encodeCodecConfig.hevcConfig.sliceMode,
                int(cfg.encodeCodecConfig.h264Config.adaptiveTransformMode), int(cfg.encodeCodecConfig.h264Config.entropyCodingMode), int(cfg.encodeCodecConfig.h264Config.numRefL0), cfg.encodeCodecConfig.h264Config.maxNumRefFrames);
        adapt = o.num("adapt", 0) != 0; fastQp = o.num("minqp", 20); slack = o.num("slack", 1);
        cfg.frameIntervalP = 1;
        cfg.gopLength = product ? uint32_t(hevc ? std::min(7200, fps * 240) : fps * 4) : NVENC_INFINITE_GOPLENGTH;
        cfg.rcParams.zeroReorderDelay = 1;
        cfg.rcParams.rateControlMode = product ? NV_ENC_PARAMS_RC_VBR : NV_ENC_PARAMS_RC_CBR;
        if (product) { cfg.rcParams.enableMinQP = 1; cfg.rcParams.minQP = {20, 20, 20}; }
        if (o.v.count("aq")) cfg.rcParams.enableAQ = o.num("aq", 0) ? 1 : 0;
        if (o.v.count("pass")) cfg.rcParams.multiPass = NV_ENC_MULTI_PASS(o.num("pass", 0));
        if (o.v.count("kf")) cfg.rcParams.lowDelayKeyFrameScale = uint8_t(o.num("kf", 1));
        if (o.v.count("iqp")) { const uint32_t q = uint32_t(o.num("iqp", 24)); cfg.rcParams.enableInitialRCQP = 1; cfg.rcParams.initialRCQP = {q + uint32_t(o.num("pqp", 3)), q + 3, q}; }
        if (o.v.count("minqp") && !adapt) { const uint32_t q = uint32_t(o.num("minqp", 20)); cfg.rcParams.minQP = {q, q, q}; }
        if (hevc && o.v.count("refs")) { cfg.encodeCodecConfig.hevcConfig.maxNumRefFramesInDPB = uint32_t(o.num("refs", 0)); }
        if (hevc && o.v.count("cu")) { cfg.encodeCodecConfig.hevcConfig.minCUSize = NV_ENC_HEVC_CUSIZE(o.num("cu", 0)); }
        if (hevc) cfg.encodeCodecConfig.hevcConfig.level = uint32_t(o.num("level", 0)); else cfg.encodeCodecConfig.h264Config.level = uint32_t(o.num("level", 0));
        rate(bitrate);
        if (hevc && o.num("hdr", 0)) {
            format = NV_ENC_BUFFER_FORMAT_YUV420_10BIT; cfg.profileGUID = NV_ENC_HEVC_PROFILE_MAIN10_GUID;
            cfg.encodeCodecConfig.hevcConfig.inputBitDepth = cfg.encodeCodecConfig.hevcConfig.outputBitDepth = NV_ENC_BIT_DEPTH_10;
        }
        if (hevc) { cfg.encodeCodecConfig.hevcConfig.idrPeriod = cfg.gopLength; cfg.encodeCodecConfig.hevcConfig.repeatSPSPPS = 1; }
        else { cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID; cfg.encodeCodecConfig.h264Config.idrPeriod = cfg.gopLength; cfg.encodeCodecConfig.h264Config.repeatSPSPPS = 1; }
        ip.encodeGUID = codec; ip.presetGUID = preset; ip.tuningInfo = tuning;
        ip.encodeWidth = ip.darWidth = uint32_t(w); ip.encodeHeight = ip.darHeight = uint32_t(h); ip.frameRateNum = uint32_t(fps); ip.frameRateDen = 1;
        ip.enablePTD = 1; ip.enableEncodeAsync = 1; ip.encodeConfig = &cfg;
        NV(f.nvEncInitializeEncoder(enc, &ip));
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        NV_ENC_EVENT_PARAMS ep{NV_ENC_EVENT_PARAMS_VER}; ep.completionEvent = event;
        NV(f.nvEncRegisterAsyncEvent(enc, &ep));
        NV_ENC_REGISTER_RESOURCE rr{NV_ENC_REGISTER_RESOURCE_VER};
        rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX; rr.width = uint32_t(w); rr.height = uint32_t(h); rr.resourceToRegister = input;
        rr.bufferFormat = format; rr.bufferUsage = NV_ENC_INPUT_IMAGE;
        NV(f.nvEncRegisterResource(enc, &rr)); reg = rr.registeredResource;
        NV_ENC_CREATE_BITSTREAM_BUFFER bb{NV_ENC_CREATE_BITSTREAM_BUFFER_VER};
        NV(f.nvEncCreateBitstreamBuffer(enc, &bb)); out = bb.bitstreamBuffer;
    }
    // 지금 설정으로 나올 VPS/SPS/PPS. 프리셋을 바꿔도 이것이 그대로여야 IDR 없이 이어서 디코딩할 수 있다.
    std::vector<uint8_t> headers() {
        std::vector<uint8_t> b(1024); uint32_t n = 0;
        NV_ENC_SEQUENCE_PARAM_PAYLOAD sp{NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER}; sp.inBufferSize = uint32_t(b.size()); sp.spsppsBuffer = b.data(); sp.outSPSPPSPayloadSize = &n;
        NV(f.nvEncGetSequenceParams(enc, &sp)); b.resize(n); return b;
    }
    void compareHeaders() {
        const auto base = headers(); const GUID keep = ip.presetGUID;
        std::printf("파라미터 세트 %zu바이트. 프리셋을 바꾼 뒤:", base.size());
        static const GUID all[] = {NV_ENC_PRESET_P1_GUID, NV_ENC_PRESET_P2_GUID, NV_ENC_PRESET_P3_GUID, NV_ENC_PRESET_P4_GUID, NV_ENC_PRESET_P5_GUID, NV_ENC_PRESET_P6_GUID, NV_ENC_PRESET_P7_GUID};
        for (int i = 0; i < 7; ++i) {
            ip.presetGUID = all[i];
            NV_ENC_RECONFIGURE_PARAMS rp{NV_ENC_RECONFIGURE_PARAMS_VER}; rp.reInitEncodeParams = ip;
            NV(f.nvEncReconfigureEncoder(enc, &rp));
            std::printf(" P%d %s", i + 1, headers() == base ? "같음" : "다름");
        }
        std::printf("\n"); ip.presetGUID = keep;
        NV_ENC_RECONFIGURE_PARAMS rp{NV_ENC_RECONFIGURE_PARAMS_VER}; rp.reInitEncodeParams = ip; NV(f.nvEncReconfigureEncoder(enc, &rp));
    }
    template <class Sink> void encode(int i, int bps, Sink&& sink) {
        // adapt=1: 직전 프레임이 최소 QP 가까이에서 끝났으면(비트가 남으면) P1, 아니면 처음 프리셋으로 인코딩한다.
        const bool wantFast = adapt && lastQp <= uint32_t((fast ? fastQp : slowQp) + slack);
        if (bps != applied || wantFast != fast) {
            const double s0 = nowMs(); const bool change = wantFast != fast;
            if (change) {
                static const GUID slow = ip.presetGUID;
                fast = wantFast; ++switches; ip.presetGUID = fast ? NV_ENC_PRESET_P1_GUID : slow;
                const uint32_t q = uint32_t(fast ? fastQp : slowQp); cfg.rcParams.minQP = {q, q, q};
            }
            struct Clock { double s, &sum; bool on; ~Clock() { if (on) sum += nowMs() - s; } } clock{s0, switchMs, change};
            rate(bps);
            NV_ENC_RECONFIGURE_PARAMS rp{NV_ENC_RECONFIGURE_PARAMS_VER}; rp.reInitEncodeParams = ip;
            NV(f.nvEncReconfigureEncoder(enc, &rp));
        }
        NV_ENC_MAP_INPUT_RESOURCE mr{NV_ENC_MAP_INPUT_RESOURCE_VER}; mr.registeredResource = reg;
        NV(f.nvEncMapInputResource(enc, &mr));
        NV_ENC_PIC_PARAMS p{NV_ENC_PIC_PARAMS_VER};
        p.inputBuffer = mr.mappedResource; p.bufferFmt = format; p.inputWidth = uint32_t(w); p.inputHeight = uint32_t(h); p.outputBitstream = out; p.completionEvent = event;
        p.pictureStruct = NV_ENC_PIC_STRUCT_FRAME; p.inputTimeStamp = uint64_t(i); p.frameIdx = uint32_t(i);
        if (i == 0) p.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        NV(f.nvEncEncodePicture(enc, &p));
        if (WaitForSingleObject(event, 1000) != WAIT_OBJECT_0) die("완료 신호", 0);
        NV_ENC_LOCK_BITSTREAM lb{NV_ENC_LOCK_BITSTREAM_VER}; lb.outputBitstream = out;
        NV(f.nvEncLockBitstream(enc, &lb));
        lastQp = lb.frameAvgQP; qps.push_back(lastQp);
        if (i > 0 && lb.pictureType == NV_ENC_PIC_TYPE_IDR) ++extraIdr;
        sink(static_cast<const uint8_t*>(lb.bitstreamBufferPtr), size_t(lb.bitstreamSizeInBytes));
        f.nvEncUnlockBitstream(enc, out);
        f.nvEncUnmapInputResource(enc, mr.mappedResource);
    }
};

// 다른 D3D11 장치로 작은 복사를 <us>마다 시켜 GPU 클럭이 내려가지 않게 한다.
static DWORD WINAPI keepAwake(void* us) {
    ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c))) return 1;
    D3D11_TEXTURE2D_DESC td{2560, 1440, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D11Texture2D> a, b;
    if (FAILED(d->CreateTexture2D(&td, nullptr, &a)) || FAILED(d->CreateTexture2D(&td, nullptr, &b))) return 1;
    for (double t = nowMs();; t += double(reinterpret_cast<intptr_t>(us)) / 1000.0) { waitUntil(t); c->CopyResource(a.Get(), b.Get()); c->Flush(); }
}

// ---- 무늬 ----
static uint32_t hash32(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
struct Image {
    int w, h; std::vector<uint32_t> px;
    Image(int w_, int h_) : w(w_), h(h_), px(size_t(w_) * size_t(h_)) {}
    void blend(int x, int y, uint32_t c, double a) {
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0) return;
        uint32_t& d = px[size_t(y) * size_t(w) + size_t(x)]; uint32_t r = 0xff000000u;
        a = std::min(a, 1.0);
        for (int s = 0; s < 24; s += 8) r |= uint32_t(std::lround(double((d >> s) & 255) * (1 - a) + double((c >> s) & 255) * a)) << s;
        d = r;
    }
};
// 글자 같은 그림: 칸마다 굵기 1.3픽셀쯤의 획을 3~5개 긋는다. 획 가장자리는 부드럽게 한다.
// 왼쪽 절반은 밝은 바탕, 오른쪽 절반은 어두운 바탕에 색 글자다.
static void drawGlyph(Image& im, int gx, int gy, uint32_t seed, uint32_t color) {
    const int strokes = 3 + int(seed % 3);
    for (int s = 0; s < strokes; ++s) {
        const uint32_t r = hash32(seed * 31u + uint32_t(s) * 977u);
        const double x0 = 1 + double(r & 7), y0 = 2 + double((r >> 3) & 15) * 0.8, x1 = (r >> 7) & 1 ? x0 : 1 + double((r >> 8) & 7), y1 = (r >> 11) & 1 ? y0 : 2 + double((r >> 12) & 15) * 0.8;
        const double dx = x1 - x0, dy = y1 - y0, len2 = std::max(1e-6, dx * dx + dy * dy);
        for (int y = 0; y < 18; ++y) for (int x = 0; x < 10; ++x) {
            const double t = std::clamp(((x - x0) * dx + (y - y0) * dy) / len2, 0.0, 1.0);
            const double d = std::hypot(x - x0 - t * dx, y - y0 - t * dy);
            im.blend(gx + x, gy + y, color, 1.15 - d);
        }
    }
}
static Image textImage(int w, int h, uint32_t salt) {
    Image im(w, h);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) im.px[size_t(y) * size_t(w) + size_t(x)] = x < w / 2 ? 0xfffafafau : 0xff1e1e1eu;
    static const uint32_t light[] = {0xff202020u, 0xff202020u, 0xff0451a5u, 0xffa31515u}, dark[] = {0xffd4d4d4u, 0xffd4d4d4u, 0xff569cd6u, 0xffce9178u, 0xff6a9955u};
    for (int row = 0; row * 24 + 20 < h; ++row) {
        for (int col = 0; col * 11 + 10 < w; ++col) {
            const uint32_t word = hash32(uint32_t(row) * 7919u + uint32_t(col / 7) + salt), g = hash32(uint32_t(row) * 104729u + uint32_t(col) + salt * 3u);
            const bool left = col * 11 < w / 2;
            const int half = w / 22, line = left ? col : col - half, length = half / 3 + int(hash32(uint32_t(row * 2 + left) + salt) % uint32_t(half * 2 / 3));
            if (col % 7 == int(word % 3) + 4 || line > length || row % 9 == 8) continue;
            drawGlyph(im, col * 11, row * 24 + 3, g % 90 + 1, left ? light[word % 4] : dark[word % 5]);
        }
    }
    return im;
}
// 사진 같은 그림: 부드러운 그러데이션, 여러 크기의 잡음, 몇 개의 또렷한 가장자리.
static Image photoImage(int w, int h) {
    Image im(w, h);
    auto lattice = [](int x, int y, int o) { return double(hash32(uint32_t(x) * 73856093u ^ uint32_t(y) * 19349663u ^ uint32_t(o) * 83492791u) & 0xffff) / 65535.0; };
    auto noise = [&](double x, double y, int o) {
        const int xi = int(std::floor(x)), yi = int(std::floor(y)); double fx = x - xi, fy = y - yi;
        fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
        return (lattice(xi, yi, o) * (1 - fx) + lattice(xi + 1, yi, o) * fx) * (1 - fy) + (lattice(xi, yi + 1, o) * (1 - fx) + lattice(xi + 1, yi + 1, o) * fx) * fy;
    };
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        double n = 0, amp = 0.5;
        for (int o = 0, scale = 512; o < 8; ++o, scale /= 2) { n += amp * noise(double(x) / scale, double(y) / scale, o); amp *= 0.65; }
        const double sky = double(y) / h, sun = std::exp(-(std::pow((x - w * 0.6) / 420.0, 2) + std::pow((y - h * 0.35) / 420.0, 2)));
        const bool hill = y > h * (0.55 + 0.12 * noise(double(x) / 300, 3.5, 20));
        double c[3] = {0.55 + 0.35 * sky + 0.25 * n, 0.45 + 0.30 * sky + 0.22 * n, 0.35 + 0.25 * (1 - sky) + 0.30 * n};
        if (hill) { c[0] = 0.12 + 0.30 * n; c[1] = 0.22 + 0.45 * n; c[2] = 0.10 + 0.35 * n; }
        const double grain = (double(hash32(uint32_t(y) * uint32_t(w) + uint32_t(x)) & 255) / 255.0 - 0.5) * 0.03;
        for (double& k : c) k += grain;
        c[0] += 0.25 * sun; c[1] += 0.45 * sun; c[2] += 0.55 * sun;
        uint32_t v = 0xff000000u;
        for (int k = 0; k < 3; ++k) v |= uint32_t(std::lround(std::clamp(c[k], 0.0, 1.0) * 255)) << (k * 8);
        im.px[size_t(y) * size_t(w) + size_t(x)] = v;
    }
    return im;
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    if (argc == 3 && !strcmp(argv[1], "keep")) { timeBeginPeriod(1); return int(keepAwake(reinterpret_cast<void*>(intptr_t(atoi(argv[2]))))); }
    Options o;
    for (int i = 1; i < argc; ++i) {
        const char* eq = strchr(argv[i], '=');
        if (!eq) { std::printf("이름=값 꼴이 아님: %s\n", argv[i]); return 2; }
        o.v[std::string(argv[i], size_t(eq - argv[i]))] = eq + 1;
    }
    const std::string encName = o.str("enc", "mf"), codecName = o.str("codec", "hevc"), pattern = o.str("pattern", "static");
    const bool nv = encName == "nv", hevc = codecName == "hevc", settle = pattern == "settle", refOnly = encName == "none";
    int W = 2560, H = 1440, lo = 0, hi = 0;
    std::sscanf(o.str("size", "2560x1440").c_str(), "%dx%d", &W, &H);
    const int fps = o.num("fps", 60), count = o.num("frames", 210), bitrate = o.num("bitrate", 13271040), skip = std::min(o.num("skip", 30), count - 1);
    if (std::sscanf(o.str("interval", "0").c_str(), "%d-%d", &lo, &hi) < 2) hi = lo;
    const bool hdr = hevc && o.num("hdr", 0) != 0;
    GpuMeter meter; const bool gpu = o.num("gpu", 0) != 0; char meterText[128] = "";
    if (gpu) {
        if (!meter.open()) die("nvml", 0);
        const auto s = meter.read(); std::snprintf(meterText, sizeof(meterText), "%u/%u/P%u", s.gr, s.mem, s.pstate);
    }
    const bool split = o.num("split", 0) != 0, copy = o.num("copy", 1) != 0;
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx));

    const int PW = W + 512, PH = pattern == "page" ? H * 2 : H + 512;
    const Image source = pattern == "photo" ? photoImage(PW, PH) : textImage(PW, PH, 1);
    D3D11_TEXTURE2D_DESC td{UINT(PW), UINT(PH), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA init{source.px.data(), UINT(PW * 4), 0};
    ComPtr<ID3D11Texture2D> art, screen, converted, nv12, readback;
    HR(dev->CreateTexture2D(&td, &init, &art));
    td.Width = UINT(W); td.Height = UINT(H); td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HR(dev->CreateTexture2D(&td, nullptr, &screen));
    td.Format = hdr ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    HR(dev->CreateTexture2D(&td, nullptr, &converted));
    HR(dev->CreateTexture2D(&td, nullptr, &nv12));
    td.BindFlags = 0; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    HR(dev->CreateTexture2D(&td, nullptr, &readback));
    ComPtr<ID3D11VideoDevice> vd; ComPtr<ID3D11VideoContext> vc; HR(dev.As(&vd)); HR(ctx.As(&vc));
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, UINT(W), UINT(H), {60, 1}, UINT(W), UINT(H), D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
    ComPtr<ID3D11VideoProcessorEnumerator> en; ComPtr<ID3D11VideoProcessor> vp;
    HR(vd->CreateVideoProcessorEnumerator(&cd, &en)); HR(vd->CreateVideoProcessor(en.Get(), 0, &vp));
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{0, D3D11_VPIV_DIMENSION_TEXTURE2D, {0, 0}}; D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{D3D11_VPOV_DIMENSION_TEXTURE2D};
    ComPtr<ID3D11VideoProcessorInputView> in; ComPtr<ID3D11VideoProcessorOutputView> ovw;
    HR(vd->CreateVideoProcessorInputView(screen.Get(), en.Get(), &iv, &in)); HR(vd->CreateVideoProcessorOutputView(converted.Get(), en.Get(), &ov, &ovw));
    // 제품과 같이 BT.709 제한 범위(16~235)로 바꾼다.
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{}, yuv{}; yuv.YCbCr_Matrix = 1; yuv.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    vc->VideoProcessorSetStreamColorSpace(vp.Get(), 0, &rgb); vc->VideoProcessorSetOutputColorSpace(vp.Get(), &yuv);
    ComPtr<ID3D11Query> done; D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0}; HR(dev->CreateQuery(&qd, &done));
    auto blit = [&](int dx, int dy, int sx, int sy, int w, int h) {
        D3D11_BOX b{UINT(sx), UINT(sy), 0, UINT(sx + w), UINT(sy + h), 1};
        ctx->CopySubresourceRegion(screen.Get(), 0, UINT(dx), UINT(dy), 0, art.Get(), 0, &b);
    };
    blit(0, 0, 0, 0, W, H);
    const bool shaderLoad = o.str("load", "") == "product";
    Shader shader; ComPtr<ID3D11Texture2D> scratch; ComPtr<ID3D11ShaderResourceView> scratchView; ComPtr<ID3D11RenderTargetView> planeY, planeUV;
    if (shaderLoad) {
        if (hdr || !shader.open(dev.Get())) die("셰이더", 0);
        D3D11_TEXTURE2D_DESC sd{UINT(W), UINT(H), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        HR(dev->CreateTexture2D(&sd, nullptr, &scratch)); HR(dev->CreateShaderResourceView(scratch.Get(), nullptr, &scratchView));
        D3D11_RENDER_TARGET_VIEW_DESC rd{DXGI_FORMAT_R8_UNORM, D3D11_RTV_DIMENSION_TEXTURE2D}; HR(dev->CreateRenderTargetView(converted.Get(), &rd, &planeY));
        rd.Format = DXGI_FORMAT_R8G8_UNORM; HR(dev->CreateRenderTargetView(converted.Get(), &rd, &planeUV));
    }

    std::string err;
    tv::Encoder product; Nvenc nvenc;
    std::mutex m; std::condition_variable cv; int got = 0; double gotAt = 0; size_t bytes = 0;
    FILE* out = o.v.count("out") ? std::fopen(o.v["out"].c_str(), "wb") : nullptr;
    FILE* ref = o.v.count("ref") ? std::fopen(o.v["ref"].c_str(), "wb") : nullptr;
    if ((o.v.count("out") && !out) || (o.v.count("ref") && !ref)) die("파일 열기", 0);
    std::vector<size_t> sizes;
    auto sink = [&](const uint8_t* p, size_t n) { bytes += n; sizes.push_back(n); if (out) std::fwrite(p, 1, n, out); };
    if (nv) { nvenc.open(dev.Get(), copy ? nv12.Get() : converted.Get(), hevc, o, W, H, fps, bitrate); if (o.num("headers", 0)) { nvenc.compareHeaders(); return 0; } }
    else if (!refOnly) {
        const std::string want = o.str("profile", "high");
        const auto profile = want == "high" ? tv::H264Profile::High : want == "main" ? tv::H264Profile::Main : tv::H264Profile::Baseline;
        const std::string backend = encName == "mf" ? (hevc ? "hevc_mf" : "h264_mf") : encName == "product" ? (hevc ? "hevc_nvenc" : "h264_nvenc") : encName;
        if (!product.open(dev.Get(), backend, W, H, fps, bitrate, nullptr, &err, profile, hdr)) { std::printf("%s: %s\n", backend.c_str(), err.c_str()); return 1; }
        product.setPacketCallback([&](const tv::EncodedPacket& p) { std::lock_guard lk(m); gotAt = nowMs(); sink(p.data, p.size); ++got; cv.notify_all(); });
    }
    if (o.v.count("qvs")) {
        VARIANT q{}; q.vt = VT_UI4; q.ulVal = ULONG(o.num("qvs", 50)); ICodecAPI* api = tv::EncoderTestAccess::codec(product);
        if (!api) die("qvs", 0);
        HR(api->SetValue(&CODECAPI_AVEncCommonQualityVsSpeed, &q));
    }
    const int boost = o.num("boost", 0), boostLead = o.num("boostlead", -1);
    ComPtr<ID3D11Device> boostDev = dev;
    if (boost >= 2) HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &boostDev, nullptr, nullptr));
    std::vector<double> boostCall;
    auto setBoost = [&](bool on) {
        const double b0 = nowMs();
        if (const int s = reflexBoost(boostDev.Get(), on && boost != 3, on)) die("Reflex Boost", s);
        boostCall.push_back(nowMs() - b0);
    };
    if (boost && boostLead < 0) setBoost(true);
    Burner bg, fill;
    if (o.num("bg", 0)) { if (!bg.open(1024)) die("bg", 0); bg.start(o.num("bghz", 75), o.num("bg", 0)); }
    if (o.num("fill", 0)) { if (!fill.open(1024)) die("fill", 0); fill.start(o.num("fillhz", 75), o.num("fill", 0)); }
    // 제품이 화면이 멈춘 뒤 보내는 간격(RtcMedia.cpp의 stillInterval).
    static const int stillMs[] = {35, 50, 70, 95, 120, 150, 250, 250, 250};
    std::vector<double> lat, conv, latFast, latSlow;
    double next = nowMs() + 5;
    int64_t pts = 0;
    for (int i = 0; i < count; ++i) {
        waitUntil(next);
        if (gpu && i == skip) meter.start();
        const int step = settle ? i % 10 : 0;
        const double gap = lo > 0 ? lo + double(hash32(uint32_t(i)) % 1000) / 1000.0 * (hi - lo) : 1000.0 / fps;
        next += settle && !split && lo == 0 ? 1000.0 / fps : gap;
        if (i > 0) pts += settle ? (step == 0 ? 90 * 250 : 90 * stillMs[step - 1]) : (lo > 0 ? int64_t(gap * 90) : 90000 / fps);
        const bool still = settle && step != 0;
        if (pattern == "scroll") blit(40, 144, i * 7 % 512, 0, 960, 540);
        else if (pattern == "page") blit(0, 0, 0, i * 12 % H, W, H);
        else if (pattern == "photo") blit(0, 0, i * 3 % 512, i * 2 % 512, W, H);
        else if (settle) { if (!still) blit(300, 200, i / 10 * 37 % 512, i / 10 * 53 % 512, 1600, 1000); }
        else blit(40, 40, i % 2 * 64, 0, 400, 64);
        if (o.num("input", 0)) tv::GpuBoost::inputReceived();
        if (boost && boostLead >= 0) { setBoost(true); ctx->Flush(); if (boostLead > 0) { const double until = nowMs() + boostLead; waitUntil(until); } }
        const double t0 = nowMs();
        D3D11_VIDEO_PROCESSOR_STREAM s{}; s.Enable = TRUE; s.pInputSurface = in.Get();
        if (shaderLoad) {
            ctx->CopyResource(scratch.Get(), screen.Get());
            shader.draw(ctx.Get(), shader.y.Get(), scratchView.Get(), planeY.Get(), W, H); shader.draw(ctx.Get(), shader.uv.Get(), scratchView.Get(), planeUV.Get(), W / 2, H / 2);
        } else HR(vc->VideoProcessorBlt(vp.Get(), ovw.Get(), 0, 1, &s));
        if (split) {
            ctx->End(done.Get()); ctx->Flush();
            while (ctx->GetData(done.Get(), nullptr, 0, 0) == S_FALSE) YieldProcessor();
            if (i >= skip) conv.push_back(nowMs() - t0);
        }
        double t1 = t0;
        if (nv) {
            if (copy) ctx->CopyResource(nv12.Get(), converted.Get());
            int bps = bitrate;
            if (still) bps = int(std::min<int64_t>({int64_t(bitrate) * stillMs[step - 1] * fps / 1000, int64_t(bitrate) * o.num("still", 100) / 100, 100000000LL}));
            nvenc.encode(i, std::max(bps, bitrate), sink); t1 = nowMs();
        } else if (!refOnly) {
            if (o.v.count("step") && i == count / 2) product.setBitrate(o.num("step", bitrate));
            if (!product.encode(converted.Get(), pts, i == 0, &err, still)) { std::printf("%s: %s\n", encName.c_str(), err.c_str()); return 1; }
            std::unique_lock lk(m);
            if (!cv.wait_for(lk, std::chrono::seconds(1), [&] { return got > i; })) die("출력 없음", i);
            t1 = gotAt;
        }
        if (boost && boostLead >= 0) setBoost(false);
        if (i >= skip) { lat.push_back(t1 - t0); if (nvenc.adapt) (nvenc.fast ? latFast : latSlow).push_back(t1 - t0); }
        if (ref) {
            ctx->CopyResource(readback.Get(), converted.Get());
            D3D11_MAPPED_SUBRESOURCE map{}; HR(ctx->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &map));
            for (int y = 0; y < H * 3 / 2; ++y) std::fwrite(static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch, 1, size_t(W) * (hdr ? 2 : 1), ref);
            ctx->Unmap(readback.Get(), 0);
        }
    }
    if (gpu) { const size_t used = std::strlen(meterText); meterText[used] = ','; meter.stop(meterText + used + 1, sizeof(meterText) - used - 1); }
    bg.stop(); fill.stop();
    if (out) std::fclose(out);
    if (ref) std::fclose(ref);
    auto pct = [](std::vector<double>& v, double p) { std::sort(v.begin(), v.end()); return v.empty() ? 0.0 : v[std::min(v.size() - 1, size_t(double(v.size()) * p))]; };
    const size_t largest = sizes.size() > 1 ? *std::max_element(sizes.begin() + 1, sizes.end()) : 0;
    if (o.num("csv", 0))
        std::printf("%s,%s,%d,%s,%dx%d,%d,%.2f,%.2f,%.2f,%zu,%.0f,%zu%s%s\n", encName.c_str(), codecName.c_str(), nv ? o.num("preset", 1) : 0, pattern.c_str(), W, H, bitrate,
            pct(lat, .5), pct(lat, .95), pct(lat, 0), lat.size(), double(bytes) / count, largest, gpu ? "," : "", meterText);
    else
        std::printf("%-10s %-4s P%d %3dfps 간격 %d-%d %-6s %dx%d  중앙값 %.2f  p95 %.2f  최소 %.2f ms  n=%zu  평균 %.0f 바이트  최대 %zu\n", encName.c_str(), codecName.c_str(), nv ? o.num("preset", 1) : 0, fps, lo, hi,
            pattern.c_str(), W, H, pct(lat, .5), pct(lat, .95), pct(lat, 0), lat.size(), double(bytes) / count, largest);
    if (gpu && !o.num("csv", 0)) std::printf("  시작 전 클럭/메모리/P상태, 측정 중 그래픽,비디오,메모리,P상태,인코더 사용률 %%,전력 W: %s\n", meterText);
    if (nvenc.adapt && o.num("dump", 0))
        std::printf("  프리셋 바꾼 횟수 %d, 한 번에 %.3f ms, 중간 IDR %d | P1 중앙값 %.2f (n=%zu), 처음 프리셋 중앙값 %.2f (n=%zu)\n", nvenc.switches, nvenc.switches ? nvenc.switchMs / nvenc.switches : 0.0, nvenc.extraIdr,
            pct(latFast, .5), latFast.size(), pct(latSlow, .5), latSlow.size());
    if (!boostCall.empty() && !o.num("csv", 0)) std::printf("  Boost 호출 중앙값 %.2f  최대 %.2f ms (n=%zu)\n", pct(boostCall, .5), pct(boostCall, 1), boostCall.size());
    if (o.num("qps", 0)) { for (uint32_t q : nvenc.qps) std::printf("%u ", q); std::printf("\n"); }
    if (o.num("sizes", 0)) { for (size_t n : sizes) std::printf("%zu ", n); std::printf("\n"); }
    if (split) std::printf("  색 변환 완료까지 중앙값 %.2f  p95 %.2f ms\n", pct(conv, .5), pct(conv, .95));
    std::fflush(stdout);
    ExitProcess(0);
}
