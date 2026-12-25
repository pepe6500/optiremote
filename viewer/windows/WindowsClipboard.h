#pragma once
#include "../core/ClipboardLink.h"
#include "HostClient.h"

namespace viewer {

std::unique_ptr<LocalClipboard> windowsClipboard();

// The clipboard of the PC the client is signed in to.
class HostClipboard final : public RemoteClipboard {
public:
    explicit HostClipboard(std::unique_ptr<HostClient> host) : host_(std::move(host)) {}
    int get(std::string& text) override { return host_->clipboard(text); }
    int put(const std::string& text) override { return host_->setClipboard(text); }

private:
    std::unique_ptr<HostClient> host_;
};

} // namespace viewer
