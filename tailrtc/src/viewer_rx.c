#include "viewer_rx.h"

#include <stdlib.h>
#include <string.h>

#define RX_RING 2048u /* packets; about 2.4 MB of video */
#define RX_MASK (RX_RING - 1u)
#define RX_PAYLOAD 1500u
#define TWCC_RING 4096u
#define TWCC_MASK (TWCC_RING - 1u)
#define TWCC_PER_REPORT 480u

#define NACK_MAX_TRIES 10u
#define NACK_MIN_INTERVAL_US 8000u
#define GIVE_UP_US 200000u
#define RR_INTERVAL_US 500000u
#define TWCC_INTERVAL_US 50000u
#define PLI_INTERVAL_US 250000u
#define LOCAL_SSRC 1u

typedef enum { SLOT_EMPTY = 0, SLOT_MISSING, SLOT_FILLED } slot_state_t;

typedef struct {
    slot_state_t state;
    uint8_t marker, tries;
    uint16_t len;
    uint32_t ts;
    uint64_t at_us; /* arrival; for a missing packet, when it was first missed */
    uint64_t asked_us;
    uint8_t data[RX_PAYLOAD];
} rx_slot_t;

struct viewer_rx_s {
    viewer_rx_config_t cfg;
    rx_slot_t *ring;
    int started, delivered;
    int64_t next;    /* first packet of the frame being collected */
    int64_t scan;    /* first packet not yet known to belong to it */
    int64_t highest; /* newest packet seen */
    int64_t first;
    size_t missing;
    int wait_keyframe;
    uint64_t pli_sent_us;

    uint8_t *frame;
    size_t frame_len, frame_cap;

    int twcc_started;
    int64_t twcc_next, twcc_high;
    uint64_t twcc_at[TWCC_RING];
    uint8_t twcc_count;
    uint64_t twcc_sent_us;

    uint32_t last_sr;
    uint64_t last_sr_us, rr_sent_us;
    uint64_t received, rr_expected, rr_received;

    uint64_t bytes, recovered, nacks, plis, frames, skipped;
};

viewer_rx_t *viewer_rx_create(void)
{
    viewer_rx_t *rx = (viewer_rx_t *)calloc(1, sizeof(*rx));
    if (!rx) {
        return NULL;
    }
    rx->ring = (rx_slot_t *)calloc(RX_RING, sizeof(rx_slot_t));
    if (!rx->ring) {
        free(rx);
        return NULL;
    }
    rx->wait_keyframe = 1;
    return rx;
}

void viewer_rx_destroy(viewer_rx_t *rx)
{
    if (rx) {
        free(rx->ring);
        free(rx->frame);
        free(rx);
    }
}

void viewer_rx_configure(viewer_rx_t *rx, const viewer_rx_config_t *cfg)
{
    rx->cfg = *cfg;
}

int viewer_rx_urgent(const viewer_rx_t *rx)
{
    return rx->missing > 0;
}

void viewer_rx_request_keyframe(viewer_rx_t *rx)
{
    rx->wait_keyframe = 1;
}

static rx_slot_t *slot_at(viewer_rx_t *rx, int64_t seq)
{
    return &rx->ring[(uint64_t)seq & RX_MASK];
}

static void clear_slots(viewer_rx_t *rx, int64_t from, int64_t to)
{
    for (int64_t s = from; s < to; s++) {
        rx_slot_t *slot = slot_at(rx, s);
        if (slot->state == SLOT_MISSING) {
            rx->missing--;
        }
        slot->state = SLOT_EMPTY;
    }
}

static int put(viewer_rx_t *rx, const uint8_t *data, size_t len)
{
    if (rx->frame_len + len > rx->frame_cap) {
        size_t cap = rx->frame_cap ? rx->frame_cap : 256u * 1024u;
        while (cap < rx->frame_len + len) {
            cap *= 2u;
        }
        uint8_t *grown = (uint8_t *)realloc(rx->frame, cap);
        if (!grown) {
            return -1;
        }
        rx->frame = grown;
        rx->frame_cap = cap;
    }
    memcpy(rx->frame + rx->frame_len, data, len);
    rx->frame_len += len;
    return 0;
}

static int start_nal(viewer_rx_t *rx, const uint8_t *header, size_t header_len, int *key)
{
    static const uint8_t start_code[4] = {0, 0, 0, 1};
    if (rx->cfg.h265) {
        const unsigned type = (header[0] >> 1) & 0x3Fu;
        *key |= type >= 16u && type <= 23u;
    } else {
        *key |= (header[0] & 0x1Fu) == 5u;
    }
    return put(rx, start_code, sizeof(start_code)) != 0 || put(rx, header, header_len) != 0 ? -1 : 0;
}

