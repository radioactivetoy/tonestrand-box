#pragma once

/*
 * The parts of the USB audio capture test (audcap.c) that need no hardware: counting what the pedal's isochronous packets did, storing the
 * frames, finding out how the 24-bit samples sit in their 4-byte slots, measuring levels and writing WAV. Plain C with no ESP-IDF
 * headers, so test/audcap_core_test.c runs on a PC.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUDCAP_MAX_GAPS 16

/* What the isochronous packets of one recording did. A packet is one microframe (125 us) of the pedal's recording endpoint. */
typedef struct {
    uint32_t packets;      /* packets seen */
    uint32_t good;         /* completed, with audio */
    uint32_t zero_len;     /* completed but empty: the pedal sent nothing in that microframe */
    uint32_t bad;          /* not completed (skipped by the host controller, error, overflow): a microframe the box did not receive */
    uint32_t misaligned;   /* completed with a byte count that is not a whole number of frames */
    uint32_t gap_events;   /* runs of one or more consecutive zero_len or bad packets */
    uint32_t gap_uframes;  /* microframes in those runs */
    uint32_t max_gap_run;  /* longest run, in microframes */
    uint32_t run;          /* the run in progress */
    uint32_t min_bytes;    /* smallest and largest packet that carried audio */
    uint32_t max_bytes;
    uint64_t frames;       /* audio frames received */
    uint32_t gap_at_frame[AUDCAP_MAX_GAPS]; /* where the first gaps began (frames received before them) */
    uint32_t gap_len[AUDCAP_MAX_GAPS];      /* and how long each was, in microframes */
} audcap_stats_t;

void audcap_stats_reset(audcap_stats_t *s);
/* One isochronous packet: `completed` says the host controller delivered it, `bytes` is what arrived, `frame_bytes` is channels * slot size. */
void audcap_stats_packet(audcap_stats_t *s, bool completed, uint32_t bytes, uint32_t frame_bytes);

/* Frames in memory, `frame_bytes` each. */
typedef struct {
    uint8_t *data;
    uint32_t cap_frames;
    uint32_t frames;
    uint32_t frame_bytes;
    bool full;
} audcap_store_t;

/* Appends whole frames from `src` (`bytes` long); returns the frames kept. Sets `full` when the store ran out. */
uint32_t audcap_store_append(audcap_store_t *st, const uint8_t *src, uint32_t bytes);

/* How a 24-bit sample sits in its 4-byte little-endian slot. */
typedef enum {
    AUDCAP_ALIGN_UNKNOWN = 0, /* silence, or no pattern: treated as left */
    AUDCAP_ALIGN_LEFT,        /* the 24 bits are the top three bytes, the lowest byte is 0 */
    AUDCAP_ALIGN_RIGHT,       /* the 24 bits are the low three bytes, the top byte repeats the sign */
    AUDCAP_ALIGN_MIXED        /* neither: the data is not what was expected */
} audcap_align_t;

/* Decides from the whole recording; a stray sample that breaks the pattern (up to 1% of the slots) does not change the answer. The
 * counts of slots that break each pattern (low byte not 0, top byte not the sign) are returned when the pointers are not NULL. */
audcap_align_t audcap_detect_align(const uint8_t *data, uint32_t frames, uint32_t nch, uint32_t *low_nonzero, uint32_t *top_bad);
const char *audcap_align_name(audcap_align_t a);

/* Sample of channel `ch` in frame `i`, as a signed 32-bit number with the 24 bits at the top (full scale = 2^31). */
int32_t audcap_sample(const uint8_t *data, uint32_t nch, uint32_t i, uint32_t ch, audcap_align_t a);

typedef struct {
    double peak_db; /* dB relative to full scale; -200 for silence */
    double rms_db;
    uint32_t clipped; /* samples at or beyond 99.9% of full scale */
} audcap_level_t;

void audcap_levels(const uint8_t *data, uint32_t frames, uint32_t nch, audcap_align_t a, audcap_level_t *out /* nch entries */);

/* A 44-byte WAV header for linear PCM. */
void audcap_wav_header(uint8_t hdr[44], uint32_t channels, uint32_t rate, uint32_t bits, uint32_t data_bytes);

/* Writes `n` frames (from frame `first`) of the two channels `ch` and `ch + 1` as 32-bit little-endian stereo, left-justified,
 * into `out` (8 bytes a frame). */
void audcap_pair_chunk(uint8_t *out, const uint8_t *data, uint32_t first, uint32_t n, uint32_t nch, uint32_t ch, audcap_align_t a);

/* The same two channels as packed 24-bit signed little-endian samples, interleaved left, right (6 bytes a frame). */
void audcap_pair_chunk24(uint8_t *out, const uint8_t *data, uint32_t first, uint32_t n, uint32_t nch, uint32_t ch, audcap_align_t a);


/* The editing-channel probe's result, as the JSON fragment `"editing_probe":{...}` (pure so a host test checks it). */
typedef struct {
    uint32_t runs, answered;
    bool have, answered_last, closed_last, boot_last;
    uint32_t ms, bytes, at_s;
    int open_rc;
    char head[49];
    char stages[128]; /* "hello=0,resend=0,...": every step tried and whether an answer came after it */
} audcap_probe_t;

/* Appends "name=0|1" to p->stages (comma separated); a step that does not fit is dropped. */
void audcap_probe_stage(audcap_probe_t *p, const char *name, bool answered);
/* Writes the fragment; returns the length written (at most cap - 1). */
int audcap_probe_json(char *out, size_t cap, const audcap_probe_t *p, bool leading_comma);

#ifdef __cplusplus
}
#endif
