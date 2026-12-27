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

/* Which channels a client wants stored: "1256" (digits 1 to 8, any order, repeats allowed) gives the mask with bit 0 for channel 1. An empty
 * string, anything but the digits 1 to 8, or more than 8 characters gives 0 (not valid). */
uint32_t audcap_channel_mask(const char *s);

/* Like audcap_store_append, but keeps only the channels listed in `sel` (`nsel` indexes, ascending, from 0) of each frame of `src_frame_bytes`
 * (4 bytes a channel). The store's frame_bytes must be nsel * 4. Returns the frames kept. */
uint32_t audcap_store_append_sel(audcap_store_t *st, const uint8_t *src, uint32_t bytes, uint32_t src_frame_bytes, const uint8_t *sel, uint32_t nsel);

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

/* One channel alone as packed 24-bit signed little-endian samples (3 bytes a frame). Never reads outside channel `ch`'s own slot. */
void audcap_mono_chunk24(uint8_t *out, const uint8_t *data, uint32_t first, uint32_t n, uint32_t nch, uint32_t ch, audcap_align_t a);

/* ---- live level meter (revision 3) ------------------------------------------------------------------------------------------------
 * No clip is kept. The USB callback feeds frames into blocks of `block_frames` (100 ms); each finished block (peak and sum of squares per
 * kept channel, in integers: the P4 has no double FPU) goes into a small ring that the HTTP handler reads. Plain C, runs on a PC. */
#define AUDCAP_METER_CH 8
#define AUDCAP_METER_RING 32 /* 3.2 s of blocks: a client that asks every 100 to 500 ms never misses one */

typedef struct {
    uint32_t seq;                    /* number of this block, from 0 */
    uint32_t frames;                 /* frames in it (block_frames when finished) */
    uint32_t peak[AUDCAP_METER_CH];  /* largest absolute sample, 2^31 = full scale */
    uint64_t sumsq[AUDCAP_METER_CH]; /* sum of (sample >> 12)^2, as audcap_levels */
} audcap_meter_block_t;

typedef struct {
    uint32_t block_frames;
    uint32_t nsel;
    uint8_t sel[AUDCAP_METER_CH]; /* channels measured: indexes in the pedal's frame, ascending */
    audcap_meter_block_t cur;
    audcap_meter_block_t ring[AUDCAP_METER_RING];
    volatile uint32_t done; /* finished blocks so far = the next block's number */
} audcap_meter_t;

void audcap_meter_init(audcap_meter_t *m, uint32_t block_frames, const uint8_t *sel, uint32_t nsel);
/* Whole frames of `src_frame_bytes` (4 bytes a channel, the 24 bits at the top as the Stomp sends them). */
void audcap_meter_feed(audcap_meter_t *m, const uint8_t *src, uint32_t bytes, uint32_t src_frame_bytes);
/* Copies finished blocks numbered `since` or later (at most `max`, oldest first) to `out`. `*lost` is how many the ring no longer holds (asked
 * for before its oldest). Returns the count copied. A block overwritten while it was being copied is dropped and counted as lost. */
uint32_t audcap_meter_read(const audcap_meter_t *m, uint32_t since, audcap_meter_block_t *out, uint32_t max, uint32_t *lost);
/* dBFS of channel slot `k` of a finished block (-200 for silence), as audcap_levels would give for the same frames. */
void audcap_meter_db(const audcap_meter_block_t *b, uint32_t k, double *peak_db, double *rms_db);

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

/* How long a new client must still wait before it may open the pedal, so its handshake does not meet a pedal that is tearing down the
 * session before it: `settle_ms` after the pedal last saw our traffic end (`last_ms`, 0 = never), at most `cap_ms`. Times are a wrapping
 * 32-bit millisecond clock. Pure so a host test checks it. */
uint32_t audcap_settle_wait_ms(uint32_t now_ms, uint32_t last_ms, uint32_t settle_ms, uint32_t cap_ms);

/* The gate a new client passes before the Box opens the pedal for it. `busy`: the check that closes the previous session is pending or running.
 * WAIT while it is, and for `settle_ms` after the last session traffic; GO after that; GIVE_UP when `total_ms` have passed since `started_ms`
 * (the caller cuts the check short and goes on). Called every few ms. */
typedef enum { AUDCAP_GATE_WAIT, AUDCAP_GATE_GO, AUDCAP_GATE_GIVE_UP } audcap_gate_t;
audcap_gate_t audcap_gate_step(uint32_t now_ms, uint32_t started_ms, bool busy, uint32_t last_traffic_ms, uint32_t settle_ms, uint32_t total_ms);

#ifdef __cplusplus
}
#endif
