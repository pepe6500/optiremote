#pragma once
#include "../core/H264.h"
#include "../core/Hevc.h"
#include <d3d11_1.h>
#include <memory>
#include <string>
#include <vector>
#include <wrl/client.h>

namespace viewer {
using Microsoft::WRL::ComPtr;

enum class Codec { H264, Hevc };

struct DecodedFrame {
    ID3D11Texture2D* texture = nullptr;
    UINT slice = 0;
    int left = 0, top = 0, width = 0, height = 0;
    bool fullRange = false, tenBit = false;
};

// Drives the GPU's fixed-function decoder directly. A frame is usable by later GPU commands as soon as decode()
// returns: the driver orders the work, so nothing here waits for the decoder to finish.
class Decoder {
public:
    Decoder(ID3D11Device* device, Codec codec);
    enum class Result { Frame, Nothing, NeedKeyframe, Failed };
    // pinned: a frame whose picture must survive this call because it has not been presented yet.
    Result decode(const uint8_t* annexB, size_t size, DecodedFrame& out, const DecodedFrame* pinned = nullptr);
    const std::string& error() const { return error_; }
    static bool supported(ID3D11Device* device, Codec codec, int width, int height);

private:
    static constexpr int kSurfaces = 20;
    bool configure(int width, int height, int references, bool tenBit);
    bool begin(int surface);
    bool put(D3D11_VIDEO_DECODER_BUFFER_TYPE type, const void* data, size_t size);
    bool putSlices(const std::vector<Nal>& slices);
    bool finish();
    bool submit(const HevcPicture&);
    bool submit(const H264Picture&);
    bool fail(const char* what, HRESULT hr);

    Codec codec_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11VideoDevice> video_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11VideoContext> videoContext_;
    ComPtr<ID3D11VideoDecoder> decoder_;
    ComPtr<ID3D11Texture2D> texture_;
    std::vector<ComPtr<ID3D11VideoDecoderOutputView>> views_;
    std::vector<D3D11_VIDEO_DECODER_BUFFER_DESC> buffers_;
    HevcStream hevc_{kSurfaces};
    H264Stream h264_{kSurfaces};
    int width_ = 0, height_ = 0;
    bool tenBit_ = false;
    UINT statusNumber_ = 0;
    std::string error_;
};

} // namespace viewer
