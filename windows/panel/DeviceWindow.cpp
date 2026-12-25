#include "DeviceWindow.h"
#include "PanelState.h"
#include <ctime>
#include <memory>
#include <thread>
#include <uxtheme.h>

namespace panel_ui {
namespace {
using tv::i18n::Key;

constexpr wchar_t kClass[] = L"TailRemote.Devices";
constexpr UINT kLoaded = WM_APP + 1, kRemoved = WM_APP + 2;
constexpr UINT_PTR kReload = 1;
enum Id { List = 101, Left, Right };
// Removing is asked about in this window, because it closes by itself when a guest takes over.
enum class Ask { Nothing, One, All };

struct Row {
    std::string id;
    std::wstring name;
    int64_t lastSeen = 0;
    bool connected = false;
    bool operator==(const Row &) const = default;
};

struct Devices {
    HWND window = nullptr, note = nullptr, list = nullptr, left = nullptr, right = nullptr;
    HFONT font = nullptr;
    HBRUSH back = nullptr;
    std::vector<Row> rows;
    Ask ask = Ask::Nothing;
    Row asked;
    bool loaded = false, failed = false, removing = false;
};
Devices ui;

std::wstring whenText(const Row &row) {
    if (row.connected) return T(Key::PairedConnected);
    const time_t at = time_t(row.lastSeen);
    tm local{};
    if (localtime_s(&local, &at)) return {};
    const SYSTEMTIME st{WORD(local.tm_year + 1900), WORD(local.tm_mon + 1), 0, WORD(local.tm_mday),
                        WORD(local.tm_hour), WORD(local.tm_min), 0, 0};
    wchar_t date[80]{}, clock[80]{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, date, 80, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, clock, 80);
    return tv::i18n::format(T(Key::PairedLastUsedFmt), L"{time}", std::wstring(date) + L" " + clock);
}

int selected() { return ui.list ? ListView_GetNextItem(ui.list, -1, LVNI_SELECTED) : -1; }

void select(int index) {
    if (index < 0 || index >= int(ui.rows.size())) return;
    ListView_SetItemState(ui.list, index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(ui.list, index, FALSE);
}

void update() {
    const bool asking = ui.ask != Ask::Nothing;
    std::wstring note = ui.ask == Ask::One ? tv::i18n::format(T(Key::PairedRemoveAskFmt), L"{name}", ui.asked.name)
                        : asking           ? T(Key::PairedRemoveAllAsk)
                        : ui.failed        ? T(Key::PairedFailed)
                        : ui.loaded && ui.rows.empty() ? T(Key::PairedEmpty)
                                                       : T(Key::PairedNote);
    if (getText(ui.note) != note) SetWindowTextW(ui.note, note.c_str());
    SetWindowTextW(ui.left, T(asking ? Key::VddCancelBtn : Key::PairedRemoveAll).c_str());
    SetWindowTextW(ui.right, T(Key::PairedRemove).c_str());
    EnableWindow(ui.left, asking || (!ui.rows.empty() && !ui.removing));
    EnableWindow(ui.right, asking || (selected() >= 0 && !ui.removing));
    InvalidateRect(ui.note, nullptr, TRUE);
    InvalidateRect(ui.left, nullptr, FALSE);
    InvalidateRect(ui.right, nullptr, FALSE);
}

void setAsk(Ask next) {
    if (next == Ask::One) {
        const int at = selected();
        if (at < 0) return;
        ui.asked = ui.rows[size_t(at)];
    }
    ui.ask = next;
    ui.failed = false;
    update();
    // The safe answer has the focus, and a screen reader reads the question.
    SetFocus(next == Ask::Nothing ? ui.list : ui.left);
    if (next != Ask::Nothing) NotifyWinEvent(EVENT_SYSTEM_ALERT, ui.note, OBJID_CLIENT, CHILDID_SELF);
}

void load(HWND w) {
    std::thread([w] {
        std::unique_ptr<std::vector<Row>> rows;
        if (auto conn = tv::http::connectDirect(L"127.0.0.1", apiPort(), 2000, 2000, 2000, 4000)) {
            if (auto doc = request(conn, L"/api/direct/devices"); doc && doc["devices"].isArray()) {
                rows = std::make_unique<std::vector<Row>>();
                doc["devices"].forEachArray([&](tv::JsonVal v) {
                    rows->push_back({v.str("id"), wide(v.str("name")), v.i64("lastSeen"), v.boolean("connected", false)});
                });
            }
        }
        if (rows && PostMessageW(w, kLoaded, 0, LPARAM(rows.get()))) rows.release();
    }).detach();
}

void show(std::vector<Row> rows) {
    if (ui.loaded && rows == ui.rows) return;
    const int at = selected();
    const std::string kept = at >= 0 ? ui.rows[size_t(at)].id : std::string();
    ui.rows = std::move(rows);
    ui.loaded = true;
    SendMessageW(ui.list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(ui.list);
    int next = std::clamp(at, 0, std::max(0, int(ui.rows.size()) - 1));
    for (int i = 0; i < int(ui.rows.size()); ++i) {
        Row &row = ui.rows[size_t(i)];
        std::wstring when = whenText(row);
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = i;
        item.pszText = row.name.data();
        ListView_InsertItem(ui.list, &item);
        ListView_SetItemText(ui.list, i, 1, when.data());
        if (row.id == kept) next = i;
    }
    select(next);
    SendMessageW(ui.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(ui.list, nullptr, TRUE);
    update();
}

void removeAsked() {
    auto body = tv::MutJsonDoc::object();
    if (ui.ask == Ask::All) body.root().set("all", true);
    else body.root().set("id", ui.asked.id);
    ui.removing = true;
    setAsk(Ask::Nothing);
    std::thread([w = ui.window, text = body.dump()] {
        bool ok = false;
        if (auto conn = tv::http::connectDirect(L"127.0.0.1", apiPort(), 2000, 2000, 2000, 4000))
            ok = bool(request(conn, L"/api/direct/devices/remove", text));
        PostMessageW(w, kRemoved, ok, 0);
    }).detach();
}

void arrange(HWND w, int dpiNow) {
    const auto dpx = [dpiNow](int n) { return MulDiv(n, dpiNow * theme.textScale, 9600); };
    HFONT font = CreateFontW(-dpx(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_NATURAL_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    for (HWND h : {ui.note, ui.list}) SendMessageW(h, WM_SETFONT, WPARAM(font), TRUE);
    if (ui.font) DeleteObject(ui.font);
    ui.font = font;
    RECT r{};
    GetClientRect(w, &r);
    const int pad = dpx(16), noteH = dpx(42), buttonH = dpx(32), buttonW = dpx(120);
    const int inner = r.right - 2 * pad, buttonY = r.bottom - pad - buttonH, listY = pad + noteH + dpx(8);
    MoveWindow(ui.note, pad, pad, inner, noteH, TRUE);
    MoveWindow(ui.list, pad, listY, inner, buttonY - dpx(12) - listY, TRUE);
    MoveWindow(ui.left, pad, buttonY, buttonW, buttonH, TRUE);
    MoveWindow(ui.right, r.right - pad - buttonW, buttonY, buttonW, buttonH, TRUE);
    const int columns = inner - GetSystemMetricsForDpi(SM_CXVSCROLL, UINT(dpiNow)) - dpx(4);
    const int names = columns * 42 / 100;
    ListView_SetColumnWidth(ui.list, 0, names);
    ListView_SetColumnWidth(ui.list, 1, columns - names);
}

void applyColors(HWND w) {
    BOOL dark = theme.darkMode;
    DwmSetWindowAttribute(w, 20, &dark, sizeof dark);
    if (ui.back) DeleteObject(ui.back);
    ui.back = CreateSolidBrush(theme.card);
    SetWindowTheme(ui.list, theme.darkMode ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    ListView_SetBkColor(ui.list, theme.card);
    ListView_SetTextBkColor(ui.list, theme.card);
    ListView_SetTextColor(ui.list, theme.ink);
    InvalidateRect(w, nullptr, TRUE);
}

void create(HWND w) {
    const auto child = [w](DWORD ex, const wchar_t *cls, DWORD style, int id) {
        return CreateWindowExW(ex, cls, L"", WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1, w, HMENU(INT_PTR(id)),
                               GetModuleHandleW(nullptr), nullptr);
    };
    ui.window = w;
    ui.note = child(0, L"STATIC", SS_NOPREFIX, 0);
    ui.list = child(0, WC_LISTVIEWW, WS_TABSTOP | WS_BORDER | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL | LVS_SHOWSELALWAYS, List);
    ui.left = child(0, L"BUTTON", WS_TABSTOP | BS_OWNERDRAW, Left);
    ui.right = child(0, L"BUTTON", WS_TABSTOP | BS_OWNERDRAW, Right);
    SetWindowTextW(ui.list, T(Key::PairedTitle).c_str());
    ListView_SetExtendedListViewStyle(ui.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    LVCOLUMNW column{};
    column.mask = LVCF_WIDTH;
    column.cx = 1;
    ListView_InsertColumn(ui.list, 0, &column);
    ListView_InsertColumn(ui.list, 1, &column);
    for (HWND h : {ui.left, ui.right}) SetWindowSubclass(h, hoverProc, 1, 0);
    applyColors(w);
    arrange(w, int(GetDpiForWindow(w)));
    update();
    SetFocus(ui.list);
    load(w);
    SetTimer(w, kReload, 3000, nullptr);
}

LRESULT CALLBACK devicesProc(HWND w, UINT msg, WPARAM a, LPARAM b) {
    switch (msg) {
    case WM_CREATE: create(w); return 0;
    case WM_SETFOCUS: SetFocus(ui.ask == Ask::Nothing ? ui.list : ui.left); return 0;
    case WM_TIMER: load(w); return 0;
    case kLoaded: {
        std::unique_ptr<std::vector<Row>> rows(reinterpret_cast<std::vector<Row> *>(b));
        if (ui.ask == Ask::Nothing) show(std::move(*rows)); // not under the question
        return 0;
    }
    case kRemoved:
        ui.removing = false;
        ui.failed = !a;
        update();
        load(w);
        refresh();
        return 0;
    case WM_NOTIFY: {
        const auto &n = *reinterpret_cast<const NMHDR *>(b);
        if (n.hwndFrom != ui.list) break;
        if (n.code == LVN_ITEMCHANGED) update();
        if (n.code == LVN_KEYDOWN && reinterpret_cast<const NMLVKEYDOWN *>(b)->wVKey == VK_DELETE && ui.ask == Ask::Nothing && !ui.removing)
            setAsk(Ask::One);
        return 0;
    }
    case WM_COMMAND: {
        const bool asking = ui.ask != Ask::Nothing;
        int id = LOWORD(a);
        if (id == IDOK) id = GetFocus() == ui.left ? int(Left) : GetFocus() == ui.right ? int(Right) : 0;
        if (id == IDCANCEL) {
            if (asking) setAsk(Ask::Nothing);
            else DestroyWindow(w);
        } else if (id == Left) {
            setAsk(asking ? Ask::Nothing : Ask::All);
        } else if (id == Right) {
            if (asking) removeAsked();
            else setAsk(Ask::One);
        }
        return 0;
    }
    case WM_DRAWITEM: {
        const auto &d = *reinterpret_cast<const DRAWITEMSTRUCT *>(b);
        drawDialogButton(d, false);
        return TRUE;
    }
    case WM_CTLCOLORSTATIC:
        SetBkColor(HDC(a), theme.card);
        SetTextColor(HDC(a), ui.ask != Ask::Nothing || ui.failed ? theme.ink : theme.muted);
        return LRESULT(ui.back);
    case WM_ERASEBKGND: {
        RECT r{};
        GetClientRect(w, &r);
        FillRect(HDC(a), &r, ui.back);
        return 1;
    }
    case WM_DPICHANGED: {
        const auto &r = *reinterpret_cast<const RECT *>(b);
        SetWindowPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        arrange(w, HIWORD(a));
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
        colors();
        applyColors(w);
        return 0;
    case WM_DESTROY:
        KillTimer(w, kReload);
        if (ui.font) DeleteObject(ui.font);
        if (ui.back) DeleteObject(ui.back);
        ui = {};
        return 0;
    }
    return DefWindowProcW(w, msg, a, b);
}
} // namespace

void openDevicesWindow() {
    if (ui.window) {
        SetForegroundWindow(ui.window);
        return;
    }
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    if (!GetClassInfoW(instance, kClass, &wc)) {
        INITCOMMONCONTROLSEX lists{sizeof lists, ICC_LISTVIEW_CLASSES};
        InitCommonControlsEx(&lists);
        wc.lpfnWndProc = devicesProc;
        wc.hInstance = instance;
        wc.lpszClassName = kClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
        RegisterClassW(&wc);
    }
    constexpr DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT r{0, 0, px(510), px(340)}, owner{};
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, UINT(dpi));
    GetWindowRect(mainWindow, &owner);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(mainWindow, MONITOR_DEFAULTTONEAREST), &mi);
    const int w = std::min<int>(r.right - r.left, mi.rcWork.right - mi.rcWork.left);
    const int h = std::min<int>(r.bottom - r.top, mi.rcWork.bottom - mi.rcWork.top);
    const int x = std::clamp<int>((owner.left + owner.right - w) / 2, mi.rcWork.left, mi.rcWork.right - w);
    const int y = std::clamp<int>((owner.top + owner.bottom - h) / 2, mi.rcWork.top, mi.rcWork.bottom - h);
    CreateWindowExW(0, kClass, T(Key::PairedTitle).c_str(), style | WS_VISIBLE, x, y, w, h, mainWindow, nullptr, instance, nullptr);
}

void closeDevicesWindow() {
    if (ui.window) DestroyWindow(ui.window);
}

bool devicesWindowTakes(MSG *msg) { return ui.window && IsDialogMessageW(ui.window, msg); }
} // namespace panel_ui
