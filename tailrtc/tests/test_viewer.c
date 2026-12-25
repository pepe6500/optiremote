/* The receiving side: reassembly, loss recovery and feedback packet by packet, then a whole session with a host. */
#include "test_common.h"
#include "tailrtc_viewer.h"
#include "viewer_rx.h"

#include <string.h>
#if defined(_WIN32)
#define sleep_ms(n) Sleep(n)
#else
#include <unistd.h>
#define sleep_ms(n) usleep((n) * 1000)
#endif

#define VIDEO_SSRC 0x11223344u
#define RTX_SSRC 0x55667788u
#define TWCC_ID 3u
#define MAX_PKTS 4096

/* ---- frames ---- */

typedef struct {
    uint8_t data[400000];
    size_t len;
} blob_t;

static void add_nal(blob_t *b, const uint8_t *hdr, size_t hdr_len, size_t body, uint32_t seed)
{
    static const uint8_t start[4] = {0, 0, 0, 1};
    memcpy(b->data + b->len, start, 4);
    memcpy(b->data + b->len + 4, hdr, hdr_len);
    b->len += 4 + hdr_len;
    for (size_t i = 0; i < body; i++) {
        seed = seed * 1103515245u + 12345u;
        b->data[b->len++] = (uint8_t)((seed >> 16) | 1u); /* never zero, so never a start code */
    }
}

static const uint8_t VPS[] = {0x40, 0x01, 0x0c, 0x01, 0xff}, SPS5[] = {0x42, 0x01, 0x01, 0x01, 0x60},
                     PPS5[] = {0x44, 0x01, 0xc1, 0x72}, SPS4[] = {0x67, 0x64, 0x00, 0x34, 0xac},
                     PPS4[] = {0x68, 0xee, 0x3c, 0x80};

/* slices only; the packetizer puts the parameter sets in front of a keyframe */
static void make_slices(blob_t *b, int h265, int key, size_t size, int slices, uint32_t seed)
{
    b->len = 0;
    for (int i = 0; i < slices; i++) {
        const uint8_t h5[2] = {(uint8_t)((key ? 19u : 1u) << 1), 0x01}, h4[1] = {key ? 0x65 : 0x41};
        add_nal(b, h265 ? h5 : h4, h265 ? 2 : 1, size / (size_t)slices, seed + (uint32_t)i);
    }
}

static void expected_frame(blob_t *out, const blob_t *slices, int h265, int key)
{
    static const uint8_t start[4] = {0, 0, 0, 1};
    out->len = 0;
#define PUT(p, n) (memcpy(out->data + out->len, (p), (n)), out->len += (n))
    if (key) {
        if (h265) PUT(start, 4), PUT(VPS, sizeof(VPS));
        PUT(start, 4), h265 ? PUT(SPS5, sizeof(SPS5)) : PUT(SPS4, sizeof(SPS4));
        PUT(start, 4), h265 ? PUT(PPS5, sizeof(PPS5)) : PUT(PPS4, sizeof(PPS4));
    }
    PUT(slices->data, slices->len);
#undef PUT
}

/* ---- packets ---- */

typedef struct {
    uint8_t data[1500];
    size_t len, hdr_len;
} pkt_t;

static struct {
    pkt_t pkt[MAX_PKTS];
    size_t count;
    uint16_t twcc;
    tailrtc_rtp_sender_t sender;
} wire;

static uint8_t *acquire(void *ctx, size_t *cap)
{
    (void)ctx;
    CHECK(wire.count < MAX_PKTS);
    *cap = sizeof(wire.pkt[0].data);
    return wire.pkt[wire.count].data;
}

static int commit(void *ctx, size_t len)
{
    (void)ctx;
    pkt_t *p = &wire.pkt[wire.count++];
    p->len = len;
    p->hdr_len = tailrtc_rtp_sender_header_len(&wire.sender);
    tailrtc_wr_be16(p->data + tailrtc_rtp_sender_twcc_offset(&wire.sender), wire.twcc++);
    return 0;
}

