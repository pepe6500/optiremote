#include "NvencEncoder.h"
#include <d3d11.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <vector>

namespace tv {
namespace {
using Clock = std::chrono::steady_clock;
constexpr DWORD kOutputTimeoutMs = 2000;
constexpr size_t kMaxInFlight = 2; // one encoding, one waiting

bool nvencOk(NVENCSTATUS status, const char* op, std::string* err) {
    if (status == NV_ENC_SUCCESS) return true;
    if (err) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "%s (NVENC status %d)", op, static_cast<int>(status));
        *err = buf;
    }
    return false;
}
} // namespace

struct NvencEncoder::State {
    struct Slot {
        ComPtr<ID3D11Texture2D> texture;
        NV_ENC_REGISTERED_PTR registered = nullptr;
        NV_ENC_INPUT_PTR mapped = nullptr;
        NV_ENC_OUTPUT_PTR bitstream = nullptr;
        HANDLE event = nullptr;
        bool eventRegistered = false;
        int64_t pts = 0;
        Clock::time_point submitTime{};
    };

    ComPtr<ID3D11Device> device;
    NV_ENCODE_API_FUNCTION_LIST api{};
    void* session = nullptr;
    NV_ENC_BUFFER_FORMAT format = NV_ENC_BUFFER_FORMAT_NV12;
    Slot slots[kMaxInFlight];

    std::mutex mutex;
    std::condition_variable changed;
    uint64_t submitted = 0;
    uint64_t completed = 0;
    uint32_t lastFrameQp = 51;
    bool stopping = false;
    bool finished = false;
    bool failed = false;
    std::string error;

    std::mutex callbackMutex;
    Encoder::Packet callback;

    ~State() { close(); }

    void close() {
        if (session) {
            for (auto& slot : slots) {
                if (slot.mapped) api.nvEncUnmapInputResource(session, slot.mapped);
                if (slot.registered) api.nvEncUnregisterResource(session, slot.registered);
                if (slot.bitstream) api.nvEncDestroyBitstreamBuffer(session, slot.bitstream);
                if (slot.eventRegistered) {
                    NV_ENC_EVENT_PARAMS params{NV_ENC_EVENT_PARAMS_VER};
                    params.completionEvent = slot.event;
                    api.nvEncUnregisterAsyncEvent(session, &params);
                }
            }
            api.nvEncDestroyEncoder(session);
            session = nullptr;
        }
        for (auto& slot : slots) {
            if (slot.event) CloseHandle(slot.event);
            slot = Slot{};
        }
        device.Reset();
    }

    void fail(std::string message) {
        {
            std::lock_guard lk(mutex);
            if (!failed) error = std::move(message);
            failed = true;
        }
        changed.notify_all();
    }

    bool deliver(Slot& slot, uint32_t& qp, std::string* err) {
        if (WaitForSingleObject(slot.event, kOutputTimeoutMs) != WAIT_OBJECT_0) {
            if (err) *err = "Timed out waiting for NVENC output";
            return false;
        }
        NV_ENC_LOCK_BITSTREAM lock{NV_ENC_LOCK_BITSTREAM_VER};
        lock.outputBitstream = slot.bitstream;
        if (!nvencOk(api.nvEncLockBitstream(session, &lock), "Read NVENC output", err)) return false;
        const double seconds = std::chrono::duration<double>(Clock::now() - slot.submitTime).count();
        {
            std::lock_guard lk(callbackMutex);
            if (callback) {
                callback(EncodedPacket{static_cast<const uint8_t*>(lock.bitstreamBufferPtr), lock.bitstreamSizeInBytes,
                                       slot.pts, lock.pictureType == NV_ENC_PIC_TYPE_IDR, seconds});
            }
        }
        qp = lock.frameAvgQP;
        return nvencOk(api.nvEncUnlockBitstream(session, slot.bitstream), "Release NVENC output", err);
    }
};

NvencEncoder::Loader NvencEncoder::loader_ = &NvencEncoder::loadDriver;

