#include "Presenter.h"
#include <cstdio>

namespace viewer {
namespace {

bool fail(std::string* err, const char* what, HRESULT hr) {
    char text[160];
    snprintf(text, sizeof(text), "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
    if (err) *err = text;
    return false;
}

constexpr UINT kSwapFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

} // namespace

RECT fitRect(int videoWidth, int videoHeight, int windowWidth, int windowHeight) {
    if (videoWidth <= 0 || videoHeight <= 0 || windowWidth <= 0 || windowHeight <= 0) return {};
    int w = windowWidth, h = int((int64_t(windowWidth) * videoHeight + videoWidth / 2) / videoWidth);
    if (h > windowHeight) {
        h = windowHeight;
        w = int((int64_t(windowHeight) * videoWidth + videoHeight / 2) / videoHeight);
    }
    const LONG x = (windowWidth - w) / 2, y = (windowHeight - h) / 2;
    return {x, y, x + w, y + h};
}

bool Presenter::open(ID3D11Device* device, HWND window, std::string* err) {
    device_ = device;
    device->GetImmediateContext(&context_);
    HRESULT hr = device_.As(&video_);
    if (SUCCEEDED(hr)) hr = context_.As(&videoContext_);
    if (FAILED(hr)) return fail(err, "ID3D11VideoContext1", hr);
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory5> factory;
    if (FAILED(hr = device_.As(&dxgi)) || FAILED(hr = dxgi->GetAdapter(&adapter)) || FAILED(hr = adapter->GetParent(IID_PPV_ARGS(&factory))))
        return fail(err, "IDXGIFactory5", hr);
    BOOL tearing = FALSE;
    tearing_ = SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc = {1, 0};
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    // One on screen, one waiting, one to draw into, so replacing the waiting frame never blocks.
    desc.BufferCount = 3;
    desc.Scaling = DXGI_SCALING_NONE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = kSwapFlags | (tearing_ ? UINT(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) : 0u);
    ComPtr<IDXGISwapChain1> swap;
    if (FAILED(hr = factory->CreateSwapChainForHwnd(device, window, &desc, nullptr, nullptr, &swap)) || FAILED(hr = swap.As(&swap_)))
        return fail(err, "CreateSwapChainForHwnd", hr);
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    swap_->SetMaximumFrameLatency(1);
    waitable_.reset(swap_->GetFrameLatencyWaitableObject());
    return resize(err);
}

bool Presenter::resize(std::string* err) {
    output_.Reset();
    enumerator_.Reset();
    processor_.Reset();
    inputs_.clear();
    inputTexture_ = nullptr;
    HRESULT hr = swap_->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, kSwapFlags | (tearing_ ? UINT(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) : 0u));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (SUCCEEDED(hr)) hr = swap_->GetDesc1(&desc);
    if (FAILED(hr)) return fail(err, "ResizeBuffers", hr);
    width_ = desc.Width;
    height_ = desc.Height;
    return true;
}

bool Presenter::prepare(const DecodedFrame& f, std::string* err) {
    if (processor_ && inputTexture_ == f.texture && prepared_.width == f.width && prepared_.height == f.height &&
        prepared_.left == f.left && prepared_.top == f.top && prepared_.fullRange == f.fullRange)
        return true;
    processor_.Reset();
    enumerator_.Reset();
    output_.Reset();
    inputs_.clear();
    D3D11_TEXTURE2D_DESC source{};
    f.texture->GetDesc(&source);
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = cd.OutputFrameRate = {60, 1};
    cd.InputWidth = source.Width;
    cd.InputHeight = source.Height;
    cd.OutputWidth = width_;
    cd.OutputHeight = height_;
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    HRESULT hr = video_->CreateVideoProcessorEnumerator(&cd, &enumerator_);
    if (SUCCEEDED(hr)) hr = video_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
    if (FAILED(hr)) return fail(err, "CreateVideoProcessor", hr);
    for (UINT i = 0; i < source.ArraySize; ++i) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC vd{};
        vd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        vd.Texture2D.ArraySlice = i;
        ComPtr<ID3D11VideoProcessorInputView> view;
        if (FAILED(hr = video_->CreateVideoProcessorInputView(f.texture, enumerator_.Get(), &vd, &view)))
            return fail(err, "CreateVideoProcessorInputView", hr);
        inputs_.push_back(std::move(view));
    }
    target_ = fitRect(f.width, f.height, int(width_), int(height_));
    const RECT from{f.left, f.top, f.left + f.width, f.top + f.height};
    auto* c = videoContext_.Get();
    c->VideoProcessorSetStreamFrameFormat(processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    c->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
    c->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &from);
    c->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &target_);
    c->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0,
        f.fullRange ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    c->VideoProcessorSetOutputColorSpace1(processor_.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    D3D11_VIDEO_COLOR black{};
    black.RGBA.A = 1.0f;
    c->VideoProcessorSetOutputBackgroundColor(processor_.Get(), FALSE, &black);
    inputTexture_ = f.texture;
    prepared_ = f;
    return true;
}

bool Presenter::show(const DecodedFrame& frame, PresentMode mode, std::string* err) {
    if (!prepare(frame, err)) return false;
    HRESULT hr = S_OK;
    // Buffer 0 is always the one to draw into with this swap effect, so one view lasts until the next resize.
    if (!output_) {
        ComPtr<ID3D11Texture2D> back;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC vd{};
        vd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(hr = swap_->GetBuffer(0, IID_PPV_ARGS(&back))) ||
            FAILED(hr = video_->CreateVideoProcessorOutputView(back.Get(), enumerator_.Get(), &vd, &output_)))
            return fail(err, "CreateVideoProcessorOutputView", hr);
    }
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inputs_[frame.slice].Get();
    if (FAILED(hr = videoContext_->VideoProcessorBlt(processor_.Get(), output_.Get(), 0, 1, &stream)))
        return fail(err, "VideoProcessorBlt", hr);
    if (beforePresent) beforePresent(beforePresentContext);
    const bool tear = mode == PresentMode::Tearing && tearing_;
    hr = swap_->Present(mode == PresentMode::Queue ? 1 : 0, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
    return SUCCEEDED(hr) || fail(err, "Present", hr);
}

} // namespace viewer
