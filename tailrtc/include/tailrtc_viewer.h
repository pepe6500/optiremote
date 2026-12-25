#ifndef TAILRTC_VIEWER_H
#define TAILRTC_VIEWER_H

/*
 * The other end of a TailRTC host: makes the offer, receives video and sound, and sends input over DataChannels.
 * It speaks only to TailRTC hosts, so it expects one host candidate, DTLS 1.2, H.264 or H.265, and Opus.
 */

#include "tailrtc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tailrtc_viewer_s tailrtc_viewer_t;

typedef struct tailrtc_viewer_frame_s {
    tailrtc_video_codec_t codec;
    const uint8_t *data; /* one Annex B access unit; valid only during the callback */
    size_t len;
    uint32_t rtp_timestamp_90khz;
    uint64_t first_packet_us; /* same clock as tailrtc_viewer_now_us() */
    uint64_t last_packet_us;
} tailrtc_viewer_frame_t;

#define TAILRTC_VIEWER_MAX_AUDIO 1500u
typedef struct tailrtc_viewer_audio_s {
    const uint8_t *data; /* one RTP payload, not checked to be a valid Opus packet; valid only during the callback */
    size_t len;          /* 1 to TAILRTC_VIEWER_MAX_AUDIO */
    uint16_t sequence;
    uint32_t rtp_timestamp_48khz;
} tailrtc_viewer_audio_t;

/* All callbacks run on the viewer's I/O thread and must not destroy the viewer. */
typedef struct tailrtc_viewer_config_s {
    void *user_data;
    void (*on_channel_open)(void *user_data); /* input can be sent from now on */
    void (*on_disconnected)(void *user_data); /* at most once */
    void (*on_message)(void *user_data, const uint8_t *data, size_t len);
    void (*on_video_frame)(void *user_data, const tailrtc_viewer_frame_t *frame);
    void (*on_audio)(void *user_data, const tailrtc_viewer_audio_t *packet); /* NULL = never offer sound */
    int audio_off;        /* 1 = the host sends no sound until tailrtc_viewer_offer_audio() asks for it */
    int offer_h265;
    int offer_h264;
    int h265_level_id;    /* e.g. 156 for level 5.2; 0 = 156 */
    int h264_level_idc;   /* e.g. 52 for level 5.2; 0 = 52 */
    int tailscale_only;   /* 1 = refuse host addresses outside the Tailscale ranges */
} tailrtc_viewer_config_t;

typedef struct tailrtc_viewer_stats_s {
    int connected;
    uint64_t packets_received;
    uint64_t bytes_received;
    uint64_t packets_recovered; /* arrived by retransmission */
    uint64_t nacks_sent;
    uint64_t keyframe_requests;
    uint64_t frames_received;
    uint64_t frames_skipped; /* given up because packets never came */
    double rtt_ms;
    tailrtc_video_codec_t codec;
} tailrtc_viewer_stats_t;

tailrtc_viewer_t *tailrtc_viewer_create(const tailrtc_viewer_config_t *config);
/* Stops the I/O thread, then frees everything. Safe to call with NULL. */
void tailrtc_viewer_destroy(tailrtc_viewer_t *viewer);

/* Writes the SDP offer. Returns 0 on success. */
int tailrtc_viewer_create_offer(tailrtc_viewer_t *viewer, char *buf, size_t cap);
/* Takes the host's SDP answer and starts connecting. Returns 0 on success. */
int tailrtc_viewer_accept_answer(tailrtc_viewer_t *viewer, const char *sdp);

/*
 * Switches the sound on or off while the video goes on: writes an offer for the same connection, which the host answers
 * as it does a new one. The answer goes to tailrtc_viewer_accept_audio(). From one thread at a time, after
 * tailrtc_viewer_accept_answer(), and only with an on_audio callback. Both return 0 on success.
 */
int tailrtc_viewer_offer_audio(tailrtc_viewer_t *viewer, int on, char *buf, size_t cap);
int tailrtc_viewer_accept_audio(tailrtc_viewer_t *viewer, const char *sdp);

#define TAILRTC_VIEWER_MAX_MESSAGE 1024u
/* Reliable, in order. Thread-safe. Returns 0 on success, negative if not connected or the queue is full. */
int tailrtc_viewer_send(tailrtc_viewer_t *viewer, const void *data, size_t len, int is_text);
/* For pointer moves, which carry their own sequence number: a lost one does not hold up the next. */
int tailrtc_viewer_send_unordered(tailrtc_viewer_t *viewer, const void *data, size_t len);

void tailrtc_viewer_request_keyframe(tailrtc_viewer_t *viewer);
void tailrtc_viewer_get_stats(tailrtc_viewer_t *viewer, tailrtc_viewer_stats_t *out);
uint64_t tailrtc_viewer_now_us(void);

#ifdef __cplusplus
}
#endif

#endif /* TAILRTC_VIEWER_H */
