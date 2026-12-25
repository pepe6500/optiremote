#include "ShareRoutes.h"
#include "GuestPolicy.h"
#include <cctype>

namespace tv::host_detail {
namespace {
constexpr const char* kGuestCookie = "tr_guest";

void replyCode(Res& res, int status, const char* code, std::string_view error, int retryAfter = 0) {
    auto doc = MutJsonDoc::object();
    doc.root().set("error", error).set("code", code);
    if (retryAfter > 0) {
        doc.root().set("retryAfter", retryAfter);
        res.set_header("Retry-After", std::to_string(retryAfter));
    }
    reply(res, doc, status);
}

void setGuestCookie(Res& res, const std::string& ticket, int seconds, bool secure) {
    std::string cookie = std::string(kGuestCookie) + "=" + ticket + "; HttpOnly; SameSite=Strict; Path=/; Max-Age=" +
                         std::to_string(seconds);
    if (secure) cookie += "; Secure";
    res.set_header("Set-Cookie", std::move(cookie));
}

bool sameOrigin(const Req& r, bool secure) {
    const std::string expected = (secure ? "https://" : "http://") + r.get_header_value("Host");
    return _stricmp(r.get_header_value("Origin").c_str(), expected.c_str()) == 0;
}

bool updateRunning(HostState& state) {
    const auto phase = state.updaterMgr.snapshot().phase;
    return phase == updater::RemotePhase::Downloading || phase == updater::RemotePhase::Verifying ||
           phase == updater::RemotePhase::Installing;
}

// Addresses a guest can open. The code sits after '#', which browsers and the link previews
// of messengers never send, so opening the link neither uses the code nor asks for control.
// The internet address comes first: it also works for someone at home, the others only work there.
void writeGuestLinks(MutJsonVal out, const DirectConfig& cfg, const std::string& internetUrl, const std::string& code) {
    if (!internetUrl.empty()) {
        const std::string name = internetUrl.substr(internetUrl.find("//") + 2);
        out.pushObj().set("label", name).set("address", name).set("internet", true)
            .set("url", internetUrl + "/#share=" + code);
    }
    if (!cfg.enabled) return;
    for (const auto& iface : listDirectInterfaces()) {
        out.pushObj()
            .set("label", iface.label)
            .set("address", iface.address)
            .set("url", directBaseURL(iface.address, cfg.port) + "/#share=" + code);
    }
}
} // namespace

std::string guestTicket(const Req& r) {
    std::string ticket;
    extractCookie(r, kGuestCookie, ticket);
    return ticket;
}

bool isShareRoute(std::string_view path) {
    return path == "/api/share/request" || path == "/api/share/guest" || path == "/api/share/leave";
}

void dropEndedGuests(HostState& state) {
    std::vector<std::shared_ptr<Session>> ended;
    {
        std::lock_guard lock(state.mutex);
        for (auto it = state.sessions.begin(); it != state.sessions.end();) {
            if (it->second.guest.empty() || state.share.alive(it->second.guest)) {
                ++it;
                continue;
            }
            ended.push_back(std::move(it->second.session));
            it = state.sessions.erase(it);
        }
    }
    if (ended.empty()) return;
    for (const auto& s : ended) s->endWith("share-ended");
    Sleep(40);  // lets the message leave before the connection goes away
}

GuestGate admitGuest(HostState& state, const Req& r, Res& res, const GuestDoor& door) {
    const bool shareRoute = isShareRoute(r.path);
    const std::string guest = state.share.guestFor(guestTicket(r));
    if (!shareRoute && guest.empty()) return GuestGate::NotGuest;
    if (!share::guestMayCall(r.method, r.path)) {
        replyCode(res, 403, "guest-not-allowed", "Not available during a temporary share.");
        return GuestGate::Handled;
    }
    if (r.method != "GET" && r.method != "HEAD") {
        if (!sameOrigin(r, door.secure)) {
            replyError(res, "Open this action from OptiRemote.", 403);
            return GuestGate::Handled;
        }
        if (shareRoute && r.contentLength > kShareBodyLimit) {
            replyError(res, "Request body too large", 413);
            return GuestGate::Handled;
        }
        if (!checkBodyLimit(r, res)) return GuestGate::Handled;
    }
    r.guest = guest;
    return GuestGate::Allowed;
}

void registerGuestRoutes(http::Server& srv, HostState& state, const GuestDoor& door) {
    srv.Post("/api/share/request", [&state, door](const Req& r, Res& res) {
        auto doc = parseBody(r.body);
        if (!doc || !doc.root().isObject()) return replyError(res, "Invalid JSON body", 400);
        const std::string peer = door.peer(r);
        std::string ticket;
        int wait = 0;
        const auto result = state.share.request(doc.root().str("code"), doc.root().str("name"), peer,
                                                door.internet ? share::Via::Internet : share::viaForAddress(peer),
                                                ticket, &wait);
        switch (result) {
        case share::RequestResult::Ok: break;
        case share::RequestResult::TooManyTries:
            return replyCode(res, 429, "share-wait", "Too many attempts. Try again in a minute.", wait);
        case share::RequestResult::BadName:
            return replyCode(res, 400, "share-name", "Enter your name.");
        case share::RequestResult::WrongCode:
            return replyCode(res, 401, "share-code", "This code is wrong, already used or expired.");
        case share::RequestResult::NoRandom:
            return replyError(res, "Could not create a guest ticket.", 500);
        }
        setGuestCookie(res, ticket, state.share.cookieSeconds(ticket), door.secure);
        auto out = MutJsonDoc::object();
        out.root().set("state", "requested").set("remainingMs", state.share.guestView(ticket).remainingMs);
        reply(res, out);
    });
    srv.Get("/api/share/guest", [&state, door](const Req& r, Res& res) {
        const std::string ticket = guestTicket(r);
        const auto view = state.share.guestView(ticket);
        auto out = MutJsonDoc::object();
        const char* name = "none";
        switch (view.state) {
        case share::TicketState::Requested: name = "requested"; break;
        case share::TicketState::Active: name = "active"; break;
        case share::TicketState::Ended: name = "ended"; break;
        case share::TicketState::Unknown: break;
        }
        out.root().set("state", name).set("remainingMs", view.remainingMs);
        if (view.state == share::TicketState::Ended) out.root().set("end", share::endName(view.end));
        if (view.state == share::TicketState::Active) {
            // The clock starts at approval, so the cookie is cut to the time that is really left.
            setGuestCookie(res, ticket, state.share.cookieSeconds(ticket), door.secure);
        } else if (view.state == share::TicketState::Unknown && !ticket.empty()) {
            setGuestCookie(res, {}, 0, door.secure);
        }
        reply(res, out);
    });
    srv.Post("/api/share/leave", [&state, door](const Req& r, Res& res) {
        state.share.leave(guestTicket(r));
        dropEndedGuests(state);
        setGuestCookie(res, {}, 0, door.secure);
        replyEmpty(res);
    });
}

void writeShareState(MutJsonVal out, HostState& state, const share::OwnerView& view) {
    bool connected = false;
    {
        std::lock_guard lock(state.mutex);
        for (const auto& [id, active] : state.sessions) connected |= !active.guest.empty();
    }
    out.set("phase", share::phaseName(view.phase))
       .set("minutes", view.minutes)
       .set("remainingMs", view.remainingMs)
       .set("connected", connected);
    if (view.phase == share::Phase::Requested) {
        out.set("request", view.request).set("via", view.via == share::Via::Internet ? "internet" : "lan");
    }
    if (!view.guestName.empty()) out.set("guestName", view.guestName);
    if (view.lastEnd != share::End::None) out.set("lastEnd", share::endName(view.lastEnd));
}

void registerShareRoutes(http::Server& srv, HostState& state) {
    const auto shareDoc = [&state](std::string_view window) {
        auto out = MutJsonDoc::object();
        writeShareState(out.root(), state, state.share.view(window));
        return out;
    };
    srv.Get("/api/share", [&state, shareDoc](const Req& r, Res& res) {
        if (!state.local(r)) return replyError(res, "Local access required.", 403);
        reply(res, shareDoc(r.get_param_value("window")));
    });
    srv.Post("/api/share", [&state](const Req& r, Res& res) {
        if (!state.local(r)) return replyError(res, "Local access required.", 403);
        auto doc = parseBody(r.body);
        if (!doc || !doc.root().isObject()) return replyError(res, "Invalid JSON body", 400);
        DirectConfig cfg;
        {
            std::lock_guard lock(state.mutex);
            cfg = state.directCfg;
        }
        const std::string internetUrl = state.internetUrl ? state.internetUrl() : std::string{};
        if (!cfg.enabled && internetUrl.empty()) {
            return replyCode(res, 409, "direct-off", "Direct Network is off, so nobody could open the link.");
        }
        if (updateRunning(state)) return replyCode(res, 409, "share-updating", "OptiRemote is being updated.");
        share::Created made;
        switch (state.share.create(doc.root().i32("minutes", 0), made)) {
        case share::CreateResult::Ok: break;
        case share::CreateResult::Busy: return replyCode(res, 409, "share-busy", "A temporary share is already open.");
        case share::CreateResult::BadMinutes: return replyError(res, "Choose 15, 30 or 60 minutes.", 400);
        case share::CreateResult::NoRandom: return replyError(res, "Could not create a code.", 500);
        }
        auto out = MutJsonDoc::object();
        out.root().set("code", share::groupedCode(made.code)).set("window", made.window)
                  .set("remainingMs", share::kCodeLifeMs);
        writeGuestLinks(out.root().addArr("links"), cfg, internetUrl, made.code);
        reply(res, out);
    });
    srv.Post("/api/share/decision", [&state](const Req& r, Res& res) {
        if (!state.local(r)) return replyError(res, "Local access required.", 403);
        auto doc = parseBody(r.body);
        if (!doc || !doc.root().isObject()) return replyError(res, "Invalid JSON body", 400);
        const bool allow = doc.root().boolean("allow", false);
        if (allow && updateRunning(state)) {
            return replyCode(res, 409, "share-updating", "OptiRemote is being updated.");
        }
        const auto decide = [&](bool yes) {
            return state.share.decide(doc.root().str("window"), doc.root().str("request"), yes);
        };
        // The guest can read this PC's screen and files, so from here on there is no passcode to
        // find, on disk either. Nobody is paired between these two steps.
        std::lock_guard changing(state.pairing.changing);
        std::string err;
        if (allow && !removeCodeHeld(state, &err)) {
            decide(false);
            return replyError(res, err.empty() ? "Could not put the passcode away." : err, 500);
        }
        if (!decide(allow)) {
            return replyCode(res, 409, "share-gone", "This request is no longer open.");
        }
        replyEmpty(res);
    });
    srv.Post("/api/share/end", [&state](const Req& r, Res& res) {
        if (!state.local(r)) return replyError(res, "Local access required.", 403);
        state.share.end(state.share.locked() ? share::End::OwnerEnded : share::End::Cancelled);
        dropEndedGuests(state);
        replyEmpty(res);
    });
}

bool refuseWhileShared(HostState& state, const Req& r, Res& res) {
    if (!r.path.starts_with("/api/") || !state.share.locked()) return false;
    const bool reading = r.method == "GET" || r.method == "HEAD";
    if (reading && (r.path == "/api/status" || r.path == "/api/device" || r.path == "/api/share")) return false;
    if (r.method == "POST" && r.path == "/api/share/end") return false;
    replyCode(res, 423, "share-active", "Locked while this PC is shared. End the share first.");
    return true;
}

MutJsonDoc guestStatusDoc(HostState& state, const Req& r) {
    std::string ticket = guestTicket(r);
    const auto view = state.share.guestView(ticket);
    const auto outputs = state.available();
    auto doc = MutJsonDoc::object();
    auto root = doc.root();
    root.set("name", deviceName())
        .set("platform", "windows")
        .set("deviceType", deviceType())
        .set("url", "")
        .set("screenRecording", !outputs.empty())
        .set("accessibility", true)
        .set("sameDevice", false)
        .set("localSettings", false)
        .set("displayModes", false)
        .set("virtualDisplays", false);
    auto codecs = root.addArr("codecs");
    if (state.rtc.hevcSupported()) codecs.push("H265");
    codecs.push("H264");
    auto screens = root.addArr("displays");
    for (const auto& d : outputs) {
        const int w = d.bounds.right - d.bounds.left, h = d.bounds.bottom - d.bounds.top;
        screens.pushObj()
            .set("id", d.id).set("name", d.id)
            .set("width", MulDiv(w, 96, d.dpi)).set("height", MulDiv(h, 96, d.dpi))
            .set("pixelWidth", w).set("pixelHeight", h)
            .set("refreshRate", d.refreshRate).set("primary", d.primary).set("isVirtual", false)
            .set("hdr", d.hdr);
    }
    root.addObj("guest").set("name", view.name).set("remainingMs", view.remainingMs);
    return doc;
}

void tickShare(HostState& state) {
    bool connected = false;
    {
        std::lock_guard lock(state.mutex);
        for (const auto& [id, active] : state.sessions) connected |= !active.guest.empty();
    }
    state.share.tick(connected);
    dropEndedGuests(state);
    ensureCode(state);  // after a share there is a new passcode
}

} // namespace tv::host_detail
