#include "ClipboardLink.h"
#include <utility>

namespace viewer {
namespace {

bool worked(int status) { return status >= 200 && status < 300; }
// Not now, or not for us: asking again on every copy would not help.
bool forbidden(int status) { return status == 401 || status == 403 || status == 404 || status == 405 || status == 423; }

} // namespace

void ClipboardLink::setOn(bool on) {
    on_ = on;
    if (on) return look();
    missed_ = false;
    seen_ = 0; // what is copied meanwhile counts once it is on again
}

void ClipboardLink::connect(std::shared_ptr<RemoteClipboard> remote, bool fresh) {
    ++connection_;
    remote_ = std::move(remote);
    if (sending_ || fresh) seen_ = 0; // it may not have arrived
    sending_ = 0;
    missed_ = refused_ = false;
    if (fresh) worker_.run([this] { both_ = {}; });
    look();
}

void ClipboardLink::setFront(bool front, uint64_t nowMs) {
    if (front == front_) return;
    front_ = front;
    if (front) everFront_ = true;
    else leftAt_ = nowMs;
    look();
}

void ClipboardLink::look() {
    if (!on_ || !remote_ || !front_ || refused_) return;
    if (const uint32_t now = local_->sequence(); now != seen_) {
        seen_ = now;
        missed_ = false;
        send();
    } else if (missed_) {
        missed_ = false;
        events_.remoteIsNewer();
        take(std::nullopt);
    }
}

void ClipboardLink::send() {
    ++sending_;
    events_.sending();
    worker_.run([this, remote = remote_, connection = connection_.load()] {
        if (connection != connection_) return;
        std::string text;
        Problem problem = Problem::None;
        switch (local_->read(text)) {
        case LocalClipboard::Content::NotSent: problem = Problem::NotSent; break;
        case LocalClipboard::Content::TooLarge: problem = Problem::TooLarge; break;
        case LocalClipboard::Content::Busy: problem = Problem::Failed; break;
        case LocalClipboard::Content::Text:
            if (mark(text) == both_) break;
            const int status = remote->put(text);
            if (worked(status)) both_ = mark(text);
            else problem = status == 413 ? Problem::TooLarge : forbidden(status) ? Problem::Refused : Problem::Failed;
        }
        toWindow_([this, connection, problem] {
            if (connection != connection_) return;
            --sending_;
            if (problem == Problem::Refused) return refuse();
            if (problem == Problem::Failed) seen_ = 0; // so that the next look sends it
            if (!sending_) events_.sent(problem);
        });
    });
}

void ClipboardLink::refuse() {
    if (std::exchange(refused_, true)) return;
    events_.sent(Problem::Refused);
}

void ClipboardLink::remoteChanged(std::optional<std::string> text, uint64_t nowMs) {
    if (!on_ || !remote_ || refused_) return;
    if (!front_ && (!everFront_ || nowMs - leftAt_ >= kGraceMs)) {
        missed_ = true;
        worker_.run([this] { both_ = {}; });
        return;
    }
    missed_ = false;
    if (!seen_) seen_ = local_->sequence(); // what could not be sent is older than this
    events_.remoteIsNewer();
    take(std::move(text));
}

void ClipboardLink::take(std::optional<std::string> given) {
    worker_.run([this, remote = remote_, connection = connection_.load(), given = std::move(given)] {
        if (connection != connection_) return;
        std::string text;
        if (given) text = *given;
        else if (const int status = remote->get(text); !worked(status)) {
            both_ = {};
            if (forbidden(status)) toWindow_([this, connection] { if (connection == connection_) refuse(); });
            return;
        }
        const Mark theirs = mark(text);
        if (theirs == both_) return;
        both_ = {};
        // Empty: it is no text, or marked as secret there. If something was copied here meanwhile, that is newer.
        if (text.empty() || local_->sequence() != seen_ || !local_->write(text)) return;
        both_ = theirs;
        seen_ = local_->sequence();
    });
}

} // namespace viewer
