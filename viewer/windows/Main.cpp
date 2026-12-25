// OptiRemote for Windows: asks for a host, then shows its screen in a window of its own.
#include "../core/ConnectLayout.h"
#include "../core/RecentHosts.h"
#include "../core/Settings.h"
#include "../core/StreamChoice.h"
#include "../core/UpdatePolicy.h"
#include "../core/View.h"
#include "../core/Wake.h"
#include "Input.h"
#include "Menu.h"
#include "SignIn.h"
#include "Stream.h"
#include "Update.h"
#include "WindowsClipboard.h"
#include <bcrypt.h>
#include <imm.h>
#include <shellapi.h>
#include <timeapi.h>
#include <windowsx.h>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <functional>

using namespace viewer;

namespace {

const wchar_t* tr(const wchar_t* ko, const wchar_t* en) {
    static const bool korean = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_KOREAN;
    return korean ? ko : en;
}

struct Options {
    std::wstring address, display;
    bool fullscreen = false, h264 = true, h265 = true;
    bool resume = false; // the address is from before an update: closing the session does not end the program
    bool moved = false;  // this is the copy just put in the user's own folder
    int fps = 0;
};

Options readOptions() {
    Options o;
    int n = 0;
    LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &n);
    for (int i = 1; args && i < n; ++i) {
        const std::wstring_view a = args[i];
        auto value = [&] { return i + 1 < n ? std::wstring(args[++i]) : std::wstring(); };
        if (a == L"--address") o.address = value();          // a code or password is never taken from here:
        else if (a == L"--resume") { o.address = value(); o.resume = true; }
        else if (a == L"--moved") o.moved = true;
        else if (a == L"--display") o.display = value();     // other programs can read a command line
        else if (a == L"--fps") o.fps = _wtoi(value().c_str());
        else if (a == L"--codec") { const auto c = value(); o.h264 = c != L"h265"; o.h265 = c != L"h264"; }
        else if (a == L"--fullscreen") o.fullscreen = true;
    }
    LocalFree(args);
    return o;
}

std::string newClientId() {
    uint8_t raw[16]{};
    BCryptGenRandom(nullptr, raw, sizeof(raw), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    std::string s;
    for (uint8_t b : raw) { char h[3]; snprintf(h, sizeof(h), "%02x", b); s += h; }
    return s;
}

std::filesystem::path keptFile(const wchar_t* name) {
    wchar_t folder[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    return std::filesystem::path(folder) / L"OptiRemote" / name;
}

std::wstring ownPath() {
    wchar_t path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    return n < MAX_PATH ? path : L"";
}

double refreshRateOf(HWND window) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &info) ||
        !EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) return 60;
    return mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 60;
}

// Of the screen the window is on, in pixels.
HostClient::Size screenSize(HWND window) {
    MONITORINFO info{sizeof(info)};
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &info);
    return {int(info.rcMonitor.right - info.rcMonitor.left), int(info.rcMonitor.bottom - info.rcMonitor.top)};
}

// False on the lock screen, the Ctrl+Alt+Del screen and a UAC prompt, where no key release reaches us.
bool onOwnDesktop() {
    HDESK desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desk) return false;
    wchar_t name[64]{};
    const bool ok = GetUserObjectInformationW(desk, UOI_NAME, name, sizeof(name), nullptr) && _wcsicmp(name, L"Default") == 0;
    CloseDesktop(desk);
    return ok;
}

// The look of a static control: one centred line, or several from the left. Empty if it could not be drawn.
Label drawnLabel(const wchar_t* text, HFONT font, int width, int height, bool lines = false) {
    Label label;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(info.bmiHeader), width, -height, 1, 32, BI_RGB};
    void* bits = nullptr;
    const HDC dc = CreateCompatibleDC(nullptr);
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dc && bitmap) {
        const HGDIOBJ oldBitmap = SelectObject(dc, bitmap), oldFont = SelectObject(dc, font);
        RECT r{0, 0, width, height};
        FillRect(dc, &r, GetSysColorBrush(COLOR_BTNFACE));
        FrameRect(dc, &r, GetSysColorBrush(COLOR_WINDOWFRAME));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
        if (lines) InflateRect(&r, -height / 8, -height / 8);
        DrawTextW(dc, text, -1, &r, DT_NOPREFIX | (lines ? DT_LEFT : DT_CENTER | DT_VCENTER | DT_SINGLELINE));
        GdiFlush();
        const auto* p = static_cast<const uint32_t*>(bits);
        label.pixels.assign(p, p + size_t(width) * size_t(height));
        for (uint32_t& c : label.pixels) c |= 0xff000000u;
        label.width = width;
        label.height = height;
        SelectObject(dc, oldFont);
        SelectObject(dc, oldBitmap);
    }
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
    return label;
}

// As large as the text needs, but not narrower than minWidth, so that changing numbers do not resize it all the time.
Label statsLabel(const std::wstring& text, HFONT font, int minWidth) {
    RECT r{};
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return {};
    const HGDIOBJ old = SelectObject(dc, font);
    DrawTextW(dc, text.c_str(), -1, &r, DT_CALCRECT | DT_NOPREFIX);
    SelectObject(dc, old);
    DeleteDC(dc);
    const int height = r.bottom * 4 / 3 + 2, pad = height / 8;
    return drawnLabel(text.c_str(), font, (std::max)(int(r.right) + 2 * pad + 2, minWidth), height, true);
}

// What was typed as the code or password: one copy, wiped with its last user.
struct Secret {
    std::wstring text;
    ~Secret() { SecureZeroMemory(text.data(), text.capacity() * sizeof(wchar_t)); }
};

std::wstring recentLine(const RecentHost& host) {
    const std::string address = host.address.brief();
    return widen(host.name.empty() ? address : host.name + " (" + address + ")");
}

struct Outcome : SignIn {
    HostClient::Result result = HostClient::Result::Unreachable;
    size_t display = 0;
    bool sound = false; // the host was asked for it
    std::string sessionId;
    std::unique_ptr<Stream> stream;
};

// What the web page asks for in its data saver mode.
constexpr int kSaverFps = 30;
constexpr char kSaverLimit[] = ",\"maxBitrateMbps\":3";

class App {
public:
    explicit App(Options options) : options_(std::move(options)), clientId_(newClientId()) {}
    int run();

private:
    static constexpr UINT kOutcome = WM_APP + 50, kUpdateLooked = WM_APP + 51, kUpdateFound = WM_APP + 52, kRun = WM_APP + 53, kMoved = WM_APP + 54;
    static_assert(kConnect == IDOK);
    static constexpr UINT_PTR kTick = 1, kRetry = 2, kHint = 3, kStats = 4, kUpdateWait = 5, kPan = 6;
    static constexpr int kMaxRetries = 6;

    static LRESULT CALLBACK route(HWND h, UINT m, WPARAM w, LPARAM l);
    LRESULT dialogMessage(UINT m, WPARAM w, LPARAM l);
    LRESULT videoMessage(UINT m, WPARAM w, LPARAM l);
    bool createWindows();
    void layoutDialog();
    void say(const std::wstring& text) { message_ = text; showStatus(); }
    void showStatus();
    std::wstring updateNotice() const;
    int updateButtons() const;
    std::wstring whyNot(const UpdateResult& result) const;
    bool canMove() const;
    bool canElevate() const;
    UpdateOffer offer() const;
    void elevate();
    void moveAndUpdate();
    void moved();
    void openOther();
    void title(const wchar_t* state = nullptr);
    void hint(const wchar_t* text);
    void drawHint();
    void endHint();
    void toggleStats();
    void startStats();
    void drawStats();

    bool typedAddress(Address& out);
    void showAddress(const Address& address);
    void showRecent();
    void matchRecent();
    void pickRecent(int index);
    void removeRecent();
    const RecentHost* chosen();
    void showWake();
    void wake();
    void stopWaking();
    void woken(Waking how);

    void startFromDialog();
    void connectTyped();
    void updateAndConnect();
    void updateOrNot(int button);
    void restart(const std::wstring& address);
    void startConnect(std::shared_ptr<Secret> typed = std::make_shared<Secret>(), Saved saved = {});
    void keepKey(const SignIn& in);
    void finished(std::unique_ptr<Outcome> outcome);
    void ended(Stream::End why);
    void dropStream();
    void backToDialog(const std::wstring& message, bool askSecret = false);
    void later(std::function<void()> work);
    void lookForUpdate(UpdateMoment moment);
    bool fetchedAlready();
    void updateFound();
    void updateLooked();
    bool updateStopped() const { return GetTickCount64() >= updateUntil_; }

    void setFullscreen(bool on);
    void updateCapture();

    // The menu, and what is chosen there.
    MenuState menuState() const;
    void openMenu();
    void command(UINT id);
    struct Before {
        Settings settings;
        std::string display;
    };
    void reconnect(const Before& before);
    void revert();
    static void toWindow(HWND window, std::function<void()> work);
    void ask(std::function<int(HostClient&, const std::string& session)> request, std::function<void(bool ok)> done);
    void negotiateSound();
    void changeMode();
    void changeSpeaker();
    bool confirm(const std::wstring& question);
    void changeDisplays(std::function<int(HostClient&, const std::string& session)> request, std::function<void(int status)> done);
    void resizeDisplay(HostClient::Size size);
    void addDisplay();
    void removeDisplay();
    void showDisplay(const std::string& id);
    void lookAtDisplays();
    void lookAtSizes();
    void clipboardSent(ClipboardLink::Problem problem);
    void clipboardHint();
    void pan();
    static void CALLBACK desktopSwitched(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);

    Options options_;
    std::string clientId_;
    HWND dialog_ = nullptr, video_ = nullptr, hint_ = nullptr;
    HFONT font_ = nullptr;
    RecentHosts recent_{keptFile(L"viewer-hosts.json")};
    std::shared_ptr<HostClient> client_;
    std::string protectedKey_; // the one client_ shows, as it is in the list
    Address streamAddress_;
    std::thread worker_;
    std::unique_ptr<Stream> stream_;
    Input input_;
    RemoteStatus status_;
    std::string sessionId_, displayId_;
    std::wstring hintText_;
    bool statsOn_ = false;    // kept across connections, not across runs
    StatsSample statsBefore_; // of stream_
    StatsRates statsRates_;    // what is on show

    const std::filesystem::path settingsFile_ = keptFile(L"viewer-settings.json");
    Settings settings_ = loadSettings(settingsFile_);
    std::optional<Before> undo_; // while connecting again because of a choice in the menu
    HMENU sessionMenu_ = nullptr; // in the system menu
    bool menuOpen_ = false; // or a question
    bool displaysBusy_ = false;            // changeDisplays() has not come back
    std::vector<HostClient::Size> sizes_;  // that the display shown can have, once known
    std::atomic<unsigned> connection_ = 0; // counts them, so that an answer meant for an earlier one is noticed
    std::shared_ptr<HostClient> side_;     // for requests while the video goes on, on requests_
    bool soundAsked_ = false, soundBusy_ = false; // what the host was asked last, and whether its answer is still to come
    bool speakerStays_ = false;
    ClipboardLink::Problem clipboardProblem_ = ClipboardLink::Problem::None;
    ULONGLONG clipboardSince_ = 0; // when it began to be sent
    POINT scroll_{}; // of a picture shown pixel for pixel
    ClipboardLink clipboard_{windowsClipboard(), [this](std::function<void()> work) { toWindow(video_, std::move(work)); },
                             {[this] { clipboardSince_ = GetTickCount64(); input_.holdPastes(); }, [this](ClipboardLink::Problem p) { clipboardSent(p); }, [this] { input_.refusePaste(false); }}};
    Worker requests_;

