#include "OpusDecoder.h"
#include <mfapi.h>
#include <mferror.h>
#include <algorithm>
#include <cstring>

namespace viewer {
namespace {

constexpr CLSID kMicrosoftOpusDecoder = {0x63e17c10, 0x2d43, 0x4c42, {0x8f, 0xe3, 0x8d, 0x8b, 0x63, 0xe4, 0x6a, 0x6a}};
constexpr DWORD kMaxPacket = 1500;

} // namespace

bool OpusDecoder::open() {
    static const HMODULE platform = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!platform) return false;
    const auto createType = reinterpret_cast<decltype(&MFCreateMediaType)>(GetProcAddress(platform, "MFCreateMediaType"));
    const auto createSample = reinterpret_cast<decltype(&MFCreateSample)>(GetProcAddress(platform, "MFCreateSample"));
    const auto createBuffer = reinterpret_cast<decltype(&MFCreateMemoryBuffer)>(GetProcAddress(platform, "MFCreateMemoryBuffer"));
    if (!createType || !createSample || !createBuffer) return false;
    ComPtr<IMFMediaType> in, out;
    if (FAILED(CoCreateInstance(kMicrosoftOpusDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&transform_))) ||
        FAILED(createType(&in)) || FAILED(in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
        FAILED(in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Opus)) || FAILED(in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000)) ||
        FAILED(in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2)) || FAILED(transform_->SetInputType(0, in.Get(), 0)))
        return false;
    for (DWORD i = 0; SUCCEEDED(transform_->GetOutputAvailableType(0, i, &out)); ++i) {
        GUID kind{};
        UINT32 rate = 0, channels = 0;
        out->GetGUID(MF_MT_SUBTYPE, &kind);
        out->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        out->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
        if (kind == MFAudioFormat_Float && rate == 48000 && channels == 2) break;
        out.Reset();
    }
    MFT_OUTPUT_STREAM_INFO about{};
    if (!out || FAILED(transform_->SetOutputType(0, out.Get(), 0)) || FAILED(transform_->GetOutputStreamInfo(0, &about)) ||
        (about.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) || about.cbSize > 4u * 1024 * 1024 ||
        FAILED(createSample(&input_)) || FAILED(createBuffer(kMaxPacket, &inputBuffer_)) || FAILED(input_->AddBuffer(inputBuffer_.Get())) ||
        FAILED(createSample(&output_)) || FAILED(createBuffer(about.cbSize, &outputBuffer_)) || FAILED(output_->AddBuffer(outputBuffer_.Get())))
        return false;
    return SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) &&
           SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
}

int OpusDecoder::decode(const uint8_t* packet, size_t size, float* out, int maxFrames) {
    BYTE* to = nullptr;
    if (!transform_ || !size || size > kMaxPacket || FAILED(inputBuffer_->Lock(&to, nullptr, nullptr))) return 0;
    std::memcpy(to, packet, size);
    inputBuffer_->Unlock();
    inputBuffer_->SetCurrentLength(DWORD(size));
    input_->SetSampleTime(time_);
    time_ += 200000;
    if (FAILED(transform_->ProcessInput(0, input_.Get(), 0))) return 0;
    int frames = 0;
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER data{0, output_.Get(), 0, nullptr};
        DWORD status = 0;
        outputBuffer_->SetCurrentLength(0);
        const HRESULT hr = transform_->ProcessOutput(0, 1, &data, &status);
        if (data.pEvents) data.pEvents->Release();
        if (FAILED(hr)) {
            if (hr != MF_E_TRANSFORM_NEED_MORE_INPUT) transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0); // so that it takes the next one
            return frames;
        }
        BYTE* from = nullptr;
        DWORD length = 0;
        if (FAILED(outputBuffer_->Lock(&from, nullptr, &length))) return frames;
        const int n = (std::min)(int(length / (2 * sizeof(float))), maxFrames - frames);
        std::memcpy(out + size_t(frames) * 2, from, size_t(n) * 2 * sizeof(float));
        outputBuffer_->Unlock();
        frames += n;
        if (!n) return frames;
    }
}

} // namespace viewer
