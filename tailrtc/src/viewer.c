#include "tailrtc_viewer.h"
#include "viewer_rx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <mswsock.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#endif

#define SCTP_PPID_DCEP_   50u
#define SCTP_PPID_STRING_ 51u
#define SCTP_PPID_BINARY_ 53u
#define DCEP_OPEN 0x03u
#define DCEP_RELIABLE 0x00u
#define DCEP_RELIABLE_UNORDERED 0x80u
#define STREAM_INPUT 0u /* the DTLS client opens even stream numbers (RFC 8832) */
#define STREAM_MOUSE 2u

#define PT_H265 96u
#define PT_H265_RTX 97u
#define PT_H264 98u
#define PT_H264_RTX 99u
#define PT_OPUS 111u
#define EXT_TWCC 3u

#define SEND_QUEUE 256u
#define STUN_RING 16u
/* A host says nothing when it goes away; missing this many of the one-second checks means it has. */
#define CONSENT_TIMEOUT_MS 6000u
#define CONNECT_TIMEOUT_MS 15000u

typedef struct {
    uint8_t stream, ppid, len_hi, len_lo;
    uint8_t data[TAILRTC_VIEWER_MAX_MESSAGE];
} send_slot_t;

struct tailrtc_viewer_s {
    tailrtc_viewer_config_t cfg;
    tailrtc_sock_t sock, wake_recv, wake_send;
    struct sockaddr_storage peer;
    socklen_t peer_len;
    char ufrag[16], pwd[32], peer_ufrag[257], peer_pwd[257], peer_fp[128];
    uint64_t tie_breaker;
    tailrtc_stun_tx_t stun_tx[STUN_RING];
    size_t stun_next;
    tailrtc_dtls_t *dtls;
    tailrtc_srtp_t *srtp;
    tailrtc_sctp_t *sctp;
    viewer_rx_t *rx;
    uint32_t video_ssrc, rtx_ssrc;
    int offered, ice_up, dtls_up, channels_opened, disconnected;
    uint64_t started_ms, last_consent_ms;
    double rtt_ms;

    _Atomic int stop, ready, want_keyframe;
    _Atomic uint32_t audio_ssrc; /* 0 = the host sends no sound */
    unsigned sdp_version;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
    int thread_started;

    tailrtc_mutex_t lock; /* guards the send queue and the published statistics */
    send_slot_t *queue;
    uint32_t queue_head, queue_tail;
    tailrtc_viewer_stats_t stats;
};

uint64_t tailrtc_viewer_now_us(void)
{
    return tailrtc_now_us();
}

static int random_text(char *out, size_t count)
{
    static const char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t raw[32];
    if (count > sizeof(raw) || tailrtc_random_bytes(raw, count) != 0) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        out[i] = chars[raw[i] & 63u];
    }
    out[count] = '\0';
    return 0;
}

static void prepare_socket(tailrtc_sock_t s)
{
#if defined(_WIN32)
    u_long one = 1;
    BOOL off = FALSE;
    DWORD bytes = 0;
    (void)ioctlsocket(s, FIONBIO, &one);
    (void)WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof(off), NULL, 0, &bytes, NULL, NULL);
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
}

/* A loopback socket pair wakes the I/O thread, the same way the host engine does on Windows. */
static int open_wake_pair(tailrtc_viewer_t *v)
{
    struct sockaddr_in a;
    socklen_t len = sizeof(a);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    v->wake_recv = socket(AF_INET, SOCK_DGRAM, 0);
    v->wake_send = socket(AF_INET, SOCK_DGRAM, 0);
    if (!tailrtc_sock_is_valid(v->wake_recv) || !tailrtc_sock_is_valid(v->wake_send) ||
        bind(v->wake_recv, (struct sockaddr *)&a, sizeof(a)) != 0 ||
        getsockname(v->wake_recv, (struct sockaddr *)&a, &len) != 0) {
        return -1;
    }
    struct sockaddr_in from = a;
    from.sin_port = 0;
    if (bind(v->wake_send, (struct sockaddr *)&from, sizeof(from)) != 0 ||
        connect(v->wake_send, (struct sockaddr *)&a, len) != 0) {
        return -1;
    }
    prepare_socket(v->wake_recv);
    prepare_socket(v->wake_send);
    return 0;
}

static void wake(tailrtc_viewer_t *v)
{
    char b = 1;
    (void)send(v->wake_send, &b, 1, 0);
}

