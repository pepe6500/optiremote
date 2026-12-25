// The owner's side of a temporary share, in a process of its own (TailRemote.exe --share):
// choosing the time, the code with its link and QR, the question before control, and the bar
// that stays on top while a guest is in control. The host only keeps the share open while this
// window keeps reporting in, so nobody is ever in control without the bar on this PC's screen.
#include "PanelState.h"

namespace panel_ui {
namespace {

using tv::i18n::Key;

constexpr wchar_t kShareClass[] = L"OptiRemote.Share";
constexpr wchar_t kAskClass[] = L"OptiRemote.ShareAsk";
constexpr wchar_t kBarClass[] = L"OptiRemote.ShareBar";
constexpr UINT replied = WM_APP + 1, comeForward = WM_APP + 2;
constexpr UINT_PTR kTick = 1, kCopied = 2;
constexpr int kMainW = 380, kAskW = 420, kPad = 20;
constexpr ULONGLONG kPollMs = 1000;
// A click or key that was meant for something else cannot allow a guest.
constexpr ULONGLONG kAllowAfterMs = 1500, kKeysAfterMs = 700;
// The host gives up on this window after 10 seconds, so by then the share is over there too.
constexpr ULONGLONG kLostAfterMs = 10000;

enum Id {
    Minutes15 = 101, Minutes30, Minutes60, Primary, Secondary, Address, Allow, Deny, EndBar,
};
enum class Role : DWORD_PTR { Title = 1, Line, Body, Small, Warn, Code, Qr, Button, Primary, Choice, Danger };
enum class View { Pick, DirectOff, Code, Asked, Sharing, Ended };
enum class Call { Create, Poll, Decide };

struct Reply {
    Call call = Call::Poll;
    std::string window;
    uint32_t status = 0; // 0: the host did not answer
    tv::JsonDoc doc;
};

struct Link {
    std::wstring label, url;
    bool internet = false; // opens from anywhere, the others only at home
};

struct ShareUi {
    HWND main = nullptr, ask = nullptr, bar = nullptr;
    HWND body, code, qrBox, address, addressHint, pickLabel, minutes[3], left, note, primary, secondary;
    HWND askTitle, askName, askInfo, askNote, askLeft, allow, deny;
    HWND barText, barEnd;
    View view = View::Pick;
    int chosenMinutes = 30;
    std::string window, request, end;
    std::wstring guest;
    std::vector<Link> links;
    size_t link = 0;
    std::optional<QrCode> qr;
    ULONGLONG endsAt = 0, askShownAt = 0, keysFrom = 0, polledAt = 0, heardAt = 0;
    bool creating = false, polling = false, deciding = false, copied = false, connected = false, failed = false;
};
ShareUi ui;

Role roleOf(HWND h) { return static_cast<Role>(GetWindowLongPtrW(h, GWLP_USERDATA)); }

IDWriteTextFormat *formatOf(Role role) {
    switch (role) {
    case Role::Title: return theme.fmtHost.Get();
    case Role::Small: return theme.fmtSmall.Get();
    case Role::Code: return theme.fmtCode.Get();
    case Role::Line:
    case Role::Button:
    case Role::Primary:
    case Role::Choice:
    case Role::Danger: return theme.fmtSemiBold.Get();
    default: return theme.fmtRegular.Get();
    }
}

ComPtr<IDWriteTextLayout> wrapped(const std::wstring &text, IDWriteTextFormat *fmt, float w) {
    ComPtr<IDWriteTextLayout> out;
    if (!fmt || FAILED(theme.dwFactory->CreateTextLayout(text.c_str(), UINT32(text.size()), fmt, w, 4000.0f, &out)))
        return nullptr;
    out->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    return out;
}

void useDpiOf(HWND w) {
    const int now = int(GetDpiForWindow(w));
    if (now >= 96 && now != theme.dpi) {
        theme.dpi = now;
        initThemeFonts();
    }
}

template <class Draw> void paintBuffered(HWND w, Draw draw) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(w, &ps);
    RECT r{};
    GetClientRect(w, &r);
    const int cw = std::max(1L, r.right), ch = std::max(1L, r.bottom);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, cw, ch);
    auto old = SelectObject(mem, bmp);
    ensureD2D();
    if (theme.d2dRT) {
        const RECT all{0, 0, cw, ch};
        theme.d2dRT->BindDC(mem, &all);
        theme.d2dRT->BeginDraw();
        theme.d2dRT->SetTransform(D2D1::Matrix3x2F::Identity());
        theme.d2dRT->Clear(d2dColor(theme.card));
        draw(float(cw), float(ch));
        theme.d2dRT->EndDraw();
    }
    BitBlt(dc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w, &ps);
}