bool NvencEncoder::loadDriver(NV_ENCODE_API_FUNCTION_LIST& api, std::string* err) {
    // The driver installs this DLL in System32. Never search the application or current directory for it.
    static const HMODULE module = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) {
        if (err) *err = "NVIDIA encoder driver not found";
        return false;
    }
    using MaxVersion = NVENCSTATUS(NVENCAPI*)(uint32_t*);
    using CreateInstance = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
    const auto maxVersion = reinterpret_cast<MaxVersion>(
        reinterpret_cast<void*>(GetProcAddress(module, "NvEncodeAPIGetMaxSupportedVersion")));
    const auto create = reinterpret_cast<CreateInstance>(
        reinterpret_cast<void*>(GetProcAddress(module, "NvEncodeAPICreateInstance")));
    uint32_t version = 0;
    if (!maxVersion || !create || maxVersion(&version) != NV_ENC_SUCCESS || !nvencDriverSupported(version)) {
        if (err) *err = "NVIDIA driver is too old for direct NVENC";
        return false;
    }
    api = {};
    api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    return nvencOk(create(&api), "Create NVENC instance", err);
}

NvencEncoder::NvencEncoder() : state_(std::make_shared<State>()) {}

std::unique_ptr<NvencEncoder> NvencEncoder::open(ID3D11Device* device, const NvencRequest& request, std::string* err) {
    if (!device) {
        if (err) *err = "No D3D11 device for NVENC";
        return nullptr;
    }
    std::unique_ptr<NvencEncoder> encoder(new NvencEncoder());
    if (!encoder->openSession(device, request, err)) return nullptr;
    encoder->worker_ = std::thread([state = encoder->state_] { run(state); });
    encoder->boost_ = std::make_unique<GpuBoost>(device);
    return encoder;
}