tailrtc_viewer_t *tailrtc_viewer_create(const tailrtc_viewer_config_t *config)
{
    if (!config || (!config->offer_h264 && !config->offer_h265)) {
        return NULL;
    }
#if defined(_WIN32)
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return NULL;
    }
#endif
    tailrtc_viewer_t *v = (tailrtc_viewer_t *)calloc(1, sizeof(*v));
    if (!v) {
        return NULL;
    }
    v->cfg = *config;
    v->sock = v->wake_recv = v->wake_send = TAILRTC_INVALID_SOCK;
    tailrtc_mutex_init(&v->lock);
    atomic_init(&v->stop, 0);
    atomic_init(&v->ready, 0);
    atomic_init(&v->want_keyframe, 0);
    atomic_init(&v->audio_ssrc, 0);
    v->sdp_version = 2;
    v->queue = (send_slot_t *)calloc(SEND_QUEUE, sizeof(send_slot_t));
    v->dtls = tailrtc_dtls_create();
    v->rx = viewer_rx_create();
    if (!v->queue || !v->dtls || !v->rx || tailrtc_srtp_global_init() != 0 || open_wake_pair(v) != 0 ||
        random_text(v->ufrag, 8) != 0 || random_text(v->pwd, 24) != 0 ||
        tailrtc_random_bytes((uint8_t *)&v->tie_breaker, sizeof(v->tie_breaker)) != 0) {
        tailrtc_viewer_destroy(v);
        return NULL;
    }
    return v;
}

void tailrtc_viewer_destroy(tailrtc_viewer_t *v)
{
    if (!v) {
        return;
    }
    atomic_store(&v->stop, 1);
    if (v->thread_started) {
        wake(v);
#if defined(_WIN32)
        WaitForSingleObject(v->thread, INFINITE);
        CloseHandle(v->thread);
#else
        pthread_join(v->thread, NULL);
#endif
    }
    if (tailrtc_sock_is_valid(v->sock)) tailrtc_sock_close(v->sock);
    if (tailrtc_sock_is_valid(v->wake_recv)) tailrtc_sock_close(v->wake_recv);
    if (tailrtc_sock_is_valid(v->wake_send)) tailrtc_sock_close(v->wake_send);
    tailrtc_sctp_destroy(v->sctp);
    tailrtc_srtp_destroy(v->srtp);
    tailrtc_dtls_destroy(v->dtls);
    viewer_rx_destroy(v->rx);
    if (v->queue) {
        tailrtc_zeroize(v->queue, SEND_QUEUE * sizeof(send_slot_t));
        free(v->queue);
    }
    tailrtc_mutex_destroy(&v->lock);
    tailrtc_zeroize(v, sizeof(*v));
    free(v);
#if defined(_WIN32)
    WSACleanup();
#endif
}

