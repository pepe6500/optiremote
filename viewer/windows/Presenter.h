#pragma once
#include "Decoder.h"
#include <dxgi1_5.h>
#include <optional>

namespace viewer {

enum class PresentMode {
    Queue,   // every frame waits its turn for a refresh
    Newest,  // a frame that arrives before the refresh replaces the one still waiting
    Tearing, // switch in the middle of a refresh
};

// Owns the flip-model swap chain and draws decoded frames into it.
class Presenter {
public:
    bool open(ID3D11Device* device, HWND window, std::string* err);
    bool resize(std::string* err);
    // Draws the frame scaled to fit the window with black bars, and presents it.
    bool show(const DecodedFrame& frame, PresentMode mode, std::string* err);
    RECT videoRect() const { return target_; }
    IDXGISwapChain2* swapChain() const { return swap_.Get(); }
    HANDLE frameLatencyWaitable() const { return waitable_.get(); }
    bool tearingSupported() const { return tearing_; }
    // Called between drawing and presenting; the measuring tool puts its GPU timestamps here.
    void (*beforePresent)(void*) = nullptr;
    void* beforePresentContext = nullptr;

private:
    struct Close {
        void operator()(HANDLE h) const { CloseHandle(h); }
    };
    bool prepare(const DecodedFrame& frame, std::string* err);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11VideoDevice> video_;
    ComPtr<ID3D11VideoContext1> videoContext_;
    ComPtr<IDXGISwapChain2> swap_;
    std::unique_ptr<void, Close> waitable_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;
    ComPtr<ID3D11VideoProcessorOutputView> output_;
    std::vector<ComPtr<ID3D11VideoProcessorInputView>> inputs_;
    ID3D11Texture2D* inputTexture_ = nullptr;
    DecodedFrame prepared_{};
    UINT width_ = 0, height_ = 0;
    RECT target_{};
    bool tearing_ = false;
};

RECT fitRect(int videoWidth, int videoHeight, int windowWidth, int windowHeight);

} // namespace viewer