/* RFC 7798 and RFC 6184. Returns 0, or -1 when the packets do not form a whole frame. */
static int unpack(viewer_rx_t *rx, int64_t from, int64_t to, int *key)
{
    const size_t hdr = rx->cfg.h265 ? 2u : 1u;
    int in_fragment = 0;
    rx->frame_len = 0;
    *key = 0;
    for (int64_t s = from; s <= to; s++) {
        const rx_slot_t *slot = slot_at(rx, s);
        const uint8_t *p = slot->data;
        size_t len = slot->len;
        if (len == 0) {
            continue;
        }
        if (len <= hdr) {
            return -1;
        }
        const unsigned type = rx->cfg.h265 ? (p[0] >> 1) & 0x3Fu : p[0] & 0x1Fu;
        if (type == (rx->cfg.h265 ? 49u : 28u)) {
            if (len <= hdr + 1u) {
                return -1;
            }
            const uint8_t fu = p[hdr];
            if (fu & 0x80u) {
                uint8_t header[2];
                if (in_fragment) {
                    return -1;
                }
                header[0] = rx->cfg.h265 ? (uint8_t)((p[0] & 0x81u) | ((fu & 0x3Fu) << 1))
                                         : (uint8_t)((p[0] & 0xE0u) | (fu & 0x1Fu));
                header[1] = p[1];
                if (start_nal(rx, header, hdr, key) != 0) {
                    return -1;
                }
                in_fragment = 1;
            } else if (!in_fragment) {
                return -1;
            }
            if (put(rx, p + hdr + 1u, len - hdr - 1u) != 0) {
                return -1;
            }
            if (fu & 0x40u) {
                in_fragment = 0;
            }
            continue;
        }
        if (in_fragment) {
            return -1;
        }
        if (type == (rx->cfg.h265 ? 48u : 24u)) {
            size_t off = hdr;
            while (off + 2u <= len) {
                const size_t n = tailrtc_rd_be16(p + off);
                off += 2u;
                if (n <= hdr || n > len - off || start_nal(rx, p + off, hdr, key) != 0 ||
                    put(rx, p + off + hdr, n - hdr) != 0) {
                    return -1;
                }
                off += n;
            }
        } else if (start_nal(rx, p, hdr, key) != 0 || put(rx, p + hdr, len - hdr) != 0) {
            return -1;
        }
    }
    return in_fragment || rx->frame_len == 0 ? -1 : 0;
}

/* The host puts parameter sets in front of every keyframe, so one that starts otherwise has lost its beginning. */
static int starts_with_parameters(const viewer_rx_t *rx)
{
    const uint8_t header = rx->frame[4];
    return rx->cfg.h265 ? ((header >> 1) & 0x3Fu) >= 32u : (header & 0x1Fu) >= 6u && (header & 0x1Fu) <= 9u;
}

static void finish_frame(viewer_rx_t *rx, int64_t to)
{
    uint64_t first_us = UINT64_MAX, last_us = 0;
    int key = 0;
    const uint32_t ts = slot_at(rx, rx->next)->ts;
    for (int64_t s = rx->next; s <= to; s++) {
        const uint64_t at = slot_at(rx, s)->at_us;
        first_us = at < first_us ? at : first_us;
        last_us = at > last_us ? at : last_us;
    }
    const int bad = unpack(rx, rx->next, to, &key) != 0;
    clear_slots(rx, rx->next, to + 1);
    rx->next = rx->scan = to + 1;
    rx->delivered = 1;
    if (bad || (rx->wait_keyframe && !(key && starts_with_parameters(rx)))) {
        rx->skipped++;
        rx->wait_keyframe = 1;
        return;
    }
    rx->wait_keyframe = 0;
    rx->frames++;
    rx->cfg.on_frame(rx->cfg.ctx, rx->frame, rx->frame_len, ts, first_us, last_us);
}

static void deliver(viewer_rx_t *rx)
{
    while (rx->scan <= rx->highest) {
        const rx_slot_t *slot = slot_at(rx, rx->scan);
        if (slot->state != SLOT_FILLED) {
            return;
        }
        if (rx->scan > rx->next && slot->ts != slot_at(rx, rx->next)->ts) {
            finish_frame(rx, rx->scan - 1); /* the frame ended without a marker */
        } else if (slot->marker) {
            finish_frame(rx, rx->scan);
        } else {
            rx->scan++;
        }
    }
}

