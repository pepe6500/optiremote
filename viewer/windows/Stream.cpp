#include "Stream.h"
#include "../core/Pacer.h"
#include <cstdio>
#include <string_view>
#include <utility>

namespace viewer {
namespace {

double nowMs() { return double(tailrtc_viewer_now_us()) / 1000.0; }

double counterMs(LARGE_INTEGER t) {
    static const double perMs = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart) / 1000.0; }();
    return double(t.QuadPart) / perMs;
}

// The GPU that drives the monitor the window is on: showing a frame from another one costs a copy between them.
ComPtr<ID3D11Device> createDevice(HWND window, std::string* err) {
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter, chosen;
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        for (UINT a = 0; !chosen && factory->EnumAdapters1(a, &adapter) == S_OK; ++a) {
            ComPtr<IDXGIOutput> output;
            DXGI_OUTPUT_DESC desc{};
            for (UINT o = 0; adapter->EnumOutputs(o, &output) == S_OK; ++o)
                if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) chosen = adapter;
        }
    ComPtr<ID3D11Device> device;
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr = E_FAIL;
    if (chosen) hr = D3D11CreateDevice(chosen.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (FAILED(hr) && err) {
        char text[64];
        snprintf(text, sizeof(text), "D3D11CreateDevice failed (0x%08lx)", static_cast<unsigned long>(hr));
        *err = text;
    }
    return device;
}

WPARAM cursorId(std::string_view shape) {
    struct { std::string_view name; LPCWSTR id; } const known[] = {
        {"text", IDC_IBEAM}, {"pointer", IDC_HAND}, {"ew-resize", IDC_SIZEWE}, {"ns-resize", IDC_SIZENS},
        {"nwse-resize", IDC_SIZENWSE}, {"nesw-resize", IDC_SIZENESW}, {"move", IDC_SIZEALL}, {"wait", IDC_WAIT},
        {"progress", IDC_APPSTARTING}, {"crosshair", IDC_CROSS}, {"not-allowed", IDC_NO}, {"grab", IDC_HAND}, {"grabbing", IDC_HAND},
    };
    if (shape == "none") return 0;
    for (const auto& k : known) if (k.name == shape) return reinterpret_cast<WPARAM>(k.id);
    return reinterpret_cast<WPARAM>(IDC_ARROW);
}

uint64_t pack(LONG a, LONG b) { return uint64_t(uint32_t(a)) << 32 | uint32_t(b); }

} // namespace

Stream::~Stream() { stop(); }

void Stream::stop() {
    stopping_ = true;
    if (stopEvent_) SetEvent(stopEvent_.get());
    if (video_.joinable()) video_.join(); // first, because it uses rtc_
    tailrtc_viewer_destroy(rtc_);
    rtc_ = nullptr;
    sound_.reset();
}

void Stream::ended(End why) {
    if (!stopping_ && !ended_.exchange(true)) post(kEnded, why);
}

bool Stream::openDevice(std::string* err) {
    if (device_) return true;
    device_ = createDevice(window_, err);
    if (!device_) return false;
    decodesHevc_ = Decoder::supported(device_.Get(), Codec::Hevc, 1920, 1088);
    decodesH264_ = Decoder::supported(device_.Get(), Codec::H264, 1920, 1088);
    return true;
}

void Stream::enableSound(bool on) {
    soundOn_ = on;
    sound_ = std::make_unique<SoundPlayer>(on);
}

bool Stream::createOffer(bool h265, bool h264, std::string& sdp, std::string* err) {
    if (!openDevice(err)) return false;
    h265 = h265 && decodesHevc_;
    h264 = h264 && decodesH264_;
    if (!h265 && !h264) { *err = "This GPU cannot decode H.264 or H.265"; return false; }
    tailrtc_viewer_config_t config{};
    config.user_data = this;
    config.on_channel_open = [](void* self) {
        auto* s = static_cast<Stream*>(self);
        s->open_ = true;
        if (s->firstShown_ && !s->readySent_.exchange(true)) tailrtc_viewer_send(s->rtc_, "video-ready", 11, 1);
        s->post(kReady);
    };
    config.on_disconnected = [](void* self) { static_cast<Stream*>(self)->ended(Lost); };
    config.on_message = [](void* self, const uint8_t* data, size_t size) { static_cast<Stream*>(self)->onMessage(data, size); };
    config.on_video_frame = [](void* self, const tailrtc_viewer_frame_t* frame) { static_cast<Stream*>(self)->onFrame(*frame); };
    if (sound_) config.on_audio = [](void* self, const tailrtc_viewer_audio_t* packet) { static_cast<Stream*>(self)->sound_->push(packet->sequence, packet->data, packet->len); };
    config.audio_off = !soundOn_;
    config.offer_h265 = h265;
    config.offer_h264 = h264;
    rtc_ = tailrtc_viewer_create(&config);
    std::string text(8192, '\0');
    if (!rtc_ || tailrtc_viewer_create_offer(rtc_, text.data(), text.size()) != 0) { *err = "Could not prepare the connection"; return false; }
    text.resize(strlen(text.c_str()));
    sdp = std::move(text);
    frameEvent_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    changeEvent_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    stopEvent_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!frameEvent_ || !changeEvent_ || !stopEvent_) { *err = "Out of resources"; return false; }
    return true;
}

