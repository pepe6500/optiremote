#include <winsock2.h>
#include "Wake.h"
#include "Json.h"
#include <algorithm>
#include <thread>

namespace viewer {
namespace {

constexpr size_t kMaxCards = 8;
constexpr char kEverywhere[] = "255.255.255.255";

sockaddr_in endpoint(uint32_t address, uint16_t port) {
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(port);
    at.sin_addr.s_addr = htonl(address);
    return at;
}

} // namespace

std::vector<tv::LanInterface> readLan(tv::JsonVal list) {
    std::vector<tv::LanInterface> cards;
    list.forEachArray([&](tv::JsonVal v) {
        if (!v.isObject() || cards.size() == kMaxCards) return;
        const auto mac = tv::wol::normalizeMac(v.str("mac"));
        tv::LanInterface card{"", mac.value_or(""), v.str("ip"), v.str("broadcast"), v.str("subnet")};
        uint32_t address = 0, mask = 0;
        uint8_t prefix = 0;
        if (!mac || !tv::wol::parseIPv4(card.ip, address) || !tv::wol::isValidBroadcastIPv4(card.broadcast)) return;
        if (!tv::wol::parseCIDR(card.subnet, address, mask, prefix)) card.subnet.clear();
        cards.push_back(std::move(card));
    });
    return cards;
}

std::vector<WakePacket> wakePackets(const std::vector<tv::LanInterface>& host, const std::vector<tv::LanInterface>& here) {
    std::vector<WakePacket> packets;
    for (const auto& card : host) {
        for (const auto& own : here) {
            packets.push_back({card.mac, own.ip, own.broadcast});
            packets.push_back({card.mac, own.ip, kEverywhere});
        }
        // here lacks some adapters, such as one shared with a virtual machine, and one of those may lead there.
        if (std::none_of(here.begin(), here.end(), [&](const tv::LanInterface& own) { return own.broadcast == card.broadcast; }))
            packets.push_back({card.mac, "", card.broadcast});
    }
    return packets;
}

bool onAnotherNetwork(const std::vector<tv::LanInterface>& host, const std::vector<tv::LanInterface>& here) {
    return std::none_of(host.begin(), host.end(), [&](const tv::LanInterface& card) { return tv::wol::matchesSubnet(here, card.subnet, card.ip); });
}

bool sendWake(const std::vector<WakePacket>& packets, uint16_t port) {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return false;
    bool sent = false;
    for (const WakePacket& p : packets) {
        std::array<uint8_t, tv::wol::kMagicPacketLength> bytes{};
        uint32_t from = INADDR_ANY, to = 0;
        if (!tv::wol::buildMagicPacket(p.mac, bytes) || !tv::wol::parseIPv4(p.to, to) || (!p.from.empty() && !tv::wol::parseIPv4(p.from, from))) continue;
        const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) continue;
        const BOOL on = TRUE;
        // Bound to an adapter's address, it leaves through that adapter; otherwise only one of them would send it.
        const sockaddr_in own = endpoint(from, 0), target = endpoint(to, port);
        if (setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on)) == 0 &&
            bind(s, reinterpret_cast<const sockaddr*>(&own), sizeof(own)) == 0)
            for (int i = 0; i < 3; ++i) // nobody confirms one
                sent |= sendto(s, reinterpret_cast<const char*>(bytes.data()), int(bytes.size()), 0, reinterpret_cast<const sockaddr*>(&target), sizeof(target)) == int(bytes.size());
        closesocket(s);
    }
    WSACleanup();
    return sent;
}

Waking wakeAndWait(const std::function<bool()>& send, const std::function<bool()>& answers, const std::atomic<bool>& stop,
                   std::chrono::milliseconds limit, std::chrono::milliseconds pause) {
    const auto end = std::chrono::steady_clock::now() + limit;
    for (bool sent = false;;) {
        if (stop) return Waking::Stopped;
        sent |= send();
        const bool answered = answers();
        if (stop) return Waking::Stopped;
        if (answered) return Waking::Answered;
        if (!sent) return Waking::NotSent;
        if (std::chrono::steady_clock::now() + pause >= end) return Waking::NoAnswer;
        std::this_thread::sleep_for(pause);
    }
}

} // namespace viewer
