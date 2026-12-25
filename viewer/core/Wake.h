#pragma once
#include "WakeOnLAN.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace tv { class JsonVal; }

namespace viewer {

// Turning on a PC that is asleep or off, with magic packets from here. Certain only within one local network.

// The network cards in a host's status or in the list of recent hosts, as far as they make sense.
std::vector<tv::LanInterface> readLan(tv::JsonVal list);

struct WakePacket {
    std::string mac, from, to; // no from: whichever way Windows sends it
    bool operator==(const WakePacket&) const = default;
};
// here: this PC's own network cards. The packet leaves through each of them.
std::vector<WakePacket> wakePackets(const std::vector<tv::LanInterface>& host, const std::vector<tv::LanInterface>& here);
bool onAnotherNetwork(const std::vector<tv::LanInterface>& host, const std::vector<tv::LanInterface>& here);
// False if none could be sent.
bool sendWake(const std::vector<WakePacket>& packets, uint16_t port = tv::wol::kWolPort);

enum class Waking { Answered, NoAnswer, NotSent, Stopped };
// Sends again and again until the host answers. Blocks, for up to limit and one more question; nothing is sent once
// stop is set.
Waking wakeAndWait(const std::function<bool()>& send, const std::function<bool()>& answers, const std::atomic<bool>& stop,
                   std::chrono::milliseconds limit = std::chrono::minutes(2), std::chrono::milliseconds pause = std::chrono::seconds(1));

} // namespace viewer
