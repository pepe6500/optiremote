/* A host behind a router: only a few UDP ports are forwarded, and the answer names more than one address. */
#include "test_common.h"
#include "tailrtc_internal.h"

#include <string.h>

#define PORTS 4

static const char *k_offer =
    "v=0\r\n"
    "o=- 1 2 IN IP4 127.0.0.1\r\n"
    "s=-\r\n"
    "t=0 0\r\n"
    "a=group:BUNDLE 0\r\n"
    "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
    "c=IN IP4 0.0.0.0\r\n"
    "a=ice-ufrag:remufrag\r\n"
    "a=ice-pwd:remotepassword1234567890\r\n"
    "a=fingerprint:sha-256 11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00\r\n"
    "a=setup:actpass\r\n"
    "a=mid:0\r\n"
    "a=recvonly\r\n"
    "a=rtcp-mux\r\n"
    "a=rtpmap:104 H264/90000\r\n"
    "a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640032\r\n";

int main(void)
{
    tailrtc_config_t config;
    memset(&config, 0, sizeof(config));

    /* Without a range nothing changes: any free port, and never "taken". */
    int taken = 7;
    tailrtc_t *any = tailrtc_create_in_range(&config, 0, 0, &taken);
    CHECK(any != NULL && taken == 0 && tailrtc_local_port(any) != 0);
    CHECK(any->is_dual_stack || any->local_port != 0);
    tailrtc_destroy(any);

    /* Look for four ports in a row that nobody on this machine uses. */
    tailrtc_t *rtc[PORTS] = {0};
    uint16_t first = 0;
    for (uint16_t base = 21400; base < 29000 && first == 0; base = (uint16_t)(base + 37)) {
        int got = 0;
        while (got < PORTS) {
            rtc[got] = tailrtc_create_in_range(&config, (uint16_t)(base + got), (uint16_t)(base + got), NULL);
            if (!rtc[got]) {
                break;
            }
            got++;
        }
        if (got == PORTS) {
            first = base;
        }
        for (int i = 0; i < got; i++) {
            tailrtc_destroy(rtc[i]);
        }
    }
    CHECK(first != 0);
    const uint16_t last = (uint16_t)(first + PORTS - 1);

    for (int i = 0; i < PORTS; i++) {
        rtc[i] = tailrtc_create_in_range(&config, first, last, &taken);
        CHECK(rtc[i] != NULL && taken == 0);
        CHECK(tailrtc_local_port(rtc[i]) == first + i);
        CHECK(!rtc[i]->is_dual_stack);
    }
    CHECK(tailrtc_create_in_range(&config, first, last, &taken) == NULL && taken == 1);
    CHECK(tailrtc_create_in_range(&config, first, last, NULL) == NULL);

    /* A session outside the range is not held up by a full one. */
    any = tailrtc_create(&config);
    CHECK(any != NULL && (tailrtc_local_port(any) < first || tailrtc_local_port(any) > last));
    tailrtc_destroy(any);

    /* A port is free again as soon as its session ends. */
    tailrtc_destroy(rtc[1]);
    rtc[1] = tailrtc_create_in_range(&config, first, last, &taken);
    CHECK(rtc[1] != NULL && tailrtc_local_port(rtc[1]) == first + 1);

    /* Both addresses are offered with the forwarded port, the first one preferred. */
    const char *ips[2] = {"192.0.2.10", "203.0.113.50"};
    char answer[8192], line[2][160];
    CHECK(tailrtc_handle_offer(rtc[1], k_offer, ips, 2, answer, sizeof(answer)) == 0);
    snprintf(line[0], sizeof(line[0]), "a=candidate:1 1 udp 2122260223 192.0.2.10 %u typ host", first + 1u);
    snprintf(line[1], sizeof(line[1]), "a=candidate:2 1 udp 2122259967 203.0.113.50 %u typ host", first + 1u);
    const char *near_one = strstr(answer, line[0]), *far_one = strstr(answer, line[1]);
    CHECK(near_one != NULL && far_one != NULL && near_one < far_one);
    CHECK(strstr(answer, "c=IN IP4 192.0.2.10\r\n") != NULL);

    /* Anyone can send to an open port. However much waits there, one turn takes a part of it, so that sending the
       picture gets its turn in between. rtc[0] has no thread of its own yet, so the turns are counted here. */
    enum { FLOOD = 300 };
    tailrtc_sock_t stranger = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(first);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    static const char k_kinds[][24] = {"\x16\xfe\xfd junk", "\x80\xc8 junk", "junk", "\x00\x01 junk"};
    for (int i = 0; i < FLOOD; i++) {
        CHECK(tailrtc_sendto(stranger, k_kinds[i % 4], sizeof(k_kinds[0]), 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)sizeof(k_kinds[0]));
    }
    int taken_in_all = 0, turns = 0;
    for (int n; (n = tailrtc_receive_turn(rtc[0])) > 0; turns++) {
        CHECK(n <= TAILRTC_RX_PER_TURN);
        taken_in_all += n;
    }
    CHECK(taken_in_all == FLOOD && turns == (FLOOD + TAILRTC_RX_PER_TURN - 1) / TAILRTC_RX_PER_TURN);
    CHECK(!atomic_load(&rtc[0]->ice_connected) && !atomic_load(&rtc[0]->dtls_connected));
    tailrtc_sock_close(stranger);

    for (int i = 0; i < PORTS; i++) {
        tailrtc_destroy(rtc[i]);
    }
    return 0;
}
