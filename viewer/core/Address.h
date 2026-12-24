#pragma once
#include <string>
#include <string_view>

namespace viewer {

// Where a host is. A Direct Network host is plain HTTP on an address of the local network, port 7444 unless changed;
// a Tailscale host is HTTPS on its MagicDNS name.
struct Address {
    bool https = false;
    std::string host;
    int port = 0;
    // As the Host and Origin headers write it: without the port the scheme implies.
    std::string authority() const;
    std::string origin() const { return (https ? "https://" : "http://") + authority(); }
    bool loopback() const { return host == "127.0.0.1" || host == "localhost"; }
};

// Accepts what a person would paste or type: a full URL, a bare host name, or an address with or without a port.
// Without a scheme, an IPv4 address or a name without dots means Direct Network and anything else means HTTPS.
bool parseAddress(std::string_view text, Address& out);

} // namespace viewer
