#include "audcap_core.h"

#include <math.h>
#include <string.h>

void audcap_stats_reset(audcap_stats_t *s)
{
    memset(s, 0, sizeof(*s));
}

void audcap_stats_packet(audcap_stats_t *s, bool completed, uint32_t bytes, uint32_t frame_bytes)
{
    s->packets++;
    bool missing = false;
    if (!completed) {
        s->bad++;
        missing = true;
    } else if (bytes == 0) {
        s->zero_len++;
        missing = true;
    } else {
        s->good++;
        if (frame_bytes && bytes % frame_bytes != 0) {
            s->misaligned++;
        }
        if (frame_bytes) {
            s->frames += bytes / frame_bytes;
        }
        if (s->min_bytes == 0 || bytes < s->min_bytes) {
            s->min_bytes = bytes;
        }
        if (bytes > s->max_bytes) {
            s->max_bytes = bytes;
        }
    }
    if (missing) {
        if (s->run == 0) {
            if (s->gap_events < AUDCAP_MAX_GAPS) {
                s->gap_at_frame[s->gap_events] = (uint32_t)s->frames;
                s->gap_len[s->gap_events] = 0;
            }
            s->gap_events++;
        }
        s->run++;
        s->gap_uframes++;
        if (s->run > s->max_gap_run) {
            s->max_gap_run = s->run;
        }
        if (s->gap_events >= 1 && s->gap_events <= AUDCAP_MAX_GAPS) {
            s->gap_len[s->gap_events - 1] = s->run;
        }
    } else {
        s->run = 0;
    }
}

uint32_t audcap_store_append(audcap_store_t *st, const uint8_t *src, uint32_t bytes)
{
    if (!st->data || st->frame_bytes == 0) {
        return 0;
    }
    uint32_t n = bytes / st->frame_bytes;
    uint32_t room = st->cap_frames - st->frames;
    if (n > room) {
        n = room;
        st->full = true;
    }
    memcpy(st->data + (size_t)st->frames * st->frame_bytes, src, (size_t)n * st->frame_bytes);
    st->frames += n;
    if (st->frames >= st->cap_frames) {
        st->full = true;
    }
    return n;
}

audcap_align_t audcap_detect_align(const uint8_t *data, uint32_t frames, uint32_t nch, uint32_t *low_nonzero, uint32_t *top_bad)
{
    size_t slots = (size_t)frames * nch;
    size_t low = 0, top = 0;
    bool any = false; /* some slot is not all zero */
    for (size_t k = 0; k < slots; k++) {
        const uint8_t *p = data + k * 4;
        if (p[0] | p[1] | p[2] | p[3]) {
            any = true;
        }
        if (p[0] != 0) {
            low++;
        }
        uint8_t sign = (p[2] & 0x80) ? 0xFF : 0x00;
        if (p[3] != sign) {
            top++;
        }
    }
    if (low_nonzero) {
        *low_nonzero = (uint32_t)low;
    }
    if (top_bad) {
        *top_bad = (uint32_t)top;
    }
    if (!any) {
        return AUDCAP_ALIGN_UNKNOWN;
    }
    size_t tol = slots / 100;
    bool left = low <= tol, right = top <= tol;
    if (left && right) {
        return AUDCAP_ALIGN_UNKNOWN; /* both fit: only very quiet data */
    }
    if (left) {
        return AUDCAP_ALIGN_LEFT;
    }
    return right ? AUDCAP_ALIGN_RIGHT : AUDCAP_ALIGN_MIXED;
}

const char *audcap_align_name(audcap_align_t a)
{
    switch (a) {
    case AUDCAP_ALIGN_LEFT: return "left";
    case AUDCAP_ALIGN_RIGHT: return "right";
    case AUDCAP_ALIGN_MIXED: return "mixed";
    default: return "unknown";
    }
}

int32_t audcap_sample(const uint8_t *data, uint32_t nch, uint32_t i, uint32_t ch, audcap_align_t a)
{
    const uint8_t *p = data + ((size_t)i * nch + ch) * 4;
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    if (a == AUDCAP_ALIGN_RIGHT) {
        v <<= 8; /* the 24 bits move to the top; the sign bit is bit 23 */
    }
    return (int32_t)v;
}

void audcap_levels(const uint8_t *data, uint32_t frames, uint32_t nch, audcap_align_t a, audcap_level_t *out)
{
    for (uint32_t ch = 0; ch < nch; ch++) {
        double peak = 0, sum = 0;
        uint32_t clipped = 0;
        for (uint32_t i = 0; i < frames; i++) {
            double v = (double)audcap_sample(data, nch, i, ch, a) / 2147483648.0;
            double m = v < 0 ? -v : v;
            if (m > peak) {
                peak = m;
            }
            if (m >= 0.999) {
                clipped++;
            }
            sum += v * v;
        }
        out[ch].peak_db = peak > 0 ? 20.0 * log10(peak) : -200.0;
        double rms = frames ? sqrt(sum / frames) : 0;
        out[ch].rms_db = rms > 0 ? 20.0 * log10(rms) : -200.0;
        out[ch].clipped = clipped;
    }
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

void audcap_wav_header(uint8_t hdr[44], uint32_t channels, uint32_t rate, uint32_t bits, uint32_t data_bytes)
{
    memcpy(hdr, "RIFF", 4);
    put32(hdr + 4, 36 + data_bytes);
    memcpy(hdr + 8, "WAVEfmt ", 8);
    put32(hdr + 16, 16);
    hdr[20] = 1; /* PCM */
    hdr[21] = 0;
    hdr[22] = (uint8_t)channels;
    hdr[23] = 0;
    put32(hdr + 24, rate);
    put32(hdr + 28, rate * channels * (bits / 8));
    hdr[32] = (uint8_t)(channels * (bits / 8));
    hdr[33] = 0;
    hdr[34] = (uint8_t)bits;
    hdr[35] = 0;
    memcpy(hdr + 36, "data", 4);
    put32(hdr + 40, data_bytes);
}

void audcap_pair_chunk(uint8_t *out, const uint8_t *data, uint32_t first, uint32_t n, uint32_t nch, uint32_t ch, audcap_align_t a)
{
    for (uint32_t i = 0; i < n; i++) {
        put32(out + (size_t)i * 8, (uint32_t)audcap_sample(data, nch, first + i, ch, a));
        put32(out + (size_t)i * 8 + 4, (uint32_t)audcap_sample(data, nch, first + i, ch + 1, a));
    }
}

void audcap_pair_chunk24(uint8_t *out, const uint8_t *data, uint32_t first, uint32_t n, uint32_t nch, uint32_t ch, audcap_align_t a)
{
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t k = 0; k < 2; k++) {
            uint32_t v = (uint32_t)audcap_sample(data, nch, first + i, ch + k, a); /* the 24 bits are the top three bytes */
            uint8_t *o = out + (size_t)i * 6 + k * 3;
            o[0] = (uint8_t)(v >> 8);
            o[1] = (uint8_t)(v >> 16);
            o[2] = (uint8_t)(v >> 24);
        }
    }
}