static void send_frame(const blob_t *f, int h265, int key, uint32_t ts)
{
    wire.count = 0;
    int n = h265 ? tailrtc_h265_packetize_frame(&wire.sender, f->data, f->len, 0, ts, key, VPS, sizeof(VPS), SPS5,
                                                sizeof(SPS5), PPS5, sizeof(PPS5), acquire, commit, NULL)
                 : tailrtc_h264_packetize_frame(&wire.sender, f->data, f->len, 0, ts, key, SPS4, sizeof(SPS4), PPS4,
                                                sizeof(PPS4), acquire, commit, NULL);
    CHECK(n > 0 && wire.count > 0);
}

/* ---- receiver ---- */

static struct {
    int count;
    uint32_t ts[64];
    uint64_t first_us, last_us;
    blob_t last;
} got;

static void on_frame(void *ctx, const uint8_t *data, size_t len, uint32_t ts, uint64_t first_us, uint64_t last_us)
{
    (void)ctx;
    CHECK(got.count < 64 && len <= sizeof(got.last.data));
    got.ts[got.count++] = ts;
    got.first_us = first_us;
    got.last_us = last_us;
    memcpy(got.last.data, data, len);
    got.last.len = len;
}

static viewer_rx_t *new_rx(int h265)
{
    memset(&wire, 0, sizeof(wire));
    memset(&got, 0, sizeof(got));
    tailrtc_rtp_sender_init(&wire.sender, VIDEO_SSRC, 96, 1180);
    tailrtc_rtp_sender_set_playout_delay(&wire.sender, 4);
    tailrtc_rtp_sender_set_twcc(&wire.sender, TWCC_ID);
    wire.sender.seq = 65500; /* wrap early */
    wire.twcc = 65400;
    viewer_rx_t *rx = viewer_rx_create();
    CHECK(rx != NULL);
    viewer_rx_config_t cfg = {h265, VIDEO_SSRC, RTX_SSRC, TWCC_ID, NULL, on_frame};
    viewer_rx_configure(rx, &cfg);
    return rx;
}

static void give(viewer_rx_t *rx, size_t i, uint64_t now)
{
    viewer_rx_rtp(rx, wire.pkt[i].data, wire.pkt[i].len, now);
}

static void check_last(const blob_t *slices, int h265, int key)
{
    static blob_t want;
    expected_frame(&want, slices, h265, key);
    CHECK(got.last.len == want.len && memcmp(got.last.data, want.data, want.len) == 0);
}

static tailrtc_rtcp_events_t feedback(viewer_rx_t *rx, uint64_t now, double rtt)
{
    static uint8_t buf[1400];
    tailrtc_rtcp_events_t ev;
    int len = viewer_rx_build_rtcp(rx, now, rtt, buf, sizeof(buf));
    CHECK(len >= 0 && len % 4 == 0 && len <= (int)sizeof(buf));
    tailrtc_rtcp_parse_compound(buf, (size_t)len, VIDEO_SSRC, 0, NULL, &ev);
    return ev;
}

static void test_frames(int h265)
{
    static blob_t f;
    viewer_rx_t *rx = new_rx(h265);
    uint64_t now = 1000000;
    for (int n = 0; n < 40; n++) {
        const int key = n % 13 == 0;
        make_slices(&f, h265, key, n % 5 == 0 ? 90000 : 700, n % 4 == 0 ? 3 : 1, (uint32_t)n);
        send_frame(&f, h265, key, (uint32_t)n * 1200u);
        for (size_t i = 0; i < wire.count; i++) give(rx, i, now + i);
        CHECK(got.count == n + 1 && got.ts[n] == (uint32_t)n * 1200u);
        CHECK(got.first_us == now && got.last_us == now + wire.count - 1);
        check_last(&f, h265, key);
        now += 13333;
    }
    CHECK(!viewer_rx_urgent(rx));
    viewer_rx_destroy(rx);
}