/* Forgets everything up to seq: what is missing will not come in time to be worth waiting for. */
static void skip_to(viewer_rx_t *rx, int64_t seq)
{
    const int64_t end = rx->highest + 1 < rx->next + (int64_t)RX_RING ? rx->highest + 1 : rx->next + (int64_t)RX_RING;
    clear_slots(rx, rx->next, end);
    rx->next = rx->scan = seq;
    rx->highest = seq - 1;
    rx->wait_keyframe = 1;
    rx->skipped++;
}

static void insert(viewer_rx_t *rx, uint16_t seq16, uint32_t ts, int marker, const uint8_t *data, size_t len,
                   uint64_t now_us, int retransmitted)
{
    if (len > RX_PAYLOAD) {
        return;
    }
    if (!rx->started) {
        if (retransmitted) {
            return;
        }
        rx->started = 1;
        rx->next = rx->scan = rx->first = (int64_t)seq16 + 0x10000;
        rx->highest = rx->next - 1;
        rx->pli_sent_us = now_us; /* the first frame is a keyframe; ask only if it does not come through */
    }
    const int64_t seq = rx->highest + (int16_t)(uint16_t)(seq16 - (uint16_t)rx->highest);
    if (seq < rx->next) {
        if (rx->delivered || retransmitted || rx->next - seq > 64) {
            return;
        }
        for (int64_t s = seq + 1; s < rx->next; s++) { /* the very first packets arrived out of order */
            rx_slot_t *slot = slot_at(rx, s);
            slot->state = SLOT_MISSING;
            slot->tries = 0;
            slot->at_us = now_us;
            rx->missing++;
        }
        rx->next = rx->scan = rx->first = seq;
    } else if (seq - rx->next >= (int64_t)RX_RING) {
        skip_to(rx, seq);
    }
    for (int64_t s = rx->highest + 1; s < seq; s++) {
        rx_slot_t *slot = slot_at(rx, s);
        slot->state = SLOT_MISSING;
        slot->tries = 0;
        slot->at_us = now_us;
        rx->missing++;
    }
    rx->highest = seq > rx->highest ? seq : rx->highest;
    rx_slot_t *slot = slot_at(rx, seq);
    if (slot->state == SLOT_FILLED) {
        return;
    }
    if (slot->state == SLOT_MISSING) {
        rx->missing--;
        rx->recovered += retransmitted ? 1u : 0u;
    }
    slot->state = SLOT_FILLED;
    slot->marker = marker != 0;
    slot->ts = ts;
    slot->len = (uint16_t)len;
    slot->at_us = now_us;
    memcpy(slot->data, data, len);
    rx->received++;
    deliver(rx);
}

static void record_twcc(viewer_rx_t *rx, uint16_t seq16, uint64_t now_us)
{
    if (!rx->twcc_started) {
        rx->twcc_started = 1;
        rx->twcc_next = (int64_t)seq16 + 0x10000;
        rx->twcc_high = rx->twcc_next - 1;
        rx->twcc_sent_us = now_us;
    }
    const int64_t seq = rx->twcc_high + (int16_t)(uint16_t)(seq16 - (uint16_t)rx->twcc_high);
    if (seq <= rx->twcc_high - (int64_t)TWCC_RING / 2 || seq < 0) {
        return;
    }
    if (seq - rx->twcc_high >= (int64_t)TWCC_RING) {
        memset(rx->twcc_at, 0, sizeof(rx->twcc_at));
        rx->twcc_next = seq;
    } else {
        for (int64_t s = rx->twcc_high + 1; s < seq; s++) {
            rx->twcc_at[(uint64_t)s & TWCC_MASK] = 0;
        }
    }
    rx->twcc_at[(uint64_t)seq & TWCC_MASK] = now_us;
    rx->twcc_high = seq > rx->twcc_high ? seq : rx->twcc_high;
    if (seq < rx->twcc_next) {
        rx->twcc_next = seq; /* it was reported lost: report it again, with everything after it */
    } else if (rx->twcc_high - rx->twcc_next >= (int64_t)TWCC_RING) {
        rx->twcc_next = rx->twcc_high - (int64_t)TWCC_RING + 1;
    }
}