bool NvencEncoder::openSession(ID3D11Device* device, const NvencRequest& request, std::string* err) {
    State& st = *state_;
    if (!loader_(st.api, err)) return false;
    st.device = device;
    st.format = request.hdr ? NV_ENC_BUFFER_FORMAT_YUV420_10BIT : NV_ENC_BUFFER_FORMAT_NV12;
    hevc_ = request.hevc;
    targetBitrate_ = appliedBitrate_ = std::max(1, request.bitrate);

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER};
    open.device = device;
    open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    open.apiVersion = NVENCAPI_VERSION;
    const NVENCSTATUS opened = st.api.nvEncOpenEncodeSessionEx(&open, &st.session);
    if (opened != NV_ENC_SUCCESS) {
        // The API asks for a failed session to be destroyed too.
        if (st.session) st.api.nvEncDestroyEncoder(st.session);
        st.session = nullptr;
        return nvencOk(opened, "Open NVENC session", err);
    }

    const GUID codec = request.hevc ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
    NV_ENC_PRESET_CONFIG defaults{NV_ENC_PRESET_CONFIG_VER};
    defaults.presetCfg.version = NV_ENC_CONFIG_VER;
    if (!nvencOk(st.api.nvEncGetEncodePresetConfigEx(st.session, codec, nvencPreset(request.hevc, false),
                                                     NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &defaults),
                 "Read NVENC preset", err))
        return false;
    config_ = defaults.presetCfg;
    config_.version = NV_ENC_CONFIG_VER;
    applyNvencSettings(config_, request);

    params_ = {};
    params_.version = NV_ENC_INITIALIZE_PARAMS_VER;
    params_.encodeGUID = codec;
    params_.presetGUID = nvencPreset(request.hevc, false);
    params_.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
    params_.encodeWidth = params_.darWidth = static_cast<uint32_t>(request.width);
    params_.encodeHeight = params_.darHeight = static_cast<uint32_t>(request.height);
    params_.frameRateNum = static_cast<uint32_t>(std::max(1, request.fps));
    params_.frameRateDen = 1;
    params_.enablePTD = 1;
    params_.enableEncodeAsync = 1;
    params_.encodeConfig = &config_;
    if (!nvencOk(st.api.nvEncInitializeEncoder(st.session, &params_), "Initialize NVENC", err)) return false;

    for (auto& slot : st.slots) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(request.width);
        desc.Height = static_cast<UINT>(request.height);
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = request.hdr ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (!setHrError(device->CreateTexture2D(&desc, nullptr, &slot.texture), "Create NVENC input texture", err)) return false;

        NV_ENC_REGISTER_RESOURCE resource{NV_ENC_REGISTER_RESOURCE_VER};
        resource.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        resource.resourceToRegister = slot.texture.Get();
        resource.width = desc.Width;
        resource.height = desc.Height;
        resource.bufferFormat = st.format;
        resource.bufferUsage = NV_ENC_INPUT_IMAGE;
        if (!nvencOk(st.api.nvEncRegisterResource(st.session, &resource), "Register NVENC input", err)) return false;
        slot.registered = resource.registeredResource;

        NV_ENC_CREATE_BITSTREAM_BUFFER output{NV_ENC_CREATE_BITSTREAM_BUFFER_VER};
        if (!nvencOk(st.api.nvEncCreateBitstreamBuffer(st.session, &output), "Create NVENC output", err)) return false;
        slot.bitstream = output.bitstreamBuffer;

        slot.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!slot.event) {
            if (err) *err = "Create NVENC event";
            return false;
        }
        NV_ENC_EVENT_PARAMS event{NV_ENC_EVENT_PARAMS_VER};
        event.completionEvent = slot.event;
        if (!nvencOk(st.api.nvEncRegisterAsyncEvent(st.session, &event), "Register NVENC event", err)) return false;
        slot.eventRegistered = true;
    }

    // Allow the fast preset only if the decoder cannot tell the two apart from the VPS/SPS/PPS.
    auto parameterSets = [&](std::vector<uint8_t>& out) {
        out.assign(NV_MAX_SEQ_HDR_LEN, 0);
        uint32_t size = 0;
        NV_ENC_SEQUENCE_PARAM_PAYLOAD payload{NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER};
        payload.inBufferSize = static_cast<uint32_t>(out.size());
        payload.spsppsBuffer = out.data();
        payload.outSPSPPSPayloadSize = &size;
        if (st.api.nvEncGetSequenceParams(st.session, &payload) != NV_ENC_SUCCESS || size == 0 || size > out.size()) return false;
        out.resize(size);
        return true;
    };
    std::vector<uint8_t> base, fast;
    if (parameterSets(base) && reconfigure(appliedBitrate_, true, nullptr)) preset_.allowed = parameterSets(fast) && fast == base;
    return reconfigure(appliedBitrate_, false, err);
}

bool NvencEncoder::reconfigure(int bitrate, bool fast, std::string* err) {
    applyNvencRate(config_, bitrate, fast);
    params_.presetGUID = nvencPreset(hevc_, fast);
    NV_ENC_RECONFIGURE_PARAMS change{NV_ENC_RECONFIGURE_PARAMS_VER};
    change.reInitEncodeParams = params_;
    if (!nvencOk(state_->api.nvEncReconfigureEncoder(state_->session, &change), "Reconfigure NVENC", err)) return false;
    appliedBitrate_ = bitrate;
    preset_.fast = fast;
    return true;
}

void NvencEncoder::run(const std::shared_ptr<State>& state) {
    State& st = *state;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    while (true) {
        State::Slot* slot = nullptr;
        {
            std::unique_lock lk(st.mutex);
            st.changed.wait(lk, [&] { return st.stopping || st.completed < st.submitted; });
            if (st.completed == st.submitted) break;
            slot = &st.slots[st.completed % kMaxInFlight];
        }
        uint32_t qp = 51;
        std::string err;
        if (!st.deliver(*slot, qp, &err)) {
            st.fail(std::move(err));
            break;
        }
        {
            std::lock_guard lk(st.mutex);
            ++st.completed;
            st.lastFrameQp = qp;
        }
        st.changed.notify_all();
    }
    {
        // After a failure the owner may still be calling into the session, so close it only once it lets go.
        std::unique_lock lk(st.mutex);
        st.changed.wait(lk, [&] { return st.stopping; });
    }
    st.close();
    {
        std::lock_guard lk(st.mutex);
        st.finished = true;
    }
    st.changed.notify_all();
}