static void test_reordered_and_duplicated(void)
{
    static blob_t f;
    viewer_rx_t *rx = new_rx(1);
    for (int n = 0; n < 6; n++) {
        make_slices(&f, 1, n == 0, 50000, 1, (uint32_t)n);
        send_frame(&f, 1, n == 0, (uint32_t)n);
        for (size_t i = 0; i < wire.count; i += 2) { /* swap neighbours, even the first two of the session */
            if (i + 1 < wire.count) give(rx, i + 1, 1000);
            give(rx, i, 1000);
            give(rx, i, 1000);
        }
        CHECK(got.count == n + 1);
        check_last(&f, 1, n == 0);
    }
    viewer_rx_destroy(rx);
}

static void test_retransmission(void)
{
    static blob_t f, later;
    viewer_rx_t *rx = new_rx(1);
    make_slices(&f, 1, 1, 90000, 1, 1);
    send_frame(&f, 1, 1, 10);
    const size_t lost[] = {3, 4, 9, 40};
    static pkt_t kept[4];
    for (size_t i = 0, k = 0; i < wire.count; i++) {
        if (k < 4 && i == lost[k]) kept[k++] = wire.pkt[i];
        else give(rx, i, 5000);
    }
    CHECK(got.count == 0 && viewer_rx_urgent(rx));
    tailrtc_rtcp_events_t ev = feedback(rx, 5100, 2.0);
    CHECK(ev.got_nack && ev.nack_seq_count == 4 && !ev.got_pli);
    for (int k = 0; k < 4; k++) CHECK(ev.nack_seqs[k] == tailrtc_rd_be16(kept[k].data + 2));
    CHECK(!feedback(rx, 6000, 2.0).got_nack);  /* too soon to ask again */
    CHECK(feedback(rx, 14000, 2.0).got_nack);  /* still missing */

    make_slices(&later, 1, 0, 700, 1, 2); /* a complete later frame has to wait for its turn */
    send_frame(&later, 1, 0, 20);
    give(rx, 0, 15000);
    CHECK(got.count == 0);
    for (int k = 0; k < 4; k++) {
        uint8_t rtx[1500];
        const size_t hdr = kept[k].hdr_len;
        int n = tailrtc_rtp_build_rtx_packet(kept[k].data, hdr, kept[k].len - hdr, 97, RTX_SSRC, (uint16_t)(7 + k),
                                             tailrtc_rtp_sender_twcc_offset(&wire.sender), wire.twcc++, rtx, sizeof(rtx));
        CHECK(n > 0);
        viewer_rx_rtp(rx, rtx, (size_t)n, 16000);
        viewer_rx_rtp(rx, rtx, (size_t)n, 16000);
    }
    CHECK(got.count == 2 && got.ts[0] == 10 && got.ts[1] == 20 && !viewer_rx_urgent(rx));
    check_last(&later, 1, 0);
    tailrtc_viewer_stats_t st;
    memset(&st, 0, sizeof(st));
    viewer_rx_fill_stats(rx, &st);
    CHECK(st.packets_recovered == 4 && st.frames_received == 2 && st.frames_skipped == 0);
    viewer_rx_destroy(rx);
}

static void test_lost_for_good(void)
{
    static blob_t f;
    viewer_rx_t *rx = new_rx(0);
    uint64_t now = 1000000;
    for (int n = 0; n < 60; n++) {
        const int key = n == 0 || n == 40;
        make_slices(&f, 0, key, 6000, 1, (uint32_t)n);
        send_frame(&f, 0, key, (uint32_t)n);
        for (size_t i = 0; i < wire.count; i++) {
            if (!(n == 5 && i == 2)) give(rx, i, now);
        }
        tailrtc_rtcp_events_t ev = feedback(rx, now, 1.0);
        if (n < 5) CHECK(got.count == n + 1 && !ev.got_pli);
        if (n >= 5 && n < 40) CHECK(got.count == 5); /* nothing that depends on the broken frame */
        if (n == 5) CHECK(ev.got_nack && !ev.got_pli);
        if (n == 39) {
            tailrtc_viewer_stats_t st;
            memset(&st, 0, sizeof(st));
            viewer_rx_fill_stats(rx, &st);
            CHECK(st.keyframe_requests >= 1 && st.keyframe_requests <= 3);
        }
        now += 13333;
    }
    CHECK(got.count == 5 + 20);
    check_last(&f, 0, 0);
    viewer_rx_destroy(rx);
}

