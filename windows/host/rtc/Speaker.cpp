#include "Speaker.h"
#include "media/Desktop.h"
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <algorithm>

namespace tv {
namespace {

bool contains(const std::vector<std::string>& all, const std::string& id) { return std::find(all.begin(), all.end(), id) != all.end(); }

class WindowsSpeakers final : public SpeakerDevices {
public:
    std::string current() override {
        ComPtr<IMMDevice> device;
        LPWSTR id = nullptr;
        std::string out;
        if (ready() && SUCCEEDED(all_->GetDefaultAudioEndpoint(eRender, eConsole, &device)) && SUCCEEDED(device->GetId(&id)))
            for (const wchar_t* c = id; *c; ++c) out += *c < 0x80 ? char(*c) : '?'; // braces, digits and dots
        CoTaskMemFree(id);
        return out;
    }
    std::optional<bool> muted(const std::string& id) override {
        BOOL on = FALSE;
        const auto volume = open<IAudioEndpointVolume>(id);
        if (!volume || FAILED(volume->GetMute(&on))) return std::nullopt;
        return on != FALSE;
    }
    bool setMuted(const std::string& id, bool on) override {
        const auto volume = open<IAudioEndpointVolume>(id);
        return volume && SUCCEEDED(volume->SetMute(on, nullptr));
    }
    // The meter of a device measures before its volume and mute are applied.
    bool playing(const std::string& id) override {
        float peak = 0;
        const auto meter = open<IAudioMeterInformation>(id);
        return meter && SUCCEEDED(meter->GetPeakValue(&peak)) && peak > 0.001f;
    }

private:
    bool ready() {
        return all_ || SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all_)));
    }
    template <class T>
    ComPtr<T> open(const std::string& id) {
        ComPtr<IMMDevice> device;
        ComPtr<T> out;
        DWORD state = 0;
        if (ready() && SUCCEEDED(all_->GetDevice(std::wstring(id.begin(), id.end()).c_str(), &device)) &&
            SUCCEEDED(device->GetState(&state)) && state == DEVICE_STATE_ACTIVE)
            device->Activate(__uuidof(T), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(out.GetAddressOf()));
        return out;
    }
    ComPtr<IMMDeviceEnumerator> all_;
};

} // namespace

std::unique_ptr<SpeakerDevices> windowsSpeakers() { return std::make_unique<WindowsSpeakers>(); }

bool SpeakerKeeper::step(const SpeakerNeed& need, Time now) {
    if (need.quiet) {
        active_ = true;
        lastWanted_ = now;
    } else if (active_ && (need.atOnce || now - lastWanted_ >= kGrace)) {
        active_ = false;
    }
    const bool refused = active_ && keepQuiet(need);
    if (!active_) { leave_.clear(); failed_.clear(); }
    if (owing()) giveBack(active_ ? devices_.current() : std::string());
    return refused;
}

bool SpeakerKeeper::keepQuiet(const SpeakerNeed& need) {
    // Someone at this PC wants to hear it.
    if (std::erase_if(ours_, [&](const std::string& id) {
            if (devices_.muted(id) != false) return false;
            leave_.push_back(id);
            return true;
        })) record_(ours_);

    const std::string id = devices_.current();
    if (id.empty() || !need.quiet) return false;
    if (contains(unable_, id) || contains(failed_, id)) return true;
    if (!contains(ours_, id)) {
        if (contains(leave_, id)) return false;
        const auto muted = devices_.muted(id);
        if (!muted) return false; // it is just going away or coming
        if (*muted) { leave_.push_back(id); return false; } // as it is to stay afterwards
        ours_.push_back(id);
        deaf_ = 0;
        if (record_(ours_) && devices_.setMuted(id, true)) return false;
        std::erase(ours_, id);
        record_(ours_);
        failed_.push_back(id);
        return true;
    }
    if (!need.sending || contains(proven_, id)) return false;
    if (need.heard) proven_.push_back(id);
    else if (devices_.playing(id) && ++deaf_ >= kDeafSteps) {
        unable_.push_back(id); // giveBack() does the rest if this does not work
        if (devices_.setMuted(id, false)) {
            std::erase(ours_, id);
            record_(ours_);
        }
        return true;
    }
    return false;
}

// A device that is not there now keeps its place on the record until it is back.
void SpeakerKeeper::giveBack(const std::string& except) {
    if (std::erase_if(ours_, [&](const std::string& id) {
            if (id == except && !contains(unable_, id)) return false;
            const auto muted = devices_.muted(id);
            return muted && (!*muted || devices_.setMuted(id, false));
        })) record_(ours_);
}

Speaker::~Speaker() {
    if (thread_.joinable()) {
        thread_.request_stop();
        thread_.join();
    }
}

void Speaker::start(std::function<std::unique_ptr<SpeakerDevices>()> make, std::vector<std::string> left, SpeakerKeeper::Record record) {
    std::lock_guard lock(mutex_);
    make_ = std::move(make);
    left_ = std::move(left);
    record_ = std::move(record);
    started_.store(true, std::memory_order_release);
    if (left_.empty()) return;
    news_ = true;
    launch();
}

void Speaker::launch() {
    if (!thread_.joinable()) thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
}

void Speaker::changed(const std::shared_ptr<SpeakerWish>& wish) {
    if (!available()) return;
    {
        std::lock_guard lock(mutex_);
        if (std::none_of(wishes_.begin(), wishes_.end(), [&](const auto& w) { return w.lock() == wish; })) wishes_.push_back(wish);
        news_ = true;
        launch();
    }
    wake_.notify_one();
}

void Speaker::run(std::stop_token stop) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        const auto devices = make_();
        SpeakerKeeper keeper(*devices, std::move(left_), record_);
        while (!stop.stop_requested()) {
            SpeakerNeed need;
            std::vector<std::shared_ptr<SpeakerWish>> wishes;
            {
                std::unique_lock lock(mutex_);
                std::erase_if(wishes_, [](const auto& w) { return w.expired(); });
                // Something may be left on a device that is not there, and it may take days until it is.
                const auto pause = std::chrono::milliseconds(keeper.quiet() || !wishes_.empty() ? 250 : 5000);
                if (keeper.quiet() || keeper.owing() || !wishes_.empty()) wake_.wait_for(lock, stop, pause, [&] { return news_; });
                else wake_.wait(lock, stop, [&] { return news_; });
                news_ = false;
                for (const auto& w : wishes_) if (auto wish = w.lock()) wishes.push_back(std::move(wish));
            }
            if (stop.stop_requested()) break;
            need.atOnce = !wishes.empty();
            for (const auto& w : wishes) {
                need.quiet |= w->quiet.load();
                need.sending |= w->sending.load();
                need.heard |= w->heard.exchange(false);
            }
            if (keeper.step(need, std::chrono::steady_clock::now()))
                for (const auto& w : wishes) if (w->quiet && !w->told.exchange(true)) w->refused = true;
        }
        keeper.giveBackAll();
    }
    if (SUCCEEDED(com)) CoUninitialize();
}

} // namespace tv
