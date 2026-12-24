#include "Address.h"
#include <algorithm>
#include <cctype>

namespace viewer {
namespace {
constexpr int kDirectPort = 7444;
constexpr int kTailscalePort = 7443; // where the hosts put themselves with tailscale serve

bool isIPv4(std::string_view s) {
    int parts = 0, value = -1;
    for (char c : s) {
        if (c >= '0' && c <= '9') { value = std::max(value, 0) * 10 + (c - '0'); if (value > 255) return false; }
        else if (c == '.' && value >= 0 && parts < 3) { ++parts; value = -1; }
        else return false;
    }
    return parts == 3 && value >= 0;
}
} // namespace

std::string Address::authority() const {
    return port == (https ? 443 : 80) ? host : host + ":" + std::to_string(port);
}

std::string Address::brief() const {
    for (const std::string& text : {host, host + ":" + std::to_string(port)}) {
        Address read;
        if (parseAddress(text, read) && read == *this) return text;
    }
    return full();
}

bool parseAddress(std::string_view text, Address& out) {
    while (!text.empty() && std::isspace(uint8_t(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(uint8_t(text.back()))) text.remove_suffix(1);
    std::string s(text);
    std::transform(s.begin(), s.end(), s.begin(), [](char c) { return char(std::tolower(uint8_t(c))); });
    enum { None, Http, Https } scheme = None;
    if (s.starts_with("https://")) { scheme = Https; s.erase(0, 8); }
    else if (s.starts_with("http://")) { scheme = Http; s.erase(0, 7); }
    s.erase(std::min(s.find_first_of("/?#"), s.size())); // a pasted URL may carry a path; a code in it is not read
    int port = 0;
    if (const auto colon = s.find(':'); colon != std::string::npos) {
        const std::string digits = s.substr(colon + 1);
        if (digits.empty() || digits.size() > 5 || digits.find_first_not_of("0123456789") != std::string::npos) return false;
        port = std::stoi(digits);
        if (port < 1 || port > 65535) return false;
        s.erase(colon);
    }
    if (s.empty() || s.front() == '.' || s.front() == '-' ||
        !std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum(uint8_t(c)) || c == '.' || c == '-'; })) return false;
    const bool https = scheme == Https || (scheme == None && !isIPv4(s) && s.find('.') != std::string::npos && !s.ends_with(".local"));
    if (!port && scheme == None && s.ends_with(".ts.net")) port = kTailscalePort;
    out = {https, s, port ? port : https ? 443 : scheme == Http && !isIPv4(s) && s.find('.') != std::string::npos && !s.ends_with(".local") ? 80 : kDirectPort};
    return true;
}

} // namespace viewer