bool Stream::connect(const std::string& answer, std::string* err) {
    video_ = std::thread([this] { videoLoop(); });
    if (tailrtc_viewer_accept_answer(rtc_, answer.c_str()) == 0) return true;
    *err = "The host's answer could not be used";
    return false;
}

void Stream::resized() {
    resized_ = true;
    if (changeEvent_) SetEvent(changeEvent_.get());
}

void Stream::setActualSize(bool on, POINT scroll) {
    {
        std::lock_guard lock(mutex_);
        actual_ = on;
        scroll_ = scroll;
    }
    replaced_ = true;
    if (changeEvent_) SetEvent(changeEvent_.get());
}

bool Stream::offerSound(bool on, std::string& sdp) {
    std::string text(8192, '\0');
    if (!sound_ || !rtc_ || tailrtc_viewer_offer_audio(rtc_, on, text.data(), text.size()) != 0) return false;
    text.resize(strlen(text.c_str()));
    sdp = std::move(text);
    return true;
}

std::string Stream::takeClipboard() {
    std::lock_guard lock(clipboardMutex_);
    return std::exchange(clipboard_, {});
}

void Stream::setLabel(Label label) {
    {
        std::lock_guard lock(mutex_);
        label_ = std::move(label);
    }
    relabelled_ = true;
    if (changeEvent_) SetEvent(changeEvent_.get());
}

void Stream::setStats(Label stats) {
    {
        std::lock_guard lock(mutex_);
        stats_ = std::move(stats);
    }
    restatted_ = true;
    if (changeEvent_) SetEvent(changeEvent_.get());
}

void Stream::measure(bool on) {
    std::lock_guard lock(mutex_);
    measuring_ = on;
    delaysUs_.clear();
}

StatsSample Stream::sample() {
    tailrtc_viewer_stats_t s{};
    if (rtc_) tailrtc_viewer_get_stats(rtc_, &s);
    StatsSample out{tailrtc_viewer_now_us(), s.bytes_received, s.packets_recovered, s.frames_skipped, s.rtt_ms, s.codec == TAILRTC_CODEC_H265, {}};
    std::lock_guard lock(mutex_);
    out.delaysUs.swap(delaysUs_);
    return out;
}

RECT Stream::videoRect() const {
    const uint64_t a = rectOrigin_, b = rectEnd_;
    return {LONG(a >> 32), LONG(uint32_t(a)), LONG(b >> 32), LONG(uint32_t(b))};
}

bool Stream::send(const wire::Message& m, bool unordered) {
    if (!rtc_ || !m.size) return false;
    return (unordered ? tailrtc_viewer_send_unordered(rtc_, m.bytes.data(), m.size) : tailrtc_viewer_send(rtc_, m.bytes.data(), m.size, 0)) == 0;
}

void Stream::secureAttention() {
    if (rtc_) tailrtc_viewer_send(rtc_, "sas", 3, 1);
}

void Stream::onMessage(const uint8_t* data, size_t size) {
    if (!size) return;
    if (data[0] >= 0x20) {
        const std::string_view text(reinterpret_cast<const char*>(data), size);
        if (text == "session-replaced" || text == "direction-switched") ended(Replaced);
        else if (text == "speaker-stays") post(kSpeakerStays);
        else if (text == "display-configuration-changed") post(kDisplays);
        return;
    }
    if (data[0] == 0x10 && size >= 2) post(kCursorDrawn, data[1] != 0);
    else if (data[0] == 0x11 && size >= 2 && size >= size_t(2) + data[1]) post(kCursor, cursorId({reinterpret_cast<const char*>(data) + 2, data[1]}));
    else if (data[0] == 0x14 && size >= 2 && !data[1]) post(kNoAttention);
    else if (data[0] == 0x15) post(kClipboard, 0); // a picture, or text along with something else
    else if (data[0] == 0x12 && size >= 6) {
        const size_t length = data[2] | size_t(data[3]) << 8 | size_t(data[4]) << 16 | size_t(data[5]) << 24;
        if (data[1]) return post(kClipboard, 0);
        if (length > size - 6) return;
        {
            std::lock_guard lock(clipboardMutex_);
            clipboard_.assign(reinterpret_cast<const char*>(data) + 6, length);
        }
        post(kClipboard, 1);
    }
}

