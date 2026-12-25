#pragma once
#include "../core/Stats.h"
#include "HostClient.h"
#include "Input.h"
#include "Presenter.h"
#include "SoundPlayer.h"
#include "tailrtc_viewer.h"
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace viewer {

// When each frame got where. Times are microseconds of tailrtc_viewer_now_us(), which is the performance counter.
struct FrameTimes {
    uint32_t rtp = 0;
    uint64_t firstPacket = 0, lastPacket = 0, decoded = 0, presented = 0, displayed = 0;
    UINT present = 0;
    bool composed = false; // drawn into the desktop by Windows instead of shown straight from our buffer
};

// One connection to a host: receives, decodes and shows its video in a window, and carries input back.
class Stream final : public InputSender {
public:
    // Posted to the window. lParam is always the Stream, so that what an earlier one posted can be told apart.
    static constexpr UINT kReady = WM_APP + 1;     // input can be sent
    static constexpr UINT kEnded = WM_APP + 2;     // wParam: End
    static constexpr UINT kCursor = WM_APP + 3;    // wParam: the resource id of a system cursor, 0 for none
    static constexpr UINT kCursorDrawn = WM_APP + 4; // wParam: 1 while the picture itself shows the pointer
    static constexpr UINT kNoAttention = WM_APP + 5; // the host could not do Ctrl+Alt+Del
    static constexpr UINT kClipboard = WM_APP + 6;   // the remote clipboard changed. wParam: 1 if takeClipboard() has the text, 0 if it is to be asked for
    static constexpr UINT kSpeakerStays = WM_APP + 7; // the host cannot silence its loudspeakers without silencing what it sends
    static constexpr UINT kDisplays = WM_APP + 8; // the host's displays are other ones, or have another size
    enum End { Lost, Replaced, DecoderFailed };

    explicit Stream(HWND window) : window_(window) {}
    ~Stream();
    // Before createOffer(), which does so itself otherwise. Then decodes() knows.
    bool openDevice(std::string* err);
    bool decodes(Codec codec) const { return codec == Codec::Hevc ? decodesHevc_ : decodesH264_; }
    // Before createOffer(). Without it, the stream has no sound at all.
    void enableSound(bool on);
    bool createOffer(bool h265, bool h264, std::string& sdp, std::string* err);
    bool connect(const std::string& answer, std::string* err);
    void resized();
    // Pixel for pixel, scrolled by so many pixels, or scaled to fit.
    void setActualSize(bool on, POINT scroll);

    // Here, at once. Whether the host sends any is up to the two after it: an offer for the host while the video goes
    // on, and what it answered.
    void setSound(bool on) { if (sound_) sound_->setOn(on); }
    bool offerSound(bool on, std::string& sdp);
    bool acceptSound(const std::string& answer) { return rtc_ && tailrtc_viewer_accept_audio(rtc_, answer.c_str()) == 0; }
    SoundPlayer::State sound() const { return sound_ ? sound_->state() : SoundPlayer::State::Off; }
    std::string takeClipboard();
    // Drawn into the picture until an empty one is given. Shows at once, even if the picture stands still.
    void setLabel(Label label);
    // The statistics, drawn likewise. One that replaces another waits for the next frame, so that it delays none,
    // and shows by itself only if the picture stands still.
    void setStats(Label stats);
    // Whether to note how long each new frame takes, for sample().
    void measure(bool on);
    // The counts as of now, with the times of the frames since the call before.
    StatsSample sample();
    bool showing() const { return firstShown_; }
    RECT videoRect() const;
    std::string statistics() const;
    // Keeps the times of every frame shown, for measuring, and hands each one over right after it was presented.
    // Call before connect(). shown runs on the video thread.
    using Shown = std::function<void(ID3D11DeviceContext*, const DecodedFrame&, UINT present)>;
    void recordTimes(Shown shown = {}) { recording_ = true; observer_ = std::move(shown); }
    // Only after the stream has ended or been stopped.
    const std::vector<FrameTimes>& times() const { return times_; }
    void stop();

    bool send(const wire::Message& message, bool unordered) override;
    void secureAttention() override;

private:
    struct Frame {
        std::vector<uint8_t> data;
        FrameTimes times;
    };
    struct Close {
        void operator()(HANDLE h) const { CloseHandle(h); }
    };
    using Event = std::unique_ptr<void, Close>;

    void onFrame(const tailrtc_viewer_frame_t& frame);
    void onMessage(const uint8_t* data, size_t size);
    void videoLoop();
    void ended(End why);
    void post(UINT message, WPARAM w = 0) { PostMessageW(window_, message, w, reinterpret_cast<LPARAM>(this)); }

    HWND window_;
    ComPtr<ID3D11Device> device_;
    bool decodesHevc_ = false, decodesH264_ = false;
    std::unique_ptr<SoundPlayer> sound_; // rtc_ uses it
    bool soundOn_ = false;
    tailrtc_viewer_t* rtc_ = nullptr;
    std::thread video_;
    Event frameEvent_, changeEvent_, stopEvent_;
    std::mutex mutex_; // guards frames_, spare_, label_, stats_, delaysUs_, actual_ and scroll_
    bool actual_ = false;
    POINT scroll_{};
    std::mutex clipboardMutex_;
    std::string clipboard_;
    Label label_, stats_;
    std::vector<uint32_t> delaysUs_;
    std::atomic<bool> resized_ = false, replaced_ = false, relabelled_ = false, restatted_ = false, measuring_ = false;
    std::deque<Frame> frames_;
    std::vector<std::vector<uint8_t>> spare_;
    Codec codec_ = Codec::Hevc;
    std::atomic<uint64_t> rectOrigin_ = 0, rectEnd_ = 0;
    std::atomic<unsigned> shown_ = 0, dropped_ = 0;
    std::atomic<unsigned> composed_ = 0, direct_ = 0; // how many of the frames shown went through the desktop, and how many did not
    std::atomic<int> turn_ = 0;
    std::atomic<bool> open_ = false, firstShown_ = false, readySent_ = false, ended_ = false, stopping_ = false;
    bool recording_ = false;
    Shown observer_;
    std::vector<FrameTimes> times_;
};

} // namespace viewer
