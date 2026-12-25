#pragma once
#include "../core/Label.h"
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
//
// Windows shows our buffer as it is, a refresh earlier than when it draws the buffer into the desktop first, if the
// window covers the monitor with nothing above it and the buffer has the very shape the monitor scans out. Some PCs
// can do so in other cases too, but only while no other program takes up what they need for it.
class Presenter {
public:
    Presenter() = default;
    // turning: draw lying down for a monitor that stands on its side. Off only to measure what it is worth.
    explicit Presenter(bool turning) : turning_(turning) {}
    bool open(ID3D11Device* device, HWND window, std::string* err);
    bool resize(std::string* err);
    // Draws the frame scaled to fit the window with black bars, and presents it.
    bool show(const DecodedFrame& frame, PresentMode mode, std::string* err);
    // Drawn over every frame from the next show() on, until an empty one is set.
    void setLabel(Label label);
    void setStats(Label stats); // likewise, in a place of its own
    // Pixel for pixel instead of scaled to fit, from the next show() on. What does not fit is reached by scrolling.
    void setActualSize(bool on, POINT scroll);
    // Where the picture is in the window; larger than the window if part of it is out of sight.
    RECT videoRect() const { return target_; }
    int turn() const { return turn_; }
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
    int wantedTurn(const RECT& client) const;
    bool prepare(const DecodedFrame& frame, std::string* err);
    void place(const DecodedFrame& frame);
    bool draw(const DecodedFrame& frame, std::string* err);
    void drawLabels();
    void copyLabel(const Label& label, ComPtr<ID3D11Texture2D>& texture, const Box& upright, int width, int height);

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
    HWND window_ = nullptr;
    Label label_, stats_;
    ComPtr<ID3D11Texture2D> labelTexture_, statsTexture_; // the same the way they go into the buffer
    UINT width_ = 0, height_ = 0;          // of the buffer
    int turn_ = 0;                         // clockwise quarter turns of what is drawn into it
    RECT target_{};
    POINT scroll_{};
    bool actual_ = false, placed_ = false;
    bool tearing_ = false, turning_ = true, canTurn_ = false;
};

RECT fitRect(int videoWidth, int videoHeight, int windowWidth, int windowHeight);

} // namespace viewer