static void test_keyframe_without_its_beginning(void)
{
    static blob_t f;
    viewer_rx_t *rx = new_rx(1);
    make_slices(&f, 1, 1, 3000, 3, 1); /* several slices: the tail alone looks like whole key slices */
    send_frame(&f, 1, 1, 1);
    for (size_t i = 1; i < wire.count; i++) give(rx, i, 1000);
    CHECK(got.count == 0);
    make_slices(&f, 1, 0, 500, 1, 2);
    send_frame(&f, 1, 0, 2);
    give(rx, 0, 2000);
    CHECK(got.count == 0);
    CHECK(feedback(rx, 400000, 1.0).got_pli);
    make_slices(&f, 1, 1, 3000, 3, 3);
    send_frame(&f, 1, 1, 3);
    for (size_t i = 0; i < wire.count; i++) give(rx, i, 3000);
    CHECK(got.count == 1);
    check_last(&f, 1, 1);
    viewer_rx_request_keyframe(rx); /* the decoder can ask as well */
    CHECK(feedback(rx, 900000, 1.0).got_pli);
    viewer_rx_destroy(rx);
}

static void test_bad_packets(void)
{
    static blob_t f;
    viewer_rx_t *rx = new_rx(1);
    uint8_t junk[300];
    uint32_t seed = 7;
    make_slices(&f, 1, 1, 3000, 1, 1);
    send_frame(&f, 1, 1, 1);
    for (int round = 0; round < 20000; round++) { /* truncated and damaged headers must not read outside the packet */
        const pkt_t *p = &wire.pkt[(size_t)round % wire.count];
        seed = seed * 1103515245u + 12345u;
        const size_t len = (seed >> 16) % sizeof(junk);
        memcpy(junk, p->data, len);
        for (int k = 0; k < 3 && len; k++) {
            seed = seed * 1103515245u + 12345u;
            const size_t at = (seed >> 16) % len;
            if (at < 8 || at > 11) junk[at] = (uint8_t)seed;
        }
        got.count = 0;
        viewer_rx_rtp(rx, junk, len, 1000 + (uint64_t)round * 100);
        viewer_rx_rtcp(rx, junk, len, 1000 + (uint64_t)round * 100);
        if (round % 50 == 0) (void)feedback(rx, 1000 + (uint64_t)round * 100, 1.0);
    }
    viewer_rx_destroy(rx);
}