void viewer_rx_rtp(viewer_rx_t *rx, const uint8_t *pkt, size_t len, uint64_t now_us)
{
    if (len < 12u || (pkt[0] >> 6) != 2u) {
        return;
    }
    size_t hdr = 12u + 4u * (pkt[0] & 0x0Fu);
    if (hdr > len) {
        return;
    }
    if (pkt[0] & 0x10u) {
        if (hdr + 4u > len) {
            return;
        }
        const size_t ext = 4u * (size_t)tailrtc_rd_be16(pkt + hdr + 2u);
        if (hdr + 4u + ext > len) {
            return;
        }
        if (tailrtc_rd_be16(pkt + hdr) == 0xBEDEu && rx->cfg.twcc_ext_id) {
            const uint8_t *p = pkt + hdr + 4u, *end = p + ext;
            while (p < end) {
                const unsigned id = *p >> 4, n = (*p & 0x0Fu) + 1u;
                if (*p == 0) {
                    p++;
                    continue;
                }
                if (id == 15u || n > (size_t)(end - p) - 1u) {
                    break;
                }
                if (id == rx->cfg.twcc_ext_id && n == 2u) {
                    record_twcc(rx, tailrtc_rd_be16(p + 1), now_us);
                }
                p += 1u + n;
            }
        }
        hdr += 4u + ext;
    }
    if (pkt[0] & 0x20u) {
        const size_t pad = pkt[len - 1u];
        if (pad == 0 || pad > len - hdr) {
            return;
        }
        len -= pad;
    }
    const uint32_t ssrc = tailrtc_rd_be32(pkt + 8), ts = tailrtc_rd_be32(pkt + 4);
    const int marker = pkt[1] & 0x80u;
    rx->bytes += len;
    if (ssrc == rx->cfg.video_ssrc) {
        insert(rx, tailrtc_rd_be16(pkt + 2), ts, marker, pkt + hdr, len - hdr, now_us, 0);
    } else if (ssrc == rx->cfg.rtx_ssrc && len - hdr >= 2u) {
        insert(rx, tailrtc_rd_be16(pkt + hdr), ts, marker, pkt + hdr + 2u, len - hdr - 2u, now_us, 1);
    }
}

int viewer_rx_audio(const uint8_t *pkt, size_t len, uint32_t ssrc, uint8_t pt, tailrtc_viewer_audio_t *out)
{
    if (len < 12u || (pkt[0] >> 6) != 2u || tailrtc_rd_be32(pkt + 8) != ssrc || (pkt[1] & 0x7Fu) != pt) {
        return 0;
    }
    size_t hdr = 12u + 4u * (pkt[0] & 0x0Fu);
    if (pkt[0] & 0x10u) {
        if (hdr + 4u > len) {
            return 0;
        }
        hdr += 4u + 4u * (size_t)tailrtc_rd_be16(pkt + hdr + 2u);
    }
    if (hdr >= len) {
        return 0;
    }
    if (pkt[0] & 0x20u) {
        const size_t pad = pkt[len - 1u];
        if (pad == 0 || pad >= len - hdr) {
            return 0;
        }
        len -= pad;
    }
    if (len - hdr > TAILRTC_VIEWER_MAX_AUDIO) {
        return 0;
    }
    out->data = pkt + hdr;
    out->len = len - hdr;
    out->sequence = tailrtc_rd_be16(pkt + 2);
    out->rtp_timestamp_48khz = tailrtc_rd_be32(pkt + 4);
    return 1;
}

void viewer_rx_rtcp(viewer_rx_t *rx, const uint8_t *pkt, size_t len, uint64_t now_us)
{
    for (size_t off = 0; off + 4u <= len;) {
        const size_t n = 4u * ((size_t)tailrtc_rd_be16(pkt + off + 2u) + 1u);
        if ((pkt[off] >> 6) != 2u || n > len - off) {
            return;
        }
        if (pkt[off + 1u] == 200u && n >= 28u && tailrtc_rd_be32(pkt + off + 4u) == rx->cfg.video_ssrc) {
            rx->last_sr = (tailrtc_rd_be32(pkt + off + 8u) << 16) | (tailrtc_rd_be32(pkt + off + 12u) >> 16);
            rx->last_sr_us = now_us;
        }
        off += n;
    }
}

static void feedback_header(uint8_t *p, unsigned fmt, uint8_t pt, size_t len, uint32_t media_ssrc)
{
    p[0] = (uint8_t)(0x80u | fmt);
    p[1] = pt;
    tailrtc_wr_be16(p + 2, (uint16_t)(len / 4u - 1u));
    tailrtc_wr_be32(p + 4, LOCAL_SSRC);
    tailrtc_wr_be32(p + 8, media_ssrc);
}

