// Direct NVENC encoder. Settings, fallback and failure handling run against a fake driver, so they need no GPU.
// The last part encodes on a real NVIDIA GPU and is skipped, with the reason, when there is none.
#include "../host/media/CaptureFit.h"
#include "../host/media/Encoder.h"
#include "../host/media/GpuBoost.h"
#include "../host/media/NvencEncoder.h"

#include <d3d11.h>
#include <dxgi.h>
#include <objbase.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace tv;

static std::atomic<int> g_checks{0};

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

namespace tv {
struct NvencTestAccess {
    static void useDriver(bool (*loader)(NV_ENCODE_API_FUNCTION_LIST&, std::string*)) {
        NvencEncoder::loader_ = loader ? loader : &NvencEncoder::loadDriver;
    }
    static bool switchingAllowed(const NvencEncoder& encoder) { return encoder.preset_.allowed; }
};
struct GpuBoostTestAccess {
    static void use(bool (*change)(ID3D11Device*, bool), unsigned holdMs, bool anyGpu) {
        GpuBoost::switch_ = change ? change : &GpuBoost::setBoost;
        GpuBoost::holdMs_ = holdMs;
        GpuBoost::anyGpu_ = anyGpu;
    }
};
struct EncoderTestAccess {
    static void setInputTimeout(Encoder& encoder, unsigned ms) { encoder.inputTimeoutMs_ = ms; }
    static const NvencEncoder* nvenc(const Encoder& encoder) { return encoder.nvenc_.get(); }
};
} // namespace tv