static void test_audio_packets(void)
{
    enum { SSRC = 0x99aabbcc, PT = 111 };
    uint8_t p[1600] = {0x80, PT | 0x80, 0x12, 0x34, 0, 0, 3, 0xc0, 0x99, 0xaa, 0xbb, 0xcc, 0xfc, 1, 2, 3};
    tailrtc_viewer_audio_t a;
    CHECK(viewer_rx_audio(p, 16, SSRC, PT, &a) && a.data == p + 12 && a.len == 4);
    CHECK(a.sequence == 0x1234 && a.rtp_timestamp_48khz == 960);
    CHECK(!viewer_rx_audio(p, 16, SSRC + 1, PT, &a) && !viewer_rx_audio(p, 16, SSRC, PT - 1, &a));
    CHECK(!viewer_rx_audio(p, 12, SSRC, PT, &a) && !viewer_rx_audio(p, 11, SSRC, PT, &a)); /* nothing in it */
    CHECK(viewer_rx_audio(p, 12 + TAILRTC_VIEWER_MAX_AUDIO, SSRC, PT, &a) && !viewer_rx_audio(p, 1600, SSRC, PT, &a));
    p[0] = 0xa0; /* padding: the last byte says how much, and can lie */
    p[15] = 2;
    CHECK(viewer_rx_audio(p, 16, SSRC, PT, &a) && a.len == 2);
    p[15] = 4;
    CHECK(!viewer_rx_audio(p, 16, SSRC, PT, &a));
    p[15] = 0;
    CHECK(!viewer_rx_audio(p, 16, SSRC, PT, &a));
    p[0] = 0x90; /* an extension longer than the packet */
    p[14] = 0xff, p[15] = 0xff;
    CHECK(!viewer_rx_audio(p, 16, SSRC, PT, &a) && !viewer_rx_audio(p, 14, SSRC, PT, &a));
    p[0] = 0x8f; /* more contributing sources than there is room for */
    CHECK(!viewer_rx_audio(p, 16, SSRC, PT, &a));

    uint32_t seed = 11;
    for (int round = 0; round < 20000; round++) { /* whatever is said to be the payload lies inside the packet */
        uint8_t *junk;
        seed = seed * 1103515245u + 12345u;
        const size_t len = (seed >> 16) % 64;
        junk = (uint8_t *)malloc(len ? len : 1); /* of its exact size, so that a checker notices a read past it */
        CHECK(junk != NULL);
        for (size_t i = 0; i < len; i++) {
            seed = seed * 1103515245u + 12345u;
            junk[i] = (uint8_t)(seed >> 16);
        }
        if (len > 11) {
            junk[0] = (uint8_t)(0x80 | (junk[0] & 0x3f));
            junk[1] = PT;
            memcpy(junk + 8, "\x99\xaa\xbb\xcc", 4);
        }
        if (viewer_rx_audio(junk, len, SSRC, PT, &a)) CHECK(a.len > 0 && a.data >= junk + 12 && a.data + a.len <= junk + len);
        free(junk);
    }
}

static void test_congestion_feedback(void)
{
    static tailrtc_bwe_t bwe;
    static blob_t f;
    viewer_rx_t *rx = new_rx(1);
    tailrtc_bwe_init(&bwe, 1000000, 50000000);
    uint64_t now = 5000000;
    int reports = 0, dropped = 0;
    for (int n = 0; n < 210; n++) {
        const uint16_t first = wire.twcc;
        wire.count = 0;
        if (n < 200) { /* then only time passes, so that everything gets reported */
            make_slices(&f, 1, n == 0, n % 50 == 49 ? 390000 : 20000, 1, (uint32_t)n);
            send_frame(&f, 1, n == 0, (uint32_t)n);
        }
        got.count = 0;
        for (size_t i = 0; i < wire.count; i++) {
            tailrtc_bwe_on_packet_sent(&bwe, (uint16_t)(first + i), (int64_t)now, 1200, 0);
            if (n > 0 && i % 10 == 9) dropped++;
            else give(rx, i, now + 700 + i * 10);
        }
        if (n == 120) now += 20000000; /* longer than one time difference can say */
        now += 13333;
        static uint8_t buf[1400];
        int len = viewer_rx_build_rtcp(rx, now, 1.0, buf, sizeof(buf));
        tailrtc_rtcp_events_t ev;
        tailrtc_rtcp_parse_compound(buf, (size_t)len, VIDEO_SSRC, 0, NULL, &ev);
        if (ev.got_twcc) {
            uint32_t target = 0;
            CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, ev.twcc_pkt, ev.twcc_len, (int64_t)now, &target) >= 0);
            reports++;
        }
    }
    int received = 0, lost = 0;
    for (uint16_t s = (uint16_t)(wire.twcc - 2000); s != wire.twcc; s++) {
        const tailrtc_bwe_sent_pkt_t *p = &bwe.sent_ring[s & TAILRTC_BWE_PKT_MASK];
        received += p->twcc_seq == s && p->reported == 2u;
        lost += p->twcc_seq == s && p->reported == 1u;
    }
    CHECK(reports >= 40 && dropped > 0);
    CHECK(received + lost == 2000 && lost > 100 && lost <= 200);
    viewer_rx_destroy(rx);
}