static int write_offer(tailrtc_viewer_t *v, int audio_on, char *buf, size_t cap)
{
    char transport[512], codecs[1400], pts[32], audio[768];
    snprintf(transport, sizeof(transport),
             "c=IN IP4 0.0.0.0\r\n"
             "a=ice-ufrag:%s\r\n"
             "a=ice-pwd:%s\r\n"
             "a=ice-options:trickle\r\n"
             "a=fingerprint:sha-256 %s\r\n"
             "a=setup:actpass\r\n",
             v->ufrag, v->pwd, tailrtc_dtls_fingerprint(v->dtls));
    size_t n = 0;
    codecs[0] = '\0';
    for (int h265 = 1; h265 >= 0; h265--) {
        if (h265 ? !v->cfg.offer_h265 : !v->cfg.offer_h264) {
            continue;
        }
        const unsigned pt = h265 ? PT_H265 : PT_H264;
        char fmtp[128];
        if (h265) {
            snprintf(fmtp, sizeof(fmtp), "level-id=%d;profile-id=1;tier-flag=0;tx-mode=SRST",
                     v->cfg.h265_level_id > 0 ? v->cfg.h265_level_id : 156);
        } else {
            snprintf(fmtp, sizeof(fmtp), "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=6400%02x",
                     (unsigned)(v->cfg.h264_level_idc > 0 ? v->cfg.h264_level_idc : 52));
        }
        int w = snprintf(codecs + n, sizeof(codecs) - n,
                         "a=rtpmap:%u %s/90000\r\n"
                         "a=rtcp-fb:%u transport-cc\r\n"
                         "a=rtcp-fb:%u ccm fir\r\n"
                         "a=rtcp-fb:%u nack\r\n"
                         "a=rtcp-fb:%u nack pli\r\n"
                         "a=fmtp:%u %s\r\n"
                         "a=rtpmap:%u rtx/90000\r\n"
                         "a=fmtp:%u apt=%u\r\n",
                         pt, h265 ? "H265" : "H264", pt, pt, pt, pt, pt, fmtp, pt + 1u, pt + 1u, pt);
        if (w < 0 || (size_t)w >= sizeof(codecs) - n) {
            return -1;
        }
        n += (size_t)w;
    }
    snprintf(pts, sizeof(pts), "%s%s%s", v->cfg.offer_h265 ? "96 97" : "",
             v->cfg.offer_h265 && v->cfg.offer_h264 ? " " : "", v->cfg.offer_h264 ? "98 99" : "");
    audio[0] = '\0';
    if (v->cfg.on_audio) { /* there even without sound, so that a later offer can switch it on */
        int len = snprintf(audio, sizeof(audio),
                           "m=audio 9 UDP/TLS/RTP/SAVPF %u\r\n"
                           "%s"
                           "a=mid:2\r\n"
                           "a=%s\r\n"
                           "a=rtcp-mux\r\n"
                           "a=rtpmap:%u opus/48000/2\r\n"
                           "a=fmtp:%u minptime=10;useinbandfec=1;stereo=1\r\n",
                           PT_OPUS, transport, audio_on ? "recvonly" : "inactive", PT_OPUS, PT_OPUS);
        if (len < 0 || (size_t)len >= sizeof(audio)) {
            return -1;
        }
    }
    int w = snprintf(buf, cap,
                     "v=0\r\n"
                     "o=- 4611731400430051336 %u IN IP4 127.0.0.1\r\n"
                     "s=-\r\n"
                     "t=0 0\r\n"
                     "a=group:BUNDLE 0 1%s\r\n"
                     "m=video 9 UDP/TLS/RTP/SAVPF %s\r\n"
                     "%s"
                     "a=mid:0\r\n"
                     "a=extmap:%u http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01\r\n"
                     "a=recvonly\r\n"
                     "a=rtcp-mux\r\n"
                     "a=rtcp-rsize\r\n"
                     "%s"
                     "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
                     "%s"
                     "a=mid:1\r\n"
                     "a=sctp-port:5000\r\n"
                     "a=max-message-size:262144\r\n"
                     "%s",
                     v->sdp_version, audio[0] ? " 2" : "", pts, transport, EXT_TWCC, codecs, transport, audio);
    return w < 0 || (size_t)w >= cap ? -1 : 0;
}

int tailrtc_viewer_create_offer(tailrtc_viewer_t *v, char *buf, size_t cap)
{
    if (!v || !buf || v->thread_started || write_offer(v, !v->cfg.audio_off, buf, cap) != 0) {
        return -1;
    }
    v->offered = 1;
    return 0;
}

int tailrtc_viewer_offer_audio(tailrtc_viewer_t *v, int on, char *buf, size_t cap)
{
    if (!v || !buf || !v->thread_started || !v->cfg.on_audio) {
        return -1;
    }
    v->sdp_version++;
    return write_offer(v, on, buf, cap);
}

/* Copies the rest of the first line that starts with prefix. */
static int answer_field(const char *sdp, const char *prefix, char *out, size_t cap)
{
    const size_t plen = strlen(prefix);
    for (const char *p = sdp; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL) {
        if (strncmp(p, prefix, plen) != 0) {
            continue;
        }
        size_t len = strcspn(p + plen, "\r\n");
        if (len == 0 || len >= cap) {
            return -1;
        }
        memcpy(out, p + plen, len);
        out[len] = '\0';
        return 0;
    }
    return -1;
}

/* Which SSRC the host sends sound with, 0 if it sends none. The section is the last one, as in the offer. */
static uint32_t answer_audio_ssrc(const char *sdp)
{
    char line[128];
    unsigned ssrc = 0;
    const char *section = strstr(sdp, "\nm=audio ");
    if (!section || answer_field(section + 1, "a=ssrc:", line, sizeof(line)) != 0 || sscanf(line, "%u ", &ssrc) != 1) {
        return 0;
    }
    return ssrc;
}

