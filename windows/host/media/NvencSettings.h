#pragma once
// NVENC settings computed without a GPU, so they can be tested on any machine.
#include "EncoderSelection.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include "nvEncodeAPI.h"

namespace tv {

struct NvencRequest {
    bool hevc = false;
    bool hdr = false;
    int width = 0;
    int height = 0;
    int fps = 60;
    int bitrate = 0;
    H264Profile h264Profile = H264Profile::Baseline;
};

// NvEncodeAPIGetMaxSupportedVersion() packs the version as (major << 4) | minor.
inline constexpr uint32_t kNvencRequiredVersion = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
inline bool nvencDriverSupported(uint32_t maxSupportedVersion) { return maxSupportedVersion >= kNvencRequiredVersion; }

// Measured against Media Foundation with tests/latency/encbench/quality.py (GTX 1660 SUPER, driver 621.47):
// single-pass P2 (HEVC) and P4 (H.264) match its quality at the same bitrate. P1 is about twice as fast but falls
// behind once the bitrate is tight, so it is used only while the previous frame ended at the QP floor.
inline constexpr uint32_t kNvencBaseMinQp = 20;
inline constexpr uint32_t kNvencFastMinQp = 19;
// Media Foundation is asked for a 0.5 s buffer, but its streams match a buffer of about 4 s.
inline constexpr int kNvencBufferSeconds = 4;

inline GUID nvencPreset(bool hevc, bool fast) {
    if (fast) return NV_ENC_PRESET_P1_GUID;
    return hevc ? NV_ENC_PRESET_P2_GUID : NV_ENC_PRESET_P4_GUID;
}

inline uint32_t nvencMinQp(bool fast) { return fast ? kNvencFastMinQp : kNvencBaseMinQp; }

// Picks the preset for the next frame. `allowed` stays false unless both presets write the same parameter sets:
// changing presets without an IDR frame corrupts the stream when they differ (seen with HEVC P3 -> P1).
struct NvencPresetChoice {
    bool allowed = false;
    bool fast = false;

    bool next(bool key, uint32_t lastFrameQp) const {
        return allowed && !key && lastFrameQp <= nvencMinQp(fast) + 1;
    }
};

inline void applyNvencRate(NV_ENC_CONFIG& config, int bitrate, bool fast) {
    const uint32_t bps = static_cast<uint32_t>(std::max(1, bitrate));
    auto& rc = config.rcParams;
    rc.averageBitRate = rc.maxBitRate = bps;
    rc.vbvBufferSize = rc.vbvInitialDelay =
        static_cast<uint32_t>(std::min<uint64_t>(uint64_t{bps} * kNvencBufferSeconds, UINT32_MAX));
    const uint32_t minQp = nvencMinQp(fast);
    rc.enableMinQP = 1;
    rc.minQP = {minQp, minQp, minQp};
}

inline void applyNvencColor(NV_ENC_CONFIG_H264_VUI_PARAMETERS& vui, bool hdr) {
    vui.videoSignalTypePresentFlag = 1;
    vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
    vui.videoFullRangeFlag = 0;
    vui.colourDescriptionPresentFlag = 1;
    vui.colourPrimaries = hdr ? NV_ENC_VUI_COLOR_PRIMARIES_BT2020 : NV_ENC_VUI_COLOR_PRIMARIES_BT709;
    vui.transferCharacteristics = hdr ? NV_ENC_VUI_TRANSFER_CHARACTERISTIC_SMPTE2084 : NV_ENC_VUI_TRANSFER_CHARACTERISTIC_SRGB;
    vui.colourMatrix = hdr ? NV_ENC_VUI_MATRIX_COEFFS_BT2020_NCL : NV_ENC_VUI_MATRIX_COEFFS_BT709;
}

// Turns the driver's preset defaults into the stream the Media Foundation path produces.
inline void applyNvencSettings(NV_ENC_CONFIG& config, const NvencRequest& request) {
    const int fps = std::max(1, request.fps);
    config.frameIntervalP = 1; // no B-frames
    config.gopLength = static_cast<uint32_t>(request.hevc ? std::min(7200, fps * 240) : fps * 4);
    config.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
    config.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
    config.rcParams.enableAQ = 0;
    config.rcParams.enableTemporalAQ = 0;
    config.rcParams.enableLookahead = 0;
    config.rcParams.zeroReorderDelay = 1;
    applyNvencRate(config, request.bitrate, false);
    if (request.hevc) {
        config.profileGUID = request.hdr ? NV_ENC_HEVC_PROFILE_MAIN10_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID;
        auto& hevc = config.encodeCodecConfig.hevcConfig;
        hevc.level = NV_ENC_LEVEL_AUTOSELECT;
        hevc.idrPeriod = config.gopLength;
        hevc.repeatSPSPPS = 1;
        hevc.outputAUD = 1;
        hevc.chromaFormatIDC = 1;
        hevc.maxNumRefFramesInDPB = 1;
        hevc.inputBitDepth = hevc.outputBitDepth = request.hdr ? NV_ENC_BIT_DEPTH_10 : NV_ENC_BIT_DEPTH_8;
        applyNvencColor(hevc.hevcVUIParameters, request.hdr);
        return;
    }
    auto& h264 = config.encodeCodecConfig.h264Config;
    config.profileGUID = request.h264Profile == H264Profile::High ? NV_ENC_H264_PROFILE_HIGH_GUID
                       : request.h264Profile == H264Profile::Main ? NV_ENC_H264_PROFILE_MAIN_GUID
                                                                  : NV_ENC_H264_PROFILE_BASELINE_GUID;
    if (request.h264Profile != H264Profile::High) h264.adaptiveTransformMode = NV_ENC_H264_ADAPTIVE_TRANSFORM_DISABLE;
    h264.entropyCodingMode = request.h264Profile == H264Profile::Baseline ? NV_ENC_H264_ENTROPY_CODING_MODE_CAVLC
                                                                          : NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;
    h264.level = NV_ENC_LEVEL_AUTOSELECT;
    h264.idrPeriod = config.gopLength;
    h264.repeatSPSPPS = 1;
    h264.outputAUD = 1;
    h264.enableVFR = 1;
    h264.chromaFormatIDC = 1;
    h264.maxNumRefFrames = 1;
    h264.inputBitDepth = h264.outputBitDepth = NV_ENC_BIT_DEPTH_8;
    applyNvencColor(h264.h264VUIParameters, false);
    // Without this the decoder may hold frames back to reorder them.
    h264.h264VUIParameters.bitstreamRestrictionFlag = 1;
}

} // namespace tv