static size_t build_nack(viewer_rx_t *rx, uint64_t now_us, double rtt_ms, uint8_t *out, size_t cap)
{
    const uint64_t retry_us = rtt_ms > 0 ? (uint64_t)(rtt_ms * 1200.0) : 0u;
    const uint64_t interval = retry_us > NACK_MIN_INTERVAL_US ? retry_us : NACK_MIN_INTERVAL_US;
    size_t len = 12u;
    int64_t pid = -1;
    size_t left = rx->missing;
    for (int64_t s = rx->scan; left > 0 && s <= rx->highest; s++) {
        rx_slot_t *slot = slot_at(rx, s);
        if (slot->state != SLOT_MISSING) {
            continue;
        }
        left--;
        if (slot->tries >= NACK_MAX_TRIES || (slot->tries > 0 && now_us - slot->asked_us < interval)) {
            continue;
        }
        if (pid >= 0 && s - pid <= 16) {
            uint8_t *blp = out + len - 2u;
            tailrtc_wr_be16(blp, (uint16_t)(tailrtc_rd_be16(blp) | (1u << (s - pid - 1))));
        } else {
            if (len + 4u > cap || len >= 12u + 4u * 64u) {
                break;
            }
            pid = s;
            tailrtc_wr_be16(out + len, (uint16_t)s);
            tailrtc_wr_be16(out + len + 2u, 0u);
            len += 4u;
        }
        slot->tries++;
        slot->asked_us = now_us;
        rx->nacks++;
    }
    if (len == 12u) {
        return 0;
    }
    feedback_header(out, 1u, 205u, len, rx->cfg.video_ssrc);
    return len;
}

static size_t build_twcc(viewer_rx_t *rx, uint64_t now_us, uint8_t *out, size_t cap)
{
    if (!rx->twcc_started || cap < 64u) {
        return 0;
    }
    while (rx->twcc_next <= rx->twcc_high && rx->twcc_at[(uint64_t)rx->twcc_next & TWCC_MASK] == 0 &&
           rx->twcc_high - rx->twcc_next >= (int64_t)TWCC_PER_REPORT) {
        rx->twcc_next++; /* a gap longer than one report has no arrival time to start from */
    }
    int64_t count = rx->twcc_high - rx->twcc_next + 1;
    if (count <= 0 || (now_us - rx->twcc_sent_us < TWCC_INTERVAL_US && count < (int64_t)TWCC_PER_REPORT)) {
        return 0;
    }
    if (count > (int64_t)TWCC_PER_REPORT) {
        count = (int64_t)TWCC_PER_REPORT;
    }
    const size_t budget = (cap - 28u) * 7u / 16u; /* worst case: 2 bits of status and 2 bytes of time each */
    if ((size_t)count > budget) {
        count = (int64_t)budget;
    }
    uint8_t status[TWCC_PER_REPORT];
    uint8_t deltas[TWCC_PER_REPORT * 2u];
    size_t delta_len = 0;
    int64_t tick = -1;
    uint32_t ref = 0;
    int64_t n = 0;
    for (; n < count; n++) {
        const uint64_t at = rx->twcc_at[(uint64_t)(rx->twcc_next + n) & TWCC_MASK];
        status[n] = 0;
        if (at == 0) {
            continue;
        }
        const int64_t now_tick = (int64_t)(at / 250u);
        if (tick < 0) {
            ref = (uint32_t)(now_tick / 256);
            tick = (int64_t)ref * 256;
        }
        const int64_t delta = now_tick - tick;
        if (delta < INT16_MIN || delta > INT16_MAX) {
            break; /* the rest goes in the next report, with its own reference time */
        }
        tick = now_tick;
        if (delta >= 0 && delta <= 255) {
            status[n] = 1;
            deltas[delta_len++] = (uint8_t)delta;
        } else {
            status[n] = 2;
            tailrtc_wr_be16(deltas + delta_len, (uint16_t)(int16_t)delta);
            delta_len += 2u;
        }
    }
    count = n;
    if (tick < 0) {
        ref = (uint32_t)(now_us / 64000u); /* nothing arrived in this range */
    }
    size_t len = 20u;
    for (int64_t i = 0; i < count; i += 7) {
        uint16_t chunk = 0xC000u;
        for (int64_t k = 0; k < 7 && i + k < count; k++) {
            chunk = (uint16_t)(chunk | (status[i + k] << (12 - 2 * k)));
        }
        tailrtc_wr_be16(out + len, chunk);
        len += 2u;
    }
    memcpy(out + len, deltas, delta_len);
    len += delta_len;
    const size_t pad = (4u - len % 4u) % 4u;
    memset(out + len, 0, pad);
    len += pad;
    feedback_header(out, 15u, 205u, len, rx->cfg.video_ssrc);
    if (pad) {
        out[0] |= 0x20u;
        out[len - 1u] = (uint8_t)pad;
    }
    tailrtc_wr_be16(out + 12, (uint16_t)rx->twcc_next);
    tailrtc_wr_be16(out + 14, (uint16_t)count);
    out[16] = (uint8_t)(ref >> 16);
    out[17] = (uint8_t)(ref >> 8);
    out[18] = (uint8_t)ref;
    out[19] = rx->twcc_count++;
    rx->twcc_next += count;
    rx->twcc_sent_us = now_us;
    return len;
}