    WINDOWPLACEMENT placement_{sizeof(placement_)};
    HCURSOR cursor_ = LoadCursorW(nullptr, IDC_ARROW);
    bool busy_ = false, fullscreen_ = false, ready_ = false, cursorDrawn_ = false, away_ = false, shown_ = false, h265Broken_ = false, closing_ = false;
    int retries_ = 0;

    const std::wstring exe_ = ownPath();
    std::thread updater_;
    std::atomic<ULONGLONG> updateUntil_ = 0; // a time in GetTickCount64(); 0 stops the updater
    UpdateResult update_;                    // written by updater_
    std::string found_;                      // likewise, before it posts kUpdateFound
    bool updateDone_ = false;                // the last look was not cut short
    // What the connect window is doing before a session: about a new version, or about a PC that is asleep.
    enum class Gate { None, Waiting, Asking, Updating, Waking } gate_ = Gate::None;
    std::shared_ptr<std::atomic<bool>> stopWaking_; // set it, and the thread that wakes the PC ends by itself
    std::wstring otherNetwork_;                     // said about that PC, if it is so
    const std::string running_ = tv::update::fileVersion(exe_); // exe_ may become newer than this process
    std::string newer_;                                         // a version that is newer than running_
    UpdateResult failure_;                                      // why newer_ could not be had
    const std::wstring installed_ = installedViewerPath();      // where a viewer goes that cannot stay where it is
    std::string elsewhere_;                                     // the version there, if newer than this one, and not turned down
    std::thread mover_;
    UpdateResult move_;       // written by mover_
    bool moving_ = false;     // mover_ is at work
    bool elevating_ = false;  // moving_ with administrator rights, staying where it is
    const bool elevatable_ = mayElevate(exe_);
    std::wstring restartExe_; // what restart() starts, if not exe_
    std::string restartHash_; // what it must be, if that is known
    bool fetched_ = false;                                      // exe_ is newer_: it only takes a restart
    std::optional<uint64_t> checkedAt_;
    std::atomic<bool> urgent_ = false; // the user waits for the download
    std::wstring message_;             // the status without what concerns a new version
    std::wstring resumeAt_;                // the address to come back to after the download that is waited for
    std::optional<std::wstring> restart_; // set only by restart(): the address to start the new version with, or empty
    static App* app_;
};
App* App::app_ = nullptr;

LRESULT CALLBACK App::route(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (h == app_->dialog_) return app_->dialogMessage(m, w, l);
    if (h == app_->video_) return app_->videoMessage(m, w, l);
    return DefWindowProcW(h, m, w, l);
}

bool App::createWindows() {
    const HINSTANCE self = GetModuleHandleW(nullptr);
    WNDCLASSEXW c{sizeof(c)};
    c.lpfnWndProc = route;
    c.hInstance = self;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hIcon = LoadIconW(self, MAKEINTRESOURCEW(101)); // from windows/Packaging/Icon.rc
    c.hbrBackground = HBRUSH(COLOR_BTNFACE + 1);
    c.lpszClassName = L"OptiRemoteViewerConnect";
    RegisterClassExW(&c);
    c.hbrBackground = nullptr;
    c.hCursor = nullptr;
    c.lpszClassName = L"OptiRemoteViewer";
    RegisterClassExW(&c);

    dialog_ = CreateWindowExW(WS_EX_CONTROLPARENT, L"OptiRemoteViewerConnect", L"OptiRemote", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                              CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, nullptr, nullptr, self, nullptr);
    struct { const wchar_t* cls; const wchar_t* text; DWORD style; int id; } const controls[] = {
        {L"STATIC", tr(L"최근 접속", L"Recent"), 0, kRecentLabel}, // a screen reader names a control after the text before it
        {L"LISTBOX", L"", WS_BORDER | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | LBS_NOTIFY | LBS_WANTKEYBOARDINPUT, kRecent},
        {L"BUTTON", tr(L"목록에서 지우기", L"Remove from list"), WS_TABSTOP, kRemove},
        {L"STATIC", tr(L"주소", L"Address"), 0, kAddressLabel},
        {L"EDIT", options_.address.c_str(), WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, kAddress},
        {L"STATIC", tr(L"6자리 코드 또는 원격 비밀번호", L"6-character code or remote password"), 0, kSecretLabel},
        {L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD, kSecret},
        {L"BUTTON", tr(L"접속", L"Connect"), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK},
        {L"BUTTON", L"", WS_TABSTOP, kWake},
        {L"STATIC", L"", SS_EDITCONTROL, kStatus}, // breaks a long path too
        {L"BUTTON", L"", WS_TABSTOP, kUpdateYes},
        {L"BUTTON", L"", WS_TABSTOP, kUpdateNo},
        {L"STATIC", tr(L"Lewis Orton의 TailRemote를 바탕으로 만들었습니다(AGPL-3.0). 공식 TailRemote가 아니며, 보증은 없습니다.",
                       L"Based on TailRemote by Lewis Orton (AGPL-3.0). Not the official TailRemote. No warranty."), WS_DISABLED, kNotice},
    };
    for (const auto& k : controls)
        CreateWindowExW(0, k.cls, k.text, WS_CHILD | WS_VISIBLE | k.style, 0, 0, 10, 10, dialog_, HMENU(INT_PTR(k.id)), self, nullptr);
    showRecent();

    video_ = CreateWindowExW(0, L"OptiRemoteViewer", L"OptiRemote", WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, 1280, 760, nullptr, nullptr, self, nullptr);
    if (!dialog_ || !video_) return false;
    ImmAssociateContext(video_, nullptr); // keys are for the remote PC's input method, not this one's
    const HMENU menu = GetSystemMenu(video_, FALSE);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    sessionMenu_ = CreatePopupMenu();
    AppendMenuW(menu, MF_POPUP, UINT_PTR(sessionMenu_), tr(L"원격 PC\tCtrl+Alt+Shift+M", L"Remote PC\tCtrl+Alt+Shift+M"));
    input_.attach(video_);
    clipboard_.setOn(settings_.clipboard);
    AddClipboardFormatListener(video_);
    SetTimer(video_, kTick, 250, nullptr);
    SetWinEventHook(EVENT_SYSTEM_DESKTOPSWITCH, EVENT_SYSTEM_DESKTOPSWITCH, nullptr, desktopSwitched, 0, 0, WINEVENT_OUTOFCONTEXT);
    return true;
}

