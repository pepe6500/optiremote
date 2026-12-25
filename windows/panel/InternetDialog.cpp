#include "PanelState.h"
#include <cwchar>

// The settings window of internet access. The host checks every value; this window only shows what it said.
namespace panel_ui {

HWND internetWindow = nullptr;

namespace {
enum Id {
    Intro = 400, ProviderText, DuckDns, Cloudflare, DomainText, Domain, TokenText, Token, TokenHint, ChangePassword,
    PasswordText, Password, AgainText, Again, PasswordHint, OutsideText, Outside, InsideText, Inside, VideoText, Video,
    Terms, ReadTerms, Message
};
constexpr int kW = 420, kPad = 20;
constexpr wchar_t kTermsUrl[] = L"https://letsencrypt.org/repository/";

HFONT font = nullptr, smallFont = nullptr, boldFont = nullptr;
HBRUSH background = nullptr;
float unit = 1.0f;
bool saving = false, messageIsTrouble = false;

std::wstring S(Say what) { return say(model.language, what); }
std::wstring withLength(Say what) {
    return tv::i18n::format(S(what), L"{n}", std::to_wstring(model.internet.minPasswordLength));
}
HWND item(int id) { return GetDlgItem(internetWindow, id); }
int du(float n) { return int(std::lround(n * unit)); }
bool isChecked(int id) { return SendMessageW(item(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }
bool isEdit(int id) {
    return id == Domain || id == Token || id == Password || id == Again || id == Outside || id == Inside || id == Video;
}
bool isSmall(int id) {
    return id == Intro || id == TokenHint || id == PasswordHint || id == Message || id == OutsideText || id == InsideText || id == VideoText;
}
const char *provider() { return isChecked(Cloudflare) ? "cloudflare" : "duckdns"; }

bool askedAgain = false;   // The host wants the password although it has seen it, because the address is another one
enum class PasswordNeed { None, Retype, New };
PasswordNeed passwordNeed() {
    const auto &now = model.internet;
    if (!now.passwordSet || isChecked(ChangePassword)) return PasswordNeed::New;
    return now.passwordChecked && !askedAgain ? PasswordNeed::None : PasswordNeed::Retype;
}

int textHeight(const std::wstring &text, HFONT with, int w) {
    if (text.empty()) return 0;
    HDC dc = GetDC(internetWindow);
    auto old = SelectObject(dc, with);
    RECT r{0, 0, w, 0};
    DrawTextW(dc, text.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old);
    ReleaseDC(internetWindow, dc);
    return r.bottom;
}
void makeFonts() {
    for (HFONT *f : {&font, &smallFont, &boldFont}) if (*f) DeleteObject(*f);
    auto make = [](float size, int weight) {
        return CreateFontW(-du(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    };
    font = make(13.0f, FW_NORMAL);
    smallFont = make(12.0f, FW_NORMAL);
    boldFont = make(13.0f, FW_SEMIBOLD);
    for (HWND h = GetWindow(internetWindow, GW_CHILD); h; h = GetWindow(h, GW_HWNDNEXT)) {
        const int id = GetDlgCtrlID(h);
        SendMessageW(h, WM_SETFONT, WPARAM(id == IDOK || id == IDCANCEL ? boldFont : isSmall(id) ? smallFont : font), FALSE);
    }
}

void setText(int id, const std::wstring &text) {
    if (getText(item(id)) != text) SetWindowTextW(item(id), text.c_str());
}
void place(int id, bool on, int x = 0, int y = 0, int w = 0, int h = 0) {
    if (on) SetWindowPos(item(id), nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    ShowWindow(item(id), on ? SW_SHOWNA : SW_HIDE);
}

// Puts the controls below one another and returns the height they need, in pixels.
int arrange() {
    const bool cloud = isChecked(Cloudflare);
    const auto need = passwordNeed();
    const bool kept = model.internet.tokenSet && model.internet.provider == provider();
    SendMessageW(item(Domain), EM_SETCUEBANNER, TRUE, LPARAM(cloud ? L"desk.example.com" : L"desk.duckdns.org"));
    const auto keptText = S(Say::TokenKept);
    SendMessageW(item(Token), EM_SETCUEBANNER, TRUE, LPARAM(kept ? keptText.c_str() : L""));
    setText(TokenHint, S(cloud ? Say::TokenHintCloudflare : Say::TokenHintDuckDns));
    setText(PasswordText, need == PasswordNeed::New ? withLength(Say::PasswordNewFmt) : S(Say::PasswordRetype));
    setText(PasswordHint, need == PasswordNeed::New ? S(Say::PasswordHintNew) : withLength(Say::PasswordHintRetypeFmt));

    const int pad = du(kPad), full = du(kW) - pad * 2;
    int y = du(16);
    auto paragraph = [&](int id, int gap) {
        const auto text = getText(item(id));
        const int h = textHeight(text, isSmall(id) ? smallFont : font, full);
        place(id, h > 0, pad, y, full, h);
        if (h) y += h + du(float(gap));
    };
    auto field = [&](int label, int edit, int x, int w, int top) {
        place(label, true, x, top, w, du(18));
        place(edit, true, x + du(10), top + du(20) + du(7), w - du(20), du(18));
        return top + du(20) + du(32);
    };
    paragraph(Intro, 12);
    place(ProviderText, true, pad, y, full, du(18));
    place(DuckDns, true, pad, y + du(20), full / 2, du(24));
    place(Cloudflare, true, pad + full / 2, y + du(20), full - full / 2, du(24));
    y += du(52);
    y = field(DomainText, Domain, pad, full, y) + du(10);
    y = field(TokenText, Token, pad, full, y) + du(4);
    paragraph(TokenHint, 12);

    if (need != PasswordNeed::None) {
        const bool twice = need == PasswordNeed::New;
        y = field(PasswordText, Password, pad, full, y) + du(10);
        if (twice) y = field(AgainText, Again, pad, full, y) + du(10);
        else for (int id : {AgainText, Again}) place(id, false);
        y -= du(6);
        paragraph(PasswordHint, 8);
    } else {
        for (int id : {PasswordText, Password, AgainText, Again, PasswordHint}) place(id, false);
    }
    place(ChangePassword, model.internet.passwordSet, pad, y, full, du(24));
    if (model.internet.passwordSet) y += du(34);

    const int third = (full - du(24)) / 3;
    const int labels = std::max({textHeight(getText(item(OutsideText)), smallFont, third), textHeight(getText(item(InsideText)), smallFont, third),
                                 textHeight(getText(item(VideoText)), smallFont, third)});
    int x = pad;
    for (auto [label, edit] : {std::pair{OutsideText, Outside}, std::pair{InsideText, Inside}, std::pair{VideoText, Video}}) {
        place(label, true, x, y, third, labels);
        place(edit, true, x + du(10), y + labels + du(3) + du(7), third - du(20), du(18));
        x += third + du(12);
    }
    y += labels + du(3) + du(32) + du(12);

    const int linkW = textHeight(L" ", font, full) * 5;
    place(Terms, true, pad, y, full - linkW, du(24));
    place(ReadTerms, true, pad + full - linkW, y, linkW, du(24));
    y += du(34);
    paragraph(Message, 10);

    setText(IDOK, S(model.internet.enabled ? Say::Save : Say::SaveAndOpen));
    const int okW = du(132), cancelW = du(84), buttonH = du(32);
    place(IDOK, true, pad + full - okW, y, okW, buttonH);
    place(IDCANCEL, true, pad + full - okW - du(8) - cancelW, y, cancelW, buttonH);
    return y + buttonH + pad;
}

void fit(bool centre) {
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(mainWindow, MONITOR_DEFAULTTONEAREST), &mi);
    const int dpiNow = int(GetDpiForWindow(internetWindow));
    RECT frame{};
    AdjustWindowRectExForDpi(&frame, DWORD(GetWindowLongPtrW(internetWindow, GWL_STYLE)), FALSE,
                             DWORD(GetWindowLongPtrW(internetWindow, GWL_EXSTYLE)), dpiNow);
    const int frameW = frame.right - frame.left, frameH = frame.bottom - frame.top;
    const int room = mi.rcWork.bottom - mi.rcWork.top - frameH;
    unit = float(dpiNow * theme.textScale) / 9600.0f;
    makeFonts();
    int h = arrange();
    if (h > room) {   // Large text on a small screen: everything has to stay reachable
        unit *= float(room) / float(h) * 0.98f;
        makeFonts();
        h = arrange();
    }
    const int outerW = du(kW) + frameW, outerH = h + frameH;
    RECT now{};
    GetWindowRect(centre ? mainWindow : internetWindow, &now);
    int x = centre ? (now.left + now.right - outerW) / 2 : now.left, y = centre ? now.top + du(24) : now.top;
    x = std::clamp<int>(x, mi.rcWork.left, std::max<int>(mi.rcWork.left, mi.rcWork.right - outerW));
    y = std::clamp<int>(y, mi.rcWork.top, std::max<int>(mi.rcWork.top, mi.rcWork.bottom - outerH));
    SetWindowPos(internetWindow, nullptr, x, y, outerW, outerH, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(internetWindow, nullptr, TRUE);
}

void showMessage(const std::wstring &text, bool trouble) {
    messageIsTrouble = trouble;
    setText(Message, text);
    fit(false);
    if (!text.empty()) NotifyWinEvent(EVENT_SYSTEM_ALERT, item(Message), OBJID_CLIENT, CHILDID_SELF);
}
void setSaving(bool now) {
    saving = now;
    EnableWindow(item(IDOK), !now);
}

template <class Draw> void offscreen(HDC dc, const RECT &r, Draw &&draw) {
    ensureD2D();
    const int w = std::max(1L, r.right - r.left), h = std::max(1L, r.bottom - r.top);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
    auto old = SelectObject(mem, bmp);
    RECT local{0, 0, w, h};
    FillRect(mem, &local, background);
    SetBkMode(mem, TRANSPARENT);
    draw(mem, w, h);
    BitBlt(dc, r.left, r.top, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}
template <class Draw> void shapes(HDC mem, int w, int h, Draw &&draw) {
    if (!theme.d2dRT) return;
    RECT local{0, 0, w, h};
    theme.d2dRT->BindDC(mem, &local);
    theme.d2dRT->BeginDraw();
    theme.d2dRT->SetTransform(D2D1::Matrix3x2F::Identity());
    theme.d2dRT->Clear(d2dColor(theme.card));
    draw();
    theme.d2dRT->EndDraw();
}
void label(HDC mem, RECT r, HWND control, COLORREF color, UINT how) {
    auto old = SelectObject(mem, HFONT(SendMessageW(control, WM_GETFONT, 0, 0)));
    SetTextColor(mem, color);
    DrawTextW(mem, getText(control).c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | how);
    SelectObject(mem, old);
}
void focusMark(HDC dc, RECT r) {
    SetTextColor(dc, theme.ink);
    DrawFocusRect(dc, &r);
}

void drawButton(const DRAWITEMSTRUCT &d) {
    const bool primary = d.CtlID == IDOK, link = d.CtlID == ReadTerms, hot = d.hwndItem == hotButton,
               pressed = (d.itemState & ODS_SELECTED) != 0, enabled = !(d.itemState & ODS_DISABLED);
    offscreen(d.hDC, d.rcItem, [&](HDC mem, int w, int h) {
        shapes(mem, w, h, [&] {
            if (link) return;
            const float r = 8.0f * unit;
            if (primary && enabled && !theme.highContrast) {
                const COLORREF top = pressed ? RGB(32, 96, 212) : hot ? RGB(48, 120, 242) : RGB(45, 117, 240);
                const COLORREF bottom = pressed ? RGB(40, 106, 224) : hot ? RGB(66, 138, 252) : RGB(58, 130, 246);
                fillGradientButton(0, 0, float(w), float(h), r, top, bottom, 0.16f);
            } else {
                const COLORREF fill = primary && enabled ? theme.accent : pressed ? theme.tint : hot ? theme.btnHover : theme.bg;
                fillRoundRect(0, 0, float(w), float(h), r, fill, hot ? theme.muted : theme.line);
            }
        });
        RECT local{0, 0, w, h};
        label(mem, local, d.hwndItem, !enabled ? theme.muted : primary ? theme.accentText : link ? theme.accent : theme.ink,
              link ? DT_RIGHT : DT_CENTER);
        if ((d.itemState & ODS_FOCUS) && !(d.itemState & ODS_NOFOCUSRECT)) {
            InflateRect(&local, -du(3), -du(3));
            focusMark(mem, local);
        }
    });
}
// Check boxes and radio buttons keep their native behaviour and only look like the rest of the panel.
LRESULT drawChoice(const NMCUSTOMDRAW &d) {
    if (d.dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
    const int id = int(d.hdr.idFrom);
    const bool radio = id == DuckDns || id == Cloudflare, on = isChecked(id), hot = (d.uItemState & CDIS_HOT) != 0;
    offscreen(d.hdc, d.rc, [&](HDC mem, int w, int h) {
        const float size = 16.0f * unit, top = (float(h) - size) * 0.5f;
        shapes(mem, w, h, [&] {
            if (!radio) return drawCheckbox(1.0f, top, size, on, hot, true);
            const auto centre = D2D1::Point2F(1.0f + size * 0.5f, float(h) * 0.5f);
            auto ring = makeBrush(on ? theme.accent : theme.muted);
            theme.d2dRT->DrawEllipse(D2D1::Ellipse(centre, size * 0.45f, size * 0.45f), ring.Get(), (on || hot ? 2.0f : 1.3f) * unit);
            if (on) theme.d2dRT->FillEllipse(D2D1::Ellipse(centre, size * 0.24f, size * 0.24f), ring.Get());
        });
        RECT local{int(size) + du(8), 0, w, h};
        label(mem, local, d.hdr.hwndFrom, theme.ink, DT_LEFT);
        if ((d.uItemState & CDIS_FOCUS) && !(SendMessageW(d.hdr.hwndFrom, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
            local.left -= du(3);
            focusMark(mem, local);
        }
    });
    return CDRF_SKIPDEFAULT;
}
void paintDialog(HWND w) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(w, &ps);
    RECT client{};
    GetClientRect(w, &client);
    offscreen(dc, client, [&](HDC mem, int cw, int ch) {
        shapes(mem, cw, ch, [&] {
            for (HWND h = GetWindow(w, GW_CHILD); h; h = GetWindow(h, GW_HWNDNEXT)) {
                if (!isEdit(GetDlgCtrlID(h)) || !IsWindowVisible(h)) continue;
                RECT r{};
                GetWindowRect(h, &r);
                MapWindowPoints(nullptr, w, reinterpret_cast<POINT *>(&r), 2);
                InflateRect(&r, du(10), du(7));
                const bool focusedEdit = GetFocus() == h;
                fillRoundRect(float(r.left), float(r.top), float(r.right - r.left), float(r.bottom - r.top), 7.0f * unit, theme.bg,
                              focusedEdit ? theme.accent : theme.line, 1.0f, focusedEdit ? 1.6f : 1.0f);
            }
        });
    });
    EndPaint(w, &ps);
}

std::optional<int> portIn(int id) {
    const auto text = getText(item(id));
    wchar_t *end = nullptr;
    const auto value = std::wcstoul(text.c_str(), &end, 10);
    if (text.empty() || *end || value == 0 || value > 65535) return std::nullopt;
    return int(value);
}
void refuse(const std::wstring &text, int focusOn) {
    showMessage(text, true);
    SetFocus(item(focusOn));
}

void save() {
    if (saving) return;
    const auto need = passwordNeed();
    auto password = utf8(getText(item(Password)));
    if (need == PasswordNeed::New && getText(item(Password)) != getText(item(Again))) return refuse(S(Say::PasswordsDiffer), Again);
    if (need == PasswordNeed::Retype && password.empty()) return refuse(S(Say::PasswordAsk), Password);
    if (need == PasswordNeed::New && password.empty()) return refuse(withLength(Say::PasswordShortFmt), Password);
    auto doc = tv::MutJsonDoc::object();
    auto root = doc.root();
    root.set("enabled", true).set("provider", provider()).set("domain", utf8(getText(item(Domain))));
    for (auto [id, key] : {std::pair{Outside, "outsidePort"}, std::pair{Inside, "insidePort"}, std::pair{Video, "firstUdpPort"}}) {
        const auto port = portIn(id);
        if (!port) return refuse(S(Say::BadPort), id);
        root.set(key, *port);
    }
    if (auto token = utf8(getText(item(Token))); !token.empty()) {
        root.set("token", token);
        SecureZeroMemory(token.data(), token.size());
    }
    if (isChecked(Terms)) root.set("acceptTerms", true);
    if (need != PasswordNeed::None) root.set(need == PasswordNeed::New ? "newPassword" : "password", password);
    SecureZeroMemory(password.data(), password.size());
    setSaving(true);
    showMessage(S(Say::Saving), false);
    auto payload = doc.dump();
    const bool sent = sendInternetChange(payload, true);
    SecureZeroMemory(payload.data(), payload.size());
    if (sent) return;
    setSaving(false);   // The switch in the panel is still being worked on
    showMessage({}, false);
}

HWND add(HWND parent, const wchar_t *kind, int id, const std::wstring &text, DWORD style) {
    return CreateWindowExW(0, kind, text.c_str(), WS_CHILD | style, 0, 0, 1, 1, parent, HMENU(INT_PTR(id)),
                           GetModuleHandleW(nullptr), nullptr);
}
void create(HWND w) {
    const auto &now = model.internet;
    const BOOL dark = theme.darkMode;
    DwmSetWindowAttribute(w, 20, &dark, sizeof dark);
    if (!theme.highContrast) DwmSetWindowAttribute(w, 35, &theme.card, sizeof theme.card);
    background = CreateSolidBrush(theme.card);

    // Every label comes right before its box, which is how screen readers tie the two together.
    auto text = [&](int id, const std::wstring &s) { add(w, L"STATIC", id, s, SS_LEFT | SS_NOPREFIX); };
    auto edit = [&](int id, const std::wstring &s, DWORD style, int limit) {
        HWND h = add(w, L"EDIT", id, s, WS_TABSTOP | ES_AUTOHSCROLL | style);
        SendMessageW(h, EM_SETLIMITTEXT, limit, 0);
    };
    auto choice = [&](int id, Say s, DWORD style) { add(w, L"BUTTON", id, S(s), WS_TABSTOP | style); };
    text(Intro, S(Say::DialogIntro));
    text(ProviderText, S(Say::ProviderLabel));
    choice(DuckDns, Say::ProviderDuckDns, BS_AUTORADIOBUTTON | WS_GROUP);
    choice(Cloudflare, Say::ProviderCloudflare, BS_AUTORADIOBUTTON);
    text(DomainText, S(Say::DomainLabel));
    SetWindowLongPtrW(item(DomainText), GWL_STYLE, GetWindowLongPtrW(item(DomainText), GWL_STYLE) | WS_GROUP);
    edit(Domain, tv::i18n::toWide(now.domain), 0, 253);
    text(TokenText, S(Say::TokenLabel));
    edit(Token, {}, ES_PASSWORD, 200);
    text(TokenHint, {});
    text(PasswordText, {});
    edit(Password, {}, ES_PASSWORD, 256);
    text(AgainText, S(Say::PasswordAgain));
    edit(Again, {}, ES_PASSWORD, 256);
    text(PasswordHint, {});
    choice(ChangePassword, Say::PasswordChange, BS_AUTOCHECKBOX);
    text(OutsideText, S(Say::OutsideLabel));
    edit(Outside, std::to_wstring(now.outsidePort), ES_NUMBER, 5);
    text(InsideText, S(Say::InsideLabel));
    edit(Inside, std::to_wstring(now.insidePort), ES_NUMBER, 5);
    text(VideoText, S(Say::VideoLabel));
    edit(Video, std::to_wstring(now.firstUdpPort), ES_NUMBER, 5);
    choice(Terms, Say::Terms, BS_AUTOCHECKBOX);
    choice(ReadTerms, Say::TermsLink, BS_OWNERDRAW);
    text(Message, {});
    choice(IDCANCEL, Say::Cancel, BS_OWNERDRAW);
    choice(IDOK, Say::Save, BS_OWNERDRAW);
    for (int id : {int(ReadTerms), IDCANCEL, IDOK}) SetWindowSubclass(item(id), hoverProc, 1, 0);
    SendMessageW(item(now.provider == "cloudflare" ? Cloudflare : DuckDns), BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(item(Terms), BM_SETCHECK, now.termsAccepted ? BST_CHECKED : BST_UNCHECKED, 0);
}
void command(int id, int code) {
    if (isEdit(id)) {
        if (code == EN_SETFOCUS || code == EN_KILLFOCUS) InvalidateRect(internetWindow, nullptr, FALSE);
        return;
    }
    if (code != BN_CLICKED) return;
    // Enter arrives as IDOK whichever button has the focus.
    if (id == IDOK && GetFocus() == item(IDCANCEL)) id = IDCANCEL;
    if (id == IDOK && GetFocus() == item(ReadTerms)) id = ReadTerms;
    switch (id) {
    case IDOK: return save();
    case IDCANCEL: DestroyWindow(internetWindow); return;
    case ReadTerms: openUrl(kTermsUrl); return;
    case DuckDns:
    case Cloudflare:
    case ChangePassword: return fit(false);
    }
}
} // namespace

void finishInternetDialog(const std::string &code, const std::wstring &message) {
    if (!internetWindow) return;
    setSaving(false);
    if (code.empty()) {
        DestroyWindow(internetWindow);
        return;
    }
    const bool password = code.starts_with("password-");
    const int at = code == "domain-invalid"                             ? Domain
                   : code == "token-missing" || code == "token-invalid" ? Token
                   : code == "terms"                                    ? Terms
                   : code == "port-taken"                               ? Inside
                   : code == "port-invalid"                             ? Outside
                   : password                                           ? Password
                                                                        : IDOK;
    if (code == "password-recheck") askedAgain = true;
    // The password is right but too weak: only a new one helps, so ask for that instead.
    const bool weak = code == "password-short" || code == "password-domain" || code == "password-common" ||
                      code == "password-sequence" || code == "password-repeats";
    if (weak && passwordNeed() == PasswordNeed::Retype)
        SendMessageW(item(ChangePassword), BM_SETCHECK, BST_CHECKED, 0);
    if (password) {
        SetWindowTextW(item(Password), L"");
        SetWindowTextW(item(Again), L"");
    }
    refuse(message, at);
}

LRESULT CALLBACK internetProc(HWND w, UINT msg, WPARAM a, LPARAM b) {
    switch (msg) {
    case WM_CREATE:
        internetWindow = w;
        saving = messageIsTrouble = askedAgain = false;
        create(w);
        return 0;
    case WM_CTLCOLORSTATIC: {
        const int id = GetDlgCtrlID(HWND(b));
        SetBkColor(HDC(a), theme.card);
        SetTextColor(HDC(a), id == Message && messageIsTrouble ? theme.warnOrange : isSmall(id) ? theme.muted : theme.ink);
        return LRESULT(background);
    }
    case WM_CTLCOLOREDIT:
        SetBkColor(HDC(a), theme.bg);
        SetTextColor(HDC(a), theme.ink);
        return LRESULT(theme.surfaceBrush);
    case WM_NOTIFY:
        if (auto *h = reinterpret_cast<const NMHDR *>(b); h->code == UINT(NM_CUSTOMDRAW)) return drawChoice(*reinterpret_cast<const NMCUSTOMDRAW *>(b));
        break;
    case WM_DRAWITEM:
        drawButton(*reinterpret_cast<const DRAWITEMSTRUCT *>(b));
        return TRUE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paintDialog(w);
        return 0;
    case WM_COMMAND:
        command(LOWORD(a), HIWORD(a));
        return 0;
    case WM_DPICHANGED: {
        const auto *r = reinterpret_cast<const RECT *>(b);
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        fit(false);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(w);
        return 0;
    case WM_DESTROY:
        for (int id : {Token, Password, Again}) SetWindowTextW(item(id), L"");
        return 0;
    case WM_NCDESTROY:
        internetWindow = nullptr;
        for (HFONT *f : {&font, &smallFont, &boldFont}) {
            if (*f) DeleteObject(*f);
            *f = nullptr;
        }
        if (background) DeleteObject(background);
        background = nullptr;
        break;
    }
    return DefWindowProcW(w, msg, a, b);
}

void openInternetDialog(const std::wstring &message) {
    if (!internetWindow) {
        CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, internetClass, S(Say::DialogTitle).c_str(),
                        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, 0, 0, 10, 10, mainWindow, nullptr,
                        GetModuleHandleW(nullptr), nullptr);
        if (!internetWindow) return;
        fit(true);
    }
    if (!message.empty()) showMessage(message, true);
    ShowWindow(internetWindow, SW_SHOW);
    SetForegroundWindow(internetWindow);
    SetFocus(item(model.internet.domain.empty() ? Domain : passwordNeed() == PasswordNeed::None ? IDOK : Password));
}

} // namespace panel_ui
