#include "audcap_core.h"

#include <math.h>
#include <stdio.h>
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

uint32_t audcap_channel_mask(const char *s)
{
    uint32_t m = 0;
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n > 8) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '1' || s[i] > '8') {
            return 0;
        }
        m |= 1u << (s[i] - '1');
    }
    return m;
}

uint32_t audcap_store_append_sel(audcap_store_t *st, const uint8_t *src, uint32_t bytes, uint32_t src_frame_bytes, const uint8_t *sel, uint32_t nsel)
{
    if (!st->data || st->frame_bytes != nsel * 4 || src_frame_bytes == 0 || nsel == 0) {
        return 0;
    }
    uint32_t n = bytes / src_frame_bytes;
    uint32_t room = st->cap_frames - st->frames;
    if (n > room) {
        n = room;
        st->full = true;
    }
    uint8_t *dst = st->data + (size_t)st->frames * st->frame_bytes;
    for (uint32_t i = 0; i < n; i++, src += src_frame_bytes) {
        for (uint32_t k = 0; k < nsel; k++, dst += 4) {
            memcpy(dst, src + (size_t)sel[k] * 4, 4);
        }
    }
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
        uint32_t w;
        memcpy(&w, data + k * 4, 4); /* little endian */
        if (w) {
            any = true;
        }
        if (w & 0xFFu) {
            low++;
        }
        uint32_t sign = (w & 0x800000u) ? 0xFFu : 0x00u;
        if ((w >> 24) != sign) {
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

#define LV_MAX_CH 16

/* One pass over the buffer, frame by frame, in integers. The ESP32-P4 has a single-precision FPU only, so every double operation per
 * sample is done in software: with doubles the pass took about 4.4 s for 10 s of audio, with integers it is a small fraction of that.
 * The sum of squares uses the top 20 bits of each sample (below -120 dBFS), squared into 40 bits and added in 64 bits (480000 frames
 * of squares stay below 2^60), so the rms is within a few thousandths of a dB of the exact figure. The dB values are made once per channel. */
void audcap_levels(const uint8_t *data, uint32_t frames, uint32_t nch, audcap_align_t a, audcap_level_t *out)
{
    uint32_t peak[LV_MAX_CH] = {0};
    int64_t sum[LV_MAX_CH] = {0};
    uint32_t clipped[LV_MAX_CH] = {0};
    if (nch > LV_MAX_CH) {
        nch = LV_MAX_CH;
    }
    const unsigned sh = a == AUDCAP_ALIGN_RIGHT ? 8 : 0;
    const uint32_t clip_at = 2145336164u; /* 0.999 of 2^31, rounded up */
    for (uint32_t i = 0; i < frames; i++) {
        const uint8_t *row = data + (size_t)i * nch * 4;
        for (uint32_t ch = 0; ch < nch; ch++) {
            uint32_t w;
            memcpy(&w, row + (size_t)ch * 4, 4); /* little endian, as the pedal sends it */
            int32_t v = (int32_t)(w << sh);
            uint32_t m = v < 0 ? (uint32_t)0 - (uint32_t)v : (uint32_t)v; /* -2^31 gives 2^31 */
            if (m > peak[ch]) {
                peak[ch] = m;
            }
            if (m >= clip_at) {
                clipped[ch]++;
            }
            int32_t t = v >> 12;
            sum[ch] += (int64_t)t * t;
        }
    }
    for (uint32_t ch = 0; ch < nch; ch++) {
        double pk = (double)peak[ch] / 2147483648.0;
        out[ch].peak_db = pk > 0 ? 20.0 * log10(pk) : -200.0;
        double ms = frames ? (double)sum[ch] / (double)frames / (524288.0 * 524288.0) : 0; /* the samples were scaled by 2^-12 of 2^31 */
        double rms = sqrt(ms);
        out[ch].rms_db = rms > 0 ? 20.0 * log10(rms) : -200.0;
        out[ch].clipped = clipped[ch];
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
    if (a != AUDCAP_ALIGN_RIGHT) {
        /* The slots are already the output words (little endian both ways): walk a pointer and copy 8 bytes a frame. */
        const uint8_t *src = data + ((size_t)first * nch + ch) * 4;
        const size_t stride = (size_t)nch * 4;
        for (uint32_t i = 0; i < n; i++, src += stride, out += 8) {
            memcpy(out, src, 8);
        }
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        put32(out + (size_t)i * 8, (uint32_t)audcap_sample(data, nch, first + i, ch, a));
        put32(out + (size_t)i * 8 + 4, (uint32_t)audcap_sample(data, nch, first + i, ch + 1, a));
    }
}

void audcap_pair_chunk24(uint8_t *out, const uint8_t *data, uint32_t first, uint32_t n, uint32_t nch, uint32_t ch, audcap_align_t a)
{
    if (a != AUDCAP_ALIGN_RIGHT) {
        /* The 24 bits are the top three bytes of each slot: copy them straight, no per-sample index arithmetic or calls. This is the
         * path every fetch takes (the pedal is always left-justified, see DECODE_ALIGN in audcap.c). */
        const uint8_t *src = data + ((size_t)first * nch + ch) * 4;
        const size_t stride = (size_t)nch * 4;
        for (uint32_t i = 0; i < n; i++, src += stride, out += 6) {
            out[0] = src[1];
            out[1] = src[2];
            out[2] = src[3];
            out[3] = src[5];
            out[4] = src[6];
            out[5] = src[7];
        }
        return;
    }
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

void audcap_mono_chunk24(uint8_t *out, const uint8_t *data, uint32_t first, uint32_t n, uint32_t nch, uint32_t ch, audcap_align_t a)
{
    if (a != AUDCAP_ALIGN_RIGHT) {
        const uint8_t *src = data + ((size_t)first * nch + ch) * 4;
        const size_t stride = (size_t)nch * 4;
        for (uint32_t i = 0; i < n; i++, src += stride, out += 3) {
            out[0] = src[1];
            out[1] = src[2];
            out[2] = src[3];
        }
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = (uint32_t)audcap_sample(data, nch, first + i, ch, a);
        out[i * 3] = (uint8_t)(v >> 8);
        out[i * 3 + 1] = (uint8_t)(v >> 16);
        out[i * 3 + 2] = (uint8_t)(v >> 24);
    }
}

void audcap_meter_init(audcap_meter_t *m, uint32_t block_frames, const uint8_t *sel, uint32_t nsel)
{
    memset(m, 0, sizeof(*m));
    m->block_frames = block_frames ? block_frames : 4800;
    m->nsel = nsel > AUDCAP_METER_CH ? AUDCAP_METER_CH : nsel;
    memcpy(m->sel, sel, m->nsel);
}

void audcap_meter_feed(audcap_meter_t *m, const uint8_t *src, uint32_t bytes, uint32_t src_frame_bytes)
{
    if (src_frame_bytes == 0 || m->nsel == 0) {
        return;
    }
    for (uint32_t n = bytes / src_frame_bytes; n > 0; n--, src += src_frame_bytes) {
        for (uint32_t k = 0; k < m->nsel; k++) {
            uint32_t w;
            memcpy(&w, src + (size_t)m->sel[k] * 4, 4);
            int32_t v = (int32_t)w;
            uint32_t a = v < 0 ? (uint32_t)0 - (uint32_t)v : (uint32_t)v;
            if (a > m->cur.peak[k]) {
                m->cur.peak[k] = a;
            }
            int32_t t = v >> 12;
            m->cur.sumsq[k] += (uint64_t)((int64_t)t * t);
        }
        if (++m->cur.frames >= m->block_frames) {
            uint32_t seq = m->done;
            m->cur.seq = seq;
            m->ring[seq % AUDCAP_METER_RING] = m->cur;
            memset(&m->cur, 0, sizeof(m->cur));
            __sync_synchronize();
            m->done = seq + 1;
        }
    }
}

uint32_t audcap_meter_read(const audcap_meter_t *m, uint32_t since, audcap_meter_block_t *out, uint32_t max, uint32_t *lost)
{
    uint32_t done = m->done, got = 0, skipped = 0;
    __sync_synchronize();
    uint32_t oldest = done > AUDCAP_METER_RING ? done - AUDCAP_METER_RING : 0;
    if (since < oldest) {
        skipped = oldest - since;
        since = oldest;
    }
    for (uint32_t s = since; s < done && got < max; s++) {
        audcap_meter_block_t b = m->ring[s % AUDCAP_METER_RING];
        __sync_synchronize();
        if (m->done - s > AUDCAP_METER_RING || b.seq != s) { /* the writer came round while this was copied */
            skipped++;
            continue;
        }
        out[got++] = b;
    }
    if (lost) {
        *lost = skipped;
    }
    return got;
}

void audcap_meter_db(const audcap_meter_block_t *b, uint32_t k, double *peak_db, double *rms_db)
{
    double pk = (double)b->peak[k] / 2147483648.0;
    *peak_db = pk > 0 ? 20.0 * log10(pk) : -200.0;
    double ms = b->frames ? (double)b->sumsq[k] / (double)b->frames / (524288.0 * 524288.0) : 0;
    double rms = sqrt(ms);
    *rms_db = rms > 0 ? 20.0 * log10(rms) : -200.0;
}

void audcap_probe_stage(audcap_probe_t *p, const char *name, bool answered)
{
    size_t l = strlen(p->stages);
    size_t need = strlen(name) + 3 + (l ? 1 : 0);
    if (l + need >= sizeof(p->stages)) {
        return;
    }
    snprintf(p->stages + l, sizeof(p->stages) - l, "%s%s=%d", l ? "," : "", name, answered ? 1 : 0);
}

int audcap_probe_json(char *out, size_t cap, const audcap_probe_t *p, bool leading_comma)
{
    if (cap == 0) {
        return 0;
    }
    int n = snprintf(out, cap, "%s\"editing_probe\":{\"runs\":%lu,\"answered\":%lu", leading_comma ? "," : "", (unsigned long)p->runs,
                     (unsigned long)p->answered);
    if (n < 0 || (size_t)n >= cap) {
        return (int)cap - 1;
    }
    int m;
    if (p->have) {
        m = snprintf(out + n, cap - n,
                     ",\"last\":{\"answered\":%s,\"ms\":%lu,\"bytes\":%lu,\"head\":\"%s\",\"open\":%d,\"closed\":%s,\"boot\":%s,"
                     "\"at_s\":%lu,\"stages\":\"%s\"}}",
                     p->answered_last ? "true" : "false", (unsigned long)p->ms, (unsigned long)p->bytes, p->head, p->open_rc,
                     p->closed_last ? "true" : "false", p->boot_last ? "true" : "false", (unsigned long)p->at_s, p->stages);
    } else {
        m = snprintf(out + n, cap - n, ",\"last\":null}");
    }
    if (m < 0) {
        return n;
    }
    return (size_t)(n + m) >= cap ? (int)cap - 1 : n + m;
}

uint32_t audcap_settle_wait_ms(uint32_t now_ms, uint32_t last_ms, uint32_t settle_ms, uint32_t cap_ms)
{
    if (last_ms == 0) {
        return 0;
    }
    uint32_t since = now_ms - last_ms; /* wraps correctly */
    if (since >= settle_ms) {
        return 0;
    }
    uint32_t wait = settle_ms - since;
    return wait > cap_ms ? cap_ms : wait;
}

audcap_gate_t audcap_gate_step(uint32_t now_ms, uint32_t started_ms, bool busy, uint32_t last_traffic_ms, uint32_t settle_ms, uint32_t total_ms)
{
    if (now_ms - started_ms >= total_ms) {
        return AUDCAP_GATE_GIVE_UP;
    }
    if (busy || audcap_settle_wait_ms(now_ms, last_traffic_ms, settle_ms, settle_ms) > 0) {
        return AUDCAP_GATE_WAIT;
    }
    return AUDCAP_GATE_GO;
}