/* ---- a whole session ---- */

static struct {
    atomic_int host_connected, host_keyframes, host_messages, host_ordered_ok, host_moves;
    atomic_int open, closed, frames, frames_ok, messages, sounds, sounds_ok;
    blob_t want;
} live;

static void host_connected(void *u) { (void)u; atomic_store(&live.host_connected, 1); }
static void host_keyframe(void *u) { (void)u; atomic_fetch_add(&live.host_keyframes, 1); }
static void host_message(void *u, const uint8_t *d, size_t n)
{
    (void)u;
    if (n == 3 && d[0] == 5) {
        const int expect = atomic_fetch_add(&live.host_messages, 1);
        if ((d[1] | d[2] << 8) == expect) atomic_fetch_add(&live.host_ordered_ok, 1);
    } else if (n == 10 && d[0] == 1) {
        atomic_fetch_add(&live.host_moves, 1);
    }
}
static void viewer_open(void *u) { (void)u; atomic_store(&live.open, 1); }
static void viewer_closed(void *u) { (void)u; atomic_fetch_add(&live.closed, 1); }
static void viewer_message(void *u, const uint8_t *d, size_t n)
{
    (void)u;
    if (n == 5 && memcmp(d, "hello", 5) == 0) atomic_fetch_add(&live.messages, 1);
}
static void viewer_frame(void *u, const tailrtc_viewer_frame_t *f)
{
    (void)u;
    CHECK(f->last_packet_us >= f->first_packet_us && f->first_packet_us > 0);
    if (f->len == live.want.len && memcmp(f->data, live.want.data, f->len) == 0) atomic_fetch_add(&live.frames_ok, 1);
    atomic_fetch_add(&live.frames, 1);
}

static void viewer_audio(void *u, const tailrtc_viewer_audio_t *a)
{
    (void)u;
    if (a->len == 40 && a->data[0] == 0xfc && a->data[39] == 7 && a->rtp_timestamp_48khz % 960u == 0) atomic_fetch_add(&live.sounds_ok, 1);
    atomic_fetch_add(&live.sounds, 1);
}

static int wait_for(atomic_int *value, int at_least)
{
    for (int i = 0; i < 1000 && atomic_load(value) < at_least; i++) sleep_ms(10);
    return atomic_load(value) >= at_least;
}

/* The host's side of a changed offer, then the viewer's side of the answer. */
static void switch_audio(tailrtc_t *host, tailrtc_viewer_t *viewer, int on)
{
    static char offer[8192], answer[8192];
    const char *ips[] = {"127.0.0.1"};
    tailrtc_stats_t hs;
    CHECK(tailrtc_viewer_offer_audio(viewer, on, offer, sizeof(offer)) == 0);
    CHECK(tailrtc_renegotiate_offer(host, offer, ips, 1, answer, sizeof(answer)) == 0);
    CHECK(tailrtc_viewer_accept_audio(viewer, answer) == 0);
    tailrtc_get_stats(host, &hs);
    CHECK(hs.audio_enabled == on);
}

static void send_sounds(tailrtc_t *host, int count)
{
    uint8_t packet[40] = {0xfc};
    packet[39] = 7;
    for (int i = 0; i < count; i++) CHECK(tailrtc_send_audio_packet(host, packet, sizeof(packet), (uint32_t)i * 960u) == 0);
}

