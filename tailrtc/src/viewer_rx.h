#ifndef TAILRTC_VIEWER_RX_H
#define TAILRTC_VIEWER_RX_H

/*
 * Turns decrypted RTP into whole Annex B access units and writes the RTCP a TailRTC host needs back.
 * No sockets, threads or clocks of its own: the caller passes the time, so tests can drive it packet by packet.
 */

#include "tailrtc_internal.h"
#include "tailrtc_viewer.h"

typedef struct viewer_rx_s viewer_rx_t;

typedef struct viewer_rx_config_s {
    int h265;
    uint32_t video_ssrc, rtx_ssrc;
    uint8_t twcc_ext_id; /* 0 = the host did not negotiate transport-wide congestion control */
    void *ctx;
    void (*on_frame)(void *ctx, const uint8_t *data, size_t len, uint32_t rtp_ts,
                     uint64_t first_us, uint64_t last_us);
} viewer_rx_config_t;

viewer_rx_t *viewer_rx_create(void);
void viewer_rx_destroy(viewer_rx_t *rx);
void viewer_rx_configure(viewer_rx_t *rx, const viewer_rx_config_t *cfg);

void viewer_rx_rtp(viewer_rx_t *rx, const uint8_t *pkt, size_t len, uint64_t now_us);
/* Returns 1 and fills out if the packet is sound from ssrc. out->data points into pkt. */
int viewer_rx_audio(const uint8_t *pkt, size_t len, uint32_t ssrc, uint8_t pt, tailrtc_viewer_audio_t *out);
void viewer_rx_rtcp(viewer_rx_t *rx, const uint8_t *pkt, size_t len, uint64_t now_us);
/* Writes whatever feedback is due, unencrypted. Returns its length, 0 when nothing is due. */
int viewer_rx_build_rtcp(viewer_rx_t *rx, uint64_t now_us, double rtt_ms, uint8_t *out, size_t cap);
/* 1 while packets are missing, so that the caller polls more often. */
int viewer_rx_urgent(const viewer_rx_t *rx);
/* Drops every frame until the next keyframe and asks the host for one. */
void viewer_rx_request_keyframe(viewer_rx_t *rx);
void viewer_rx_fill_stats(const viewer_rx_t *rx, tailrtc_viewer_stats_t *stats);

#endif /* TAILRTC_VIEWER_RX_H */
