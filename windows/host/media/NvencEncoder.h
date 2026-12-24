#pragma once
#include "Encoder.h"
#include "GpuBoost.h"
#include "NvencSettings.h"
#include <memory>
#include <string>
#include <thread>

namespace tv {

// Encodes D3D11 textures by calling NVENC directly instead of going through Media Foundation.
// open/acquire/submit/setBitrate belong to one thread; packets arrive on the encoder's own thread.
class NvencEncoder {
public:
    static std::unique_ptr<NvencEncoder> open(ID3D11Device* device, const NvencRequest& request, std::string* err);
    NvencEncoder(const NvencEncoder&) = delete;
    ~NvencEncoder();

    void setPacketCallback(Encoder::Packet callback);
    // Returns the texture to fill with the next frame, waiting while two frames are still being encoded.
    ID3D11Texture2D* acquire(unsigned timeoutMs, std::string* err);
    bool submit(int64_t pts, bool key, std::string* err);
    bool waitPending(unsigned timeoutMs, std::string* err);
    void setBitrate(int bitrate) { targetBitrate_ = bitrate; }

private:
    friend struct NvencTestAccess;
    using Loader = bool (*)(NV_ENCODE_API_FUNCTION_LIST& api, std::string* err);
    struct State;

    NvencEncoder();
    static bool loadDriver(NV_ENCODE_API_FUNCTION_LIST& api, std::string* err);
    static void run(const std::shared_ptr<State>& state);
    bool openSession(ID3D11Device* device, const NvencRequest& request, std::string* err);
    bool reconfigure(int bitrate, bool fast, std::string* err);

    static Loader loader_;
    std::shared_ptr<State> state_;
    std::thread worker_;
    std::unique_ptr<GpuBoost> boost_;
    NV_ENC_CONFIG config_{};
    NV_ENC_INITIALIZE_PARAMS params_{};
    NvencPresetChoice preset_;
    bool hevc_ = false;
    int targetBitrate_ = 0;
    int appliedBitrate_ = 0;
};

} // namespace tv