/* audio_off: the session starts without sound, and gets it later */
static void test_session(int h265, int audio_off)
{
    static char offer[8192], answer[8192];
    static blob_t slices;
    memset(&live, 0, sizeof(live));
    tailrtc_config_t hc;
    memset(&hc, 0, sizeof(hc));
    hc.on_connected = host_connected;
    hc.on_request_keyframe = host_keyframe;
    hc.on_datachannel_message = host_message;
    hc.min_bitrate_bps = 1000000;
    hc.max_bitrate_bps = 50000000;
    hc.mtu = 1200;
    tailrtc_viewer_config_t vc;
    memset(&vc, 0, sizeof(vc));
    vc.on_channel_open = viewer_open;
    vc.on_disconnected = viewer_closed;
    vc.on_message = viewer_message;
    vc.on_video_frame = viewer_frame;
    vc.on_audio = viewer_audio;
    vc.audio_off = audio_off;
    vc.offer_h264 = 1;
    vc.offer_h265 = 1;
    tailrtc_t *host = tailrtc_create(&hc);
    tailrtc_viewer_t *viewer = tailrtc_viewer_create(&vc);
    CHECK(host && viewer);
    tailrtc_set_preferred_codec(host, h265 ? "H265" : "H264");
    const char *ips[] = {"127.0.0.1"};
    CHECK(tailrtc_viewer_accept_answer(viewer, "") != 0);
    CHECK(tailrtc_viewer_offer_audio(viewer, 1, offer, sizeof(offer)) != 0); /* there is no session yet */
    CHECK(tailrtc_viewer_create_offer(viewer, offer, sizeof(offer)) == 0);
    CHECK(tailrtc_viewer_send(viewer, "x", 1, 1) != 0); /* not connected yet */
    CHECK(tailrtc_handle_offer(host, offer, ips, 1, answer, sizeof(answer)) == 0);
    CHECK(tailrtc_viewer_accept_answer(viewer, answer) == 0);
    CHECK(wait_for(&live.host_connected, 1) && wait_for(&live.open, 1));

    for (int i = 0; i < 200; i++) { /* keys keep their order; moves may not */
        const uint8_t key[3] = {5, (uint8_t)i, (uint8_t)(i >> 8)}, move[10] = {1};
        CHECK(tailrtc_viewer_send(viewer, key, sizeof(key), 0) == 0);
        CHECK(tailrtc_viewer_send_unordered(viewer, move, sizeof(move)) == 0);
        if (i % 50 == 49) sleep_ms(20);
    }
    CHECK(wait_for(&live.host_messages, 200) && atomic_load(&live.host_ordered_ok) == 200);
    CHECK(wait_for(&live.host_moves, 200));
    CHECK(tailrtc_send_datachannel(host, "hello", 5) == 0 && wait_for(&live.messages, 1));

    int sounds = 0;
    if (!audio_off) {
        send_sounds(host, sounds = 5);
        CHECK(wait_for(&live.sounds, 5));
        switch_audio(host, viewer, 0);
    }
    send_sounds(host, 5); /* the host drops these itself, so nothing of them uses the network */
    sleep_ms(50);
    CHECK(atomic_load(&live.sounds) == sounds);
    switch_audio(host, viewer, 1);
    send_sounds(host, 5);
    CHECK(wait_for(&live.sounds, sounds + 5) && atomic_load(&live.sounds_ok) == sounds + 5);

    for (int n = 0; n < 60; n++) {
        const int key = n == 0 || n == 30;
        make_slices(&slices, h265, key, n % 10 == 0 ? 120000 : 9000, 1, (uint32_t)n);
        expected_frame(&live.want, &slices, h265, key);
        tailrtc_video_frame_t vf;
        memset(&vf, 0, sizeof(vf));
        vf.codec = h265 ? TAILRTC_CODEC_H265 : TAILRTC_CODEC_H264;
        vf.data = slices.data;
        vf.len = slices.len;
        vf.rtp_timestamp_90khz = (uint32_t)n * 1200u;
        vf.is_keyframe = key;
        vf.vps = h265 ? VPS : NULL;
        vf.vps_len = h265 ? sizeof(VPS) : 0;
        vf.sps = h265 ? SPS5 : SPS4;
        vf.sps_len = h265 ? sizeof(SPS5) : sizeof(SPS4);
        vf.pps = h265 ? PPS5 : PPS4;
        vf.pps_len = h265 ? sizeof(PPS5) : sizeof(PPS4);
        CHECK(tailrtc_send_video_frame_ex(host, &vf) > 0);
        CHECK(wait_for(&live.frames, n + 1));
    }
    CHECK(atomic_load(&live.frames_ok) == 60);
    const int before = atomic_load(&live.host_keyframes);
    sleep_ms(300);
    tailrtc_viewer_request_keyframe(viewer);
    CHECK(wait_for(&live.host_keyframes, before + 1));
    sleep_ms(700); /* one more receiver report */

    tailrtc_viewer_stats_t vs;
    tailrtc_stats_t hs;
    tailrtc_viewer_get_stats(viewer, &vs);
    tailrtc_get_stats(host, &hs);
    CHECK(vs.connected && vs.frames_received == 60 && vs.frames_skipped == 0 && vs.rtt_ms > 0);
    CHECK(vs.codec == (h265 ? TAILRTC_CODEC_H265 : TAILRTC_CODEC_H264));
    CHECK(hs.rtcp_rr_received >= 1 && hs.negotiated_twcc_ext_id == TWCC_ID && hs.rtt_ms >= 0 && hs.rtt_ms < 100);

    if (h265) {
        tailrtc_destroy(host); /* the host ends it */
        CHECK(wait_for(&live.closed, 1));
        CHECK(tailrtc_viewer_send(viewer, "x", 1, 1) != 0);
        tailrtc_viewer_destroy(viewer);
    } else {
        tailrtc_viewer_destroy(viewer);
        tailrtc_destroy(host);
    }
    CHECK(atomic_load(&live.closed) <= 1);
}

