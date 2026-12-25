#pragma once
#include "Address.h"
#include "WakeOnLAN.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace viewer {

struct RecentHost {
    Address address;
    std::string name;
    int64_t connectedAt = 0;   // seconds since 1970
    // From protectSecret(), never the key or code itself; empty if there is none. The code is from a viewer up to 0.5.1.
    std::string protectedKey, protectedCode;
    std::string protectedMark; // the same for HostClient::deviceMark(), which only internet hosts give
    std::vector<tv::LanInterface> lan; // its network cards, to wake it by; empty if it never said
};

// The hosts connected to before, latest first, one entry for each address. Every change reads the file again first,
// because another viewer may have written to it, and is written at once.
class RecentHosts {
public:
    static constexpr size_t kMax = 8;
    // A missing or broken file is an empty list. An empty path keeps the list in memory only.
    explicit RecentHosts(std::filesystem::path file) : file_(std::move(file)) { reload(); }
    const std::vector<RecentHost>& list() const { return hosts_; }
    const RecentHost* find(const Address& address) const;

    // These return false if the file could not be written.
    // An empty protectedKey or lan keeps what the entry has. A new key takes the place of an old code too.
    bool remember(const Address& address, std::string_view name, const std::string& protectedKey, int64_t now,
                  std::vector<tv::LanInterface> lan = {});
    bool forget(const Address& address);
    // For an address that is in the list.
    bool keepMark(const Address& address, const std::string& protectedMark);
    // Forgets this key or code, and only if the entry still has it: another viewer may have stored a newer one.
    bool forgetSecret(const Address& address, const std::string& protectedSecret);

private:
    void reload();
    bool save() const;

    std::filesystem::path file_;
    std::vector<RecentHost> hosts_;
};

} // namespace viewer
