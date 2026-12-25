#pragma once
#include "../HostInternal.h"

// Connects the temporary share (Share.h) to HTTP. Two sides:
//
//  - registerShareRoutes(): this PC's own windows, on the loopback server.
//  - GuestDoor: one per listener that guests may come through. A listener needs three lines:
//
//      const GuestDoor door{...};
//      in its pre-routing handler, before its own sign-in rules:
//          switch (admitGuest(state, r, res, door)) {
//          case GuestGate::Handled: return http::Server::HandlerResponse::Handled;
//          case GuestGate::Allowed: return http::Server::HandlerResponse::Unhandled;
//          case GuestGate::NotGuest: break;
//          }
//      registerGuestRoutes(server, state, door);
namespace tv::host_detail {

struct GuestDoor {
    bool secure = false;     // HTTPS: the cookie is marked Secure and the origin is https://
    bool internet = false;   // everyone here comes from the internet, whatever the address looks like
    std::function<std::string(const Req&)> peer;  // the visitor's real address
};

enum class GuestGate { NotGuest, Handled, Allowed };

// Decides once who the request belongs to. An approved, unexpired ticket always means guest
// rights, also in a browser that holds the owner's cookie: the lesser right wins. A ticket
// that is waiting, ended or unknown gives nothing and the listener's own rules apply.
GuestGate admitGuest(HostState& state, const Req& r, Res& res, const GuestDoor& door);
void registerGuestRoutes(http::Server& srv, HostState& state, const GuestDoor& door);
void registerShareRoutes(http::Server& srv, HostState& state);

// While a guest is in control, this PC's own API answers only what the bar and the locked
// window need. The guest holds the mouse, so hiding buttons alone would not be enough.
bool refuseWhileShared(HostState& state, const Req& r, Res& res);
MutJsonDoc guestStatusDoc(HostState& state, const Req& r);
void writeShareState(MutJsonVal out, HostState& state, const share::OwnerView& view);
// Advances the clock and disconnects a guest whose share is over. Called every 200 ms.
void tickShare(HostState& state);

} // namespace tv::host_detail
