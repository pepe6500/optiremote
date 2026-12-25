#include "PanelState.h"

// The "Internet" tab: reaching this PC at an ordinary web address.
namespace panel_ui {

std::optional<QrCode> internetQr;

namespace {
InternetText words;
std::string qrText;
bool addressCopied = false, changing = false;
int troubleH = 0, loginsH = 0;

constexpr int kLeft = 36, kLine = 18;

std::wstring S(Say what) { return say(model.language, what); }

ComPtr<IDWriteTextLayout> wrapped(const std::wstring &text, IDWriteTextFormat *fmt, float w) {
    ComPtr<IDWriteTextLayout> out;
    if (fmt && !text.empty() && w > 0 &&
        SUCCEEDED(theme.dwFactory->CreateTextLayout(text.c_str(), UINT32(text.size()), fmt, w, 10000.0f, &out)))
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    return out;
}
int wrappedHeight(const std::wstring &text, IDWriteTextFormat *fmt) {
    auto layout = wrapped(text, fmt, pxf(float(width - kLeft * 2)));
    DWRITE_TEXT_METRICS m{};
    if (!layout || FAILED(layout->GetMetrics(&m))) return 0;
    return int(std::ceil(m.height / pxf(1.0f))) + 2;
}

// Where each part of the card starts, from its top edge.
struct Places {
    int trouble, address, buttons, ports, logins, end;
};
Places places() {
    Places p{};
    p.trouble = 70;
    p.address = p.trouble + (troubleH ? troubleH + 10 : 0);
    p.buttons = p.address + 24 + kLine * 2 + 8;
    p.ports = p.buttons + 30 + 24;
    p.logins = p.ports + 22 + kLine + 20 * 2 + kLine + 4 + 24;
    p.end = p.logins + 22 + loginsH + 14;
    return p;
}
bool expanded() { return shareTab == ShareTab::Internet && model.internet.enabled; }
void shown(int id, bool on) { controls[id].visible = on; }
} // namespace

bool isInternetText(int id) { return id >= NetTitle && id <= NetLogins; }

float internetCardHeight() {
    if (!model.internet.supported) return 72.0f;
    return model.internet.enabled ? float(places().end) : 112.0f;
}

void renderInternet(bool languageChanged) {
    const auto &now = model.internet;
    const bool here = shareTab == ShareTab::Internet, open = expanded();
    words = describe(now, model.language);
    if (languageChanged) {
        set(TabInternet, S(Say::Tab));
        set(NetTitle, S(Say::Title));
        set(NetSettings, S(Say::Settings));
        set(NetRetry, S(Say::Retry));
        set(NetPortsTitle, S(Say::PortsTitle));
        set(NetPortsHint, S(Say::PortsHint));
        set(NetLoginsTitle, S(Say::LoginsTitle));
        set(NetSignOut, S(Say::SignOutEveryone));
    }
    set(NetCopyBtn, addressCopied ? T(tv::i18n::Key::BtnCopied) : S(Say::Copy));
    set(NetSubtitle, words.subtitle);
    set(NetTrouble, words.trouble);
    set(NetUrl, tv::i18n::toWide(now.url));
    set(NetCertificate, words.certificate);
    set(NetHomeAddress, words.homeAddress);
    set(NetLogins, words.logins);
    // Read out as one sentence per row; the drawing puts the same values in columns.
    for (size_t row = 0; row < words.ports.size(); ++row) {
        const auto &head = words.ports[0], &r = words.ports[row];
        set(NetPortsHead + int(row), row == 0 ? r.kind + L", " + r.outside + L", " + r.inside + L", " + r.pc
                                              : r.kind + L", " + head.outside + L" " + r.outside + L", " + head.inside + L" " +
                                                    r.inside + L", " + head.pc + L" " + r.pc);
    }
    if (qrText != now.url) {
        qrText = now.url;
        internetQr.reset();
        if (!qrText.empty()) internetQr = QrCode::encodeText(qrText.c_str());
    }

    for (int id : {NetTitle, NetSubtitle, NetToggle}) shown(id, here);
    shown(NetSettings, here && now.supported);
    shown(NetTrouble, open && !words.trouble.empty());
    const bool canRetry = std::any_of(now.problems.begin(), now.problems.end(),
                                      [](const InternetProblem &p) { return p.area != "password" && p.code != "acme-rate-limited"; });
    shown(NetRetry, open && canRetry);
    for (int id : {NetCopyBtn, NetUrl, NetCertificate, NetHomeAddress, NetPortsTitle, NetPortsHead, NetPortTcp, NetPortUdp,
                   NetPortsHint, NetLoginsTitle, NetSignOut, NetLogins})
        shown(id, open);
    shown(NetQrBtn, open && internetQr.has_value() && !compact());
    controls[NetToggle].enabled = model.reachable && now.supported && !changing;
    controls[NetSettings].enabled = model.reachable && !changing;
    controls[NetRetry].enabled = model.reachable && !changing;
    controls[NetSignOut].enabled = model.reachable && !changing;
    controls[NetCopyBtn].enabled = !now.url.empty();

    const int nextTrouble = open ? wrappedHeight(words.trouble, fmtSmall.Get()) : 0;
    const int nextLogins = open ? wrappedHeight(words.logins, fmtSmall.Get()) : 0;
    if (nextTrouble != troubleH || nextLogins != loginsH) {
        troubleH = nextTrouble;
        loginsH = nextLogins;
        if (here) layout();
    } else if (here) {
        InvalidateRect(window, nullptr, FALSE);
    }
}

void layoutInternet(int cardTop) {
    const Places p = places();
    const int full = width - kLeft * 2, besideQr = compact() ? full : full - 88 - 16;
    auto buttonWidth = [](int id) {
        return std::max(84, int(std::ceil(measureTextWidth(controls[id].text, fmtSemiBold.Get()) / pxf(1.0f))) + 32);
    };
    putScrollable(NetTitle, kLeft, cardTop + 14, width - 122, 21);
    putScrollable(NetSubtitle, kLeft, cardTop + 37, width - 122, 18);
    putScrollable(NetToggle, width - kLeft - 38, cardTop + 22, 38, 22);
    if (!model.internet.enabled) {
        putScrollable(NetSettings, kLeft, cardTop + 66, buttonWidth(NetSettings), 30);
        return;
    }
    putScrollable(NetTrouble, kLeft, cardTop + p.trouble, full, troubleH);
    putScrollable(NetUrl, kLeft, cardTop + p.address, besideQr, 22);
    putScrollable(NetCertificate, kLeft, cardTop + p.address + 24, besideQr, kLine);
    putScrollable(NetHomeAddress, kLeft, cardTop + p.address + 24 + kLine, besideQr, kLine);
    putScrollable(NetQrBtn, width - kLeft - 88, cardTop + p.address + 2, 88, 88);
    // The longer words of some languages are cut short in a narrow window.
    const int wanted = buttonWidth(NetCopyBtn) + 20 + buttonWidth(NetSettings) + buttonWidth(NetRetry), room = full - 16;
    int x = kLeft;
    for (int id : {NetCopyBtn, NetSettings, NetRetry}) {
        int w = id == NetCopyBtn ? buttonWidth(id) + 20 : buttonWidth(id);
        if (wanted > room) w = w * room / wanted;
        putScrollable(id, x, cardTop + p.buttons, w, 30);
        x += w + 8;
    }
    int y = cardTop + p.ports;
    putScrollable(NetPortsTitle, kLeft, y, full, 20);
    putScrollable(NetPortsHead, kLeft, y += 22, full, kLine);
    putScrollable(NetPortTcp, kLeft, y += kLine, full, 20);
    putScrollable(NetPortUdp, kLeft, y += 20, full, 20);
    putScrollable(NetPortsHint, kLeft, y += 24, full, kLine);
    const int signOutW = buttonWidth(NetSignOut);
    putScrollable(NetLoginsTitle, kLeft, cardTop + p.logins, full - signOutW - 8, 20);
    putScrollable(NetSignOut, width - kLeft - signOutW, cardTop + p.logins - 5, signOutW, 26);
    putScrollable(NetLogins, kLeft, cardTop + p.logins + 22, full, loginsH);
}

void drawInternetText(int id, float w, float h) {
    const auto &text = controls[id].text;
    if (id == NetTrouble || id == NetLogins) {
        if (auto layout = wrapped(text, fmtSmall.Get(), w)) {
            auto brush = makeBrush(id == NetTrouble ? warnOrange : muted);
            theme.drawingTarget()->DrawTextLayout(D2D1::Point2F(0, 0), layout.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        return;
    }
    if (id >= NetPortsHead && id <= NetPortUdp) {
        const size_t row = size_t(id - NetPortsHead);
        if (row >= words.ports.size()) return;
        const auto &r = words.ports[row];
        auto *fmt = row == 0 ? fmtSmall.Get() : fmtMedium.Get();
        const float at[] = {0.0f, 0.15f, 0.42f, 0.69f, 1.0f};
        const std::wstring *cells[] = {&r.kind, &r.outside, &r.inside, &r.pc};
        for (int i = 0; i < 4; ++i)
            drawText(*cells[i], fmt, w * at[i], 0.0f, w * (at[i + 1] - at[i]) - pxf(6.0f), h, row == 0 ? muted : ink);
        return;
    }
    const bool heading = id == NetPortsTitle || id == NetLoginsTitle;
    auto *fmt = id == NetTitle ? fmtHost.Get() : id == NetUrl ? fmtPeer.Get() : heading ? fmtMedium.Get() : fmtSmall.Get();
    drawText(text, fmt, 0.0f, 0.0f, w, h, id == NetTitle || id == NetUrl || heading ? ink : muted);
}

void drawInternetCard(float cardTop) {
    if (!model.internet.enabled || currentCardH < 120.0f) return;
    const Places p = places();
    auto brush = makeBrush(dividerLine);
    for (int y : {61, p.ports - 12, p.logins - 12})
        theme.drawingTarget()->DrawLine(D2D1::Point2F(pxf(kLeft), pxf(cardTop + float(y))),
                                        D2D1::Point2F(pxf(float(width - kLeft)), pxf(cardTop + float(y))), brush.Get(), 1.0f);
}

void copiedInternetAddress(bool copied) {
    addressCopied = copied;
    if (!copied) KillTimer(window, 15);
    render();
}

namespace {
struct ChangeResult {
    bool fromDialog = false;
    std::string code, error;   // Empty when the host took the change
    Internet now;
};
} // namespace

bool sendInternetChange(const std::string &payload, bool fromDialog) {
    if (changing) return false;
    changing = true;
    renderInternet(false);
    std::thread([owner = window, body = payload, fromDialog]() mutable {
        auto result = std::make_unique<ChangeResult>();
        result->fromDialog = fromDialog;
        const std::wstring headers = jsonHeaders();
        tv::http::RequestOptions options;
        options.method = L"POST";
        options.path = L"/api/internet";
        options.headers = headers.c_str();
        options.body = body;
        options.maxBytes = 256 * 1024;
        auto answer = tv::http::requestDirect(L"127.0.0.1", apiPort(), options, 2000, 2000, 3000, 20000);
        SecureZeroMemory(body.data(), body.size());
        auto doc = tv::JsonDoc::parse(answer.body);
        if (answer.transportOk && answer.status == 200 && doc) {
            result->now = readInternet(doc.root());
        } else {
            result->code = doc ? doc.root().str("code") : std::string{};
            result->error = doc ? doc.root().str("error") : std::string{};
            if (result->code.empty()) result->code = "unreachable";
        }
        if (PostMessageW(owner, internetDone, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
    }).detach();
    return true;
}

void finishInternetChange(LPARAM raw) {
    std::unique_ptr<ChangeResult> result(reinterpret_cast<ChangeResult *>(raw));
    changing = false;
    if (!window || !result || model.shareActive) return; // The address and the sign-ins stay out of a guest's sight
    const bool taken = result->code.empty();
    if (taken) model.internet = std::move(result->now);
    render();
    const auto message = taken ? std::wstring{}
        : refusalText(model.language, result->code, result->error, model.internet.minPasswordLength);
    if (result->fromDialog) finishInternetDialog(result->code, message);
    else if (!taken && model.internet.supported && result->code != "unreachable" && result->code != "save-failed")
        openInternetDialog(message);   // Something is missing that only the settings can provide
    else if (!taken) MessageBoxW(window, message.c_str(), T(tv::i18n::Key::AppTitle).c_str(), MB_ICONWARNING);
    refresh();
}

void activateInternet(int id) {
    switch (id) {
    case NetToggle:
        if (!model.internet.enabled && !model.internet.ready()) return openInternetDialog();
        sendInternetChange(model.internet.enabled ? R"({"enabled":false})" : R"({"enabled":true})", false);
        return;
    case NetRetry: sendInternetChange(R"({"retry":true})", false); return;
    case NetSignOut: sendInternetChange(R"({"signOutEveryone":true})", false); return;
    case NetCopyBtn: return copyTextToClipboard(tv::i18n::toWide(model.internet.url), 15);
    case NetSettings: return openInternetDialog();
    }
}

} // namespace panel_ui
