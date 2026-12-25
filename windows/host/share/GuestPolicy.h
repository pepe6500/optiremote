#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

// What a temporary-share guest may do. Both lists name what is allowed and refuse the
// rest, so a route or message added later is closed to guests until it is listed here.
namespace tv::share {

struct GuestRoute { std::string_view method, path; };

// "{session}" stands for one non-empty path part. HEAD counts as GET.
inline constexpr GuestRoute kGuestRoutes[] = {
    {"POST", "/api/share/request"},             // ask with a code
    {"GET", "/api/share/guest"},                // waiting, connected or ended
    {"POST", "/api/share/leave"},               // give control back
    {"GET", "/api/status"},                     // answered with guestStatusDoc(), not the owner's
    {"POST", "/api/offer"},                     // see the screen, hear sound, send input
    {"GET", "/api/sessions/{session}/stats"},
    {"POST", "/api/sessions/{session}/audio"},
    {"POST", "/api/sessions/{session}/stream"},   // frame rate, quality, cursor
    {"POST", "/api/sessions/{session}/display"},  // which screen to look at
    {"DELETE", "/api/sessions/{session}"},
    // The app itself. None of these carry anything about this PC.
    {"GET", "/"},
    {"GET", "/index.html"},
    {"GET", "/icon-180.png"},
    {"GET", "/display/{session}"},
};

inline bool guestPathMatches(std::string_view pattern, std::string_view path) {
    const size_t open = pattern.find('{');
    if (open == std::string_view::npos) return pattern == path;
    const std::string_view tail = pattern.substr(pattern.find('}') + 1);
    if (path.size() <= open + tail.size() || path.substr(0, open) != pattern.substr(0, open) ||
        path.substr(path.size() - tail.size()) != tail) {
        return false;
    }
    return path.substr(open, path.size() - open - tail.size()).find('/') == std::string_view::npos;
}

// Scripts, styles, pictures and translations shipped with the program.
inline bool isAppFile(std::string_view path) {
    if (!path.starts_with("/") || path.starts_with("/api/") || path.starts_with("/t/") || path.starts_with("/T/")) {
        return false;
    }
    for (std::string_view ext : {".js", ".css", ".svg", ".png", ".webp", ".json"}) {
        if (path.ends_with(ext)) return true;
    }
    return false;
}

inline bool guestMayCall(std::string_view method, std::string_view path) {
    if (method == "HEAD") method = "GET";
    for (const auto& route : kGuestRoutes) {
        if (route.method == method && guestPathMatches(route.path, path)) return true;
    }
    return method == "GET" && isAppFile(path);
}

// --- data channel, guest to PC ---
// 0x01..0x08 are pointer, wheel, key, typed text and pinch.
inline bool isInputFrame(const uint8_t* data, size_t len) {
    return data && len > 0 && data[0] >= 0x01 && data[0] <= 0x08;
}
inline bool guestMaySend(const uint8_t* data, size_t len) {
    if (isInputFrame(data, len)) return true;
    return data && std::string_view(reinterpret_cast<const char*>(data), len) == "request-keyframe";
}

// --- data channel, PC to guest ---
inline constexpr uint8_t kGuestPausedTag = 0x20;  // then 1 = paused, 0 = running again
inline bool guestMayReceive(const uint8_t* data, size_t len) {
    if (!data || len == 0) return false;
    if (data[0] == 0x10 || data[0] == 0x11 || data[0] == kGuestPausedTag) return true;  // cursor, pause
    const std::string_view text(reinterpret_cast<const char*>(data), len);
    return text == "display-configuration-changed" || text == "session-replaced" || text == "share-ended";
}

} // namespace tv::share