static void test_wrong_certificate(void)
{
    static char offer[8192], answer[8192];
    memset(&live, 0, sizeof(live));
    tailrtc_config_t hc;
    memset(&hc, 0, sizeof(hc));
    tailrtc_viewer_config_t vc;
    memset(&vc, 0, sizeof(vc));
    vc.on_channel_open = viewer_open;
    vc.on_disconnected = viewer_closed;
    vc.offer_h265 = 1;
    tailrtc_t *host = tailrtc_create(&hc);
    tailrtc_viewer_t *viewer = tailrtc_viewer_create(&vc);
    const char *ips[] = {"127.0.0.1"};
    CHECK(tailrtc_viewer_create_offer(viewer, offer, sizeof(offer)) == 0);
    CHECK(tailrtc_handle_offer(host, offer, ips, 1, answer, sizeof(answer)) == 0);
    char *fp = strstr(answer, "a=fingerprint:sha-256 ");
    CHECK(fp != NULL);
    fp += strlen("a=fingerprint:sha-256 ");
    *fp = *fp == 'A' ? 'B' : 'A';
    CHECK(tailrtc_viewer_accept_answer(viewer, answer) == 0);
    CHECK(wait_for(&live.closed, 1) && atomic_load(&live.open) == 0);
    tailrtc_viewer_destroy(viewer);
    tailrtc_destroy(host);

    vc.tailscale_only = 1; /* the setting the host has as well */
    viewer = tailrtc_viewer_create(&vc);
    CHECK(tailrtc_viewer_create_offer(viewer, offer, sizeof(offer)) == 0);
    CHECK(tailrtc_viewer_accept_answer(viewer, answer) != 0);
    tailrtc_viewer_destroy(viewer);
}

int main(void)
{
    test_frames(1);
    test_frames(0);
    test_reordered_and_duplicated();
    test_retransmission();
    test_lost_for_good();
    test_keyframe_without_its_beginning();
    test_bad_packets();
    test_audio_packets();
    test_congestion_feedback();
    test_session(1, 0);
    test_session(0, 1);
    test_wrong_certificate();
    printf("test_viewer passed\n");
    return 0;
}