void App::layoutDialog() {
    const UINT dpi = GetDpiForWindow(dialog_);
    const bool recent = !recent_.list().empty();
    NONCLIENTMETRICSW metrics{sizeof(metrics)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi);
    const HFONT old = font_;
    font_ = CreateFontIndirectW(&metrics.lfMessageFont);
    // As tall as what the status says.
    int more = 0;
    wchar_t status[1200]{};
    if (GetDlgItemTextW(dialog_, kStatus, status, 1200)) {
        RECT needed{0, 0, MulDiv(348, int(dpi), 96), 0};
        const HDC measure = CreateCompatibleDC(nullptr);
        const HGDIOBJ before = SelectObject(measure, font_);
        DrawTextW(measure, status, -1, &needed, DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_EXPANDTABS | DT_NOPREFIX);
        SelectObject(measure, before);
        DeleteDC(measure);
        more = (std::max)(0, MulDiv(int(needed.bottom), 96, int(dpi)) + 4 - 54);
    }
    const UpdateOffer offered = offer();
    const int buttons = updateButtons();
    const ConnectLayout layout = connectLayout(recent, int(dpi), more, buttons);
    const wchar_t* const elevated = tr(L"관리자 권한으로 업데이트", L"Update as administrator");
    const wchar_t* const move = tr(L"내 폴더로 옮겨서 업데이트", L"Move and update");
    SetDlgItemTextW(dialog_, kUpdateYes, offered == UpdateOffer::Ask         ? tr(L"업데이트하고 접속", L"Update and connect")
                                        : offered == UpdateOffer::Restart   ? tr(L"다시 시작", L"Restart")
                                        : offered == UpdateOffer::OpenOther ? tr(L"새 버전 열기", L"Open the new one")
                                        : offered == UpdateOffer::Move      ? move
                                                                            : elevated);
    SetDlgItemTextW(dialog_, kUpdateNo, offered == UpdateOffer::Ask         ? tr(L"그냥 접속", L"Just connect")
                                       : offered == UpdateOffer::OpenOther ? tr(L"이대로 계속", L"Keep this one")
                                                                           : move);
    ShowWindow(GetDlgItem(dialog_, kUpdateYes), buttons ? SW_SHOWNA : SW_HIDE);
    ShowWindow(GetDlgItem(dialog_, kUpdateNo), buttons == 2 ? SW_SHOWNA : SW_HIDE);
    for (const PartBox& b : layout.boxes) {
        const HWND h = GetDlgItem(dialog_, b.id);
        SendMessageW(h, WM_SETFONT, WPARAM(font_), TRUE); // first: the list box rounds its height to whole lines
        SetWindowPos(h, nullptr, b.x, b.y, b.w, b.h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    for (int id : {kRecentLabel, kRecent, kRemove, kWake}) ShowWindow(GetDlgItem(dialog_, id), recent ? SW_SHOWNA : SW_HIDE);
    int widest = 0;
    const HWND list = GetDlgItem(dialog_, kRecent);
    const HDC dc = GetDC(list);
    const HGDIOBJ previous = SelectObject(dc, font_);
    for (const RecentHost& h : recent_.list()) {
        SIZE size{};
        const std::wstring line = recentLine(h);
        GetTextExtentPoint32W(dc, line.c_str(), int(line.size()), &size);
        widest = (std::max)(widest, int(size.cx));
    }
    SelectObject(dc, previous);
    ReleaseDC(list, dc);
    SendMessageW(list, LB_SETHORIZONTALEXTENT, WPARAM(widest + MulDiv(6, int(dpi), 96)), 0);
    if (old) DeleteObject(old);
    RECT r{0, 0, layout.width, layout.height}, at{};
    AdjustWindowRectExForDpi(&r, DWORD(GetWindowLongW(dialog_, GWL_STYLE)), FALSE, 0, dpi);
    GetWindowRect(dialog_, &at);
    MONITORINFO info{sizeof(info)};
    GetMonitorInfoW(MonitorFromWindow(dialog_, MONITOR_DEFAULTTONEAREST), &info);
    if (const LONG lowest = info.rcWork.bottom - (r.bottom - r.top); at.top > lowest) at.top = (std::max)(info.rcWork.top, lowest); // the list makes it taller
    SetWindowPos(dialog_, nullptr, at.left, at.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

// Why a new version could not be had. The number at the end is Windows' own, for whoever has to find out more.
std::wstring App::whyNot(const UpdateResult& r) const {
    const std::wstring page = widen(tv::update::kReleasePage);
    const std::wstring number = r.error ? tr(L" (오류 ", L" (error ") + std::to_wstring(r.error) + L")" : L"";
    switch (r.kind) {
    case UpdateResult::CannotWrite: return tr(L"이 폴더에 쓸 수 없습니다.", L"This folder cannot be written to.") + number;
    case UpdateResult::CannotReplace: return tr(L"이 드라이브에서는 실행 파일을 바꿀 수 없습니다.", L"This drive does not let the program file be replaced.") + number;
    case UpdateResult::InUse:
        return tr(L"다른 프로그램이 파일을 쓰고 있습니다. 열려 있는 뷰어를 모두 닫고 다시 켜 주세요.",
                  L"Another program is using the file. Close every viewer and start it again.") + number;
    case UpdateResult::NoSpace: return tr(L"디스크에 남은 공간이 모자랍니다.", L"There is not enough space left on the disk.") + number;
    case UpdateResult::NoTemp: return tr(L"압축을 풀 임시 폴더를 만들지 못했습니다.", L"No temporary folder could be made to unpack in.") + number;
    case UpdateResult::Refused:
        return tr(L"새 버전의 서명이나 정보가 맞지 않아 설치하지 않았습니다. 지금 버전은 그대로입니다.", L"The signature or the information of the new version is wrong, so it was not installed. This version is unchanged.");
    case UpdateResult::Damaged:
        return tr(L"새 버전을 끝까지 받지 못했거나 받은 파일이 원본과 달라 설치하지 않았습니다. 지금 버전은 그대로입니다.", L"The new version did not arrive whole or differs from the original, so it was not installed. This version is unchanged.");
    case UpdateResult::Failed: return tr(L"새 버전을 설치하지 못했습니다. 여기서 받아 주세요.", L"The new version could not be installed. Get it here:") + number + L"\n" + page;
    default: return tr(L"깃허브에 연결할 수 없습니다.", L"GitHub cannot be reached.");
    }
}

// Whether a copy of the viewer in the user's own folder would get around what stopped the update.
bool App::canMove() const {
    return (failure_.kind == UpdateResult::CannotWrite || failure_.kind == UpdateResult::CannotReplace) && !installed_.empty() &&
           _wcsicmp(installed_.c_str(), exe_.c_str()) != 0;
}

bool App::canElevate() const { return failure_.kind == UpdateResult::CannotWrite && elevatable_; }

UpdateOffer App::offer() const {
    return updateOffer(gate_ == Gate::Asking, busy_ || gate_ != Gate::None, fetched_, !elsewhere_.empty(), canElevate(), canMove());
}

// What there is to say about a new version. Empty if nothing.
std::wstring App::updateNotice() const {
    const std::wstring version = widen(newer_);
    if (elevating_) return tr(L"윈도우 확인 창에서 허용하면 업데이트합니다...", L"Allow it in Windows' prompt, and it updates...");
    if (moving_) return tr(L"새 버전을 받아 내 폴더에 두는 중입니다...", L"Putting the new version in your folder...");
    if (gate_ == Gate::Asking) return tr(L"새 버전 ", L"Version ") + version + tr(L"이 있습니다.", L" is available.");
    if (gate_ == Gate::Updating) return tr(L"새 버전 ", L"Downloading version ") + version + tr(L"을 받는 중입니다...", L"...");
    if (fetched_) return tr(L"새 버전 ", L"Version ") + version + tr(L"을 받았습니다.", L" has been downloaded.");
    if (!elsewhere_.empty())
        return tr(L"내 폴더에 더 새로운 뷰어(", L"Your folder has a newer viewer (") + widen(elsewhere_) + tr(L")가 있습니다. 그것을 열까요?", L"). Open that one?");
    if (failure_.kind == UpdateResult::Nothing) return {};
    if (failure_.kind == UpdateResult::Refused || failure_.kind == UpdateResult::Damaged) return whyNot(failure_);
    std::wstring text = tr(L"새 버전(", L"There is a new version (") + version + tr(L")이 있습니다. ", L"). ") + whyNot(failure_);
    if (failure_.kind == UpdateResult::CannotWrite || failure_.kind == UpdateResult::CannotReplace) {
        text += L"\n" + exe_.substr(0, exe_.find_last_of(L'\\')); // on the screen only: it may hold the user's name
        if (canElevate()) text += tr(L"\n관리자 권한: 여기에 두며, 업데이트할 때마다 윈도우 확인 창이 나옵니다.", L"\nAdministrator: stays here; Windows asks at every update.");
        if (canMove() && canElevate()) text += tr(L"\n내 폴더: 한 번만 옮기면 됩니다.", L"\nMy folder: move once, and that is all.");
        if (!canMove() && !canElevate()) text += tr(L"\n여기서 받아 주세요.\n", L"\nGet it here:\n") + widen(tv::update::kReleasePage);
    }
    return text;
}

int App::updateButtons() const {
    switch (offer()) {
    case UpdateOffer::None: return 0;
    case UpdateOffer::Ask:
    case UpdateOffer::OpenOther:
    case UpdateOffer::ElevateOrMove: return 2;
    default: return 1;
    }
}

void App::showStatus() {
    const std::wstring notice = updateNotice();
    // (layoutDialog reads it back to see how tall it is)
    SetWindowTextW(GetDlgItem(dialog_, kStatus), (message_ + (message_.empty() || notice.empty() ? L"" : L"\n") + notice).c_str());
    layoutDialog();
    showWake();
}

bool App::typedAddress(Address& out) {
    wchar_t text[300]{};
    GetDlgItemTextW(dialog_, kAddress, text, 300);
    return parseAddress(narrow(text), out);
}

// A code or password typed for another address does not stay in the box.
void App::showAddress(const Address& address) {
    Address typed;
    if (typedAddress(typed) && typed == address) return;
    SetDlgItemTextW(dialog_, kAddress, widen(address.brief()).c_str());
    SetDlgItemTextW(dialog_, kSecret, L"");
}

void App::showRecent() {
    const HWND list = GetDlgItem(dialog_, kRecent);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (const RecentHost& h : recent_.list()) SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(recentLine(h).c_str()));
    layoutDialog();
    if (!GetWindowTextLengthW(GetDlgItem(dialog_, kAddress))) pickRecent(0);
    matchRecent();
}

// The address box alone says where to connect; the list follows it.
void App::matchRecent() {
    Address typed;
    const bool valid = typedAddress(typed);
    const auto& all = recent_.list();
    size_t i = 0;
    while (i < all.size() && !(valid && all[i].address == typed)) ++i;
    SendDlgItemMessageW(dialog_, kRecent, LB_SETCURSEL, i < all.size() ? WPARAM(i) : WPARAM(-1), 0);
    EnableWindow(GetDlgItem(dialog_, kRemove), i < all.size());
    showWake();
}

void App::pickRecent(int index) {
    if (index < 0 || size_t(index) >= recent_.list().size()) return;
    showAddress(recent_.list()[size_t(index)].address);
    matchRecent();
}

void App::removeRecent() {
    const int index = int(SendDlgItemMessageW(dialog_, kRecent, LB_GETCURSEL, 0, 0));
    if (busy_ || gate_ == Gate::Waking || index < 0 || size_t(index) >= recent_.list().size()) return;
    const Address gone = recent_.list()[size_t(index)].address;
    const bool saved = recent_.forget(gone);
    if (client_ && client_->address() == gone) client_.reset(); // its key is gone too
    say(saved ? L"" : tr(L"목록 파일을 바꾸지 못했습니다. 지운 항목이 다시 보일 수 있습니다.", L"Could not change the list file. The entry may come back."));
    SetDlgItemTextW(dialog_, kSecret, L"");
    SetDlgItemTextW(dialog_, kAddress, L"");
    showRecent();
    pickRecent((std::min)(index, int(recent_.list().size()) - 1));
    // Enter means connect again, not remove another one.
    SendDlgItemMessageW(dialog_, kRemove, BM_SETSTYLE, BS_PUSHBUTTON, TRUE);
    SendDlgItemMessageW(dialog_, IDOK, BM_SETSTYLE, BS_DEFPUSHBUTTON, TRUE);
    SetFocus(GetDlgItem(dialog_, recent_.list().empty() ? kAddress : kRecent));
}

// The entry of the list that the address box means.
const RecentHost* App::chosen() {
    Address address;
    return typedAddress(address) ? recent_.find(address) : nullptr;
}

void App::showWake() {
    const bool waking = gate_ == Gate::Waking;
    const RecentHost* const host = chosen();
    const bool known = host && !host->lan.empty();
    SetDlgItemTextW(dialog_, kWake, waking           ? tr(L"취소", L"Cancel")
                                    : host && !known ? tr(L"깨우기 (다음 접속 뒤부터)", L"Wake (once connected)")
                                                     : tr(L"깨우기", L"Wake"));
    EnableWindow(GetDlgItem(dialog_, kWake), waking || (known && !busy_ && (gate_ == Gate::None || gate_ == Gate::Asking)));
    for (int id : {kRecent, kAddress}) EnableWindow(GetDlgItem(dialog_, id), !waking);
    if (waking) EnableWindow(GetDlgItem(dialog_, kRemove), FALSE);
}

// Only ever by the user's own press. The same button stops it.
void App::wake() {
    if (gate_ == Gate::Waking) return stopWaking();
    const RecentHost* const host = chosen();
    if (busy_ || gate_ == Gate::Waiting || gate_ == Gate::Updating || !host || host->lan.empty()) return;
    otherNetwork_ = onAnotherNetwork(host->lan, tv::wol::activeLanInterfaces())
                        ? tr(L"다른 네트워크라 깨우지 못할 수 있습니다. ", L"It is on another network, so this may not wake it. ") : L"";
    gate_ = Gate::Waking;
    stopWaking_ = std::make_shared<std::atomic<bool>>(false);
    EnableWindow(GetDlgItem(dialog_, IDOK), FALSE);
    say(otherNetwork_ + tr(L"깨우는 중... 응답하면 바로 접속합니다. 2분까지 기다립니다.", L"Waking it... This connects as soon as it answers, and waits up to 2 minutes."));
    std::thread([this, window = video_, stop = stopWaking_, address = host->address, lan = host->lan] {
        HostClient client(address);
        const Waking how = wakeAndWait([&] { return sendWake(wakePackets(lan, tv::wol::activeLanInterfaces())); }, [&] {
            RemoteStatus status;
            std::string detail;
            return client.status(status, detail) != HostClient::Result::Unreachable;
        }, *stop);
        toWindow(window, [this, stop, how] { if (!*stop) woken(how); });
    }).detach();
}

void App::stopWaking() {
    *stopWaking_ = true;
    gate_ = Gate::None;
    EnableWindow(GetDlgItem(dialog_, IDOK), TRUE);
    say(L"");
    matchRecent();
}

void App::woken(Waking how) {
    stopWaking();
    // At once, and with no question about a new version: Windows soon goes back to sleep if nobody uses it.
    if (how == Waking::Answered) return connectTyped();
    if (how == Waking::NotSent) return say(tr(L"깨우는 신호를 보내지 못했습니다. 이 PC의 네트워크 연결을 확인해 주세요.", L"The wake signal could not be sent. Check this PC's network connection."));
    say(otherNetwork_ + tr(L"2분 동안 응답이 없습니다. 그 PC가 이 PC와 같은 공유기에 유선으로 연결되어 있는지, BIOS와 랜 카드 설정에서 WOL이 켜져 있는지 확인해 주세요.",
                           L"No answer for 2 minutes. Check that the PC is wired to the same router as this one, and that Wake-on-LAN is on in its BIOS and network card settings."));
}

void App::title(const wchar_t* state) {
    std::wstring t = widen(status_.name.empty() ? "OptiRemote" : status_.name + " - OptiRemote");
    if (state) t += std::wstring(L" (") + state + L")";
    SetWindowTextW(video_, t.c_str());
}

void App::hint(const wchar_t* text) {
    endHint();
    hintText_ = text;
    SetTimer(video_, kHint, 3000, nullptr);
    drawHint();
}

// Into the picture if there is one. Until then a window of its own has to do; kTick asks again while that one is up.
void App::drawHint() {
    const UINT dpi = GetDpiForWindow(video_);
    const int w = MulDiv(420, int(dpi), 96), h = MulDiv(34, int(dpi), 96);
    if (stream_ && stream_->showing()) {
        RECT client{};
        GetClientRect(video_, &client);
        if (Label label = drawnLabel(hintText_.c_str(), font_, (std::min)(w, int(client.right)), (std::min)(h, int(client.bottom)))) {
            stream_->setLabel(std::move(label));
            if (hint_) DestroyWindow(hint_);
            hint_ = nullptr;
            return;
        }
    }
    if (hint_) return;
    RECT r{};
    GetWindowRect(video_, &r);
    hint_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_LAYERED, L"STATIC", hintText_.c_str(),
                            WS_POPUP | WS_BORDER | SS_CENTER | SS_CENTERIMAGE, (r.left + r.right - w) / 2, r.top + h, w, h, video_, nullptr, nullptr, nullptr);
    if (!hint_) return;
    SetLayeredWindowAttributes(hint_, 0, 230, LWA_ALPHA);
    SendMessageW(hint_, WM_SETFONT, WPARAM(font_), FALSE);
    ShowWindow(hint_, SW_SHOWNOACTIVATE);
}

void App::endHint() {
    KillTimer(video_, kHint);
    if (hint_) DestroyWindow(hint_);
    hint_ = nullptr;
    if (stream_) stream_->setLabel({});
}

void App::toggleStats() {
    statsOn_ = !statsOn_;
    if (statsOn_) {
        SetTimer(video_, kStats, 1000, nullptr);
        startStats();
    } else {
        KillTimer(video_, kStats);
        if (stream_) {
            stream_->measure(false);
            stream_->setStats({});
        }
    }
}

// For a new stream, or when they are switched on: nothing counted before is compared with.
void App::startStats() {
    if (!stream_) return;
    stream_->measure(true);
    statsBefore_ = stream_->sample();
    statsRates_ = statsRates(statsBefore_, statsBefore_);
    drawStats();
}

// As much as the window has room for.
void App::drawStats() {
    const int dpi = int(GetDpiForWindow(video_));
    RECT client{};
    GetClientRect(video_, &client);
    const int room = int(client.right) - 8; // see placeStats
    Label label;
    for (int shorter = 0; shorter <= 2; ++shorter) {
        label = statsLabel(statsText(statsRates_, tr, shorter), font_, shorter ? 0 : (std::min)(MulDiv(380, dpi, 96), room));
        if (label.width <= room) break;
    }
    stream_->setStats(std::move(label));
}

void App::later(std::function<void()> work) {
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread(std::move(work));
}

// Another viewer, or an earlier look, may have put a newer one in our place already.
bool App::fetchedAlready() {
    const std::string there = tv::update::fileVersion(exe_);
    if (!tv::update::isNewerVersion(there, running_)) return false;
    newer_ = there;
    fetched_ = true;
    failure_ = {};
    return true;
}

// Only while the connect window waits for the user. Connecting stops it, and it starts again when that window is back.
void App::lookForUpdate(UpdateMoment moment) {
    if (!updateCheckDue(moment, checkedAt_, GetTickCount64())) return;
    // Once exe_ is newer there is nothing more this process can put in its place.
    if (fetched_ || fetchedAlready()) return showStatus();
    updateUntil_ = ULLONG_MAX;
    if (updater_.joinable()) return;
    updater_ = std::thread([this] {
        update_ = updateViewer(exe_, [this] { return updateStopped(); }, [this](const std::string& version) {
            found_ = version;
            PostMessageW(video_, kUpdateFound, 0, 0);
            // The answer was wanted soon; the download should be in nobody's way.
            if (!urgent_) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        });
        PostMessageW(video_, kUpdateLooked, 0, 0);
    });
}

void App::updateFound() {
    if (newer_ != found_) failure_ = {};
    newer_ = found_;
    checkedAt_ = GetTickCount64();
    if (gate_ != Gate::Waiting) return;
    KillTimer(video_, kUpdateWait);
    if (failure_.kind != UpdateResult::Nothing || !elsewhere_.empty()) { // no question: the reason or the other one is on show
        gate_ = Gate::None;
        return connectTyped();
    }
    gate_ = Gate::Asking;
    EnableWindow(GetDlgItem(dialog_, IDOK), TRUE);
    say(L"");
}

void App::updateLooked() {
    updater_.join();
    updateDone_ = update_.kind != UpdateResult::Cancelled;
    if (!updateDone_) {
        if (updateUntil_) lookForUpdate(UpdateMoment::Return);
        if (gate_ == Gate::Updating && fetched_) restart(resumeAt_);
        return;
    }
    checkedAt_ = GetTickCount64();
    if (update_.kind == UpdateResult::Ready) {
        newer_ = update_.version;
        fetched_ = true;
        failure_ = {};
    } else if (!fetchedAlready() && update_.kind != UpdateResult::Nothing) {
        failure_ = update_;
        if (!update_.version.empty()) newer_ = update_.version;
    }
    if (gate_ == Gate::Waiting) { // no newer version, or no way to tell
        KillTimer(video_, kUpdateWait);
        gate_ = Gate::None;
        return connectTyped();
    }
    if (gate_ == Gate::Updating && !moving_) {
        if (fetched_) return restart(resumeAt_);
        gate_ = Gate::None;
        EnableWindow(GetDlgItem(dialog_, IDOK), TRUE);
        if (failure_.kind == UpdateResult::Nothing) newer_.clear(); // ask again after the next look
        return say(tr(L"업데이트하지 못했습니다. 접속을 누르면 지금 버전으로 접속합니다.", L"Could not update. Press Connect to go on with this version."));
    }
    if (gate_ == Gate::Asking && failure_.kind != UpdateResult::Nothing) { // no use asking any more
        gate_ = Gate::None;
        return say(tr(L"접속을 누르면 지금 버전으로 접속합니다.", L"Press Connect to go on with this version."));
    }
    showStatus();
}

// The user asked for a session: first see to a new version.
void App::startFromDialog() {
    if (busy_ || gate_ == Gate::Waiting || gate_ == Gate::Updating || gate_ == Gate::Waking) return;
    Address address;
    if (!typedAddress(address)) return say(tr(L"주소를 확인해 주세요.", L"Check the address."));
    if (gate_ == Gate::Asking) { // Connect once more means as it is
        gate_ = Gate::None;
        return connectTyped();
    }
    fetchedAlready();
    switch (beforeConnect(!newer_.empty() && failure_.kind == UpdateResult::Nothing && elsewhere_.empty(), checkedAt_, GetTickCount64())) {
    case BeforeConnect::Connect: return connectTyped();
    case BeforeConnect::Ask:
        gate_ = Gate::Asking;
        return say(L"");
    case BeforeConnect::Look:
        gate_ = Gate::Waiting;
        EnableWindow(GetDlgItem(dialog_, IDOK), FALSE);
        say(tr(L"새 버전을 확인하는 중...", L"Looking for a new version..."));
        SetTimer(video_, kUpdateWait, kUpdateWaitMs, nullptr);
        return lookForUpdate(UpdateMoment::Connect);
    }
}

// The new version comes back to the address, and to nothing else of what was typed.
void App::updateAndConnect() {
    Address address;
    if (!typedAddress(address)) return say(tr(L"주소를 확인해 주세요.", L"Check the address."));
    const std::wstring to = widen(address.full());
    if (fetched_ || fetchedAlready()) return restart(to);
    resumeAt_ = to;
    gate_ = Gate::Updating;
    urgent_ = true;
    EnableWindow(GetDlgItem(dialog_, IDOK), FALSE);
    say(L"");
    lookForUpdate(UpdateMoment::Return);
}

void App::updateOrNot(int button) {
    if (gate_ == Gate::Asking) {
        if (button == kUpdateYes) return updateAndConnect();
        gate_ = Gate::None;
        connectTyped();
        return;
    }
    // Only ever by the user's own press: nothing else brings up Windows' prompt.
    switch (offer()) {
    case UpdateOffer::Restart: if (button == kUpdateYes) restart({}); break;
    case UpdateOffer::OpenOther:
        if (button == kUpdateYes) return openOther();
        elsewhere_.clear(); // keep this one
        showStatus();
        if (!options_.address.empty()) startFromDialog();
        break;
    case UpdateOffer::ElevateOrMove: button == kUpdateYes ? elevate() : moveAndUpdate(); break;
    case UpdateOffer::Elevate: if (button == kUpdateYes) elevate(); break;
    case UpdateOffer::Move: if (button == kUpdateYes) moveAndUpdate(); break;
    default: break;
    }
}

// The same program, started with administrator rights, updates this file where it is. This one stays as it is and,
// if that worked, starts the new file itself, without those rights.
void App::elevate() {
    if (mover_.joinable()) mover_.join();
    gate_ = Gate::Updating;
    moving_ = elevating_ = true;
    updateUntil_ = ULLONG_MAX;
    EnableWindow(GetDlgItem(dialog_, IDOK), FALSE);
    say(L"");
    mover_ = std::thread([this, owner = dialog_] {
        move_ = updateElevated(exe_, owner, [this] { return updateStopped(); });
        PostMessageW(video_, kMoved, 0, 0);
    });
}

void App::openOther() {
    if (newerViewerAt(installed_, running_).empty()) { // it has gone meanwhile
        elsewhere_.clear();
        return showStatus();
    }
    restartExe_ = installed_;
    restart({});
}

// The folder of this viewer cannot be written to, so the new one goes where it can, with a shortcut to it. Nothing
// here is deleted, and nobody is asked for more rights.
void App::moveAndUpdate() {
    if (mover_.joinable()) mover_.join();
    gate_ = Gate::Updating;
    moving_ = true;
    updateUntil_ = ULLONG_MAX;
    EnableWindow(GetDlgItem(dialog_, IDOK), FALSE);
    say(L"");
    mover_ = std::thread([this] {
        move_ = installViewer(installed_, running_, [this] { return updateStopped(); });
        if (move_.kind == UpdateResult::Ready)
            for (const std::wstring& folder : {startMenuFolder(), desktopFolder()})
                if (!folder.empty()) makeShortcut(folder + L"\\" + kShortcutName, installed_);
        PostMessageW(video_, kMoved, 0, 0);
    });
}

void App::moved() {
    mover_.join();
    moving_ = false;
    if (std::exchange(elevating_, false)) {
        if (fetchedAlready()) return restart({}); // the file says so, not only the exit code
        gate_ = Gate::None;
        EnableWindow(GetDlgItem(dialog_, IDOK), TRUE);
        if (move_.kind == UpdateResult::Cancelled) return say(L""); // the user said no: back to what was offered
        if (move_.kind == UpdateResult::Ready) move_.kind = UpdateResult::Failed;
        return say(tr(L"업데이트하지 못했습니다. ", L"Could not update. ") + whyNot(move_));
    }
    if (move_.kind == UpdateResult::Ready) {
        restartExe_ = installed_;
        restartHash_ = move_.sha256;
        return restart({});
    }
    gate_ = Gate::None;
    EnableWindow(GetDlgItem(dialog_, IDOK), TRUE);
    say(tr(L"옮기지 못했습니다. ", L"Could not move. ") + whyNot(move_));
}

// run() starts the new version once everything of this one is put away.
void App::restart(const std::wstring& address) {
    restart_ = address;
    DestroyWindow(video_);
}

void App::connectTyped() {
    Address address;
    if (!typedAddress(address)) {
        EnableWindow(GetDlgItem(dialog_, IDOK), TRUE);
        return say(tr(L"주소를 확인해 주세요.", L"Check the address."));
    }
    if (!client_ || client_->address() != address) {
        client_ = std::make_shared<HostClient>(address);
        protectedKey_.clear();
    }
    auto typed = std::make_shared<Secret>();
    typed->text.resize(300);
    typed->text.resize(GetDlgItemTextW(dialog_, kSecret, typed->text.data(), 300));
    SetDlgItemTextW(dialog_, kSecret, L"");
    retries_ = 0;
    h265Broken_ = false;
    displayId_ = narrow(options_.display);
    const RecentHost* known = recent_.find(address);
    if (known && protectedKey_.empty()) protectedKey_ = known->protectedKey;
    if (std::wstring mark; known && openSecret(address, known->protectedMark, mark)) client_->showDeviceMark(narrow(mark));
    startConnect(std::move(typed), known ? Saved{known->protectedKey, known->protectedCode} : Saved{});
}

// What was saved comes only from startFromDialog: reconnecting by itself must not repeat a code that may be wrong.
void App::startConnect(std::shared_ptr<Secret> typed, Saved saved) {
    busy_ = true;
    gate_ = Gate::None;
    updateUntil_ = 0;
    urgent_ = false;
    say(tr(L"접속하는 중...", L"Connecting..."));
    EnableWindow(GetDlgItem(dialog_, IDOK), FALSE);
    const double localHz = refreshRateOf(video_);
    const bool h265 = options_.h265 && !h265Broken_, h264 = options_.h264;
    later([this, client = client_, typed = std::move(typed), saved = std::move(saved), localHz, h265, h264, wanted = displayId_, fps = options_.fps, settings = settings_, scroll = scroll_]() mutable {
        using R = HostClient::Result;
        auto out = std::make_unique<Outcome>();
        out->result = signIn(*client, typed->text, saved, *out);
        if (out->result == R::Ok && out->status.displays.empty()) { out->result = R::Refused; out->detail = "No display"; }
        if (out->result == R::Ok) {
            const auto& all = out->status.displays;
            for (size_t i = 0; i < all.size(); ++i) if (all[i].primary) out->display = i;
            for (size_t i = 0; i < all.size(); ++i) if (all[i].id == wanted) out->display = i;
            const RemoteDisplay& d = all[out->display];
            auto stream = std::make_unique<Stream>(video_);
            std::string sdp, answer;
            const bool opened = stream->openDevice(&out->detail);
            bool hevc = h265 && out->status.h265 && stream->decodes(Codec::Hevc), avc = h264 && stream->decodes(Codec::H264);
            if (settings.codec == Settings::Video::H265 && hevc) avc = false; // the choice counts only where it is possible
            if (settings.codec == Settings::Video::H264 && avc) hevc = false;
            out->sound = settings.sound;
            stream->enableSound(settings.sound);
            if (settings.actualSize) stream->setActualSize(true, scroll);
            if (!opened || !stream->createOffer(hevc, avc, sdp, &out->detail)) out->result = R::Refused;
            else {
                const int rate = fps ? fps : settings.dataSaver ? kSaverFps : chooseFps(d.refreshRate, localHz, d.width, d.height);
                const std::string json = "{\"sdp\":" + jsonString(sdp) + ",\"displayID\":" + jsonString(d.id) + ",\"fps\":" + std::to_string(rate) +
                                         (settings.dataSaver ? kSaverLimit : "") + (settings.sound ? ",\"audio\":true" : ",\"audio\":false") +
                                         (out->status.speaker && !settings.remoteSpeaker ? ",\"speaker\":false" : "") +
                                         ",\"showCursor\":false,\"clientId\":\"" + clientId_ + "\",\"preferredCodec\":\"" + (hevc ? "H265" : "H264") + "\"}";
                out->result = client->offer(json, out->sessionId, answer, out->detail);
                if (out->result == R::Ok && !stream->connect(answer, &out->detail)) {
                    client->end(out->sessionId);
                    out->result = R::Refused;
                }
                if (out->result == R::Ok) out->stream = std::move(stream);
            }
        }
        if (!PostMessageW(video_, kOutcome, 0, reinterpret_cast<LPARAM>(out.get()))) return;
        out.release();
    });
}

// At once, whatever became of the connection: the code that got a key does not work again.
void App::keepKey(const SignIn& in) {
    if (in.keyRejected) recent_.forgetSecret(client_->address(), std::exchange(protectedKey_, {}));
    if (!in.rejectedCode.empty()) recent_.forgetSecret(client_->address(), in.rejectedCode);
    if (in.protectedKey.empty()) return;
    protectedKey_ = in.protectedKey;
    recent_.remember(client_->address(), in.status.name, protectedKey_, time(nullptr), in.status.lan);
}

void App::finished(std::unique_ptr<Outcome> o) {
    using R = HostClient::Result;
    busy_ = false;
    EnableWindow(GetDlgItem(dialog_, IDOK), TRUE);
    keepKey(*o);
    if (closing_) {
        if (o->stream) { o->stream.reset(); later([client = client_, id = o->sessionId] { client->end(id); }); }
        return;
    }
    if (o->result == R::Ok) {
        streamAddress_ = client_->address();
        stream_ = std::move(o->stream);
        status_ = std::move(o->status);
        sessionId_ = std::move(o->sessionId);
        displayId_ = status_.displays[o->display].id;
        side_ = client_->another();
        soundAsked_ = o->sound;
        speakerStays_ = false;
        sizes_.clear();
        say(L"");
        title();
        if (statsOn_) startStats();
        return;
    }
    if (retries_ > 0 && (o->result == R::Unreachable || o->result == R::Limited)) return ended(Stream::Lost);
    if (undo_) return revert();
    const std::wstring detail = widen(o->detail);
    switch (o->result) {
    case R::NeedCode:
        backToDialog(o->keyRejected ? tr(L"호스트가 이 PC를 더 이상 알지 못합니다. 호스트에 보이는 6자리 코드를 입력해 주세요.",
                                         L"The host no longer knows this PC. Enter the 6-character code shown on the host.")
                                    : tr(L"호스트에 보이는 6자리 코드를 입력해 주세요.", L"Enter the 6-character code shown on the host."), true);
        break;
    case R::NeedPassword: backToDialog(tr(L"호스트의 원격 비밀번호를 입력해 주세요.", L"Enter the host's remote password."), true); break;
    case R::PasswordNotSet: backToDialog(tr(L"호스트에 원격 비밀번호가 아직 없습니다. 호스트에서 먼저 정해 주세요.", L"The host has no remote password yet. Set one there first.")); break;
    case R::Wrong:
        backToDialog(o->rejectedCode.empty() ? tr(L"코드나 비밀번호가 맞지 않습니다. 코드는 한 번 쓰면 바뀌니 호스트에 지금 보이는 것을 입력해 주세요.",
                                                L"The code or password is wrong. A code changes once it is used, so enter the one the host shows now.")
                                             : tr(L"저장된 코드가 맞지 않아 지웠습니다. 호스트에 보이는 새 6자리 코드를 입력해 주세요.",
                                                  L"The saved code is wrong, so it was removed. Enter the new 6-character code shown on the host."), true);
        break;
    case R::Limited: backToDialog(tr(L"시도가 너무 많습니다. 잠시 뒤에 다시 해 주세요. ", L"Too many attempts. Try again later. ") + detail); break;
    case R::Paused:
        backToDialog(tr(L"호스트가 임시 공유 중이라 새 기기를 더할 수 없습니다. 공유가 끝난 뒤 다시 해 주세요.",
                        L"The host is being shared right now and adds no new devices. Try again after that ends."), true);
        break;
    case R::Unreachable: {
        const RecentHost* const known = recent_.find(client_->address());
        backToDialog(tr(L"호스트에 연결할 수 없습니다. ", L"Cannot reach the host. ") + detail +
                     (known && !known->lan.empty() ? tr(L"\n꺼졌거나 잠든 PC라면 깨우기를 눌러 주세요.", L"\nIf the PC is off or asleep, press Wake.") : L""));
        break;
    }
    default: backToDialog(tr(L"호스트가 거절했습니다. ", L"The host refused. ") + detail); break;
    }
}

void App::dropStream() {
    ready_ = false;
    ++connection_;
    side_.reset();
    soundBusy_ = false;
    clipboard_.connect(nullptr, false);
    KillTimer(video_, kPan);
    if (menuOpen_) EndMenu();
    updateCapture();
    input_.setSender(nullptr);
    if (stream_) OutputDebugStringA(("OptiRemote: " + stream_->statistics() + "\n").c_str()); // counts and times only
    stream_.reset();
}

void App::ended(Stream::End why) {
    dropStream();
    sessionId_.clear();
    if (why == Stream::Replaced) return backToDialog(tr(L"다른 곳에서 접속해 이 접속이 끝났습니다.", L"Another connection took over."));
    if (why == Stream::DecoderFailed) {
        if (undo_) return revert();
        if (h265Broken_ || !options_.h264) return backToDialog(tr(L"이 PC에서 영상을 풀 수 없습니다.", L"This PC cannot decode the video."));
        h265Broken_ = true;
    }
    if (++retries_ > kMaxRetries) return backToDialog(tr(L"접속이 끊겼습니다.", L"The connection was lost."));
    title(tr(L"다시 연결하는 중", L"reconnecting"));
    // The host ends the old session itself when the same client id comes back.
    SetTimer(video_, kRetry, UINT(500 << (std::min)(retries_ - 1, 4)), nullptr);
}

void App::backToDialog(const std::wstring& message, bool askSecret) {
    KillTimer(video_, kRetry);
    undo_.reset();
    if (fullscreen_) setFullscreen(false);
    ShowWindow(video_, SW_HIDE);
    shown_ = false;
    gate_ = Gate::None;
    say(message);
    showAddress(client_->address()); // the message is about this one, and so is a code typed now
    if (IsIconic(dialog_)) ShowWindow(dialog_, SW_RESTORE);
    showRecent();
    ShowWindow(dialog_, SW_SHOW);
    SetForegroundWindow(dialog_);
    const bool listed = SendDlgItemMessageW(dialog_, kRecent, LB_GETCURSEL, 0, 0) != LB_ERR;
    SetFocus(GetDlgItem(dialog_, listed && !askSecret ? kRecent : kSecret));
    lookForUpdate(UpdateMoment::Return);
}

void App::setFullscreen(bool on) {
    if (on == fullscreen_) return;
    if (!on) input_.capture(false); // before anything that could fail
    fullscreen_ = on;
    const LONG style = GetWindowLongW(video_, GWL_STYLE);
    if (on) {
        GetWindowPlacement(video_, &placement_);
        MONITORINFO info{sizeof(info)};
        GetMonitorInfoW(MonitorFromWindow(video_, MONITOR_DEFAULTTONEAREST), &info);
        const RECT& r = info.rcMonitor;
        SetWindowLongW(video_, GWL_STYLE, (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(video_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
        hint(tr(L"전체 화면 나가기: Ctrl+Alt+Shift+F    메뉴: Ctrl+Alt+Shift+M", L"Leave full screen: Ctrl+Alt+Shift+F    Menu: Ctrl+Alt+Shift+M"));
    } else {
        SetWindowLongW(video_, GWL_STYLE, (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(video_, &placement_);
        SetWindowPos(video_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
        endHint();
    }
    updateCapture();
}

// The only place that turns the hook on. Everything it depends on is asked again each time.
void App::updateCapture() {
    if (away_ && onOwnDesktop()) {
        away_ = false;
        if (GetForegroundWindow() == video_) input_.focusChanged(true);
    }
    const bool front = ready_ && !away_ && IsWindowVisible(video_) && !IsIconic(video_) && GetForegroundWindow() == video_;
    clipboard_.setFront(front, GetTickCount64()); // first: a paste must not get ahead of it
    input_.capture(fullscreen_ && front && !menuOpen_ && onOwnDesktop());
}

void CALLBACK App::desktopSwitched(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
    app_->away_ = true;
    app_->input_.focusChanged(false);
    app_->updateCapture();
}

MenuState App::menuState() const {
    MenuState s;
    s.settings = settings_;
    s.connected = ready_;
    s.fullscreen = fullscreen_;
    s.stats = statsOn_;
    if (stream_) s.sound = stream_->sound();
    s.speaker = status_.speaker && !speakerStays_;
    s.clipboardRefused = clipboard_.refused();
    s.h265 = options_.h265 && !h265Broken_ && status_.h265 && (!stream_ || stream_->decodes(Codec::Hevc));
    s.h264 = options_.h264 && (!stream_ || stream_->decodes(Codec::H264));
    for (size_t i = 0; i < status_.displays.size(); ++i) {
        const RemoteDisplay& d = status_.displays[i];
        s.displays.push_back(widen(d.name) + L" (" + std::to_wstring(d.width) + L"x" + std::to_wstring(d.height) + L")");
        if (d.id == displayId_) {
            s.display = i;
            s.size = {d.width, d.height};
            s.canRestore = d.canRestore;
            s.isVirtual = d.isVirtual;
        }
        s.canRemove |= d.isVirtual;
    }
    s.canRemove &= status_.virtualDisplays;
    s.canAdd = status_.virtualDisplays && !s.canRemove; // the host has one at most
    s.resizable = status_.displayModes;
    s.here = screenSize(video_);
    s.sizes = sizes_;
    s.changing = displaysBusy_ || !ready_;
    return s;
}

void App::openMenu() {
    if (menuOpen_ || !shown_) return;
    menuOpen_ = true;
    updateCapture(); // the menu needs the keyboard
    input_.releaseAll();
    POINT at{};
    RECT client{};
    GetClientRect(video_, &client);
    if (!GetCursorPos(&at) || !ScreenToClient(video_, &at) || !PtInRect(&client, at)) at = {client.right / 2, client.bottom / 2};
    ClientToScreen(video_, &at);
    const HMENU menu = CreatePopupMenu();
    fillMenu(menu, menuState(), tr);
    const UINT chosen = UINT(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, 0, video_, nullptr));
    DestroyMenu(menu);
    menuOpen_ = false;
    input_.menuClosed();
    updateCapture();
    if (chosen) command(chosen);
}

void App::command(UINT id) {
    const Before before{settings_, displayId_};
    Settings& s = settings_;
    if (id == kMenuFullscreen) return setFullscreen(!fullscreen_);
    if (id == kMenuStats) return toggleStats();
    if (id == kMenuAttention) { input_.releaseAll(); if (stream_) stream_->secureAttention(); return; }
    if (id == kMenuDisconnect) { PostMessageW(video_, WM_CLOSE, 0, 0); return; }
    if (id == kMenuSizeHere) return resizeDisplay(screenSize(video_));
    if (id == kMenuSizeBefore) return resizeDisplay({});
    if (id == kMenuAddDisplay) return addDisplay();
    if (id == kMenuRemoveDisplay) return removeDisplay();
    if (id >= kMenuSize) {
        if (const size_t i = (id - kMenuSize) / 0x10; i < sizes_.size()) resizeDisplay(sizes_[i]);
        return;
    }
    if (id == kMenuSound) s.sound = !s.sound;
    else if (id == kMenuRemoteSpeaker) s.remoteSpeaker = !s.remoteSpeaker;
    else if (id == kMenuClipboard) s.clipboard = !s.clipboard;
    else if (id == kMenuBest || id == kMenuSaver) s.dataSaver = id == kMenuSaver;
    else if (id == kMenuCodecAuto) s.codec = Settings::Video::Auto;
    else if (id == kMenuH265) s.codec = Settings::Video::H265;
    else if (id == kMenuH264) s.codec = Settings::Video::H264;
    else if (id == kMenuFit || id == kMenuActual) s.actualSize = id == kMenuActual;
    else if (const size_t i = (id - kMenuDisplay) / 0x10; id >= kMenuDisplay && i < status_.displays.size()) displayId_ = status_.displays[i].id;
    if (s == before.settings && displayId_ == before.display) return;
    if (s != before.settings) saveSettings(settingsFile_, s);

    if (s.codec != before.settings.codec || displayId_ != before.display) return reconnect(before);
    if (s.dataSaver != before.settings.dataSaver) changeMode();
    if (s.remoteSpeaker != before.settings.remoteSpeaker) changeSpeaker();
    if (s.clipboard != before.settings.clipboard) {
        clipboard_.setOn(s.clipboard);
        if (!s.clipboard) input_.refusePaste(false);
    }
    if (s.actualSize != before.settings.actualSize && stream_) stream_->setActualSize(s.actualSize, scroll_);
    if (s.sound != before.settings.sound && stream_) {
        stream_->setSound(s.sound);
        negotiateSound();
    }
}

// The same client id, so the host ends the old session. While that is under way already, only the next one can differ.
void App::reconnect(const Before& before) {
    if (busy_ || !stream_) return;
    undo_ = before;
    dropStream();
    startConnect();
}

void App::revert() {
    settings_ = undo_->settings;
    displayId_ = undo_->display;
    undo_.reset();
    saveSettings(settingsFile_, settings_);
    hint(tr(L"바꾸지 못해 이전 설정으로 돌아갑니다", L"That did not work. Going back to the previous setting"));
    startConnect();
}

void App::toWindow(HWND window, std::function<void()> work) {
    auto* message = new std::function<void()>(std::move(work));
    if (!PostMessageW(window, kRun, 0, reinterpret_cast<LPARAM>(message))) delete message;
}

// done runs on the window's thread, unless the connection is another one by then.
void App::ask(std::function<int(HostClient&, const std::string&)> request, std::function<void(bool)> done) {
    if (!side_) return;
    requests_.run([this, host = side_, id = sessionId_, connection = connection_.load(), request = std::move(request), done = std::move(done)] {
        if (connection != connection_) return;
        const int status = request(*host, id);
        toWindow(video_, [this, connection, status, done] { if (connection == connection_) done(status >= 200 && status < 300); });
    });
}

// So that the host stops sending sound that nobody hears, without touching the video.
void App::negotiateSound() {
    const bool on = settings_.sound;
    std::string sdp;
    if (!stream_ || !ready_ || soundBusy_ || on == soundAsked_ || !stream_->offerSound(on, sdp)) return;
    soundBusy_ = true;
    auto answer = std::make_shared<std::string>();
    ask([sdp = std::move(sdp), answer](HostClient& host, const std::string& id) { return host.offerSound(id, sdp, *answer); },
        [this, on, answer](bool ok) {
            soundBusy_ = false;
            soundAsked_ = on; // not again and again if it does not work
            if (!ok || !stream_->acceptSound(*answer)) {
                if (on) hint(tr(L"원격 PC의 소리를 받지 못했습니다", L"Could not get the remote PC's sound"));
                return;
            }
            negotiateSound(); // it may have been switched again meanwhile
        });
}

void App::changeMode() {
    const bool saver = settings_.dataSaver;
    int rate = kSaverFps;
    for (const RemoteDisplay& d : status_.displays)
        if (d.id == displayId_ && !saver) rate = options_.fps ? options_.fps : chooseFps(d.refreshRate, refreshRateOf(video_), d.width, d.height);
    const std::string json = "{\"fps\":" + std::to_string(rate) + ",\"updateBitrate\":true" + (saver ? kSaverLimit : "") + "}";
    ask([json](HostClient& host, const std::string& id) { return host.changeStream(id, json); }, [this, saver](bool ok) {
        if (ok || settings_.dataSaver != saver) return;
        settings_.dataSaver = !saver;
        saveSettings(settingsFile_, settings_);
        hint(tr(L"원격 PC에서 화면 모드를 바꾸지 못했습니다", L"The remote PC could not change the display mode"));
    });
}

void App::changeSpeaker() {
    const bool on = settings_.remoteSpeaker;
    ask([on](HostClient& host, const std::string& id) { return host.setSpeaker(id, on); }, [this, on](bool ok) {
        if (ok || settings_.remoteSpeaker != on) return;
        settings_.remoteSpeaker = !on;
        saveSettings(settingsFile_, settings_);
        hint(tr(L"원격 PC의 스피커 설정을 바꾸지 못했습니다", L"Could not change the remote PC's speakers"));
    });
}

bool App::confirm(const std::wstring& question) {
    if (menuOpen_) return false;
    menuOpen_ = true;
    updateCapture(); // the question needs the keyboard, as the menu does
    input_.releaseAll();
    const bool yes = MessageBoxW(video_, question.c_str(), L"OptiRemote", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
    menuOpen_ = false;
    input_.menuClosed();
    updateCapture();
    return yes && ready_;
}

// This can take the host minutes, if it has a driver to fetch. Nobody waits for the thread: when the viewer is closed
// meanwhile, the host finishes alone. The connection may be another one when done is called, or none.
void App::changeDisplays(std::function<int(HostClient&, const std::string&)> request, std::function<void(int)> done) {
    if (displaysBusy_ || busy_ || !ready_) return;
    displaysBusy_ = true;
    std::thread([this, window = video_, host = std::shared_ptr<HostClient>(client_->another(300000)), id = sessionId_, request = std::move(request), done = std::move(done)] {
        const int status = request(*host, id);
        toWindow(window, [this, host, status, done] {
            displaysBusy_ = false;
            if (!closing_ && client_->address() == host->address()) done(status);
        });
    }).detach();
}

void App::resizeDisplay(HostClient::Size size) {
    auto now = std::make_shared<RemoteDisplay>();
    auto again = std::make_shared<bool>(false);
    changeDisplays([size, now, again, display = displayId_](HostClient& host, const std::string& session) { return host.resizeDisplay(display, session, size, *now, *again); },
                   [this, now, again, display = displayId_](int status) {
        if (status != 200)
            return hint(status == 400 || status == 422 ? tr(L"원격 화면이 그 해상도를 지원하지 않습니다", L"The remote display does not support that resolution")
                                                       : tr(L"원격 화면의 해상도를 바꾸지 못했습니다", L"Could not change the remote resolution"));
        for (RemoteDisplay& d : status_.displays) if (d.id == display) d = *now;
        if (displayId_ != display) return;
        if (*again) return showDisplay(now->id);
        displayId_ = now->id;
        changeMode(); // the frame rate may be another one at this size
    });
}

void App::addDisplay() {
    std::wstring question = tr(L"원격 PC에 가상 디스플레이를 추가할까요?\n\n원격 PC의 화면 배치가 바뀌고, 이 창은 추가한 화면으로 옮겨 갑니다.",
                               L"Add a virtual display to the remote PC?\n\nThe arrangement of its displays changes, and this window goes to the new one.");
    if (!status_.virtualDriver)
        question += tr(L"\n\n원격 PC에 드라이버가 없어 내려받아 설치합니다. 몇 분 걸릴 수 있습니다.",
                       L"\n\nThe remote PC has no driver for it, so it downloads and installs one. That may take minutes.");
    if (!confirm(question)) return;
    auto added = std::make_shared<RemoteDisplay>();
    hint(tr(L"가상 디스플레이를 추가하는 중입니다", L"Adding a virtual display"));
    changeDisplays([added, size = screenSize(video_)](HostClient& host, const std::string&) { return host.addVirtualDisplay(size, *added); }, [this, added](int status) {
        if (status == 200) return showDisplay(added->id);
        hint(status == 412 ? tr(L"원격 PC의 OptiRemote 창에서 가상 디스플레이를 먼저 설치해 주세요", L"Install the virtual display in the remote PC's OptiRemote window first")
                           : tr(L"가상 디스플레이를 추가하지 못했습니다", L"Could not add a virtual display"));
    });
}

void App::removeDisplay() {
    std::string id;
    for (const RemoteDisplay& d : status_.displays) if (d.isVirtual) id = d.id;
    if (id.empty() || !confirm(tr(L"원격 PC의 가상 디스플레이를 제거할까요?\n\n그 화면에 있던 창은 다른 화면으로 옮겨집니다.",
                                  L"Remove the remote PC's virtual display?\n\nThe windows on it move to another display."))) return;
    changeDisplays([id](HostClient& host, const std::string&) { return host.removeVirtualDisplay(id); }, [this, id](int status) {
        if (status < 200 || status >= 300) return hint(tr(L"가상 디스플레이를 제거하지 못했습니다", L"Could not remove the virtual display"));
        if (displayId_ == id) showDisplay({}); // the main one
        else lookAtDisplays();
    });
}

// If the connection has just been lost, the next one shows it.
void App::showDisplay(const std::string& id) {
    const Before before{settings_, displayId_};
    displayId_ = id;
    reconnect(before);
}

void App::lookAtDisplays() {
    auto status = std::make_shared<RemoteStatus>();
    ask([status](HostClient& host, const std::string&) { std::string detail; return host.status(*status, detail) == HostClient::Result::Ok ? 200 : 0; }, [this, status](bool ok) {
        if (ok) status_.displays = std::move(status->displays);
        lookAtSizes();
    });
}

void App::lookAtSizes() {
    if (!status_.displayModes) return;
    auto sizes = std::make_shared<std::vector<HostClient::Size>>();
    ask([sizes, display = displayId_](HostClient& host, const std::string&) { return host.displaySizes(display, *sizes); }, [this, sizes](bool) { sizes_ = std::move(*sizes); });
}

void App::clipboardSent(ClipboardLink::Problem problem) {
    using P = ClipboardLink::Problem;
    const bool late = GetTickCount64() - clipboardSince_ > 5000; // whoever pressed the keys has moved on
    const bool waited = input_.pastes(problem == P::None && !late);
    clipboardProblem_ = problem;
    if (problem == P::None) {
        if (waited && late) hint(tr(L"클립보드가 늦게 도착했습니다. 다시 붙여 넣어 주세요", L"The clipboard arrived late. Paste once more"));
        return;
    }
    if (waited || problem == P::TooLarge || problem == P::Refused) clipboardHint();
    // Otherwise the next paste would insert what was copied before that.
    input_.refusePaste(problem == P::Failed || (problem != P::Refused && !waited));
}

void App::clipboardHint() {
    using P = ClipboardLink::Problem;
    hint(clipboardProblem_ == P::Refused ? tr(L"원격 PC가 클립보드 공유를 막았습니다", L"The remote PC does not allow sharing the clipboard")
         : clipboardProblem_ == P::Failed ? tr(L"클립보드를 보내지 못했습니다. 다시 붙여 넣어 주세요", L"The clipboard was not sent. Paste once more")
         : clipboardProblem_ == P::TooLarge ? tr(L"복사한 글이 2MB를 넘어 보내지 않았습니다", L"Not sent: more than 2 MB of text was copied")
         : tr(L"보낼 수 없는 복사본입니다. 다시 누르면 원격 PC의 것을 붙여 넣습니다", L"That copy is not sent. Press again to paste the remote PC's own"));
}

// While the pointer rests near an edge that hides more of the picture. Input goes by where the picture is on the screen.
void App::pan() {
    POINT at{};
    RECT client{};
    GetClientRect(video_, &client);
    const RECT r = stream_ ? stream_->videoRect() : RECT{};
    if (!settings_.actualSize || !ready_ || menuOpen_ || r.right <= r.left || GetForegroundWindow() != video_ || !GetCursorPos(&at) || !ScreenToClient(video_, &at)) {
        KillTimer(video_, kPan);
        return;
    }
    const int band = MulDiv(48, int(GetDpiForWindow(video_)), 96), width = r.right - r.left, height = r.bottom - r.top;
    const bool inside = PtInRect(&client, at) != FALSE;
    const POINT to{std::clamp(scroll_.x + (inside ? scrollStep(at.x, client.right, band) : 0), 0L, LONG(scrollLimit(width, client.right))),
                   std::clamp(scroll_.y + (inside ? scrollStep(at.y, client.bottom, band) : 0), 0L, LONG(scrollLimit(height, client.bottom)))};
    if (inside) input_.mouseMove(at.x, at.y, r);
    if (to.x != scroll_.x || to.y != scroll_.y) {
        scroll_ = to;
        stream_->setActualSize(true, scroll_);
        SetTimer(video_, kPan, 15, nullptr);
    } else if (r.left == placedAt(width, client.right, scroll_.x) && r.top == placedAt(height, client.bottom, scroll_.y)) {
        KillTimer(video_, kPan); // and what is on the screen has caught up
    }
}

LRESULT App::dialogMessage(UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) startFromDialog();
        else if (LOWORD(w) == IDCANCEL && gate_ == Gate::Waking) stopWaking();
        else if (LOWORD(w) == IDCANCEL) DestroyWindow(video_);
        else if (LOWORD(w) == kRemove) removeRecent();
        else if (LOWORD(w) == kWake) wake();
        else if (LOWORD(w) == kUpdateYes || LOWORD(w) == kUpdateNo) updateOrNot(LOWORD(w));
        else if (w == MAKEWPARAM(kAddress, EN_CHANGE)) {
            matchRecent();
            if (gate_ == Gate::Asking) { gate_ = Gate::None; showStatus(); } // the question was about another one
        }
        else if (w == MAKEWPARAM(kRecent, LBN_SELCHANGE)) pickRecent(int(SendDlgItemMessageW(dialog_, kRecent, LB_GETCURSEL, 0, 0)));
        else if (w == MAKEWPARAM(kRecent, LBN_DBLCLK)) startFromDialog();
        return 0;
    case WM_VKEYTOITEM: // a key pressed in the list
        if (LOWORD(w) != VK_DELETE) return -1;
        PostMessageW(dialog_, WM_COMMAND, kRemove, 0);
        return -2;
    case WM_CTLCOLORSTATIC: SetBkMode(HDC(w), TRANSPARENT); return LRESULT(GetSysColorBrush(COLOR_BTNFACE));
    case WM_DPICHANGED: layoutDialog(); return 0;
    case WM_CLOSE: DestroyWindow(video_); return 0;
    }
    return DefWindowProcW(dialog_, m, w, l);
}

LRESULT App::videoMessage(UINT m, WPARAM w, LPARAM l) {
    const bool ours = stream_ && l == reinterpret_cast<LPARAM>(stream_.get());
    auto button = [&](int which, bool down) {
        input_.mouseButton(which, down, GET_X_LPARAM(l), GET_Y_LPARAM(l), stream_ ? stream_->videoRect() : RECT{});
        if (down) SetCapture(video_);
        else if (!input_.anyButton()) ReleaseCapture();
    };
    switch (m) {
    case kOutcome: finished(std::unique_ptr<Outcome>(reinterpret_cast<Outcome*>(l))); return 0;
    case kUpdateLooked: updateLooked(); return 0;
    case kUpdateFound: updateFound(); return 0;
    case kMoved: moved(); return 0;
    case kRun: (*std::unique_ptr<std::function<void()>>(reinterpret_cast<std::function<void()>*>(l)))(); return 0;
    case Stream::kReady: {
        if (!ours) return 0;
        const bool first = !shown_;
        ready_ = true;
        retries_ = 0;
        cursorDrawn_ = false;
        if (first) {
            shown_ = true;
            ShowWindow(dialog_, SW_HIDE);
            ShowWindow(video_, SW_SHOW);
            SetForegroundWindow(video_);
            if (options_.fullscreen) setFullscreen(true);
        }
        title();
        undo_.reset();
        input_.setSender(stream_.get());
        clipboard_.connect(std::make_shared<HostClipboard>(client_->another()), first);
        updateCapture();
        stream_->setSound(settings_.sound); // it may have been switched while connecting
        negotiateSound();
        lookAtSizes();
        if (first && client_->address() == streamAddress_) {
            recent_.remember(streamAddress_, status_.name, protectedKey_, time(nullptr), status_.lan);
            if (const std::string& mark = client_->deviceMark(); !mark.empty()) recent_.keepMark(streamAddress_, protectSecret(streamAddress_, widen(mark)));
        }
        return 0;
    }
    case Stream::kEnded: if (ours) ended(Stream::End(w)); return 0;
    case Stream::kCursor: if (ours) { cursor_ = w ? LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(w)) : nullptr; PostMessageW(video_, WM_SETCURSOR, WPARAM(video_), MAKELPARAM(HTCLIENT, 0)); } return 0;
    case Stream::kCursorDrawn: if (ours) cursorDrawn_ = w != 0; return 0;
    case Stream::kNoAttention: if (ours) hint(tr(L"원격 PC에서 Ctrl+Alt+Del을 실행하지 못했습니다", L"The remote PC could not do Ctrl+Alt+Del")); return 0;
    case Stream::kSpeakerStays:
        if (!ours) return 0;
        speakerStays_ = true;
        hint(tr(L"이 원격 PC는 스피커를 조용하게 할 수 없어 그대로 둡니다", L"This remote PC cannot silence its speakers, so they stay as they are"));
        return 0;
    case Stream::kDisplays: if (ours) lookAtDisplays(); return 0;
    case Stream::kClipboard:
        if (!ours) return 0;
        if (!w) clipboard_.remoteChanged(std::nullopt, GetTickCount64());
        else if (std::string text = stream_->takeClipboard(); !text.empty()) clipboard_.remoteChanged(std::move(text), GetTickCount64());
        return 0;
    case WM_CLIPBOARDUPDATE: clipboard_.localChanged(); return 0;
    case Input::kOpenMenu: openMenu(); return 0;
    case Input::kPasteRefused:
        clipboardHint();
        clipboard_.localChanged(); // tries again if it only failed
        return 0;
    case Input::kToggleFullscreen: setFullscreen(!fullscreen_); return 0;
    case Input::kToggleStats: toggleStats(); return 0;

    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP: case WM_CHAR: case WM_SYSCHAR: case WM_DEADCHAR: case WM_SYSDEADCHAR:
        if (input_.keyMessage(m, w, l)) return 0;
        break;
    case WM_MOUSEMOVE:
        if (stream_) input_.mouseMove(GET_X_LPARAM(l), GET_Y_LPARAM(l), stream_->videoRect());
        if (settings_.actualSize) pan();
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: button(0, m == WM_LBUTTONDOWN); return 0;
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: button(1, m == WM_MBUTTONDOWN); return 0;
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: button(2, m == WM_RBUTTONDOWN); return 0;
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: button(GET_XBUTTON_WPARAM(w) == XBUTTON2 ? 4 : 3, m == WM_XBUTTONDOWN); return TRUE;
    case WM_MOUSEWHEEL: input_.mouseWheel(0, GET_WHEEL_DELTA_WPARAM(w)); return 0;
    case WM_MOUSEHWHEEL: input_.mouseWheel(GET_WHEEL_DELTA_WPARAM(w), 0); return TRUE;
    case WM_SETCURSOR:
        if (LOWORD(l) != HTCLIENT) break;
        SetCursor(!ready_ ? LoadCursorW(nullptr, IDC_WAIT) : cursorDrawn_ ? nullptr : cursor_);
        return TRUE;

    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) input_.focusChanged(false);
        else input_.focusChanged(true);
        updateCapture();
        clipboard_.setFront(LOWORD(w) != WA_INACTIVE && ready_, GetTickCount64()); // Windows may not name the new window yet
        return 0;
    case WM_INITMENU:
        if (HMENU(w) != GetSystemMenu(video_, FALSE)) break;
        while (DeleteMenu(sessionMenu_, 0, MF_BYPOSITION)) {}
        fillMenu(sessionMenu_, menuState(), tr);
        break;
    case WM_EXITMENULOOP: input_.menuClosed(); break;
    case WM_SYSCOMMAND:
        if ((w & 0xFFF0) >= kMenuFullscreen && (w & 0xFFF0) < kMenuEnd) { command(UINT(w & 0xFFF0)); return 0; }
        if ((w & 0xFFF0) == SC_KEYMENU && l != L' ') return 0;
        break;
    case WM_SIZE:
        if (stream_) {
            stream_->resized();
            if (statsOn_) drawStats(); // there may be room for more now, or for less
        }
        return 0;
    case WM_DPICHANGED: {
        const RECT& r = *reinterpret_cast<const RECT*>(l);
        if (!fullscreen_) SetWindowPos(video_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_DISPLAYCHANGE:
        if (fullscreen_) { // the monitor may have a new size, or be gone
            MONITORINFO info{sizeof(info)};
            GetMonitorInfoW(MonitorFromWindow(video_, MONITOR_DEFAULTTONEAREST), &info);
            const RECT& r = info.rcMonitor;
            SetWindowPos(video_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
            if (stream_) stream_->resized(); // it may have been turned without changing its size
        }
        break;
    case WM_TIMER:
        if (w == kTick) { updateCapture(); if (hint_) drawHint(); }
        else if (w == kRetry) {
            KillTimer(video_, kRetry);
            lookForUpdate(UpdateMoment::Reconnect); // never does: a session comes first
            if (!busy_) startConnect();
        }
        else if (w == kUpdateWait) { // no answer in time
            KillTimer(video_, kUpdateWait);
            if (gate_ != Gate::Waiting) return 0;
            gate_ = Gate::None;
            checkedAt_ = GetTickCount64(); // or every session would wait while there is no answer
            connectTyped();
        }
        else if (w == kHint) endHint();
        else if (w == kPan) pan();
        else if (w == kStats && stream_) {
            StatsSample now = stream_->sample();
            statsRates_ = statsRates(statsBefore_, now);
            statsBefore_ = std::move(now);
            drawStats();
        }
        return 0;
    case WM_ERASEBKGND:
        if (!stream_ || !stream_->videoRect().right) FillRect(HDC(w), [&] { static RECT r; GetClientRect(video_, &r); return &r; }(), HBRUSH(GetStockObject(BLACK_BRUSH)));
        return 1;
    case WM_CLOSE:
        if ((!options_.address.empty() && !options_.resume) || busy_) { DestroyWindow(video_); return 0; }
        dropStream();
        later([client = client_, id = std::exchange(sessionId_, {})] { client->end(id); });
        backToDialog(L"");
        return 0;
    case WM_DESTROY:
        closing_ = true;
        if (stopWaking_) *stopWaking_ = true;
        dropStream();
        ShowWindow(dialog_, SW_HIDE);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(video_, m, w, l);
}

int App::run() {
    app_ = this;
    if (!createWindows()) return 1;
    // Right after a restart the old program may still be running from the file it left, so give it a moment.
    bool replaced = removeReplacedViewer(exe_);
    // In a closed folder only an update with more rights can delete it, so there is nothing to wait for.
    for (int i = 0; !replaced && !elevatable_ && i < 20 && hasReplacedViewer(exe_); ++i) {
        Sleep(50);
        replaced = removeReplacedViewer(exe_);
    }
    if (replaced) say(widen(tv::update::fileVersion(exe_)) + tr(L" 버전으로 업데이트했습니다.", L" is installed now."));
    if (options_.moved) {
        const bool linked = GetFileAttributesW((startMenuFolder() + L"\\" + kShortcutName).c_str()) != INVALID_FILE_ATTRIBUTES;
        say(widen(running_) + tr(L" 버전을 내 폴더에 두었습니다. 앞으로는 ", L" is now in your folder. From now on use ") +
            (linked ? tr(L"시작 메뉴나 바탕 화면의 OptiRemote를 쓰세요.", L"OptiRemote in the Start menu or on the desktop.") : exe_) +
            tr(L" 예전 파일은 지우지 않았습니다.", L" The old file was not deleted."));
    }
    if (!installed_.empty() && _wcsicmp(installed_.c_str(), exe_.c_str()) != 0) elsewhere_ = newerViewerAt(installed_, running_);
    if (!elsewhere_.empty()) showStatus();
    ShowWindow(dialog_, SW_SHOW);
    if (!options_.address.empty() && elsewhere_.empty()) startFromDialog(); // with another one on offer, that question first
    else {
        SetFocus(GetDlgItem(dialog_, recent_.list().empty() ? kAddress : kRecent));
        lookForUpdate(UpdateMoment::Start);
    }
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(dialog_, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (worker_.joinable()) worker_.join();
    while (PeekMessageW(&m, nullptr, kOutcome, kOutcome, PM_REMOVE)) { // a connection that came through while closing
        std::unique_ptr<Outcome> late(reinterpret_cast<Outcome*>(m.lParam));
        keepKey(*late);
        if (sessionId_.empty()) sessionId_ = late->sessionId;
    }
    if (client_) client_->end(sessionId_);
    if (mover_.joinable()) { // closed while moving: stop that
        updateUntil_ = 0;
        mover_.join();
    }
    // Whoever always connects at once and then closes the window gets updates too: now it is in nobody's way.
    updateUntil_ = GetTickCount64() + 20000;
    if (updater_.joinable()) {
        updater_.join();
        updateDone_ = update_.kind != UpdateResult::Cancelled;
    }
    if (restart_) {
        const std::wstring& target = restartExe_.empty() ? exe_ : restartExe_;
        std::wstring command = restartCommand(target, *restart_, !options_.address.empty() && !options_.resume, !restartHash_.empty());
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        // Another file than our own is checked once more, and cannot be changed until it runs.
        tv::update::LockedFile program;
        if ((!restartExe_.empty() && !holdViewer(target, restartHash_, program)) ||
            !CreateProcessW(target.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            MessageBoxW(nullptr, tr(L"다시 시작하지 못했습니다. 프로그램을 직접 실행해 주세요.", L"Could not restart. Start the program yourself."), L"OptiRemote", MB_OK | MB_ICONWARNING);
            return 1;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 0;
    }
    if (!updateDone_ && !fetched_) updateViewer(exe_, [this] { return updateStopped(); });
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    const bool apply = arguments && isApplyCommand(count, arguments);
    LocalFree(arguments);
    if (apply) { // no window, nothing from whoever started us: see updateElevated
        SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
        SetDllDirectoryW(L"");
        return int(applyUpdate(ownPath()));
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);
    App app(readOptions());
    return app.run();
}
