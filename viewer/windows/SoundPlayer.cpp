#include "SoundPlayer.h"
#include "OpusDecoder.h"
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>

namespace viewer {
namespace {

using Microsoft::WRL::ComPtr;

// Tells the sound thread that Windows has another default device. Lives as long as that thread.
class DefaultWatcher final : public IMMNotificationClient {
public:
    explicit DefaultWatcher(HANDLE changed) : changed_(changed) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        const bool known = id == __uuidof(IUnknown) || id == __uuidof(IMMNotificationClient);
        *out = known ? this : nullptr;
        return known ? S_OK : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eConsole) SetEvent(changed_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    HANDLE changed_;
};

} // namespace

// The default device, shared with other programs, with the smallest buffer Windows offers for that.
class SoundPlayer::Device {
public:
    explicit Device(IMMDeviceEnumerator* all) {
        WAVEFORMATEXTENSIBLE f{};
        f.Format = {WAVE_FORMAT_EXTENSIBLE, 2, 48000, 48000 * 8, 8, 32, sizeof(f) - sizeof(WAVEFORMATEX)};
        f.Samples.wValidBitsPerSample = 32;
        f.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        f.SubFormat = {WAVE_FORMAT_IEEE_FLOAT, 0, 0x10, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
        ComPtr<IMMDevice> device;
        ready_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        ok_ = ready_ && SUCCEEDED(all->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
              SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client_)) &&
              SUCCEEDED(client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                            0, 0, &f.Format, nullptr)) &&
              SUCCEEDED(client_->SetEventHandle(ready_.get())) && SUCCEEDED(client_->GetBufferSize(&size_)) &&
              SUCCEEDED(client_->GetService(IID_PPV_ARGS(&render_)));
    }
    ~Device() { if (started_) client_->Stop(); }
    explicit operator bool() const { return ok_; }
    HANDLE ready() const { return ready_.get(); }
    bool start() { return started_ = SUCCEEDED(client_->Start()); }
    bool fill(SoundBuffer& buffer) {
        UINT32 waiting = 0;
        BYTE* out = nullptr;
        if (FAILED(client_->GetCurrentPadding(&waiting))) return false;
        const UINT32 room = size_ - (std::min)(waiting, size_);
        if (!room) return true;
        if (FAILED(render_->GetBuffer(room, &out))) return false;
        buffer.read(reinterpret_cast<float*>(out), int(room));
        return SUCCEEDED(render_->ReleaseBuffer(room, 0));
    }

private:
    Event ready_;
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioRenderClient> render_;
    UINT32 size_ = 0;
    bool ok_ = false, started_ = false;
};

SoundPlayer::SoundPlayer(bool on)
    : on_(on), stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), changed_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    if (stop_ && changed_) thread_ = std::thread([this] { run(); });
}

SoundPlayer::~SoundPlayer() {
    if (stop_) SetEvent(stop_.get());
    if (thread_.joinable()) thread_.join();
}

void SoundPlayer::setOn(bool on) {
    on_ = on;
    if (changed_) SetEvent(changed_.get());
}

void SoundPlayer::run() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        OpusDecoder decoder;
        SoundBuffer buffer([&](const uint8_t* packet, size_t size, float* out, int maxFrames) { return decoder.decode(packet, size, out, maxFrames); });
        DefaultWatcher watcher(changed_.get());
        ComPtr<IMMDeviceEnumerator> all;
        const HANDLE wake[] = {stop_.get(), changed_.get()};
        bool opened = false, watching = false;
        // Nothing of Windows' sound is touched before it is wanted.
        for (DWORD pause = 0; WaitForMultipleObjects(2, wake, FALSE, pause) != WAIT_OBJECT_0;) {
            pause = INFINITE;
            if (!on_) { state_ = State::Off; continue; }
            if (!opened && !(opened = decoder.open())) { state_ = State::NoDecoder; continue; }
            pause = 2000; // then look for a device again
            if (!all && FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all)))) { state_ = State::NoDevice; continue; }
            if (!watching) watching = SUCCEEDED(all->RegisterEndpointNotificationCallback(&watcher));
            Device device(all.Get());
            if (!device) { state_ = State::NoDevice; continue; }
            ring_.clear();
            buffer.reset();
            play(device, buffer);
            state_ = State::NoDevice;
            pause = 100; // not at once, in case the device fails every time
        }
        if (watching) all->UnregisterEndpointNotificationCallback(&watcher);
    }
    state_ = State::Off;
    if (SUCCEEDED(com)) CoUninitialize();
}

void SoundPlayer::play(Device& device, SoundBuffer& buffer) {
    DWORD task = 0;
    const HANDLE priority = AvSetMmThreadCharacteristicsW(L"Audio", &task);
    const HANDLE wake[] = {stop_.get(), changed_.get(), device.ready()};
    if (device.fill(buffer) && device.start()) {
        state_ = State::Playing;
        for (;;) {
            const DWORD woke = WaitForMultipleObjects(3, wake, FALSE, 1000);
            if (woke != WAIT_OBJECT_0 + 2) { // to stop, to change, or the device has fallen silent: run() sees to it
                if (woke == WAIT_OBJECT_0 + 1) SetEvent(changed_.get());
                break;
            }
            while (const SoundPacket* packet = ring_.front()) {
                buffer.add(*packet);
                ring_.pop();
            }
            if (!device.fill(buffer)) break;
        }
    }
    if (priority) AvRevertMmThreadCharacteristics(priority);
}

} // namespace viewer