namespace {

// ---- fake driver ----
struct FakeDriver {
    std::mutex mu;
    bool failLoad = false, failInitialize = false, failEncode = false, hangOutput = false, sameHeaders = true;
    uint32_t frameQp = 40;
    int sessions = 0, destroyed = 0, registered = 0, unregistered = 0, mapped = 0, unmapped = 0, events = 0;
    std::vector<uint32_t> pictureFlags;
    std::vector<GUID> picturePresets;
    std::vector<uint32_t> pictureBitrates;
    std::vector<HANDLE> pendingEvents;
    bool resetRequested = false;
    GUID preset{};
    uint32_t bitrate = 0;
    NV_ENC_CONFIG config{};
    std::vector<uint32_t> outputFlags;
    size_t read = 0;
} g_fake;

const uint8_t kFakeStream[] = {0, 0, 0, 1, 0x26, 1};
int g_handles = 0;

NVENCSTATUS NVENCAPI fakeOpen(NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS* p, void** session) {
    std::lock_guard lk(g_fake.mu);
    CHECK(p->device && p->deviceType == NV_ENC_DEVICE_TYPE_DIRECTX && p->apiVersion == NVENCAPI_VERSION);
    ++g_fake.sessions;
    *session = &g_fake;
    return NV_ENC_SUCCESS;
}
NVENCSTATUS NVENCAPI fakePreset(void*, GUID, GUID, NV_ENC_TUNING_INFO tuning, NV_ENC_PRESET_CONFIG* out) {
    CHECK(tuning == NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY);
    out->presetCfg.rcParams.multiPass = NV_ENC_TWO_PASS_QUARTER_RESOLUTION; // the real default
    return NV_ENC_SUCCESS;
}
void rememberConfig(const NV_ENC_INITIALIZE_PARAMS& p) {
    g_fake.preset = p.presetGUID;
    g_fake.config = *p.encodeConfig;
    g_fake.bitrate = p.encodeConfig->rcParams.averageBitRate;
}
NVENCSTATUS NVENCAPI fakeInitialize(void*, NV_ENC_INITIALIZE_PARAMS* p) {
    std::lock_guard lk(g_fake.mu);
    if (g_fake.failInitialize) return NV_ENC_ERR_UNSUPPORTED_PARAM;
    rememberConfig(*p);
    return NV_ENC_SUCCESS;
}
NVENCSTATUS NVENCAPI fakeReconfigure(void*, NV_ENC_RECONFIGURE_PARAMS* p) {
    std::lock_guard lk(g_fake.mu);
    g_fake.resetRequested |= p->resetEncoder || p->forceIDR;
    rememberConfig(p->reInitEncodeParams);
    return NV_ENC_SUCCESS;
}
NVENCSTATUS NVENCAPI fakeHeaders(void*, NV_ENC_SEQUENCE_PARAM_PAYLOAD* p) {
    std::lock_guard lk(g_fake.mu);
    auto* out = static_cast<uint8_t*>(p->spsppsBuffer);
    std::memset(out, 7, 8);
    if (!g_fake.sameHeaders && g_fake.preset == NV_ENC_PRESET_P1_GUID) out[5] = 8;
    *p->outSPSPPSPayloadSize = 8;
    return NV_ENC_SUCCESS;
}
NVENCSTATUS NVENCAPI fakeRegister(void*, NV_ENC_REGISTER_RESOURCE* p) {
    std::lock_guard lk(g_fake.mu);
    ++g_fake.registered;
    p->registeredResource = reinterpret_cast<void*>(intptr_t(++g_handles));
    return NV_ENC_SUCCESS;
}
NVENCSTATUS NVENCAPI fakeUnregister(void*, NV_ENC_REGISTERED_PTR) { std::lock_guard lk(g_fake.mu); ++g_fake.unregistered; return NV_ENC_SUCCESS; }
NVENCSTATUS NVENCAPI fakeMap(void*, NV_ENC_MAP_INPUT_RESOURCE* p) {
    std::lock_guard lk(g_fake.mu);
    ++g_fake.mapped;
    p->mappedResource = p->registeredResource;
    return NV_ENC_SUCCESS;
}
NVENCSTATUS NVENCAPI fakeUnmap(void*, NV_ENC_INPUT_PTR) { std::lock_guard lk(g_fake.mu); ++g_fake.unmapped; return NV_ENC_SUCCESS; }
NVENCSTATUS NVENCAPI fakeCreateOutput(void*, NV_ENC_CREATE_BITSTREAM_BUFFER* p) { p->bitstreamBuffer = reinterpret_cast<void*>(intptr_t(++g_handles)); return NV_ENC_SUCCESS; }
NVENCSTATUS NVENCAPI fakeDestroyOutput(void*, NV_ENC_OUTPUT_PTR) { return NV_ENC_SUCCESS; }
NVENCSTATUS NVENCAPI fakeRegisterEvent(void*, NV_ENC_EVENT_PARAMS*) { std::lock_guard lk(g_fake.mu); ++g_fake.events; return NV_ENC_SUCCESS; }
NVENCSTATUS NVENCAPI fakeUnregisterEvent(void*, NV_ENC_EVENT_PARAMS*) { std::lock_guard lk(g_fake.mu); --g_fake.events; return NV_ENC_SUCCESS; }
NVENCSTATUS NVENCAPI fakeEncode(void*, NV_ENC_PIC_PARAMS* p) {
    std::lock_guard lk(g_fake.mu);
    if (g_fake.failEncode) return NV_ENC_ERR_DEVICE_NOT_EXIST;
    g_fake.pictureFlags.push_back(p->encodePicFlags);
    g_fake.picturePresets.push_back(g_fake.preset);
    g_fake.pictureBitrates.push_back(g_fake.bitrate);
    g_fake.outputFlags.push_back(p->encodePicFlags);
    if (g_fake.hangOutput) g_fake.pendingEvents.push_back(p->completionEvent);
    else SetEvent(p->completionEvent);
    return NV_ENC_SUCCESS;
}
NVENCSTATUS NVENCAPI fakeLock(void*, NV_ENC_LOCK_BITSTREAM* p) {
    std::lock_guard lk(g_fake.mu);
    p->bitstreamBufferPtr = const_cast<uint8_t*>(kFakeStream);
    p->bitstreamSizeInBytes = sizeof(kFakeStream);
    p->pictureType = (g_fake.outputFlags[g_fake.read++] & NV_ENC_PIC_FLAG_FORCEIDR) ? NV_ENC_PIC_TYPE_IDR : NV_ENC_PIC_TYPE_P;
    p->frameAvgQP = g_fake.frameQp;
    return NV_ENC_SUCCESS;
}
NVENCSTATUS NVENCAPI fakeUnlock(void*, NV_ENC_OUTPUT_PTR) { return NV_ENC_SUCCESS; }
NVENCSTATUS NVENCAPI fakeDestroy(void*) { std::lock_guard lk(g_fake.mu); ++g_fake.destroyed; return NV_ENC_SUCCESS; }

bool loadFake(NV_ENCODE_API_FUNCTION_LIST& api, std::string* err) {
    if (g_fake.failLoad) {
        if (err) *err = "NVIDIA encoder driver not found";
        return false;
    }
    api = {};
    api.nvEncOpenEncodeSessionEx = fakeOpen;
    api.nvEncGetEncodePresetConfigEx = fakePreset;
    api.nvEncInitializeEncoder = fakeInitialize;
    api.nvEncReconfigureEncoder = fakeReconfigure;
    api.nvEncGetSequenceParams = fakeHeaders;
    api.nvEncRegisterResource = fakeRegister;
    api.nvEncUnregisterResource = fakeUnregister;
    api.nvEncMapInputResource = fakeMap;
    api.nvEncUnmapInputResource = fakeUnmap;
    api.nvEncCreateBitstreamBuffer = fakeCreateOutput;
    api.nvEncDestroyBitstreamBuffer = fakeDestroyOutput;
    api.nvEncRegisterAsyncEvent = fakeRegisterEvent;
    api.nvEncUnregisterAsyncEvent = fakeUnregisterEvent;
    api.nvEncEncodePicture = fakeEncode;
    api.nvEncLockBitstream = fakeLock;
    api.nvEncUnlockBitstream = fakeUnlock;
    api.nvEncDestroyEncoder = fakeDestroy;
    return true;
}

void resetFake() {
    std::lock_guard lk(g_fake.mu);
    g_fake.failLoad = g_fake.failInitialize = g_fake.failEncode = g_fake.hangOutput = g_fake.resetRequested = false;
    g_fake.sameHeaders = true;
    g_fake.frameQp = 40;
    g_fake.sessions = g_fake.destroyed = g_fake.registered = g_fake.unregistered = g_fake.mapped = g_fake.unmapped = g_fake.events = 0;
    g_fake.pictureFlags.clear();
    g_fake.picturePresets.clear();
    g_fake.pictureBitrates.clear();
    g_fake.pendingEvents.clear();
    g_fake.outputFlags.clear();
    g_fake.read = 0;
}

void checkAllReleased() {
    std::lock_guard lk(g_fake.mu);
    CHECK(g_fake.sessions == g_fake.destroyed);
    CHECK(g_fake.registered == g_fake.unregistered);
    CHECK(g_fake.mapped == g_fake.unmapped);
    CHECK(g_fake.events == 0);
}

ComPtr<ID3D11Device> createDevice(D3D_DRIVER_TYPE type, IDXGIAdapter* adapter = nullptr) {
    ComPtr<ID3D11Device> device;
    D3D11CreateDevice(adapter, type, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (!device) D3D11CreateDevice(adapter, type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
    return device;
}

ComPtr<ID3D11Texture2D> createFrame(ID3D11Device* device, int width, int height, DXGI_FORMAT format, const std::vector<uint8_t>* pixels = nullptr) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(width); desc.Height = UINT(height); desc.Format = format;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA data{pixels ? pixels->data() : nullptr, UINT(width * (format == DXGI_FORMAT_P010 ? 2 : 1)), 0};
    ComPtr<ID3D11Texture2D> texture;
    device->CreateTexture2D(&desc, pixels ? &data : nullptr, &texture);
    return texture;
}

struct Packets {
    struct Item { int64_t pts; bool key; std::vector<uint8_t> data; };
    std::mutex mu;
    std::vector<Item> items;
    void attach(Encoder& encoder) {
        encoder.setPacketCallback([this](const EncodedPacket& p) {
            std::lock_guard lk(mu);
            items.push_back({p.pts, p.key, {p.data, p.data + p.size}});
        });
    }
};

} // namespace

// ---- tests without a GPU ----
static void testSettings() {
    NV_ENC_CONFIG config{};
    config.rcParams.multiPass = NV_ENC_TWO_PASS_QUARTER_RESOLUTION;
    applyNvencSettings(config, {true, false, 2560, 1440, 60, 13271040, H264Profile::High});
    CHECK(config.profileGUID == NV_ENC_HEVC_PROFILE_MAIN_GUID);
    CHECK(config.frameIntervalP == 1 && config.gopLength == 7200);
    CHECK(config.rcParams.rateControlMode == NV_ENC_PARAMS_RC_VBR);
    CHECK(config.rcParams.multiPass == NV_ENC_MULTI_PASS_DISABLED);
    CHECK(config.rcParams.averageBitRate == 13271040 && config.rcParams.maxBitRate == 13271040);
    CHECK(config.rcParams.vbvBufferSize == 13271040u * 4u);
    CHECK(config.rcParams.enableMinQP == 1 && config.rcParams.minQP.qpInterP == 20 && config.rcParams.minQP.qpIntra == 20);
    CHECK(config.rcParams.enableLookahead == 0 && config.rcParams.zeroReorderDelay == 1);
    const auto& hevc = config.encodeCodecConfig.hevcConfig;
    CHECK(hevc.repeatSPSPPS == 1 && hevc.idrPeriod == 7200 && hevc.maxNumRefFramesInDPB == 1);
    CHECK(hevc.inputBitDepth == NV_ENC_BIT_DEPTH_8 && hevc.outputBitDepth == NV_ENC_BIT_DEPTH_8);
    CHECK(hevc.hevcVUIParameters.colourDescriptionPresentFlag == 1 && hevc.hevcVUIParameters.videoFullRangeFlag == 0);
    CHECK(hevc.hevcVUIParameters.colourPrimaries == 1 && hevc.hevcVUIParameters.transferCharacteristics == 13 && hevc.hevcVUIParameters.colourMatrix == 1);

    config = {};
    applyNvencSettings(config, {true, true, 3840, 2160, 60, 16000000, H264Profile::High});
    CHECK(config.profileGUID == NV_ENC_HEVC_PROFILE_MAIN10_GUID);
    CHECK(hevc.inputBitDepth == NV_ENC_BIT_DEPTH_10 && hevc.outputBitDepth == NV_ENC_BIT_DEPTH_10);
    CHECK(hevc.hevcVUIParameters.colourPrimaries == 9 && hevc.hevcVUIParameters.transferCharacteristics == 16 && hevc.hevcVUIParameters.colourMatrix == 9);

    struct { H264Profile profile; GUID guid; bool cabac; } profiles[] = {
        {H264Profile::High, NV_ENC_H264_PROFILE_HIGH_GUID, true},
        {H264Profile::Main, NV_ENC_H264_PROFILE_MAIN_GUID, true},
        {H264Profile::Baseline, NV_ENC_H264_PROFILE_BASELINE_GUID, false},
    };
    for (const auto& want : profiles) {
        config = {};
        applyNvencSettings(config, {false, false, 1920, 1080, 60, 7464960, want.profile});
        const auto& h264 = config.encodeCodecConfig.h264Config;
        CHECK(config.profileGUID == want.guid);
        CHECK((h264.entropyCodingMode == NV_ENC_H264_ENTROPY_CODING_MODE_CABAC) == want.cabac);
        CHECK((h264.adaptiveTransformMode == NV_ENC_H264_ADAPTIVE_TRANSFORM_DISABLE) == (want.profile != H264Profile::High));
        CHECK(config.gopLength == 240 && h264.repeatSPSPPS == 1 && h264.maxNumRefFrames == 1);
        CHECK(h264.h264VUIParameters.bitstreamRestrictionFlag == 1);
        CHECK(h264.h264VUIParameters.colourPrimaries == 1 && h264.h264VUIParameters.colourMatrix == 1);
    }

    // The buffer must not wrap around at any bitrate the host may ask for.
    applyNvencRate(config, 2000000000, false);
    CHECK(config.rcParams.vbvBufferSize == UINT32_MAX);
    applyNvencRate(config, 0, true);
    CHECK(config.rcParams.averageBitRate == 1 && config.rcParams.minQP.qpInterP == 19);
}

static void testPresetChoice() {
    CHECK(nvencPreset(true, false) == NV_ENC_PRESET_P2_GUID && nvencPreset(false, false) == NV_ENC_PRESET_P4_GUID);
    CHECK(nvencPreset(true, true) == NV_ENC_PRESET_P1_GUID && nvencPreset(false, true) == NV_ENC_PRESET_P1_GUID);
    NvencPresetChoice choice;
    CHECK(!choice.next(false, 0)); // not allowed until the parameter sets were compared
    choice.allowed = true;
    CHECK(choice.next(false, 21) && !choice.next(false, 22));
    CHECK(!choice.next(true, 19)); // key frames always use the base preset
    choice.fast = true;
    CHECK(choice.next(false, 20) && !choice.next(false, 21));
}

static void testDriverVersionAndCandidates() {
    CHECK(!nvencDriverSupported(0) && !nvencDriverSupported((12u << 4) | 1u) && !nvencDriverSupported((11u << 4) | 9u));
    CHECK(nvencDriverSupported((12u << 4) | 2u) && nvencDriverSupported((13u << 4) | 0u));

    CHECK((encoders(0x10DE, VideoCodec::H265) == std::vector<std::string>{"hevc_nvenc", "hevc_mf"}));
    CHECK((encoders(0x10DE, VideoCodec::H264) == std::vector<std::string>{"h264_nvenc", "h264_mf"}));
    for (UINT vendor : {0x8086u, 0x1002u, 0x1414u, 0x5143u, 0u}) {
        CHECK((encoders(vendor, VideoCodec::H265) == std::vector<std::string>{"hevc_mf"}));
        CHECK((encoders(vendor, VideoCodec::H264) == std::vector<std::string>{"h264_mf"}));
    }
    CHECK(isHardwareEncoderImplementation("hevc_nvenc") && isDirectNvencEncoder("h264_nvenc"));
    CHECK(!isDirectNvencEncoder("hevc_mf") && !isDirectNvencEncoder("h264_mf_software"));
    CHECK(skipRemainingEncoders("hevc_nvenc", {4.0, 4.0, 1.0, true}, 60));
    CHECK(!skipRemainingEncoders("hevc_nvenc", {30.0, 30.0, 1.0, true}, 60)); // too slow: compare with the others
    CHECK(!skipRemainingEncoders("hevc_mf", {4.0, 4.0, 1.0, true}, 60));
}

static void testMissingDriverAndFailedOpen(ID3D11Device* device) {
    NvencTestAccess::useDriver(loadFake);
    resetFake();
    g_fake.failLoad = true;
    std::string err;
    {
        Encoder encoder;
        CHECK(!encoder.open(device, "hevc_nvenc", 320, 180, 60, 1000000, nullptr, &err));
        CHECK(err == "NVIDIA encoder driver not found");
    }
    resetFake();
    g_fake.failInitialize = true;
    {
        Encoder encoder;
        CHECK(!encoder.open(device, "h264_nvenc", 320, 180, 60, 1000000, nullptr, &err));
        CHECK(err.find("Initialize NVENC") == 0);
    }
    checkAllReleased();
    {
        Encoder encoder;
        CHECK(!encoder.open(nullptr, "hevc_nvenc", 320, 180, 60, 1000000, nullptr, &err));
    }
}

static void testFramesKeysAndBitrate(ID3D11Device* device, ID3D11Texture2D* frame) {
    resetFake();
    Packets packets;
    {
        Encoder encoder;
        std::string err;
        CHECK(encoder.open(device, "hevc_nvenc", 320, 180, 60, 1000000, nullptr, &err));
        CHECK(!encoder.open(device, "hevc_nvenc", 320, 180, 60, 1000000, nullptr, &err));
        packets.attach(encoder);
        for (int i = 0; i < 12; ++i) {
            if (i == 6) encoder.setBitrate(4000000);
            CHECK(encoder.encode(frame, 1000 + i * 1500, i == 0 || i == 9, &err, i > 9));
        }
        CHECK(encoder.waitPending(1000, &err) && encoder.drain(1000, &err));
    }
    checkAllReleased();
    CHECK(packets.items.size() == 12);
    for (size_t i = 0; i < packets.items.size(); ++i) {
        CHECK(packets.items[i].pts == int64_t(1000 + i * 1500));
        CHECK(packets.items[i].key == (i == 0 || i == 9));
        const uint32_t idr = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        CHECK((g_fake.pictureFlags[i] & idr) == ((i == 0 || i == 9) ? idr : 0u));
        // Still frames keep the target bitrate, and a change applies without a new key frame.
        CHECK(g_fake.pictureBitrates[i] == (i < 6 ? 1000000u : 4000000u));
        CHECK(g_fake.picturePresets[i] == NV_ENC_PRESET_P2_GUID); // QP 40: bits are tight
    }
    CHECK(!g_fake.resetRequested);
    CHECK(g_fake.config.rcParams.vbvBufferSize == 16000000u);
}

static void testPresetSwitching(ID3D11Device* device, ID3D11Texture2D* frame) {
    for (const bool sameHeaders : {true, false}) {
        resetFake();
        g_fake.sameHeaders = sameHeaders;
        g_fake.frameQp = 20;
        Encoder encoder;
        std::string err;
        CHECK(encoder.open(device, "h264_nvenc", 320, 180, 60, 1000000, nullptr, &err));
        CHECK(NvencTestAccess::switchingAllowed(*EncoderTestAccess::nvenc(encoder)) == sameHeaders);
        for (int i = 0; i < 6; ++i) {
            CHECK(encoder.encode(frame, i * 1500, i == 0 || i == 4, &err));
            CHECK(encoder.waitPending(1000, &err));
        }
        std::lock_guard lk(g_fake.mu);
        for (int i = 0; i < 6; ++i) {
            // Different parameter sets would leave the decoder with the wrong ones, so the preset must never change.
            const bool fast = sameHeaders && i != 0 && i != 4;
            CHECK(g_fake.picturePresets[size_t(i)] == (fast ? NV_ENC_PRESET_P1_GUID : NV_ENC_PRESET_P4_GUID));
        }
    }
}

static void testEncodeErrorIsReported(ID3D11Device* device, ID3D11Texture2D* frame) {
    resetFake();
    {
        Encoder encoder;
        std::string err;
        CHECK(encoder.open(device, "hevc_nvenc", 320, 180, 60, 1000000, nullptr, &err));
        CHECK(encoder.encode(frame, 0, true, &err));
        { std::lock_guard lk(g_fake.mu); g_fake.failEncode = true; } // the GPU was reset
        CHECK(!encoder.encode(frame, 1500, false, &err));
        CHECK(err.find("Encode with NVENC") == 0);
    }
    checkAllReleased();
}

static void testHungDriver(ID3D11Device* device, ID3D11Texture2D* frame) {
    resetFake();
    g_fake.hangOutput = true;
    Packets packets;
    std::string err;
    auto encoder = std::make_unique<Encoder>();
    CHECK(encoder->open(device, "hevc_nvenc", 320, 180, 60, 1000000, nullptr, &err));
    EncoderTestAccess::setInputTimeout(*encoder, 100);
    packets.attach(*encoder);
    CHECK(encoder->encode(frame, 0, true, &err));
    CHECK(encoder->encode(frame, 1500, false, &err));
    CHECK(!encoder->encode(frame, 3000, false, &err)); // two frames are stuck
    CHECK(err == "Timed out waiting for NVENC input");
    CHECK(!encoder->waitPending(20, &err));

    const auto start = std::chrono::steady_clock::now();
    encoder.reset();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(600));
    // The driver comes back later. Nothing may reach the old callback, and the session is still released.
    { std::lock_guard lk(g_fake.mu); for (HANDLE event : g_fake.pendingEvents) SetEvent(event); }
    for (int i = 0; i < 100; ++i) {
        { std::lock_guard lk(g_fake.mu); if (g_fake.destroyed == 1) break; }
        Sleep(20);
    }
    checkAllReleased();
    CHECK(packets.items.empty());
}