NvencEncoder::~NvencEncoder() {
    setPacketCallback({});
    if (!worker_.joinable()) return;
    bool finished = false;
    {
        std::unique_lock lk(state_->mutex);
        state_->stopping = true;
        state_->changed.notify_all();
        finished = state_->changed.wait_for(lk, std::chrono::milliseconds(300), [&] { return state_->finished; });
    }
    // A hung driver must not block capture. The worker owns the session and closes it when the driver returns.
    if (finished) worker_.join();
    else worker_.detach();
}

void NvencEncoder::setPacketCallback(Encoder::Packet callback) {
    std::lock_guard lk(state_->callbackMutex);
    state_->callback = std::move(callback);
}

ID3D11Texture2D* NvencEncoder::acquire(unsigned timeoutMs, std::string* err) {
    State& st = *state_;
    State::Slot* slot = nullptr;
    {
        std::unique_lock lk(st.mutex);
        const bool ready = st.changed.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] {
            return st.failed || st.submitted - st.completed < kMaxInFlight;
        });
        if (st.failed || !ready) {
            if (err) *err = st.failed ? st.error : "Timed out waiting for NVENC input";
            return nullptr;
        }
        slot = &st.slots[st.submitted % kMaxInFlight];
    }
    if (slot->mapped) {
        const NVENCSTATUS status = st.api.nvEncUnmapInputResource(st.session, slot->mapped);
        slot->mapped = nullptr;
        if (!nvencOk(status, "Release NVENC input", err)) return nullptr;
    }
    return slot->texture.Get();
}

bool NvencEncoder::submit(int64_t pts, bool key, std::string* err) {
    State& st = *state_;
    State::Slot* slot = nullptr;
    uint32_t lastFrameQp = 51;
    uint64_t index = 0;
    {
        std::lock_guard lk(st.mutex);
        index = st.submitted;
        slot = &st.slots[index % kMaxInFlight];
        lastFrameQp = st.lastFrameQp;
    }
    const bool fast = preset_.next(key, lastFrameQp);
    if ((fast != preset_.fast || targetBitrate_ != appliedBitrate_) && !reconfigure(targetBitrate_, fast, err)) return false;

    NV_ENC_MAP_INPUT_RESOURCE map{NV_ENC_MAP_INPUT_RESOURCE_VER};
    map.registeredResource = slot->registered;
    if (!nvencOk(st.api.nvEncMapInputResource(st.session, &map), "Map NVENC input", err)) return false;
    slot->mapped = map.mappedResource;
    slot->pts = pts;
    slot->submitTime = Clock::now();

    NV_ENC_PIC_PARAMS picture{NV_ENC_PIC_PARAMS_VER};
    picture.inputBuffer = slot->mapped;
    picture.bufferFmt = st.format;
    picture.inputWidth = params_.encodeWidth;
    picture.inputHeight = params_.encodeHeight;
    picture.outputBitstream = slot->bitstream;
    picture.completionEvent = slot->event;
    picture.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    picture.inputTimeStamp = index;
    picture.frameIdx = static_cast<uint32_t>(index);
    if (key) picture.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    if (!nvencOk(st.api.nvEncEncodePicture(st.session, &picture), "Encode with NVENC", err)) return false;
    {
        std::lock_guard lk(st.mutex);
        ++st.submitted;
    }
    st.changed.notify_all();
    return true;
}

bool NvencEncoder::waitPending(unsigned timeoutMs, std::string* err) {
    State& st = *state_;
    std::unique_lock lk(st.mutex);
    const bool done = st.changed.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] {
        return st.failed || st.completed == st.submitted;
    });
    if (st.failed || !done) {
        if (err) *err = st.failed ? st.error : "Timed out waiting for pending encoder output";
        return false;
    }
    return true;
}

} // namespace tv
