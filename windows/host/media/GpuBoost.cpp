#include "GpuBoost.h"
#include "EncoderSelection.h"
#include <dxgi1_4.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace tv {
namespace {
// From NVAPI (nvapi.h, nvapi_interface.h). See THIRD_PARTY_LICENSES.md.
constexpr uint32_t kNvapiInitialize = 0x0150e828;
constexpr uint32_t kNvapiSetSleepMode = 0xac1ca9e0;
struct SleepModeParams { // NV_SET_SLEEP_MODE_PARAMS_V1
    uint32_t version;
    uint8_t lowLatencyMode;
    uint8_t lowLatencyBoost;
    uint32_t minimumIntervalUs;
    uint8_t useMarkersToOptimize;
    uint8_t useMinQueueTime;
    uint8_t reserved[30];
};
static_assert(sizeof(SleepModeParams) == 44);

std::mutex inputMutex;
std::condition_variable inputChanged;
std::atomic<uint64_t> lastInputMs{0}; // 0: no input yet

bool recentInput(unsigned holdMs) {
    const uint64_t last = lastInputMs.load();
    return last != 0 && GetTickCount64() - last < holdMs;
}
} // namespace

struct GpuBoost::State {
    LUID adapter{};
    bool stopping = false; // guarded by inputMutex
};

GpuBoost::Switch GpuBoost::switch_ = &GpuBoost::setBoost;
unsigned GpuBoost::holdMs_ = 10000;
bool GpuBoost::anyGpu_ = false;

GpuBoost::GpuBoost(ID3D11Device* device) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetDesc(&desc)))
        return;
    if (desc.VendorId != kNvidiaVendorId && !anyGpu_) return;
    state_ = std::make_shared<State>();
    state_->adapter = desc.AdapterLuid;
    // Never joined: a slow driver call must not hold up a display switch. The thread owns everything it uses.
    std::thread([state = state_] { run(state); }).detach();
}

GpuBoost::~GpuBoost() {
    if (!state_) return;
    {
        std::lock_guard lk(inputMutex);
        state_->stopping = true;
    }
    inputChanged.notify_all();
}

void GpuBoost::inputReceived() {
    const uint64_t now = GetTickCount64();
    const uint64_t before = lastInputMs.exchange(now);
    // A waiting thread needs waking only when the hold time may have passed.
    if (before != 0 && now - before < holdMs_ / 2) return;
    { std::lock_guard lk(inputMutex); }
    inputChanged.notify_all();
}

void GpuBoost::run(const std::shared_ptr<State>& state) {
    const auto wanted = [&] { return state->stopping || recentInput(holdMs_); };
    std::unique_lock lk(inputMutex);
    // Encoders that are only being tried out are gone within a second, so do not create a device for them.
    inputChanged.wait_for(lk, std::chrono::seconds(1), wanted);
    if (state->stopping) return;
    lk.unlock();

    // A device of its own keeps these calls away from the locks of the capture and encoding device.
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D11Device> device;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumAdapterByLuid(state->adapter, IID_PPV_ARGS(&adapter))) ||
        FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                 &device, nullptr, nullptr)))
        return;

    lk.lock();
    while (true) {
        inputChanged.wait(lk, wanted);
        if (state->stopping) return;
        lk.unlock();
        switch_(device.Get(), true);
        lk.lock();
        while (!state->stopping && recentInput(holdMs_)) {
            const uint64_t passed = GetTickCount64() - lastInputMs.load();
            inputChanged.wait_for(lk, std::chrono::milliseconds(passed < holdMs_ ? holdMs_ - passed : 1),
                                  [&] { return state->stopping; });
        }
        lk.unlock();
        switch_(device.Get(), false);
        lk.lock();
    }
}

bool GpuBoost::setBoost(ID3D11Device* device, bool on) {
    using Query = void* (*)(uint32_t);
    using Initialize = int (*)();
    using SetSleepMode = int (*)(IUnknown*, SleepModeParams*);
    // The driver installs this DLL in System32. Never search the application or current directory for it.
    static const SetSleepMode setSleepMode = []() -> SetSleepMode {
        const HMODULE module = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto query = module ? reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(module, "nvapi_QueryInterface"))) : nullptr;
        const auto initialize = query ? reinterpret_cast<Initialize>(query(kNvapiInitialize)) : nullptr;
        if (!initialize || initialize() != 0) return nullptr;
        return reinterpret_cast<SetSleepMode>(query(kNvapiSetSleepMode));
    }();
    if (!device || !setSleepMode) return false;
    SYSTEM_POWER_STATUS power{};
    if (on && GetSystemPowerStatus(&power) && power.ACLineStatus == 0) return false;
    SleepModeParams params{};
    params.version = static_cast<uint32_t>(sizeof(params)) | (1u << 16);
    params.lowLatencyBoost = on ? 1 : 0;
    return setSleepMode(device, &params) == 0;
}

} // namespace tv