// Full clocks only while there is input, and always released.
static std::atomic<int> g_boostOn{0}, g_boostOff{0};
static bool countBoost(ID3D11Device* device, bool on) {
    CHECK(device);
    ++(on ? g_boostOn : g_boostOff);
    return true;
}
static bool waitFor(const std::atomic<int>& value, int want) {
    for (int i = 0; i < 300 && value.load() < want; ++i) Sleep(10);
    return value.load() == want;
}
static void testBoostFollowsInput(ID3D11Device* device) {
    GpuBoostTestAccess::use(countBoost, 400, false);
    {
        GpuBoost otherVendor(device); // the software adapter is not NVIDIA
        GpuBoost none(nullptr);
        GpuBoost::inputReceived();
        Sleep(200);
        CHECK(g_boostOn == 0 && g_boostOff == 0);
    }
    Sleep(500);
    GpuBoostTestAccess::use(countBoost, 400, true);
    {
        GpuBoost boost(device);
        Sleep(1200);
        CHECK(g_boostOn == 0); // the viewer is only watching
        GpuBoost::inputReceived();
        CHECK(waitFor(g_boostOn, 1));
        for (int i = 0; i < 16; ++i) { Sleep(50); GpuBoost::inputReceived(); }
        CHECK(g_boostOn == 1 && g_boostOff == 0); // held through steady input, longer than the hold time
        CHECK(waitFor(g_boostOff, 1));
        GpuBoost::inputReceived();
        CHECK(waitFor(g_boostOn, 2));
    }
    CHECK(waitFor(g_boostOff, 2)); // released with the encoder
    const auto start = std::chrono::steady_clock::now();
    { GpuBoost tried(device); }
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(200));
    Sleep(500);
    CHECK(g_boostOn == g_boostOff);
    GpuBoostTestAccess::use(nullptr, 10000, false);
}

