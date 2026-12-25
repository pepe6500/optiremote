#include "WindowsClipboard.h"

namespace viewer {
namespace {

// Another program may have it open for a moment.
class Opened {
public:
    explicit Opened(HWND owner) {
        for (int i = 0; i < 20 && !(open_ = OpenClipboard(owner) != FALSE); ++i) Sleep(10);
    }
    ~Opened() { if (open_) CloseClipboard(); }
    explicit operator bool() const { return open_; }

private:
    bool open_ = false;
};

// Password managers mark what they copy like this, so that nothing passes it on.
bool isPrivate() {
    static const UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    if (IsClipboardFormatAvailable(exclude)) return true;
    for (const wchar_t* name : {L"CanIncludeInClipboardHistory", L"CanUploadToCloudClipboard"}) {
        const HANDLE data = GetClipboardData(RegisterClipboardFormatW(name));
        if (!data || GlobalSize(data) < sizeof(DWORD)) continue;
        const auto* allowed = static_cast<const DWORD*>(GlobalLock(data));
        const bool no = allowed && !*allowed;
        if (allowed) GlobalUnlock(data);
        if (no) return true;
    }
    return false;
}

class WindowsClipboard final : public LocalClipboard {
public:
    uint32_t sequence() override { return GetClipboardSequenceNumber(); }

    Content read(std::string& text) override {
        const Opened clipboard(nullptr);
        if (!clipboard) return Content::Busy;
        if (isPrivate()) return Content::NotSent;
        const HANDLE data = GetClipboardData(CF_UNICODETEXT);
        if (!data) return Content::NotSent;
        const auto* from = static_cast<const wchar_t*>(GlobalLock(data));
        if (!from) return Content::Busy;
        const size_t length = wcsnlen(from, GlobalSize(data) / sizeof(wchar_t));
        const bool fits = length <= HostClient::kMaxClipboard;
        if (fits) text = narrow({from, length});
        GlobalUnlock(data);
        return !fits || text.size() > HostClient::kMaxClipboard ? Content::TooLarge : text.empty() ? Content::NotSent : Content::Text;
    }

    bool write(const std::string& text) override {
        const std::wstring wide = widen(text);
        const size_t size = (wide.size() + 1) * sizeof(wchar_t);
        HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, size);
        void* to = data ? GlobalLock(data) : nullptr;
        if (to) {
            memcpy(to, wide.c_str(), size);
            GlobalUnlock(data);
        }
        // Windows wants an owner. What it holds stays when the window goes.
        const HWND owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        bool written = false;
        if (to && owner) {
            const Opened clipboard(owner);
            written = clipboard && EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
        }
        if (owner) DestroyWindow(owner);
        if (!written && data) GlobalFree(data);
        return written;
    }
};

} // namespace

std::unique_ptr<LocalClipboard> windowsClipboard() { return std::make_unique<WindowsClipboard>(); }

} // namespace viewer