int tailrtc_viewer_accept_audio(tailrtc_viewer_t *v, const char *sdp)
{
    if (!v || !sdp || !v->thread_started || !v->cfg.on_audio) {
        return -1;
    }
    atomic_store(&v->audio_ssrc, answer_audio_ssrc(sdp));
    return 0;
}

static int parse_candidate(tailrtc_viewer_t *v, const char *sdp)
{
    char line[256], ip[64];
    unsigned port = 0;
    if (answer_field(sdp, "a=candidate:", line, sizeof(line)) != 0 ||
        sscanf(line, "%*s %*s %*s %*s %63s %u", ip, &port) != 2 || port == 0 || port > 65535u) {
        return -1;
    }
    memset(&v->peer, 0, sizeof(v->peer));
    struct sockaddr_in *a4 = (struct sockaddr_in *)&v->peer;
    struct sockaddr_in6 *a6 = (struct sockaddr_in6 *)&v->peer;
    if (inet_pton(AF_INET, ip, &a4->sin_addr) == 1) {
        a4->sin_family = AF_INET;
        a4->sin_port = htons((uint16_t)port);
        v->peer_len = sizeof(*a4);
    } else if (inet_pton(AF_INET6, ip, &a6->sin6_addr) == 1) {
        a6->sin6_family = AF_INET6;
        a6->sin6_port = htons((uint16_t)port);
        v->peer_len = sizeof(*a6);
    } else {
        return -1;
    }
    return v->cfg.tailscale_only && !tailrtc_is_tailscale_sockaddr(&v->peer) ? -1 : 0;
}