void Stream::onFrame(const tailrtc_viewer_frame_t& f) {
    Frame frame;
    {
        std::lock_guard lock(mutex_);
        if (!spare_.empty()) { frame.data = std::move(spare_.back()); spare_.pop_back(); }
    }
    frame.data.assign(f.data, f.data + f.len);
    frame.times.rtp = f.rtp_timestamp_90khz;
    frame.times.firstPacket = f.first_packet_us;
    frame.times.lastPacket = f.last_packet_us;
    {
        std::lock_guard lock(mutex_);
        codec_ = f.codec == TAILRTC_CODEC_H265 ? Codec::Hevc : Codec::H264;
        frames_.push_back(std::move(frame));
    }
    SetEvent(frameEvent_.get());
}

void Stream::videoLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::string err;
    ComPtr<ID3D11DeviceContext> context;
    device_->GetImmediateContext(&context);
    Presenter presenter;
    if (!presenter.open(device_.Get(), window_, &err)) return ended(DecoderFailed);
    ComPtr<IDXGISwapChainMedia> media;
    presenter.swapChain()->QueryInterface(IID_PPV_ARGS(&media));
    Event timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
    std::unique_ptr<Decoder> decoder;
    Pacer pacer;
    DecodedFrame pending{}, last{};
    FrameTimes pendingTimes;
    std::deque<FrameTimes> awaiting; // presented, but not yet known when displayed
    DXGI_FRAME_STATISTICS_MEDIA first{}, seen{};
    int failures = 0;
    bool redraw = false; // the last picture has to be drawn again
    bool fresh = false;  // the pending picture has not been shown before
    // New statistics go out with the next frame. If none is presented by statsDue, the last one is drawn again for them.
    constexpr double kStatsWaitMs = 200;
    bool statsShown = false, statsStale = false;
    double statsDue = 0;
    uint64_t presentCalled = 0;
    presenter.beforePresentContext = &presentCalled;

    auto pollStatistics = [&] {
        DXGI_FRAME_STATISTICS_MEDIA s{};
        if (!media || FAILED(media->GetFrameStatisticsMedia(&s)) || s.PresentCount == seen.PresentCount) return;
        seen = s;
        ++(s.CompositionMode == DXGI_FRAME_PRESENTATION_MODE_COMPOSED ? composed_ : direct_);
        if (!first.PresentCount || s.SyncRefreshCount < first.SyncRefreshCount) first = s;
        if (s.SyncRefreshCount == first.SyncRefreshCount) return;
        const double at = counterMs(s.SyncQPCTime);
        const double period = (at - counterMs(first.SyncQPCTime)) / double(s.SyncRefreshCount - first.SyncRefreshCount);
        pacer.setRefresh(at, period);
        while (!awaiting.empty() && int(awaiting.front().present - s.PresentCount) <= 0) {
            if (awaiting.front().present == s.PresentCount) {
                awaiting.front().composed = s.CompositionMode == DXGI_FRAME_PRESENTATION_MODE_COMPOSED;
                awaiting.front().displayed = uint64_t((at - double(int(s.SyncRefreshCount - s.PresentRefreshCount)) * period) * 1000);
                times_.push_back(awaiting.front());
            }
            awaiting.pop_front();
        }
    };
    auto show = [&] {
        if (!presenter.show(pending, PresentMode::Queue, &err)) return false;
        if (statsShown) {
            if (fresh && measuring_ && pendingTimes.lastPacket && presentCalled >= pendingTimes.lastPacket) {
                std::lock_guard lock(mutex_);
                if (delaysUs_.size() < 4096) delaysUs_.push_back(uint32_t(presentCalled - pendingTimes.lastPacket));
            }
            statsStale = false;
            statsDue = nowMs() + kStatsWaitMs;
        }
        fresh = false;
        const RECT r = presenter.videoRect();
        turn_ = presenter.turn();
        rectOrigin_ = pack(r.left, r.top);
        rectEnd_ = pack(r.right, r.bottom);
        if (recording_) {
            pendingTimes.presented = tailrtc_viewer_now_us();
            presenter.swapChain()->GetLastPresentCount(&pendingTimes.present);
            awaiting.push_back(pendingTimes);
            if (observer_) observer_(context.Get(), pending, pendingTimes.present);
        }
        last = pending;
        pending.texture = nullptr;
        redraw = false;
        pacer.presented();
        ++shown_;
        if (!firstShown_.exchange(true) && open_ && !readySent_.exchange(true)) tailrtc_viewer_send(rtc_, "video-ready", 11, 1);
        return true;
    };

    for (;;) {
        HANDLE handles[4] = {stopEvent_.get(), frameEvent_.get(), changeEvent_.get()};
        DWORD count = 3;
        if (pacer.waitingForDisplay()) handles[count++] = presenter.frameLatencyWaitable();
        else if (pacer.hasFrame()) {
            LARGE_INTEGER due;
            due.QuadPart = -LONGLONG((std::max)(0.01, pacer.holdUntil() - nowMs()) * 10000);
            if (timer && SetWaitableTimer(timer.get(), &due, 0, nullptr, nullptr, FALSE)) handles[count++] = timer.get();
        }
        DWORD timeout = count == 3 && pacer.hasFrame() ? 1 : INFINITE;
        if (timeout == INFINITE && statsStale && !pacer.waitingForDisplay()) timeout = DWORD((std::max)(0.0, statsDue - nowMs())) + 1;
        const DWORD woke = WaitForMultipleObjects(count, handles, FALSE, timeout);
        if (woke == WAIT_OBJECT_0 || woke == WAIT_FAILED) break;
        if (woke == WAIT_OBJECT_0 + 3 && handles[3] == presenter.frameLatencyWaitable()) pacer.displayReady(nowMs());
        else if (pacer.waitingForDisplay() && WaitForSingleObject(presenter.frameLatencyWaitable(), 0) == WAIT_OBJECT_0) pacer.displayReady(nowMs());
        pollStatistics();
        if (resized_.exchange(false)) {
            if (!presenter.resize(&err)) { ended(DecoderFailed); break; }
            redraw = true;
        }
        if (replaced_.exchange(false)) {
            std::lock_guard lock(mutex_);
            presenter.setActualSize(actual_, scroll_);
            redraw = true;
        }
        if (relabelled_.exchange(false)) {
            std::lock_guard lock(mutex_);
            presenter.setLabel(label_);
            redraw = true;
        }
        if (restatted_.exchange(false)) {
            std::lock_guard lock(mutex_);
            const bool shows = bool(stats_);
            if (shows && statsShown) statsStale = true;
            else redraw = true; // switched on or off: at once
            statsShown = shows;
            if (!shows) statsStale = false;
            presenter.beforePresent = shows ? +[](void* at) { *static_cast<uint64_t*>(at) = tailrtc_viewer_now_us(); } : nullptr;
            presenter.setStats(std::move(stats_));
        }
        if (statsStale && nowMs() >= statsDue) {
            statsStale = false;
            redraw = true;
        }
        if (redraw && !pending.texture && last.texture && !pacer.waitingForDisplay()) { // at once, even if the picture stands still
            pending = last;
            pacer.frameArrived();
        }
        std::deque<Frame> arrived;
        {
            std::lock_guard lock(mutex_);
            arrived.swap(frames_);
        }
        bool failed = false;
        for (Frame& f : arrived) {
            if (!decoder) decoder = std::make_unique<Decoder>(device_.Get(), codec_);
            DecodedFrame picture;
            const auto result = decoder->decode(f.data.data(), f.data.size(), picture, pending.texture ? &pending : nullptr);
            if (result == Decoder::Result::Frame) {
                failures = 0;
                last = {};
                pending = picture;
                pendingTimes = f.times;
                pendingTimes.decoded = tailrtc_viewer_now_us();
                fresh = true;
                pacer.frameArrived();
            } else if (result != Decoder::Result::Nothing) {
                tailrtc_viewer_request_keyframe(rtc_);
                if (result == Decoder::Result::Failed && ++failures >= 5) failed = true;
            }
        }
        {
            std::lock_guard lock(mutex_);
            for (Frame& f : arrived) if (spare_.size() < 4) spare_.push_back(std::move(f.data));
        }
        if (!failed && pacer.shouldPresent(nowMs())) failed = !show();
        dropped_ = pacer.dropped();
        if (failed) { ended(DecoderFailed); break; }
    }
    CoUninitialize();
}

std::string Stream::statistics() const {
    tailrtc_viewer_stats_t s{};
    if (rtc_) tailrtc_viewer_get_stats(rtc_, &s);
    char text[360];
    snprintf(text, sizeof(text), "%s, frames %llu shown %u (direct %u composed %u, turn %d) replaced %u skipped %llu, packets %llu recovered %llu, NACK %llu PLI %llu, RTT %.2f ms",
             s.codec == TAILRTC_CODEC_H265 ? "H.265" : "H.264", static_cast<unsigned long long>(s.frames_received), shown_.load(), direct_.load(), composed_.load(), turn_.load(), dropped_.load(),
             static_cast<unsigned long long>(s.frames_skipped), static_cast<unsigned long long>(s.packets_received),
             static_cast<unsigned long long>(s.packets_recovered), static_cast<unsigned long long>(s.nacks_sent),
             static_cast<unsigned long long>(s.keyframe_requests), s.rtt_ms);
    return text;
}

} // namespace viewer