static size_t build_rr(viewer_rx_t *rx, uint64_t now_us, uint8_t *out)
{
    const uint64_t expected = (uint64_t)(rx->highest - rx->first + 1);
    const uint64_t received = rx->received;
    const uint64_t d_expected = expected - rx->rr_expected, d_received = received - rx->rr_received;
    const uint64_t lost = expected > received ? expected - received : 0u;
    const uint64_t d_lost = d_expected > d_received ? d_expected - d_received : 0u;
    uint32_t dlsr = 0;
    if (rx->last_sr) {
        dlsr = (uint32_t)((now_us - rx->last_sr_us) * 65536u / 1000000u);
    }
    rx->rr_expected = expected;
    rx->rr_received = received;
    out[0] = 0x81u;
    out[1] = 201u;
    tailrtc_wr_be16(out + 2, 7u);
    tailrtc_wr_be32(out + 4, LOCAL_SSRC);
    tailrtc_wr_be32(out + 8, rx->cfg.video_ssrc);
    tailrtc_wr_be32(out + 12, ((uint32_t)(d_expected ? d_lost * 255u / d_expected : 0u) << 24) |
                                  (uint32_t)(lost < 0x7FFFFFu ? lost : 0x7FFFFFu));
    tailrtc_wr_be32(out + 16, (uint32_t)(rx->highest - 0x10000));
    tailrtc_wr_be32(out + 20, 0u); /* jitter: a TailRTC host does not read it */
    tailrtc_wr_be32(out + 24, rx->last_sr);
    tailrtc_wr_be32(out + 28, dlsr);
    return 32u;
}

int viewer_rx_build_rtcp(viewer_rx_t *rx, uint64_t now_us, double rtt_ms, uint8_t *out, size_t cap)
{
    size_t len = 0;
    if (cap < 512u) {
        return 0;
    }
    if (rx->missing > 0) {
        int64_t s = rx->scan;
        while (s < rx->highest && slot_at(rx, s)->state != SLOT_MISSING) {
            s++;
        }
        const rx_slot_t *oldest = slot_at(rx, s);
        if (oldest->state == SLOT_MISSING && now_us - oldest->at_us > GIVE_UP_US + (uint64_t)(rtt_ms * 2000.0)) {
            skip_to(rx, rx->highest + 1);
        }
    }
    if (rx->started && now_us - rx->rr_sent_us >= RR_INTERVAL_US) {
        len += build_rr(rx, now_us, out);
        rx->rr_sent_us = now_us;
    }
    if (rx->wait_keyframe && rx->started && (rx->pli_sent_us == 0 || now_us - rx->pli_sent_us >= PLI_INTERVAL_US)) {
        feedback_header(out + len, 1u, 206u, 12u, rx->cfg.video_ssrc);
        len += 12u;
        rx->pli_sent_us = now_us;
        rx->plis++;
    }
    if (rx->missing > 0) {
        len += build_nack(rx, now_us, rtt_ms, out + len, cap - len);
    }
    len += build_twcc(rx, now_us, out + len, cap - len);
    return (int)len;
}

void viewer_rx_fill_stats(const viewer_rx_t *rx, tailrtc_viewer_stats_t *stats)
{
    stats->packets_received = rx->received;
    stats->bytes_received = rx->bytes;
    stats->packets_recovered = rx->recovered;
    stats->nacks_sent = rx->nacks;
    stats->keyframe_requests = rx->plis;
    stats->frames_received = rx->frames;
    stats->frames_skipped = rx->skipped;
}