// ---- tests on a real GPU ----
struct Stream {
    int parameterSets = 0, idr = 0;
    int profileIdc = 0, levelIdc = 0;
};
static Stream parse(const std::vector<uint8_t>& data, bool hevc) {
    Stream out;
    for (size_t i = 0; i + 8 < data.size(); ++i) {
        if (data[i] || data[i + 1] || data[i + 2] != 1) continue;
        const uint8_t* nal = data.data() + i + 3;
        const int type = hevc ? (nal[0] >> 1) & 63 : nal[0] & 31;
        if (hevc ? type >= 32 && type <= 34 : type == 7 || type == 8) ++out.parameterSets;
        if (hevc ? type == 19 || type == 20 : type == 5) ++out.idr;
        if (!hevc && type == 7) { out.profileIdc = nal[1]; out.levelIdc = nal[3]; }
        i += 3;
    }
    return out;
}

static std::vector<uint8_t> noise(int width, int height, bool tenBit, uint32_t seed) {
    std::vector<uint8_t> out(size_t(width) * size_t(height) * 3 / 2 * (tenBit ? 2 : 1), 128);
    for (size_t i = 0; i < size_t(width) * size_t(height); ++i) {
        seed = seed * 1664525u + 1013904223u;
        const uint8_t v = uint8_t(64 + (seed >> 25));
        if (tenBit) { out[i * 2] = 0; out[i * 2 + 1] = v; } else out[i] = v;
    }
    return out;
}

