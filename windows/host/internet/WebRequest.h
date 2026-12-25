#pragma once
#include "SmallContainers.h"
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace tv::internet {

struct WebCall {
    std::string method = "GET";
    std::string url;       // https only
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
};
struct WebReply {
    int status = 0;        // 0: no answer
    std::string failure;   // Why there was no answer. Never holds the address, which can carry a token.
    std::string body;
    tv::FlatMap<std::string, std::string> headers;   // Lower-case names
    std::string header(const std::string& name) const {
        auto it = headers.find(name);
        return it == headers.end() ? std::string{} : it->second;
    }
};
using WebFetch = std::function<WebReply(const WebCall&)>;

// Asks a public server over HTTPS, checking its certificate the way Windows does.
// `cancelled` is looked at between steps.
WebReply fetchWeb(const WebCall& call, const std::function<bool()>& cancelled);

} // namespace tv::internet
