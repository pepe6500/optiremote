#pragma once
#include "Desktop.h"
#include <memory>

namespace tv {

// Direct NVENC leaves an NVIDIA GPU so little to do that the driver lowers its clocks, and each frame then takes
// longer to encode than with the slower encoder. This asks the driver for full clocks while the viewer is sending
// input and for a short time after, and lets the GPU rest again when nobody is touching the remote screen.
//
// It uses the "boost" switch of NVIDIA Reflex. The switch belongs to one D3D device of this process: no driver
// setting or profile changes, no administrator rights, and the driver drops it when the process ends.
class GpuBoost {
public:
    // Does nothing unless the device is on an NVIDIA GPU.
    explicit GpuBoost(ID3D11Device* device);
    ~GpuBoost();
    GpuBoost(const GpuBoost&) = delete;
    GpuBoost& operator=(const GpuBoost&) = delete;

    // Cheap enough to call for every input message, from any thread.
    static void inputReceived();
    // Returns false when the driver does not support it, or while the computer runs on battery. Takes up to about 20 ms.
    static bool setBoost(ID3D11Device* device, bool on);

private:
    friend struct GpuBoostTestAccess;
    struct State;
    using Switch = bool (*)(ID3D11Device*, bool);

    static void run(const std::shared_ptr<State>& state);

    static Switch switch_;
    static unsigned holdMs_;
    static bool anyGpu_;
    std::shared_ptr<State> state_;
};

} // namespace tv