/* Binds to the one local address that reaches the host, and connects, so that nobody else's packets get in. */
static int open_socket(tailrtc_viewer_t *v)
{
    struct sockaddr_storage local;
    socklen_t len = sizeof(local);
    tailrtc_sock_t probe = socket(v->peer.ss_family, SOCK_DGRAM, 0);
    if (!tailrtc_sock_is_valid(probe)) {
        return -1;
    }
    const int found = connect(probe, (const struct sockaddr *)&v->peer, v->peer_len) == 0 &&
                      getsockname(probe, (struct sockaddr *)&local, &len) == 0;
    tailrtc_sock_close(probe);
    if (!found) {
        return -1;
    }
    if (local.ss_family == AF_INET6) {
        ((struct sockaddr_in6 *)&local)->sin6_port = 0;
    } else {
        ((struct sockaddr_in *)&local)->sin_port = 0;
    }
    v->sock = socket(v->peer.ss_family, SOCK_DGRAM, 0);
    if (!tailrtc_sock_is_valid(v->sock)) {
        return -1;
    }
    int size = 4 * 1024 * 1024;
    (void)tailrtc_setsockopt(v->sock, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    if (bind(v->sock, (const struct sockaddr *)&local, len) != 0 ||
        connect(v->sock, (const struct sockaddr *)&v->peer, v->peer_len) != 0) {
        return -1;
    }
    prepare_socket(v->sock);
    return 0;
}

static int udp_send(tailrtc_viewer_t *v, const uint8_t *buf, size_t len)
{
    return send(v->sock, (const char *)buf, (int)len, 0) < 0 ? -1 : (int)len;
}

static int dtls_send_cb(void *ctx, const uint8_t *buf, size_t len)
{
    return udp_send((tailrtc_viewer_t *)ctx, buf, len);
}

static int sctp_send_cb(void *ctx, const uint8_t *buf, size_t len)
{
    tailrtc_viewer_t *v = (tailrtc_viewer_t *)ctx;
    return v->dtls_up ? tailrtc_dtls_write_app_data(v->dtls, buf, len) : -1;
}

static void sctp_message_cb(void *ctx, uint16_t stream, uint32_t ppid, const uint8_t *data, size_t len)
{
    tailrtc_viewer_t *v = (tailrtc_viewer_t *)ctx;
    (void)stream;
    (void)ppid;
    if (v->cfg.on_message && !atomic_load(&v->stop)) {
        v->cfg.on_message(v->cfg.user_data, data, len);
    }
}

static void disconnect_once(tailrtc_viewer_t *v)
{
    if (v->disconnected) {
        return;
    }
    v->disconnected = 1;
    atomic_store(&v->ready, 0);
    if (v->cfg.on_disconnected && !atomic_load(&v->stop)) {
        v->cfg.on_disconnected(v->cfg.user_data);
    }
}

static void send_stun_check(tailrtc_viewer_t *v)
{
    uint8_t req[640];
    tailrtc_stun_tx_t *tx = &v->stun_tx[v->stun_next];
    v->stun_next = (v->stun_next + 1u) % STUN_RING;
    if (tailrtc_random_bytes(tx->id, sizeof(tx->id)) != 0) {
        return;
    }
    tx->id[0] |= 1u; /* all-zero marks an unused entry */
    tx->dest = v->peer;
    tx->sent_us = tailrtc_now_us();
    int len = tailrtc_stun_build_binding_request_as(1, v->peer_ufrag, v->ufrag, v->peer_pwd, v->tie_breaker,
                                                    tx->id, req, sizeof(req));
    if (len > 0) {
        (void)udp_send(v, req, (size_t)len);
    }
}

static void handle_stun(tailrtc_viewer_t *v, const uint8_t *pkt, size_t len)
{
    uint8_t resp[128];
    int is_req = 0, use_candidate = 0, is_resp = 0, matched = -1, error = 0;
    int rlen = tailrtc_stun_handle_packet(pkt, len, (const struct sockaddr *)&v->peer, v->ufrag, v->pwd,
                                          v->peer_ufrag, v->peer_pwd, v->stun_tx, STUN_RING, resp, sizeof(resp),
                                          &is_req, &use_candidate, &is_resp, &matched, &error);
    if (rlen > 0) {
        (void)udp_send(v, resp, (size_t)rlen);
    }
    if (rlen < 0 || !is_resp || matched < 0) {
        return;
    }
    double rtt = (double)(tailrtc_now_us() - v->stun_tx[matched].sent_us) / 1000.0;
    memset(v->stun_tx[matched].id, 0, sizeof(v->stun_tx[matched].id));
    v->rtt_ms = v->rtt_ms > 0 ? v->rtt_ms * 0.75 + rtt * 0.25 : rtt;
    v->last_consent_ms = tailrtc_now_ms();
    v->ice_up = 1;
}

static void open_channel(tailrtc_viewer_t *v, uint16_t stream, uint8_t type, const char *label, uint64_t now)
{
    uint8_t msg[12 + 16];
    size_t n = strlen(label);
    memset(msg, 0, sizeof(msg));
    msg[0] = DCEP_OPEN;
    msg[1] = type;
    tailrtc_wr_be16(msg + 8, (uint16_t)n);
    memcpy(msg + 12, label, n);
    (void)tailrtc_sctp_send_message(v->sctp, stream, SCTP_PPID_DCEP_, msg, 12u + n, now);
}

static void on_dtls_done(tailrtc_viewer_t *v, tailrtc_srtp_keys_t *keys)
{
    v->srtp = tailrtc_srtp_create(keys);
    tailrtc_zeroize(keys, sizeof(*keys));
    if (!v->srtp) {
        disconnect_once(v);
        return;
    }
    v->dtls_up = 1;
    tailrtc_mutex_lock(&v->lock);
    v->stats.connected = 1;
    tailrtc_mutex_unlock(&v->lock);
    tailrtc_sctp_start(v->sctp, tailrtc_now_ms());
}

static void drain_dtls(tailrtc_viewer_t *v)
{
    uint8_t buf[1600];
    int n;
    while ((n = tailrtc_dtls_read_app_data(v->dtls, buf, sizeof(buf))) > 0) {
        (void)tailrtc_sctp_feed_packet(v->sctp, buf, (size_t)n, tailrtc_now_ms());
    }
    if (n < 0) {
        disconnect_once(v);
    }
}

static void handle_dtls(tailrtc_viewer_t *v, const uint8_t *pkt, size_t len)
{
    tailrtc_srtp_keys_t keys;
    int rc = tailrtc_dtls_feed_packet(v->dtls, pkt, len, &keys);
    if (rc == 1) {
        on_dtls_done(v, &keys);
    } else if (rc == 2) {
        drain_dtls(v);
    } else if (rc < 0) {
        disconnect_once(v);
    }
}

static void on_frame(void *ctx, const uint8_t *data, size_t len, uint32_t ts, uint64_t first_us, uint64_t last_us)
{
    tailrtc_viewer_t *v = (tailrtc_viewer_t *)ctx;
    if (!v->cfg.on_video_frame || atomic_load(&v->stop)) {
        return;
    }
    tailrtc_viewer_frame_t f;
    f.codec = v->stats.codec;
    f.data = data;
    f.len = len;
    f.rtp_timestamp_90khz = ts;
    f.first_packet_us = first_us;
    f.last_packet_us = last_us;
    v->cfg.on_video_frame(v->cfg.user_data, &f);
}

static void send_rtcp(tailrtc_viewer_t *v, uint64_t now_us)
{
    uint8_t buf[1400];
    int len = viewer_rx_build_rtcp(v->rx, now_us, v->rtt_ms, buf, sizeof(buf) - 64u);
    if (len > 0 && tailrtc_srtp_protect_rtcp(v->srtp, buf, &len, (int)sizeof(buf)) == 0) {
        (void)udp_send(v, buf, (size_t)len);
    }
}

static void drain_send_queue(tailrtc_viewer_t *v, uint64_t now)
{
    for (;;) {
        tailrtc_mutex_lock(&v->lock);
        if (v->queue_tail == v->queue_head) {
            tailrtc_mutex_unlock(&v->lock);
            return;
        }
        send_slot_t slot = v->queue[v->queue_tail % SEND_QUEUE];
        tailrtc_mutex_unlock(&v->lock);
        const size_t len = ((size_t)slot.len_hi << 8) | slot.len_lo;
        const int rc = slot.stream == STREAM_MOUSE
                           ? tailrtc_sctp_send_unordered(v->sctp, slot.stream, slot.ppid, slot.data, len, now)
                           : tailrtc_sctp_send_message(v->sctp, slot.stream, slot.ppid, slot.data, len, now);
        tailrtc_zeroize(&slot, sizeof(slot));
        if (rc != 0) {
            return; /* the transmit window is full: try again after the next acknowledgement */
        }
        tailrtc_mutex_lock(&v->lock);
        tailrtc_zeroize(&v->queue[v->queue_tail % SEND_QUEUE], sizeof(send_slot_t));
        v->queue_tail++;
        tailrtc_mutex_unlock(&v->lock);
    }
}

static int enqueue(tailrtc_viewer_t *v, uint8_t stream, uint8_t ppid, const void *data, size_t len)
{
    if (!v || !data || len == 0 || len > TAILRTC_VIEWER_MAX_MESSAGE || !atomic_load(&v->ready)) {
        return -1;
    }
    int rc = -2;
    tailrtc_mutex_lock(&v->lock);
    /* A newer move makes a waiting one pointless, and so moves cannot fill the queue while the network stalls.
     * The entry at the tail may be on its way out already. */
    if (stream == STREAM_MOUSE && v->queue_head - v->queue_tail >= 2u &&
        v->queue[(v->queue_head - 1u) % SEND_QUEUE].stream == STREAM_MOUSE) {
        v->queue_head--;
    }
    if (v->queue_head - v->queue_tail < SEND_QUEUE) {
        send_slot_t *slot = &v->queue[v->queue_head % SEND_QUEUE];
        slot->stream = stream;
        slot->ppid = ppid;
        slot->len_hi = (uint8_t)(len >> 8);
        slot->len_lo = (uint8_t)len;
        memcpy(slot->data, data, len);
        v->queue_head++;
        rc = 0;
    }
    tailrtc_mutex_unlock(&v->lock);
    wake(v);
    return rc;
}

int tailrtc_viewer_send(tailrtc_viewer_t *v, const void *data, size_t len, int is_text)
{
    return enqueue(v, STREAM_INPUT, is_text ? SCTP_PPID_STRING_ : SCTP_PPID_BINARY_, data, len);
}

int tailrtc_viewer_send_unordered(tailrtc_viewer_t *v, const void *data, size_t len)
{
    return enqueue(v, STREAM_MOUSE, SCTP_PPID_BINARY_, data, len);
}

void tailrtc_viewer_request_keyframe(tailrtc_viewer_t *v)
{
    if (v) {
        atomic_store(&v->want_keyframe, 1);
        wake(v);
    }
}

void tailrtc_viewer_get_stats(tailrtc_viewer_t *v, tailrtc_viewer_stats_t *out)
{
    if (!v || !out) {
        return;
    }
    tailrtc_mutex_lock(&v->lock);
    *out = v->stats;
    tailrtc_mutex_unlock(&v->lock);
}

static void receive_all(tailrtc_viewer_t *v)
{
    uint8_t buf[2048];
    /* Bounded so that a flood of packets cannot keep input waiting. */
    for (int i = 0; i < 256 && !atomic_load(&v->stop); i++) {
        int n = (int)recv(v->sock, (char *)buf, sizeof(buf), 0);
        if (n <= 0) {
#if defined(_WIN32)
            if (n < 0 && WSAGetLastError() == WSAEMSGSIZE) continue;
#endif
            return;
        }
        switch (tailrtc_demux_packet(buf, (size_t)n)) {
        case TAILRTC_PKT_STUN:
            handle_stun(v, buf, (size_t)n);
            break;
        case TAILRTC_PKT_DTLS:
            handle_dtls(v, buf, (size_t)n);
            break;
        case TAILRTC_PKT_RTP:
            if (v->srtp && tailrtc_srtp_unprotect_rtp(v->srtp, buf, &n) == 0) {
                const uint32_t audio_ssrc = atomic_load(&v->audio_ssrc);
                tailrtc_viewer_audio_t audio;
                if (audio_ssrc && viewer_rx_audio(buf, (size_t)n, audio_ssrc, PT_OPUS, &audio)) {
                    v->cfg.on_audio(v->cfg.user_data, &audio);
                } else {
                    viewer_rx_rtp(v->rx, buf, (size_t)n, tailrtc_now_us());
                }
            }
            break;
        case TAILRTC_PKT_RTCP:
            if (v->srtp && tailrtc_srtp_unprotect_rtcp(v->srtp, buf, &n) == 0) {
                viewer_rx_rtcp(v->rx, buf, (size_t)n, tailrtc_now_us());
            }
            break;
        default:
            break;
        }
    }
}

static void io_loop(tailrtc_viewer_t *v)
{
    uint64_t last_stun = 0, last_dtls = 0;
    while (!atomic_load(&v->stop) && !v->disconnected) {
#if defined(_WIN32)
        WSAPOLLFD fds[2] = {{v->sock, POLLRDNORM, 0}, {v->wake_recv, POLLRDNORM, 0}};
        if (WSAPoll(fds, 2, viewer_rx_urgent(v->rx) ? 2 : 10) == SOCKET_ERROR && WSAGetLastError() != WSAEINTR) break;
#else
        struct pollfd fds[2] = {{v->sock, POLLIN, 0}, {v->wake_recv, POLLIN, 0}};
        if (poll(fds, 2, viewer_rx_urgent(v->rx) ? 2 : 10) < 0 && errno != EINTR) break;
#endif
        if (fds[1].revents) {
            char drain[64];
            while (recv(v->wake_recv, drain, sizeof(drain), 0) > 0) {}
        }
        if (fds[0].revents) {
            receive_all(v);
        }
        const uint64_t now = tailrtc_now_ms();
        if (now - last_stun >= (v->ice_up ? 1000u : 50u)) {
            send_stun_check(v);
            last_stun = now;
        }
        if (!v->ice_up || !v->dtls_up) {
            if (now - v->started_ms > CONNECT_TIMEOUT_MS) break;
        } else if (now - v->last_consent_ms > CONSENT_TIMEOUT_MS) {
            break;
        }
        if (v->ice_up && !v->dtls_up && now - last_dtls >= 25u) {
            tailrtc_srtp_keys_t keys;
            int rc = tailrtc_dtls_tick(v->dtls, &keys);
            if (rc == 1) on_dtls_done(v, &keys);
            else if (rc < 0) break;
            last_dtls = now;
        }
        if (!v->dtls_up) {
            continue;
        }
        if (tailrtc_dtls_flush_tx(v->dtls) < 0) break;
        if (tailrtc_dtls_has_pending_rx(v->dtls)) drain_dtls(v);
        if (!v->channels_opened && tailrtc_sctp_is_established(v->sctp)) {
            open_channel(v, STREAM_INPUT, DCEP_RELIABLE, "input", now);
            open_channel(v, STREAM_MOUSE, DCEP_RELIABLE_UNORDERED, "mouse", now);
            v->channels_opened = 1;
        }
        if (v->channels_opened && !atomic_load(&v->ready) && tailrtc_sctp_is_dc_open(v->sctp)) {
            atomic_store(&v->ready, 1);
            if (v->cfg.on_channel_open) v->cfg.on_channel_open(v->cfg.user_data);
        }
        drain_send_queue(v, now);
        tailrtc_sctp_tick(v->sctp, now);
        if (atomic_exchange(&v->want_keyframe, 0)) {
            viewer_rx_request_keyframe(v->rx);
        }
        send_rtcp(v, tailrtc_now_us());

        tailrtc_mutex_lock(&v->lock);
        viewer_rx_fill_stats(v->rx, &v->stats);
        v->stats.rtt_ms = v->rtt_ms;
        tailrtc_mutex_unlock(&v->lock);
    }
    if (v->dtls_up) {
        (void)tailrtc_dtls_send_close_notify(v->dtls);
    }
    disconnect_once(v);
    tailrtc_mutex_lock(&v->lock);
    v->stats.connected = 0;
    tailrtc_mutex_unlock(&v->lock);
}

#if defined(_WIN32)
static DWORD WINAPI io_thread(LPVOID arg)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    io_loop((tailrtc_viewer_t *)arg);
    return 0;
}
#else
static void *io_thread(void *arg)
{
#if defined(__APPLE__)
    (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    io_loop((tailrtc_viewer_t *)arg);
    return NULL;
}
#endif

int tailrtc_viewer_accept_answer(tailrtc_viewer_t *v, const char *sdp)
{
    if (!v || !sdp || !v->offered || v->thread_started) {
        return -1;
    }
    char line[256], id[8];
    unsigned pt = 0, ssrc = 0, rtx = 0;
    if (answer_field(sdp, "a=ice-ufrag:", v->peer_ufrag, sizeof(v->peer_ufrag)) != 0 ||
        answer_field(sdp, "a=ice-pwd:", v->peer_pwd, sizeof(v->peer_pwd)) != 0 ||
        answer_field(sdp, "a=fingerprint:sha-256 ", v->peer_fp, sizeof(v->peer_fp)) != 0 ||
        answer_field(sdp, "a=setup:", line, sizeof(line)) != 0 || strcmp(line, "passive") != 0) {
        return -2;
    }
    if (answer_field(sdp, "m=video ", line, sizeof(line)) != 0 || sscanf(line, "%*u %*s %u", &pt) != 1 ||
        (pt != PT_H264 && pt != PT_H265)) {
        return -3;
    }
    if (answer_field(sdp, "a=ssrc-group:FID ", line, sizeof(line)) != 0 || sscanf(line, "%u %u", &ssrc, &rtx) != 2) {
        return -4;
    }
    if (parse_candidate(v, sdp) != 0) {
        return -5;
    }
    snprintf(id, sizeof(id), "%u ", EXT_TWCC);
    snprintf(line, sizeof(line), "a=extmap:%s", id);
    const int twcc = strstr(sdp, line) != NULL;
    v->stats.codec = pt == PT_H265 ? TAILRTC_CODEC_H265 : TAILRTC_CODEC_H264;
    viewer_rx_config_t rx;
    memset(&rx, 0, sizeof(rx));
    rx.h265 = pt == PT_H265;
    rx.video_ssrc = ssrc;
    rx.rtx_ssrc = rtx;
    rx.twcc_ext_id = twcc ? EXT_TWCC : 0u;
    rx.ctx = v;
    rx.on_frame = on_frame;
    viewer_rx_configure(v->rx, &rx);
    if (v->cfg.on_audio) {
        atomic_store(&v->audio_ssrc, answer_audio_ssrc(sdp));
    }

    if (open_socket(v) != 0) {
        return -6;
    }

    tailrtc_sctp_config_t sc;
    memset(&sc, 0, sizeof(sc));
    sc.is_client = 1;
    sc.cb_ctx = v;
    sc.send_cb = sctp_send_cb;
    sc.on_dc_message = sctp_message_cb;
    v->sctp = tailrtc_sctp_create(&sc);
    if (!v->sctp || tailrtc_dtls_start(v->dtls, 0, v->peer_fp, dtls_send_cb, v) != 0) {
        return -7;
    }
    v->started_ms = tailrtc_now_ms();
#if defined(_WIN32)
    v->thread = CreateThread(NULL, 0, io_thread, v, 0, NULL);
    v->thread_started = v->thread != NULL;
#else
    v->thread_started = pthread_create(&v->thread, NULL, io_thread, v) == 0;
#endif
    return v->thread_started ? 0 : -8;
}