static bool testRealGpu(std::string& reason) {
    NvencTestAccess::useDriver(nullptr);
    ComPtr<IDXGIFactory1> factory;
    CHECK(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    ComPtr<ID3D11Device> device, other;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) != S_OK) break;
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (desc.VendorId != kNvidiaVendorId) continue;
        device = createDevice(D3D_DRIVER_TYPE_UNKNOWN, adapter.Get());
        other = createDevice(D3D_DRIVER_TYPE_UNKNOWN, adapter.Get());
        break;
    }
    if (!device) { reason = "no NVIDIA GPU"; return false; }
    constexpr int kWidth = 1280, kHeight = 720;
    std::string err;
    {
        Encoder probe;
        if (!probe.open(device.Get(), "h264_nvenc", kWidth, kHeight, 60, 4000000, nullptr, &err)) { reason = err; return false; }
    }
    std::printf("boost: %s\n", GpuBoost::setBoost(other.Get(), true) ? "available" : "not available (old driver or on battery)");
    GpuBoost::setBoost(other.Get(), false);
    std::vector<ComPtr<ID3D11Texture2D>> frames, tenBitFrames;
    for (uint32_t i = 0; i < 4; ++i) {
        const auto pixels = noise(kWidth, kHeight, false, i + 1), tenBit = noise(kWidth, kHeight, true, i + 1);
        frames.push_back(createFrame(device.Get(), kWidth, kHeight, DXGI_FORMAT_NV12, &pixels));
        tenBitFrames.push_back(createFrame(device.Get(), kWidth, kHeight, DXGI_FORMAT_P010, &tenBit));
        CHECK(frames.back() && tenBitFrames.back());
    }
    struct Case { const char* backend; H264Profile profile; bool hdr, crossDevice; int profileIdc; } cases[] = {
        {"h264_nvenc", H264Profile::High, false, false, 100},
        {"h264_nvenc", H264Profile::Main, false, false, 77},
        {"h264_nvenc", H264Profile::Baseline, false, false, 66},
        {"h264_nvenc", H264Profile::High, false, true, 100},
        {"hevc_nvenc", H264Profile::High, false, false, 0},
        {"hevc_nvenc", H264Profile::High, true, false, 0},
    };
    for (const auto& c : cases) {
        const bool hevc = std::strncmp(c.backend, "hevc", 4) == 0;
        Packets packets;
        Encoder encoder;
        if (!encoder.open(device.Get(), c.backend, kWidth, kHeight, 60, 8000000, c.crossDevice ? other.Get() : nullptr, &err, c.profile, c.hdr)) {
            // Older GPUs lack HEVC or 10-bit. The host then uses Media Foundation, so this is not a failure.
            std::printf("SKIP %s%s: %s\n", c.backend, c.hdr ? " HDR" : "", err.c_str());
            CHECK(hevc);
            continue;
        }
        packets.attach(encoder);
        const auto& source = c.hdr ? tenBitFrames : frames;
        for (int i = 0; i < 180; ++i) {
            if (i == 90) encoder.setBitrate(1000000);
            CHECK(encoder.encode(source[size_t(i) % source.size()].Get(), i * 1500, i == 0 || i == 60, &err));
        }
        CHECK(encoder.waitPending(2000, &err));
        std::lock_guard lk(packets.mu);
        CHECK(packets.items.size() == 180);
        size_t before = 0, after = 0;
        for (size_t i = 0; i < packets.items.size(); ++i) {
            const auto& p = packets.items[i];
            const Stream s = parse(p.data, hevc);
            CHECK(p.pts == int64_t(i) * 1500 && p.key == (i == 0 || i == 60));
            CHECK((s.idr > 0) == p.key && (s.parameterSets >= (hevc ? 3 : 2)) == p.key);
            if (p.key && !hevc) {
                CHECK(s.profileIdc == c.profileIdc);
                // Same rule the host uses to fit the picture into the level the browser agreed to.
                CHECK(s.levelIdc <= 0x2a);
            }
            if (i >= 65 && i < 90) before += p.data.size();
            if (i >= 155) after += p.data.size();
        }
        std::printf("%s%s%s: %zu -> %zu bytes in 25 frames after 8 -> 1 Mbps\n", c.backend, c.hdr ? " HDR" : "", c.crossDevice ? " (other device)" : "", before, after);
        CHECK(after * 2 < before);
    }

    std::string implementation;
    auto chosen = selectEncoder(frames[0].Get(), kNvidiaVendorId, VideoCodec::H264, 60, 4000000, implementation, {}, &err);
    CHECK(chosen && implementation == "h264_nvenc");
    chosen.reset();
    auto fallback = selectEncoder(frames[0].Get(), kNvidiaVendorId, VideoCodec::H264, 60, 4000000, implementation, {"h264_nvenc"}, &err);
    CHECK(fallback && implementation == "h264_mf");
    fallback.reset();
    // A driver that cannot be used at all leads to Media Foundation too.
    NvencTestAccess::useDriver(loadFake);
    resetFake();
    g_fake.failLoad = true;
    invalidateEncoderCache("h264_nvenc");
    fallback = selectEncoder(frames[0].Get(), kNvidiaVendorId, VideoCodec::H264, 60, 4000000, implementation, {}, &err);
    CHECK(fallback && implementation == "h264_mf");
    NvencTestAccess::useDriver(nullptr);
    return true;
}

int main() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CHECK(SUCCEEDED(comHr) || comHr == RPC_E_CHANGED_MODE);

    testSettings();
    testPresetChoice();
    testDriverVersionAndCandidates();

    const auto device = createDevice(D3D_DRIVER_TYPE_WARP);
    CHECK(device);
    const auto frame = createFrame(device.Get(), 320, 180, DXGI_FORMAT_NV12);
    CHECK(frame);
    testMissingDriverAndFailedOpen(device.Get());
    testFramesKeysAndBitrate(device.Get(), frame.Get());
    testPresetSwitching(device.Get(), frame.Get());
    testEncodeErrorIsReported(device.Get(), frame.Get());
    testHungDriver(device.Get(), frame.Get());
    testBoostFollowsInput(device.Get());

    std::string reason;
    if (!testRealGpu(reason)) std::printf("SKIP real NVENC encoding: %s\n", reason.c_str());

    if (SUCCEEDED(comHr)) CoUninitialize();
    std::printf("PASS test_nvenc (%d checks)\n", g_checks.load());
    return 0;
}
