#include "Presenter.h"
#include "../core/View.h"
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
    window_ = window;
    device->GetImmediateContext(&context_);
    HRESULT hr = device_.As(&video_);
    if (SUCCEEDED(hr)) hr = context_.As(&videoContext_);
    if (FAILED(hr)) return fail(err, "ID3D11VideoContext1", hr);
    const D3D11_VIDEO_PROCESSOR_CONTENT_DESC any{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, 1920, 1080, {60, 1}, 1920, 1080, D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
    ComPtr<ID3D11VideoProcessorEnumerator> about;
    D3D11_VIDEO_PROCESSOR_CAPS caps{};
    canTurn_ = SUCCEEDED(video_->CreateVideoProcessorEnumerator(&any, &about)) && SUCCEEDED(about->GetVideoProcessorCaps(&caps)) &&
               (caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION);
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

int Presenter::wantedTurn(const RECT& client) const {
    ComPtr<IDXGIOutput> output;
    DXGI_OUTPUT_DESC desc{};
    if (!turning_ || FAILED(swap_->GetContainingOutput(&output)) || FAILED(output->GetDesc(&desc))) return 0;
    RECT window = client;
    MapWindowPoints(window_, nullptr, reinterpret_cast<POINT*>(&window), 2);
    return turnFor(desc.Rotation, EqualRect(&window, &desc.DesktopCoordinates), canTurn_);
}

bool Presenter::resize(std::string* err) {
    output_.Reset();
    enumerator_.Reset();
    processor_.Reset();
    inputs_.clear();
    inputTexture_ = nullptr;
    RECT client{};
    GetClientRect(window_, &client);
    auto shape = [&](int turn) {
        const bool sideways = turn % 2 != 0;
        HRESULT hr = swap_->ResizeBuffers(0, sideways ? UINT(client.bottom) : 0, sideways ? UINT(client.right) : 0, DXGI_FORMAT_UNKNOWN,
                                          kSwapFlags | (tearing_ ? UINT(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) : 0u));
        // Windows is told of the turn, so the picture is upright even while it does compose the desktop.
        if (SUCCEEDED(hr) && turn != turn_) hr = swap_->SetRotation(DXGI_MODE_ROTATION(DXGI_MODE_ROTATION_IDENTITY + turn));
        if (SUCCEEDED(hr)) turn_ = turn;
        return hr;
    };
    const int turn = wantedTurn(client);
    HRESULT hr = shape(turn);
    if (FAILED(hr) && turn) hr = shape(0);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (SUCCEEDED(hr)) hr = swap_->GetDesc1(&desc);
    if (FAILED(hr)) return fail(err, "ResizeBuffers", hr);
    width_ = desc.Width;
    height_ = desc.Height;
    labelTexture_.Reset();
    statsTexture_.Reset();
    return true;
}

bool Presenter::prepare(const DecodedFrame& f, std::string* err) {
    if (processor_ && inputTexture_ == f.texture && prepared_.width == f.width && prepared_.height == f.height &&
        prepared_.left == f.left && prepared_.top == f.top && prepared_.fullRange == f.fullRange) {
        if (!placed_) place(f);
        return true;
    }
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
    auto* c = videoContext_.Get();
    c->VideoProcessorSetStreamFrameFormat(processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    c->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
    c->VideoProcessorSetStreamRotation(processor_.Get(), 0, turn_ != 0, D3D11_VIDEO_PROCESSOR_ROTATION(turn_));
    c->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0,
        f.fullRange ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    c->VideoProcessorSetOutputColorSpace1(processor_.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    D3D11_VIDEO_COLOR black{};
    black.RGBA.A = 1.0f;
    c->VideoProcessorSetOutputBackgroundColor(processor_.Get(), FALSE, &black);
    inputTexture_ = f.texture;
    prepared_ = f;
    place(f);
    return true;
}

void Presenter::place(const DecodedFrame& f) {
    const int width = int(turn_ % 2 ? height_ : width_), height = int(turn_ % 2 ? width_ : height_); // upright
    RECT from{f.left, f.top, f.left + f.width, f.top + f.height}, seen;
    if (actual_) {
        const LONG x = placedAt(f.width, width, scroll_.x), y = placedAt(f.height, height, scroll_.y);
        target_ = {x, y, x + f.width, y + f.height};
        seen = {(std::max)(x, 0L), (std::max)(y, 0L), (std::min)(target_.right, LONG(width)), (std::min)(target_.bottom, LONG(height))};
        from = {f.left + seen.left - x, f.top + seen.top - y, f.left + seen.right - x, f.top + seen.bottom - y};
    } else {
        seen = target_ = fitRect(f.width, f.height, width, height);
    }
    const Box box = turned(Box{seen.left, seen.top, seen.right, seen.bottom}, width, height, turn_);
    const RECT to{box.left, box.top, box.right, box.bottom};
    videoContext_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &from);
    videoContext_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &to);
    placed_ = true;
}

void Presenter::setActualSize(bool on, POINT scroll) {
    actual_ = on;
    scroll_ = scroll;
    placed_ = false;
}

void Presenter::setLabel(Label label) {
    label_ = std::move(label);
    labelTexture_.Reset();
}

void Presenter::setStats(Label stats) {
    stats_ = std::move(stats);
    statsTexture_.Reset();
}

// Whatever fails here, the video goes on without the label.
void Presenter::copyLabel(const Label& label, ComPtr<ID3D11Texture2D>& texture, const Box& upright, int width, int height) {
    const Box at = turned(upright, width, height, turn_);
    ComPtr<ID3D11Texture2D> back;
    if (at.right <= at.left || at.bottom <= at.top || FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&back)))) return;
    if (!texture) {
        const std::vector<uint32_t> pixels = turned(label.pixels, label.width, label.height, turn_);
        const UINT w = UINT(at.right - at.left), h = UINT(at.bottom - at.top);
        const D3D11_TEXTURE2D_DESC desc{w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        const D3D11_SUBRESOURCE_DATA data{pixels.data(), w * 4, 0};
        if (FAILED(device_->CreateTexture2D(&desc, &data, &texture))) return;
    }
    context_->CopySubresourceRegion(back.Get(), 0, UINT(at.left), UINT(at.top), 0, texture.Get(), 0, nullptr);
}

void Presenter::drawLabels() {
    if (!label_ && !stats_) return;
    const int width = int(turn_ % 2 ? height_ : width_), height = int(turn_ % 2 ? width_ : height_);
    const Box notice = label_ ? placeLabel(label_.width, label_.height, width, height) : Box{};
    if (label_) copyLabel(label_, labelTexture_, notice, width, height);
    if (stats_) copyLabel(stats_, statsTexture_, placeStats(stats_.width, stats_.height, notice, width, height), width, height);
}

bool Presenter::draw(const DecodedFrame& frame, std::string* err) {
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
    drawLabels();
    return true;
}

bool Presenter::show(const DecodedFrame& frame, PresentMode mode, std::string* err) {
    if (!draw(frame, err)) {
        if (!turn_) return false;
        turning_ = false; // the GPU says it can turn the picture, but does not
        if (!resize(err) || !draw(frame, err)) return false;
    }
    if (beforePresent) beforePresent(beforePresentContext);
    const bool tear = mode == PresentMode::Tearing && tearing_;
    const HRESULT hr = swap_->Present(mode == PresentMode::Queue ? 1 : 0, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
    return SUCCEEDED(hr) || fail(err, "Present", hr);
}

} // namespace viewer
