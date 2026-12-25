#include "RecentHosts.h"
#include "Json.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>

namespace viewer {
namespace {

constexpr size_t kMaxFile = 64 * 1024, kMaxName = 64;

// The name comes from the host: one line of a sensible length.
std::string shownName(std::string_view name) {
    std::string out;
    for (char c : name) if (uint8_t(c) >= 0x20 && c != 0x7f) out += c;
    if (out.size() > kMaxName) {
        size_t n = kMaxName;
        while (n && (uint8_t(out[n]) & 0xC0) == 0x80) --n; // not in the middle of a character
        out.resize(n);
    }
    return out;
}

// False if there is a file but it could not be read now. A missing file reads as an empty one.
bool readFile(const std::filesystem::path& file, std::string& out) {
    FILE* f = nullptr;
    if (const errno_t error = _wfopen_s(&f, file.c_str(), L"rb")) return error == ENOENT;
    out.resize(kMaxFile + 1);
    out.resize(fread(out.data(), 1, out.size(), f));
    const bool ok = !ferror(f);
    fclose(f);
    if (out.size() > kMaxFile) out.clear();
    return ok;
}

} // namespace

const RecentHost* RecentHosts::find(const Address& address) const {
    const auto at = std::find_if(hosts_.begin(), hosts_.end(), [&](const RecentHost& h) { return h.address == address; });
    return at == hosts_.end() ? nullptr : &*at;
}

void RecentHosts::reload() {
    std::string text;
    if (file_.empty() || !readFile(file_, text)) return;
    hosts_.clear();
    const auto doc = tv::JsonDoc::parse(text);
    doc["hosts"].forEachArray([&](tv::JsonVal v) {
        RecentHost h;
        if (hosts_.size() == kMax || !parseAddress(v.str("address"), h.address) || find(h.address)) return;
        h.name = shownName(v.str("name"));
        h.connectedAt = v.i64("connectedAt");
        h.protectedKey = v.str("protectedKey");
        h.protectedCode = v.str("protectedCode");
        h.protectedMark = v.str("protectedMark");
        hosts_.push_back(std::move(h));
    });
}

bool RecentHosts::save() const {
    if (file_.empty()) return false;
    auto doc = tv::MutJsonDoc::object();
    auto hosts = doc.root().addArr("hosts");
    for (const RecentHost& h : hosts_) {
        auto entry = hosts.pushObj();
        entry.set("name", h.name).set("address", h.address.full()).set("connectedAt", h.connectedAt);
        if (!h.protectedKey.empty()) entry.set("protectedKey", h.protectedKey);
        if (!h.protectedCode.empty()) entry.set("protectedCode", h.protectedCode);
        if (!h.protectedMark.empty()) entry.set("protectedMark", h.protectedMark);
    }
    const std::string text = doc.dump(true);

    std::error_code error;
    std::filesystem::create_directories(file_.parent_path(), error);
    std::filesystem::path part = file_;
    part += L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, part.c_str(), L"wbc")) return false; // c: fflush waits for the disk
    bool ok = fwrite(text.data(), 1, text.size(), f) == text.size() && fflush(f) == 0;
    ok = fclose(f) == 0 && ok;
    if (ok) {
        std::filesystem::rename(part, file_, error);
        ok = !error;
    }
    if (!ok) std::filesystem::remove(part, error);
    return ok;
}

bool RecentHosts::remember(const Address& address, std::string_view name, const std::string& protectedKey, int64_t now) {
    reload();
    RecentHost h{address, shownName(name), now, protectedKey, {}, {}};
    if (const RecentHost* old = find(address)) {
        if (h.name.empty()) h.name = old->name;
        if (h.protectedKey.empty()) { h.protectedKey = old->protectedKey; h.protectedCode = old->protectedCode; }
        h.protectedMark = old->protectedMark;
        hosts_.erase(hosts_.begin() + (old - hosts_.data()));
    }
    hosts_.insert(hosts_.begin(), std::move(h));
    if (hosts_.size() > kMax) hosts_.resize(kMax);
    return save();
}

bool RecentHosts::forget(const Address& address) {
    reload();
    std::erase_if(hosts_, [&](const RecentHost& h) { return h.address == address; });
    return save();
}

bool RecentHosts::keepMark(const Address& address, const std::string& protectedMark) {
    reload();
    for (RecentHost& h : hosts_) if (h.address == address) h.protectedMark = protectedMark;
    return save();
}

bool RecentHosts::forgetSecret(const Address& address, const std::string& protectedSecret) {
    reload();
    for (RecentHost& h : hosts_) {
        if (h.address != address) continue;
        if (h.protectedKey == protectedSecret) h.protectedKey.clear();
        if (h.protectedCode == protectedSecret) h.protectedCode.clear();
    }
    return save();
}

} // namespace viewer