void drawQr(float w, float h) {
    if (!ui.qr) return;
    const int n = ui.qr->getSize();
    if (n <= 0) return;
    fillRoundRect(0, 0, w, h, pxf(10), RGB(255, 255, 255), theme.line, 1.0f);
    // Whole pixels per module and four modules of white around it, so phones read it at a distance.
    const float module = std::floor(std::min(w, h) / float(n + 8));
    const float x0 = std::floor((w - module * float(n)) / 2), y0 = std::floor((h - module * float(n)) / 2);
    auto ink = makeBrush(RGB(18, 20, 24));
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x)
            if (ui.qr->getModule(x, y))
                theme.d2dRT->FillRectangle(D2D1::RectF(x0 + float(x) * module, y0 + float(y) * module,
                                                       x0 + float(x + 1) * module, y0 + float(y + 1) * module), ink.Get());
}

void paintPart(HWND h) {
    const Role role = roleOf(h);
    paintBuffered(h, [&](float w, float ht) {
        const std::wstring text = getText(h);
        const bool hot = h == hotButton, on = IsWindowEnabled(h) != FALSE;
        const bool pressed = (SendMessageW(h, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0;
        COLORREF color = theme.ink;
        switch (role) {
        case Role::Qr:
            drawQr(w, ht);
            return;
        case Role::Code:
            fillRoundRect(0, 0, w, ht, pxf(10), theme.tint, theme.line, 0.0f, 0.0f);
            drawText(text, theme.fmtCode.Get(), 0, 0, w, ht, theme.ink, DWRITE_TEXT_ALIGNMENT_CENTER);
            return;
        case Role::Line:
            drawText(text, formatOf(role), 0, 0, w, ht, theme.ink);
            return;
        case Role::Title:
        case Role::Body:
        case Role::Small:
        case Role::Warn: {
            color = role == Role::Warn ? theme.warnOrange : role == Role::Title ? theme.ink : theme.muted;
            if (auto layout = wrapped(text, formatOf(role), w)) {
                auto brush = makeBrush(color);
                theme.d2dRT->DrawTextLayout(D2D1::Point2F(0, 0), layout.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            return;
        }
        case Role::Primary:
        case Role::Choice:
            if (on && (role == Role::Primary || SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED)) {
                fillGradientButton(0, 0, w, ht, pxf(8), pressed ? RGB(32, 96, 212) : hot ? RGB(48, 120, 242) : RGB(45, 117, 240),
                                   pressed ? RGB(40, 106, 224) : hot ? RGB(66, 138, 252) : RGB(58, 130, 246),
                                   pressed ? 0.08f : 0.16f);
                color = theme.accentText;
                break;
            }
            [[fallthrough]];
        case Role::Button:
        case Role::Danger:
            fillRoundRect(0, 0, w, ht, pxf(8), !on ? theme.bg : pressed ? theme.tint : hot ? theme.btnHover : theme.bg,
                          on && hot ? theme.muted : theme.line, 1.0f, 1.0f);
            color = !on ? theme.muted : role == Role::Danger && !theme.highContrast ? RGB(224, 62, 62) : theme.ink;
            break;
        }
        drawText(text, theme.fmtSemiBold.Get(), pxf(6), 0, w - pxf(12), ht, color, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (GetFocus() == h && !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
            auto ring = makeBrush(role == Role::Primary && on ? theme.accentText : theme.accent);
            theme.d2dRT->DrawRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(pxf(2.5f), pxf(2.5f), w - pxf(2.5f), ht - pxf(2.5f)), pxf(6), pxf(6)),
                ring.Get(), pxf(1.5f));
        }
    });
}

LRESULT CALLBACK partProc(HWND h, UINT msg, WPARAM a, LPARAM b, UINT_PTR id, DWORD_PTR) {
    switch (msg) {
    case WM_PAINT: paintPart(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_NCDESTROY: RemoveWindowSubclass(h, partProc, id); break;
    case BM_SETSTATE:
    case BM_SETCHECK:
    case BM_SETSTYLE:
    case WM_SETTEXT:
    case WM_ENABLE:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_UPDATEUISTATE: {
        const LRESULT out = DefSubclassProc(h, msg, a, b);
        InvalidateRect(h, nullptr, FALSE);
        return out;
    }
    }
    return DefSubclassProc(h, msg, a, b);
}

HWND addPart(HWND parent, Role role, int id = 0, DWORD style = 0) {
    const bool button = role == Role::Button || role == Role::Primary || role == Role::Choice || role == Role::Danger;
    const DWORD base = role == Role::Choice ? BS_AUTORADIOBUTTON : button ? WS_TABSTOP : SS_NOPREFIX;
    HWND h = CreateWindowExW(0, button ? L"BUTTON" : L"STATIC", L"", WS_CHILD | base | style,
                             0, 0, 1, 1, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                             GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(h, GWLP_USERDATA, static_cast<LONG_PTR>(role));
    SetWindowSubclass(h, partProc, 1, 0);
    if (button) SetWindowSubclass(h, hoverProc, 2, 0);
    return h;
}

void setText(HWND h, const std::wstring &text) {
    if (getText(h) != text) SetWindowTextW(h, text.c_str());
}

int buttonWidth(HWND h, int least) {
    return std::max(px(least), int(std::ceil(measureTextWidth(getText(h), theme.fmtSemiBold.Get()))) + px(32));
}

// Puts parts under each other. `y` ends up as the height the window needs.
struct Column {
    int width, y;
    void place(HWND h, int height, int after, bool show = true) {
        ShowWindow(h, show ? SW_SHOWNA : SW_HIDE);
        if (!show) return;
        MoveWindow(h, px(kPad), y, width, height, TRUE);
        y += height + px(after);
    }
    void text(HWND h, int after, bool show = true) {
        int height = 0;
        if (show) {
            DWRITE_TEXT_METRICS m{};
            if (auto layout = wrapped(getText(h), formatOf(roleOf(h)), float(width))) layout->GetMetrics(&m);
            height = int(std::ceil(m.height)) + px(1);
        }
        place(h, height, after, show && height > px(1));
    }
    // Buttons from the right edge, the first one rightmost.
    void buttons(HWND first, HWND second) {
        int x = px(kPad) + width;
        for (HWND h : {first, second}) {
            const int w = buttonWidth(h, 84);
            x -= w;
            MoveWindow(h, x, y, w, px(34), TRUE);
            ShowWindow(h, SW_SHOWNA);
            x -= px(8);
        }
        y += px(34 + kPad);
    }
};

std::wstring minutesText(Key key, int64_t ms) {
    const int64_t minutes = std::max<int64_t>(1, (ms + 59999) / 60000);
    return tv::i18n::format(T(key), L"{n}", std::to_wstring(minutes));
}

int64_t leftMs() {
    const ULONGLONG now = GetTickCount64();
    return ui.endsAt > now ? int64_t(ui.endsAt - now) : 0;
}

Key endedKey() {
    if (ui.end == "code-expired") return Key::ShareEndedExpired;
    if (ui.end == "denied") return Key::ShareEndedDenied;
    if (ui.end == "no-answer") return Key::ShareEndedNoAnswer;
    if (ui.end == "time-up") return Key::ShareEndedTime;
    if (ui.end == "guest-left" || ui.end == "guest-gone") return Key::ShareEndedGuest;
    return Key::ShareEndedOwner;
}

void setClientHeight(HWND w, int widthPx, int heightPx) {
    RECT r{0, 0, widthPx, heightPx};
    AdjustWindowRectExForDpi(&r, DWORD(GetWindowLongPtrW(w, GWL_STYLE)), FALSE, DWORD(GetWindowLongPtrW(w, GWL_EXSTYLE)),
                             GetDpiForWindow(w));
    SetWindowPos(w, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void tickMain() {
    if (ui.view != View::Code) return;
    const int seconds = int((leftMs() + 999) / 1000);
    wchar_t clock[16]{};
    swprintf_s(clock, L"%d:%02d", seconds / 60, seconds % 60);
    setText(ui.left, tv::i18n::format(T(Key::ShareCodeLeftFmt), L"{time}", clock));
}

std::wstring linkName(const Link &link) {
    return tv::i18n::format(T(link.internet ? Key::ShareLinkAwayFmt : Key::ShareLinkHomeFmt), L"{address}", link.label);
}

void layoutMain() {
    useDpiOf(ui.main);
    const View v = ui.view;
    const bool pick = v == View::Pick, code = v == View::Code;
    setText(ui.body, T(pick                   ? Key::SharePickBody
                       : v == View::DirectOff ? Key::ShareDirectOff
                       : code                 ? Key::ShareCodeBody
                                              : endedKey()));
    setText(ui.note, ui.failed ? T(Key::ShareFailed) : L"");
    setText(ui.primary, T(pick                   ? Key::ShareMakeBtn
                          : v == View::DirectOff ? Key::ShareDirectOnBtn
                          : code ? (ui.copied ? Key::BtnCopied : Key::BtnCopyLink)
                                 : Key::ShareNewBtn));
    setText(ui.secondary, T(code || v == View::DirectOff ? Key::VddCancelBtn : Key::InstCloseBtn));
    EnableWindow(ui.primary, !ui.creating && (!code || !ui.links.empty()));
    if (code && ui.link < ui.links.size()) {
        setText(ui.address, linkName(ui.links[ui.link]) + (ui.links.size() > 1 ? L"  ▾" : L""));
        setText(ui.addressHint, T(ui.links[ui.link].internet ? Key::ShareHintAway : Key::ShareHintHome));
    }
    EnableWindow(ui.address, ui.links.size() > 1);
    tickMain();

    const int width = px(kMainW) - 2 * px(kPad);
    Column column{width, px(kPad)};
    column.text(ui.body, 14);
    column.place(ui.code, px(52), 12, code);
    column.place(ui.qrBox, px(196), 10, code && ui.qr.has_value());
    if (code && ui.qr) MoveWindow(ui.qrBox, px(kPad) + (width - px(196)) / 2, column.y - px(206), px(196), px(196), TRUE);
    column.place(ui.address, px(30), 6, code && !ui.links.empty());
    column.text(ui.addressHint, 12, code && !ui.links.empty());
    column.text(ui.left, 14, code);
    column.text(ui.pickLabel, 8, pick);
    for (int i = 0; i < 3; ++i) {
        const int w = (width - 2 * px(8)) / 3;
        MoveWindow(ui.minutes[i], px(kPad) + i * (w + px(8)), column.y, w, px(34), TRUE);
        ShowWindow(ui.minutes[i], pick ? SW_SHOWNA : SW_HIDE);
    }
    if (pick) column.y += px(34 + 16);
    column.text(ui.note, 14, ui.failed);
    column.buttons(ui.primary, ui.secondary);
    setClientHeight(ui.main, px(kMainW), column.y);
    InvalidateRect(ui.main, nullptr, FALSE);
}

void show(View view) {
    ui.view = view;
    if (view == View::Asked || view == View::Sharing) {
        ShowWindow(ui.main, SW_HIDE);
        return;
    }
    layoutMain();
    if (!IsWindowVisible(ui.main)) ShowWindow(ui.main, SW_SHOWNOACTIVATE);
}

// --- Calls to the host. Each runs on its own thread and comes back as a message. ---

Reply call(Call what, const wchar_t *method, const std::wstring &path, const std::string &body) {
    Reply out;
    out.call = what;
    const std::wstring headers = jsonHeaders();
    tv::http::RequestOptions opts;
    opts.method = method;
    opts.path = path.c_str();
    opts.headers = headers.c_str();
    opts.body = body;
    opts.maxBytes = 256 * 1024;
    const auto resp = tv::http::requestDirect(L"127.0.0.1", apiPort(), opts);
    if (!resp.transportOk || resp.truncated) return out;
    out.status = resp.status;
    out.doc = tv::JsonDoc::parse(resp.body);
    return out;
}

template <class Work> void inBackground(Work work) {
    std::thread([owner = ui.main, work = std::move(work)] {
        auto reply = std::make_unique<Reply>(work());
        if (PostMessageW(owner, replied, 0, reinterpret_cast<LPARAM>(reply.get()))) reply.release();
    }).detach();
}

void create(bool turnOnDirect) {
    if (ui.creating) return;
    ui.creating = true;
    ui.failed = false;
    layoutMain();
    inBackground([turnOnDirect, minutes = ui.chosenMinutes] {
        if (turnOnDirect) call(Call::Create, L"POST", L"/api/direct", R"({"enabled":true})");
        auto body = tv::MutJsonDoc::object();
        body.root().set("minutes", minutes);
        return call(Call::Create, L"POST", L"/api/share", body.dump());
    });
}

void poll() {
    if (ui.polling || ui.window.empty()) return;
    ui.polling = true;
    ui.polledAt = GetTickCount64();
    inBackground([window = ui.window] {
        auto reply = call(Call::Poll, L"GET", L"/api/share?window=" + tv::i18n::toWide(window), {});
        reply.window = window;
        return reply;
    });
}

void decide(bool allow) {
    if (ui.deciding || !ui.ask) return;
    if (allow && !lockOpenPanel()) {
        setText(ui.askNote, T(Key::SharePanelStuck));
        PostMessageW(ui.ask, WM_SIZE, 0, 0);
        return;
    }
    ui.deciding = true;
    EnableWindow(ui.allow, FALSE);
    EnableWindow(ui.deny, FALSE);
    inBackground([window = ui.window, id = ui.request, allow] {
        auto body = tv::MutJsonDoc::object();
        body.root().set("window", window).set("request", id).set("allow", allow);
        return call(Call::Decide, L"POST", L"/api/share/decision", body.dump());
    });
}

void endShare() {
    if (!ui.window.empty()) call(Call::Decide, L"POST", L"/api/share/end", "{}");
    ui.window.clear();
}

void quit() {
    endShare();
    DestroyWindow(ui.main);
}

// --- The question ---

void tickAsk() {
    const ULONGLONG now = GetTickCount64();
    setText(ui.askLeft, tv::i18n::format(T(Key::ShareAskLeftFmt), L"{n}", std::to_wstring((leftMs() + 999) / 1000)));
    if (!ui.deciding && !IsWindowEnabled(ui.allow) && now >= ui.askShownAt + kAllowAfterMs) EnableWindow(ui.allow, TRUE);
}

void layoutAsk(HWND w) {
    useDpiOf(w);
    Column column{px(kAskW) - 2 * px(kPad), px(kPad)};
    column.text(ui.askTitle, 6);
    column.text(ui.askName, 10);
    column.text(ui.askInfo, 10);
    column.text(ui.askLeft, 14);
    column.text(ui.askNote, 14, GetWindowTextLengthW(ui.askNote) > 0);
    column.buttons(ui.deny, ui.allow);
    RECT r{};
    GetWindowRect(w, &r);
    if (r.bottom - r.top != column.y)
        SetWindowPos(w, nullptr, 0, 0, px(kAskW), column.y, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(w, nullptr, FALSE);
}

LRESULT CALLBACK askProc(HWND w, UINT msg, WPARAM a, LPARAM b) {
    switch (msg) {
    case WM_CREATE: {
        const DWORD corner = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(w, 33, &corner, sizeof corner);
        ui.askTitle = addPart(w, Role::Title);
        ui.askName = addPart(w, Role::Warn);
        ui.askInfo = addPart(w, Role::Body);
        ui.askLeft = addPart(w, Role::Small);
        ui.askNote = addPart(w, Role::Warn);
        ui.deny = addPart(w, Role::Primary, Deny, BS_DEFPUSHBUTTON);
        ui.allow = addPart(w, Role::Button, Allow);
        EnableWindow(ui.allow, FALSE);
        SendMessageW(w, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(a) == WA_INACTIVE) break;
        ui.keysFrom = GetTickCount64() + kKeysAfterMs;
        SetFocus(ui.deny);
        return 0;
    case WM_COMMAND:
        if (HIWORD(a) != BN_CLICKED) return 0;
        if (LOWORD(a) == Allow && GetTickCount64() >= ui.askShownAt + kAllowAfterMs) decide(true);
        if (LOWORD(a) == Deny || LOWORD(a) == IDCANCEL) decide(false);
        return 0;
    case WM_CLOSE:
        decide(false);
        return 0;
    case WM_SIZE:
        layoutAsk(w);
        return 0;
    case WM_DPICHANGED:
        layoutAsk(w);
        return 0;
    case WM_NCHITTEST: {
        const LRESULT hit = DefWindowProcW(w, msg, a, b);
        return hit == HTCLIENT ? HTCAPTION : hit;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
        paintBuffered(w, [](float cw, float ch) {
            auto edge = makeBrush(theme.accent);
            theme.d2dRT->DrawRectangle(D2D1::RectF(1, 1, cw - 1, ch - 1), edge.Get(), pxf(2));
        });
        return 0;
    }
    return DefWindowProcW(w, msg, a, b);
}

// Keys that were on their way to the window in front, or are still held down, do not answer the question.
bool strayKey(const MSG &msg) {
    if (!ui.ask || msg.message != WM_KEYDOWN || (msg.hwnd != ui.ask && !IsChild(ui.ask, msg.hwnd))) return false;
    const bool held = (msg.lParam & (1L << 30)) != 0;
    return GetTickCount64() < ui.keysFrom || (held && (msg.wParam == VK_RETURN || msg.wParam == VK_SPACE));
}

void openAsk(const tv::JsonVal &state) {
    ui.request = state.str("request");
    ui.guest = tv::i18n::toWide(state.str("guestName"));
    ui.deciding = false;
    ui.askShownAt = GetTickCount64();
    ui.keysFrom = 0;
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY), &mi);
    ui.ask = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, kAskClass, T(Key::ShareBtn).c_str(),
                             WS_POPUP | WS_CLIPCHILDREN, mi.rcWork.left, mi.rcWork.top, 10, 10, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    useDpiOf(ui.ask);
    setText(ui.askTitle, tv::i18n::format(T(Key::ShareAskTitleFmt), L"{name}", ui.guest));
    setText(ui.askName, T(Key::ShareAskName));
    std::wstring info = tv::i18n::format(T(Key::ShareAskInfoFmt), L"{place}",
                                         T(state.str("via") == "internet" ? Key::ShareFromInternet : Key::ShareFromLan));
    setText(ui.askInfo, tv::i18n::format(info, L"{n}", std::to_wstring(state.i32("minutes", 0))));
    setText(ui.allow, T(Key::ShareAllowBtn));
    setText(ui.deny, T(Key::ShareDenyBtn));
    tickAsk();
    const int width = px(kAskW);
    SetWindowPos(ui.ask, HWND_TOPMOST, (mi.rcWork.left + mi.rcWork.right - width) / 2,
                 mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top) / 5, width, px(200), SWP_NOACTIVATE);
    layoutAsk(ui.ask);
    ShowWindow(ui.ask, SW_SHOWNOACTIVATE);
    MessageBeep(MB_ICONQUESTION);
    FLASHWINFO flash{sizeof flash, ui.ask, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0};
    FlashWindowEx(&flash);
    show(View::Asked);
}

void closeAsk() {
    if (ui.ask) DestroyWindow(ui.ask);
    ui.ask = nullptr;
}

// --- The bar while a guest is in control ---

void keepOnScreen(RECT &r) {
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
    const int dx = std::max(mi.rcWork.left - r.left, 0L) - std::max(r.right - mi.rcWork.right, 0L);
    const int dy = std::max(mi.rcWork.top - r.top, 0L) - std::max(r.bottom - mi.rcWork.bottom, 0L);
    OffsetRect(&r, dx, dy);
}

void tickBar(bool place = false) {
    const std::wstring text = tv::i18n::format(minutesText(ui.connected ? Key::ShareBarFmt : Key::ShareBarAwayFmt, leftMs()),
                                               L"{name}", ui.guest);
    if (place || getText(ui.barText) != text) {
        useDpiOf(ui.bar);
        setText(ui.barText, text);
        const int endW = buttonWidth(ui.barEnd, 80), h = px(42);
        RECT r{};
        GetWindowRect(ui.bar, &r);
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTOPRIMARY), &mi);
        const int most = int(mi.rcWork.right - mi.rcWork.left) - endW - px(60);
        const int textW = std::min(int(std::ceil(measureTextWidth(text, formatOf(Role::Line)))) + px(4), most);
        const int width = px(34) + textW + px(12) + endW + px(6);
        const int centre = place ? (mi.rcWork.left + mi.rcWork.right) / 2 : (r.left + r.right) / 2;
        RECT next{centre - width / 2, place ? mi.rcWork.top + px(8) : r.top, 0, 0};
        next.right = next.left + width;
        next.bottom = next.top + h;
        keepOnScreen(next);
        SetWindowPos(ui.bar, HWND_TOPMOST, next.left, next.top, width, h, SWP_NOACTIVATE);
        MoveWindow(ui.barText, px(34), (h - px(22)) / 2, textW, px(22), TRUE);
        MoveWindow(ui.barEnd, width - endW - px(6), px(6), endW, h - px(12), TRUE);
        InvalidateRect(ui.bar, nullptr, FALSE);
    }
    // Other windows may also ask to be on top. This one goes back above them.
    SetWindowPos(ui.bar, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

LRESULT CALLBACK barProc(HWND w, UINT msg, WPARAM a, LPARAM b) {
    switch (msg) {
    case WM_CREATE: {
        const DWORD corner = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(w, 33, &corner, sizeof corner);
        ui.barText = addPart(w, Role::Line, 0, WS_VISIBLE);
        ui.barEnd = addPart(w, Role::Danger, EndBar, WS_VISIBLE);
        return 0;
    }
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_COMMAND:
        if (LOWORD(a) == EndBar && HIWORD(a) == BN_CLICKED) quit();
        return 0;
    case WM_CLOSE:
        quit();
        return 0;
    case WM_NCHITTEST: {
        const LRESULT hit = DefWindowProcW(w, msg, a, b);
        return hit == HTCLIENT ? HTCAPTION : hit;
    }
    case WM_MOVING:
        keepOnScreen(*reinterpret_cast<RECT *>(b));
        return TRUE;
    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
        tickBar(true);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
        paintBuffered(w, [](float cw, float ch) {
            auto edge = makeBrush(RGB(224, 62, 62), 0.9f);
            theme.d2dRT->DrawRectangle(D2D1::RectF(0.5f, 0.5f, cw - 0.5f, ch - 0.5f), edge.Get(), pxf(1.5f));
            auto dot = ui.connected ? makeBrush(RGB(224, 62, 62)) : makeBrush(theme.muted);
            theme.d2dRT->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pxf(20), ch / 2), pxf(5), pxf(5)), dot.Get());
        });
        return 0;
    }
    return DefWindowProcW(w, msg, a, b);
}

void openBar() {
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY), &mi);
    ui.bar = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kBarClass, T(Key::ShareLockTitle).c_str(),
                             WS_POPUP | WS_CLIPCHILDREN, mi.rcWork.left, mi.rcWork.top, 10, 10, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    setText(ui.barEnd, T(Key::ShareEndBtn));
    tickBar(true);
    ShowWindow(ui.bar, SW_SHOWNOACTIVATE);
    show(View::Sharing);
}

// --- Answers from the host ---

void onCreated(const Reply &reply) {
    ui.creating = false;
    const auto root = reply.doc.root();
    if (reply.status == 409 && root.str("code") == "direct-off") return show(View::DirectOff);
    if (reply.status != 200 || root.str("window").empty()) {
        ui.failed = true;
        return layoutMain();
    }
    ui.window = root.str("window");
    ui.heardAt = GetTickCount64();
    ui.endsAt = ui.heardAt + ULONGLONG(std::max(0.0, root.num("remainingMs", 0)));
    ui.links.clear();
    root["links"].forEachArray([](tv::JsonVal link) {
        ui.links.push_back({wide(link.str("label")), wide(link.str("url")), link.boolean("internet")});
    });
    ui.link = 0;
    ui.qr.reset();
    if (!ui.links.empty()) ui.qr = QrCode::encodeText(utf8(ui.links[0].url).c_str());
    setText(ui.code, wide(root.str("code")));
    show(View::Code);
    SetFocus(ui.primary);
}

void finish(const std::string &end) {
    closeAsk();
    if (ui.bar) DestroyWindow(ui.bar);
    ui.bar = nullptr;
    ui.window.clear();
    ui.links.clear();
    ui.qr.reset();
    setText(ui.code, L"");
    ui.end = end;
    // The owner pressed the button for this one, so there is nothing to tell.
    if (end == "owner-ended" || end == "cancelled") {
        DestroyWindow(ui.main);
        return;
    }
    show(View::Ended);
}

void onPolled(const Reply &reply) {
    ui.polling = false;
    if (reply.window != ui.window) return;
    const auto root = reply.doc.root();
    if (reply.status != 200) {
        if (GetTickCount64() - ui.heardAt > kLostAfterMs) finish("window-gone");
        return;
    }
    const std::string phase = root.str("phase");
    ui.heardAt = GetTickCount64();
    ui.endsAt = ui.heardAt + ULONGLONG(std::max(0.0, root.num("remainingMs", 0)));
    ui.connected = root.boolean("connected", false);
    if (phase == "waiting") return;
    if (phase == "requested") {
        if (!ui.ask) openAsk(root);
        return;
    }
    if (phase == "active") {
        closeAsk();
        if (!ui.bar) {
            ui.guest = wide(root.str("guestName"));
            openBar();
        }
        tickBar();
        InvalidateRect(ui.bar, nullptr, FALSE);
        return;
    }
    finish(root.str("lastEnd"));
}

void onReply(const Reply &reply) {
    if (reply.call == Call::Create) onCreated(reply);
    if (reply.call == Call::Poll) onPolled(reply);
    if (reply.call == Call::Decide) {
        ui.deciding = false;
        if (reply.status == 0 && ui.ask) EnableWindow(ui.deny, TRUE);
        poll();
    }
}

void copyLink() {
    if (ui.link >= ui.links.size()) return;
    copyTextToClipboard(ui.links[ui.link].url);
    ui.copied = true;
    SetTimer(ui.main, kCopied, 1600, nullptr);
    layoutMain();
}

void chooseAddress() {
    std::vector<PopupMenuItem> items;
    for (size_t i = 0; i < ui.links.size(); ++i) items.push_back({UINT(i + 1), linkName(ui.links[i]), i == ui.link, false});
    RECT r{};
    GetWindowRect(ui.address, &r);
    const UINT chosen = showPopupMenu(ui.main, r.left, r.bottom + px(4), items);
    if (!chosen || chosen > ui.links.size()) return;
    ui.link = chosen - 1;
    ui.qr = QrCode::encodeText(utf8(ui.links[ui.link].url).c_str());
    layoutMain();
}

void onMainCommand(int id) {
    if (id >= Minutes15 && id <= Minutes60) {
        constexpr int kMinutes[] = {15, 30, 60};
        ui.chosenMinutes = kMinutes[id - Minutes15];
        return;
    }
    if (id == Address) return chooseAddress();
    if (id == Secondary || id == IDCANCEL) {
        PostMessageW(ui.main, WM_CLOSE, 0, 0);
        return;
    }
    if (id != Primary) return;
    switch (ui.view) {
    case View::Pick: return create(false);
    case View::DirectOff: return create(true);
    case View::Code: return copyLink();
    case View::Ended: return show(View::Pick);
    default: return;
    }
}

LRESULT CALLBACK shareProc(HWND w, UINT msg, WPARAM a, LPARAM b) {
    switch (msg) {
    case WM_CREATE: {
        ui.main = mainWindow = w;
        const BOOL dark = theme.darkMode;
        DwmSetWindowAttribute(w, 20, &dark, sizeof dark);
        ui.body = addPart(w, Role::Body);
        ui.code = addPart(w, Role::Code);
        ui.qrBox = addPart(w, Role::Qr);
        ui.address = addPart(w, Role::Button, Address);
        ui.addressHint = addPart(w, Role::Small);
        ui.left = addPart(w, Role::Small);
        ui.pickLabel = addPart(w, Role::Body);
        setText(ui.pickLabel, T(Key::SharePickTime));
        setText(ui.qrBox, L"QR");
        constexpr int kMinutes[] = {15, 30, 60};
        for (int i = 0; i < 3; ++i) {
            ui.minutes[i] = addPart(w, Role::Choice, Minutes15 + i, i == 0 ? WS_GROUP | WS_TABSTOP : 0);
            setText(ui.minutes[i], tv::i18n::format(T(Key::ShareMinutesFmt), L"{n}", std::to_wstring(kMinutes[i])));
        }
        SendMessageW(ui.minutes[1], BM_SETCHECK, BST_CHECKED, 0);
        ui.note = addPart(w, Role::Warn);
        ui.primary = addPart(w, Role::Primary, Primary, WS_GROUP | BS_DEFPUSHBUTTON);
        ui.secondary = addPart(w, Role::Button, Secondary);
        SetTimer(w, kTick, 250, nullptr);
        return 0;
    }
    case WM_TIMER:
        if (a == kCopied) {
            KillTimer(w, kCopied);
            ui.copied = false;
            if (ui.view == View::Code) layoutMain();
        }
        if (a == kTick) {
            tickMain();
            if (ui.ask) tickAsk();
            if (ui.bar) tickBar();
            if (GetTickCount64() - ui.polledAt >= kPollMs) poll();
        }
        return 0;
    case replied: {
        const std::unique_ptr<Reply> reply(reinterpret_cast<Reply *>(b));
        onReply(*reply);
        return 0;
    }
    case comeForward: {
        HWND front = ui.ask ? ui.ask : ui.bar ? nullptr : w;
        if (front) SetForegroundWindow(front);
        return 0;
    }
    case DM_GETDEFID:
        return MAKELRESULT(Primary, DC_HASDEFID);
    case WM_COMMAND:
        if (HIWORD(a) == BN_CLICKED) onMainCommand(LOWORD(a));
        return 0;
    case WM_DPICHANGED: {
        const auto r = reinterpret_cast<const RECT *>(b);
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layoutMain();
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED: {
        initThemeColors();
        initThemeFonts();
        const BOOL dark = theme.darkMode;
        DwmSetWindowAttribute(w, 20, &dark, sizeof dark);
        for (HWND h : {ui.main, ui.ask, ui.bar})
            if (h) RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
        paintBuffered(w, [](float, float) {});
        return 0;
    case WM_CLOSE:
        quit();
        return 0;
    case WM_DESTROY:
        KillTimer(w, kTick);
        ui.window.clear();
        closeAsk();
        if (ui.bar) DestroyWindow(ui.bar);
        ui.bar = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, msg, a, b);
}

HWND openShareWindowOf(uint16_t port) {
    for (HWND w = nullptr; (w = FindWindowExW(nullptr, w, kShareClass, nullptr)) != nullptr;)
        if (GetWindowLongPtrW(w, GWLP_USERDATA) == LONG_PTR(port)) return w;
    return nullptr;
}

} // namespace
} // namespace panel_ui

using namespace panel_ui;

namespace tv {
int runShareWindow(HINSTANCE instance) {
    panel::useTestFolder();
    const std::wstring mutexName = L"Local\\OptiRemote.Share." + std::to_wstring(panel::apiPort());
    HANDLE single = CreateMutexW(nullptr, FALSE, mutexName.c_str());
    if (!single) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND open = openShareWindowOf(panel::apiPort())) {
            DWORD pid = 0;
            GetWindowThreadProcessId(open, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(open, comeForward, 0, 0);
        }
        CloseHandle(single);
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX cc{sizeof cc, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&cc);
    theme.dpi = int(GetDpiForSystem());
    ensureD2D();
    initThemeColors();
    initThemeFonts();
    WNDCLASSW wc{};
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wc.lpfnWndProc = shareProc;
    wc.lpszClassName = kShareClass;
    RegisterClassW(&wc);
    wc.lpfnWndProc = askProc;
    wc.lpszClassName = kAskClass;
    RegisterClassW(&wc);
    wc.lpfnWndProc = barProc;
    wc.lpszClassName = kBarClass;
    RegisterClassW(&wc);

    HWND w = CreateWindowExW(0, kShareClass, T(tv::i18n::Key::ShareBtn).c_str(),
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, 400, 300, nullptr, nullptr, instance, nullptr);
    if (w) {
        SetWindowLongPtrW(w, GWLP_USERDATA, LONG_PTR(panel::apiPort()));
        layoutMain();
        RECT r{};
        GetWindowRect(w, &r);
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
        // Room is left below for the code and the QR, which make the window taller.
        SetWindowPos(w, nullptr, (mi.rcWork.left + mi.rcWork.right - (r.right - r.left)) / 2,
                     mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top) / 6, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        ShowWindow(w, SW_SHOWNORMAL);
        SetFocus(ui.primary);
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (strayKey(msg)) continue;
            if ((ui.ask && IsDialogMessageW(ui.ask, &msg)) || (IsWindow(ui.main) && IsDialogMessageW(ui.main, &msg))) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    releaseRenderResources();
    CoUninitialize();
    CloseHandle(single);
    return 0;
}
} // namespace tv
