/* Host test of audcap_core.c:  cc -std=gnu11 -Wall -Wextra -I.. -o /tmp/audcap_core_test audcap_core_test.c ../audcap_core.c -lm && /tmp/audcap_core_test */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audcap_core.h"

static void put_slot(uint8_t *p, int32_t v24, int left)
{
    uint32_t u = left ? ((uint32_t)v24 << 8) : (uint32_t)v24; /* right-justified: sign-extended to 32 bits */
    p[0] = (uint8_t)u; p[1] = (uint8_t)(u >> 8); p[2] = (uint8_t)(u >> 16); p[3] = (uint8_t)(u >> 24);
}

int main(void)
{
    /* stats: 6-frame packets with a 3-microframe hole and a single bad packet */
    audcap_stats_t s;
    audcap_stats_reset(&s);
    for (int i = 0; i < 10; i++) audcap_stats_packet(&s, true, 192, 32);
    for (int i = 0; i < 3; i++) audcap_stats_packet(&s, true, 0, 32);
    for (int i = 0; i < 5; i++) audcap_stats_packet(&s, true, 224, 32);
    audcap_stats_packet(&s, false, 0, 32);
    audcap_stats_packet(&s, true, 190, 32);
    assert(s.packets == 20 && s.good == 16 && s.zero_len == 3 && s.bad == 1);
    assert(s.gap_events == 2 && s.gap_uframes == 4 && s.max_gap_run == 3 && s.misaligned == 1);
    assert(s.gap_at_frame[0] == 60 && s.gap_len[0] == 3);
    assert(s.gap_at_frame[1] == 60 + 35 && s.gap_len[1] == 1);
    assert(s.min_bytes == 190 && s.max_bytes == 224 && s.frames == 60 + 35 + 5);

    /* store */
    uint8_t mem[32 * 10];
    audcap_store_t st = {.data = mem, .cap_frames = 10, .frame_bytes = 32};
    uint8_t src[32 * 12] = {0};
    assert(audcap_store_append(&st, src, 32 * 6) == 6 && !st.full);
    assert(audcap_store_append(&st, src, 32 * 6 + 5) == 4 && st.full && st.frames == 10);

    /* alignment, samples, levels: a 1 kHz sine at -6 dBFS peak on channel 2, silence elsewhere, both layouts */
    for (int left = 0; left <= 1; left++) {
        enum { N = 4800, NCH = 8 };
        uint8_t *buf = calloc(N, NCH * 4);
        for (int i = 0; i < N; i++) {
            double v = 0.5 * sin(2 * 3.14159265358979323846 * 1000.0 * i / 48000.0);
            int32_t s24 = (int32_t)lrint(v * 8388607.0);
            put_slot(buf + ((size_t)i * NCH + 2) * 4, s24, left);
        }
        audcap_align_t a = audcap_detect_align(buf, N, NCH, NULL, NULL);
        assert(a == (left ? AUDCAP_ALIGN_LEFT : AUDCAP_ALIGN_RIGHT));
        audcap_level_t lv[NCH];
        audcap_levels(buf, N, NCH, a, lv);
        assert(fabs(lv[2].peak_db - -6.02) < 0.05);
        assert(fabs(lv[2].rms_db - -9.03) < 0.05);
        assert(lv[0].peak_db == -200.0 && lv[2].clipped == 0);
        uint8_t out[8 * 4];
        audcap_pair_chunk(out, buf, 1, 4, NCH, 2, a); /* channels 2 and 3 */
        int32_t l0 = (int32_t)((uint32_t)out[0] | out[1] << 8 | out[2] << 16 | (uint32_t)out[3] << 24);
        assert(l0 == audcap_sample(buf, NCH, 1, 2, a) && l0 != 0);
        assert(out[4] == 0 && out[5] == 0 && out[6] == 0 && out[7] == 0);
        uint8_t o24[4 * 6];
        audcap_pair_chunk24(o24, buf, 1, 4, NCH, 2, a);
        for (int i = 0; i < 4; i++) {
            int32_t want = audcap_sample(buf, NCH, 1 + i, 2, a) >> 8;
            int32_t got = (int32_t)((uint32_t)(o24[i * 6] | o24[i * 6 + 1] << 8 | o24[i * 6 + 2] << 16) << 8) >> 8;
            assert(got == want);
            assert(o24[i * 6 + 3] == 0 && o24[i * 6 + 4] == 0 && o24[i * 6 + 5] == 0);
        }
        free(buf);
    }
    {   /* real HX Stomp data: 24 bits in the top three bytes, other bits in the lowest byte -> "mixed"; a live piece (LEFT) must be
         * byte for byte the same as the whole-clip piece (MIXED) */
        enum { N3 = 2000, NCH3 = 8 };
        uint8_t *buf = calloc((size_t)N3 * NCH3, 4);
        assert(buf);
        for (uint32_t i = 0; i < N3; i++) {
            for (uint32_t c = 0; c < NCH3; c++) {
                int32_t v = (int32_t)(8000000.0 * sin(0.05 * i + c)) * 256 + (int32_t)((i * 37 + c * 11) & 0xFF);
                uint8_t *p = buf + ((size_t)i * NCH3 + c) * 4;
                p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
            }
        }
        audcap_align_t a = audcap_detect_align(buf, N3, NCH3, NULL, NULL);
        assert(a == AUDCAP_ALIGN_MIXED);
        uint8_t live[6 * 500], whole[6 * 500];
        audcap_pair_chunk24(live, buf, 100, 500, NCH3, 4, AUDCAP_ALIGN_LEFT);
        audcap_pair_chunk24(whole, buf, 100, 500, NCH3, 4, a);
        assert(memcmp(live, whole, sizeof(live)) == 0);
        free(buf);
    }
    {   /* the integer single-pass levels equal the sample-by-sample reference (peak exactly, rms within 0.005 dB), for every alignment */
        enum { N4 = 3000, NCH4 = 8 };
        uint8_t *buf = malloc((size_t)N4 * NCH4 * 4);
        assert(buf);
        uint32_t x = 12345;
        for (size_t k = 0; k < (size_t)N4 * NCH4 * 4; k++) {
            x = x * 1664525u + 1013904223u;
            buf[k] = (uint8_t)(x >> 24);
        }
        for (int ai = 0; ai < 3; ai++) {
            audcap_align_t al = ai == 0 ? AUDCAP_ALIGN_LEFT : ai == 1 ? AUDCAP_ALIGN_RIGHT : AUDCAP_ALIGN_MIXED;
            audcap_level_t lv[NCH4];
            audcap_levels(buf, N4, NCH4, al, lv);
            for (uint32_t ch = 0; ch < NCH4; ch++) {
                double peak = 0, sum = 0;
                uint32_t clip = 0;
                for (uint32_t i = 0; i < N4; i++) {
                    double v = (double)audcap_sample(buf, NCH4, i, ch, al) / 2147483648.0;
                    double m = v < 0 ? -v : v;
                    if (m > peak) {
                        peak = m;
                    }
                    if (m >= 0.999) {
                        clip++;
                    }
                    sum += v * v;
                }
                assert(fabs(lv[ch].peak_db - 20.0 * log10(peak)) < 1e-9);
                assert(fabs(lv[ch].rms_db - 20.0 * log10(sqrt(sum / N4))) < 0.005);
                assert(lv[ch].clipped == clip);
            }
        }
        free(buf);
    }
    {   /* the probe's JSON: every field, the steps list, and the cut-off at a small buffer */
        audcap_probe_t pr;
        memset(&pr, 0, sizeof(pr));
        char out[400];
        audcap_probe_json(out, sizeof(out), &pr, true);
        assert(strcmp(out, ",\"editing_probe\":{\"runs\":0,\"answered\":0,\"last\":null}") == 0);
        pr.runs = 3; pr.answered = 1; pr.have = true; pr.answered_last = false; pr.boot_last = false; pr.at_s = 128; pr.open_rc = 0;
        audcap_probe_stage(&pr, "hello", false);
        audcap_probe_stage(&pr, "resend", false);
        audcap_probe_stage(&pr, "setif0", true);
        assert(strcmp(pr.stages, "hello=0,resend=0,setif0=1") == 0);
        audcap_probe_json(out, sizeof(out), &pr, false);
        assert(strcmp(out, "\"editing_probe\":{\"runs\":3,\"answered\":1,\"last\":{\"answered\":false,\"ms\":0,\"bytes\":0,\"head\":\"\","
                           "\"open\":0,\"closed\":false,\"boot\":false,\"at_s\":128,\"stages\":\"hello=0,resend=0,setif0=1\"}}") == 0);
        char tiny[30];
        int n = audcap_probe_json(tiny, sizeof(tiny), &pr, false);
        assert(n == (int)strlen(tiny) && n == 29);
        for (int i = 0; i < 40; i++) {
            audcap_probe_stage(&pr, "closeall", false);
        }
        assert(strlen(pr.stages) < sizeof(pr.stages));
    }
    {   /* a QUIET HX Stomp clip (24 bits in the top three bytes, small values, junk in the lowest byte) looks "right-justified" to the end-of-clip
         * check; decoding by its answer turned the junk into a loud signal. The firmware decodes with LEFT always; this keeps the trap visible. */
        enum { N5 = 2000, NCH5 = 8 };
        uint8_t *buf = calloc((size_t)N5 * NCH5, 4);
        assert(buf);
        for (uint32_t i = 0; i < N5; i++) {
            for (uint32_t c = 0; c < NCH5; c++) {
                int32_t v = (int32_t)((i * 7 + c) % 41) - 20; /* a 24-bit value of at most +-20, about -108 dBFS, in the top three bytes */
                uint8_t *p = buf + ((size_t)i * NCH5 + c) * 4;
                p[0] = (uint8_t)((i * 131 + c * 17) | 1); /* junk in the lowest byte */
                p[1] = (uint8_t)v; p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)(v >> 16);
            }
        }
        assert(audcap_detect_align(buf, N5, NCH5, NULL, NULL) == AUDCAP_ALIGN_RIGHT);
        audcap_level_t left[NCH5], right[NCH5];
        audcap_levels(buf, N5, NCH5, AUDCAP_ALIGN_LEFT, left);
        audcap_levels(buf, N5, NCH5, AUDCAP_ALIGN_RIGHT, right);
        assert(left[2].rms_db < -100.0);  /* the real, quiet signal */
        assert(right[2].rms_db > left[2].rms_db + 30.0); /* the junk byte read as signal: what the whole-clip path used to report */
        free(buf);
    }
    uint8_t quiet[32 * 4] = {0};
    assert(audcap_detect_align(quiet, 4, 8, NULL, NULL) == AUDCAP_ALIGN_UNKNOWN);
    uint8_t mixed[8] = {1, 2, 3, 0x55, 0, 0, 0, 0};
    assert(audcap_detect_align(mixed, 1, 2, NULL, NULL) == AUDCAP_ALIGN_MIXED);
    {   /* a few odd samples in a right-justified recording do not turn it into "mixed" */
        enum { N2 = 4800, NCH2 = 2 };
        uint8_t *b2 = calloc(N2, NCH2 * 4);
        for (int i = 0; i < N2; i++) {
            put_slot(b2 + (size_t)i * NCH2 * 4, (int32_t)(100000.0 * sin(i * 0.05)), 0);
        }
        b2[3] = 0x55; /* one slot with a wrong top byte */
        b2[40 * 8 + 3] = 0x12;
        uint32_t low = 0, top = 0;
        assert(audcap_detect_align(b2, N2, NCH2, &low, &top) == AUDCAP_ALIGN_RIGHT);
        assert(top == 2 && low > 0);
        free(b2);
    }

    uint8_t h[44];
    audcap_wav_header(h, 2, 48000, 32, 1000);
    assert(!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVEfmt ", 8) && h[22] == 2 && h[34] == 32);
    assert(h[28] == 0x00 && h[29] == 0xDC && h[30] == 0x05 && h[31] == 0x00); /* 48000 * 2 * 4 = 384000 = 0x0005DC00 */
    printf("audcap_core ok\n");
        /* the pointer-walking fast paths of audcap_pair_chunk / _chunk24 give the same bytes as the per-sample reference, for every channel pair
     * of a noisy 8-channel buffer, from an offset, in both layouts */
    {
        enum { NF = 1000, NC = 8 };
        uint8_t *rnd = malloc((size_t)NF * NC * 4);
        srand(7);
        for (size_t k = 0; k < (size_t)NF * NC * 4; k++) rnd[k] = (uint8_t)rand();
        for (int al = 0; al < 3; al++) {
            audcap_align_t a = al == 0 ? AUDCAP_ALIGN_LEFT : al == 1 ? AUDCAP_ALIGN_UNKNOWN : AUDCAP_ALIGN_RIGHT;
            for (uint32_t ch = 0; ch + 1 < NC; ch++) {
                uint8_t o32[300 * 8], o24[300 * 6];
                audcap_pair_chunk(o32, rnd, 37, 300, NC, ch, a);
                audcap_pair_chunk24(o24, rnd, 37, 300, NC, ch, a);
                for (uint32_t i = 0; i < 300; i++) {
                    for (uint32_t k = 0; k < 2; k++) {
                        uint32_t v = (uint32_t)audcap_sample(rnd, NC, 37 + i, ch + k, a);
                        assert(memcmp(o32 + i * 8 + k * 4, &v, 4) == 0); /* little-endian host */
                        assert(o24[i * 6 + k * 3] == (uint8_t)(v >> 8) && o24[i * 6 + k * 3 + 1] == (uint8_t)(v >> 16) &&
                               o24[i * 6 + k * 3 + 2] == (uint8_t)(v >> 24));
                    }
                }
            }
        }
        free(rnd);
    }

    /* channel selection: "1256" keeps four of eight channels, and every decoder gives the same bytes as on the full store */
    {
        assert(audcap_channel_mask("1256") == 0x33 && audcap_channel_mask("8") == 0x80 && audcap_channel_mask("65215") == 0x33);
        assert(audcap_channel_mask("") == 0 && audcap_channel_mask("9") == 0 && audcap_channel_mask("12a") == 0 && audcap_channel_mask("0") == 0 &&
               audcap_channel_mask("123456789") == 0 && audcap_channel_mask(NULL) == 0);
        enum { NF = 700 };
        uint8_t *full = malloc((size_t)NF * 8 * 4), *part = malloc((size_t)NF * 4 * 4);
        srand(11);
        for (size_t k = 0; k < (size_t)NF * 8 * 4; k++) full[k] = (uint8_t)rand();
        static const uint8_t sel[4] = {0, 1, 4, 5};
        audcap_store_t sp = {.data = part, .cap_frames = NF, .frames = 0, .frame_bytes = 16};
        /* fed in packets of 7 frames, each with 5 stray bytes after the last whole frame */
        uint32_t fed = 0;
        while (fed < NF) {
            uint32_t k = NF - fed < 7 ? NF - fed : 7;
            assert(audcap_store_append_sel(&sp, full + (size_t)fed * 32, k * 32 + 5, 32, sel, 4) == k);
            fed += k;
        }
        assert(sp.frames == NF && sp.full);
        assert(audcap_store_append_sel(&sp, full, 32, 32, sel, 4) == 0); /* full: nothing more is kept */
        for (uint32_t k = 0; k < 4; k++) {
            for (uint32_t i = 0; i < NF; i += 97) {
                assert(audcap_sample(part, 4, i, k, AUDCAP_ALIGN_LEFT) == audcap_sample(full, 8, i, sel[k], AUDCAP_ALIGN_LEFT));
            }
        }
        audcap_level_t lf[8], lp[4];
        audcap_levels(full, NF, 8, AUDCAP_ALIGN_LEFT, lf);
        audcap_levels(part, NF, 4, AUDCAP_ALIGN_LEFT, lp);
        for (uint32_t k = 0; k < 4; k++) {
            assert(lp[k].peak_db == lf[sel[k]].peak_db && lp[k].rms_db == lf[sel[k]].rms_db && lp[k].clipped == lf[sel[k]].clipped);
        }
        /* stereo pair 5/6 of the small store (stored indexes 2, 3) is the same as pair 5/6 of the big one */
        uint8_t a[300 * 6], b[300 * 6];
        audcap_pair_chunk24(a, full, 40, 300, 8, 4, AUDCAP_ALIGN_LEFT);
        audcap_pair_chunk24(b, part, 40, 300, 4, 2, AUDCAP_ALIGN_LEFT);
        assert(memcmp(a, b, sizeof(a)) == 0);
        /* a mono channel is the first half of the same frames, also for the last stored channel */
        for (int al = 0; al < 3; al++) {
            audcap_align_t m = al == 0 ? AUDCAP_ALIGN_LEFT : al == 1 ? AUDCAP_ALIGN_UNKNOWN : AUDCAP_ALIGN_RIGHT;
            uint8_t two[300 * 6], one[300 * 3];
            audcap_pair_chunk24(two, full, 40, 300, 8, 4, m);
            audcap_mono_chunk24(one, full, 40, 300, 8, 4, m);
            for (uint32_t i = 0; i < 300; i++) assert(memcmp(two + i * 6, one + i * 3, 3) == 0);
            audcap_mono_chunk24(one, part, NF - 300, 300, 4, 3, m);
            for (uint32_t i = 0; i < 300; i++) {
                uint32_t v = (uint32_t)audcap_sample(part, 4, NF - 300 + i, 3, m);
                assert(one[i * 3] == (uint8_t)(v >> 8) && one[i * 3 + 1] == (uint8_t)(v >> 16) && one[i * 3 + 2] == (uint8_t)(v >> 24));
            }
        }
        free(full);
        free(part);
    }

    /* the live meter: blocks of 100 frames over a noisy 8-channel buffer give the same peaks and levels as audcap_levels on the same frames */
    {
        enum { NF = 1000 };
        uint8_t *buf = malloc((size_t)NF * 32);
        srand(5);
        for (size_t k = 0; k < (size_t)NF * 32; k++) buf[k] = (uint8_t)rand();
        static audcap_meter_t m;
        static const uint8_t sel[3] = {1, 4, 5};
        audcap_meter_init(&m, 100, sel, 3);
        for (uint32_t i = 0; i < NF;) { /* packets of 7 frames and 3 stray bytes, which are ignored */
            uint32_t k = NF - i < 7 ? NF - i : 7;
            audcap_meter_feed(&m, buf + (size_t)i * 32, k * 32 + 3, 32);
            i += k;
        }
        assert(m.done == 10);
        audcap_meter_block_t out[32];
        uint32_t lost = 99;
        assert(audcap_meter_read(&m, 0, out, 32, &lost) == 10 && lost == 0);
        assert(audcap_meter_read(&m, 7, out, 2, &lost) == 2 && out[0].seq == 7 && out[1].seq == 8);
        assert(audcap_meter_read(&m, 10, out, 32, &lost) == 0 && lost == 0);
        audcap_meter_read(&m, 0, out, 32, &lost);
        for (uint32_t b = 0; b < 10; b++) {
            audcap_level_t lv[8];
            audcap_levels(buf + (size_t)b * 100 * 32, 100, 8, AUDCAP_ALIGN_LEFT, lv);
            for (uint32_t k = 0; k < 3; k++) {
                double pk, rm;
                audcap_meter_db(&out[b], k, &pk, &rm);
                assert(out[b].seq == b && out[b].frames == 100 && pk == lv[sel[k]].peak_db && rm == lv[sel[k]].rms_db);
            }
        }
        /* a client that comes back late loses the blocks the ring no longer holds, and is told how many */
        for (uint32_t i = 0; i < 50; i++) audcap_meter_feed(&m, buf, 100 * 32, 32);
        assert(m.done == 60);
        assert(audcap_meter_read(&m, 3, out, 32, &lost) == AUDCAP_METER_RING && lost == 60 - AUDCAP_METER_RING - 3 && out[0].seq == 60 - AUDCAP_METER_RING);
        double pk, rm;
        audcap_meter_block_t z = {.frames = 100};
        audcap_meter_db(&z, 0, &pk, &rm);
        assert(pk == -200.0 && rm == -200.0);
        free(buf);
    }

/* settle: a new client waits until 2 s after the pedal's last session traffic, never more than the cap, and not at all when it never had any */
    assert(audcap_settle_wait_ms(5000, 0, 2000, 3000) == 0);
    assert(audcap_settle_wait_ms(5000, 4900, 2000, 3000) == 1900);
    assert(audcap_settle_wait_ms(5000, 3000, 2000, 3000) == 0);
    assert(audcap_settle_wait_ms(5000, 2500, 2000, 3000) == 0);
    assert(audcap_settle_wait_ms(5000, 4900, 9000, 3000) == 3000);
    /* the gate, stepped every 20 ms. A client writes a slot and leaves; the check starts 100 ms later and takes `tidy_ms`; the new client arrives
     * `gap` ms after the leave (0 = at once). It passes after the check plus the settle, or is let go after the total when the check is too long. */
    for (int gap = 0; gap <= 3000; gap += 500) {
        for (int tidy_ms = 1000; tidy_ms <= 5000; tidy_ms += 1000) {
            uint32_t leave = 1000000, last_traffic = leave, now = leave + gap, started = now, passed = 0;
            for (int guard = 0; guard < 1000 && !passed; guard++, now += 20) {
                bool busy = now < leave + 100 + tidy_ms; /* pending, then running */
                if (!busy && last_traffic < leave + 100 + tidy_ms) last_traffic = leave + 100 + tidy_ms; /* the check ends: traffic marked */
                audcap_gate_t g = audcap_gate_step(now, started, busy, last_traffic, 1000, 4000);
                if (g != AUDCAP_GATE_WAIT) passed = g == AUDCAP_GATE_GO ? 1 : 2;
                assert(g != AUDCAP_GATE_GO || !busy);
                if (g == AUDCAP_GATE_GO) assert(now >= last_traffic + 1000 || now == started + 0);
                assert(now - started <= 4020);
            }
            assert(passed);
            if (tidy_ms <= 2000 && gap == 0) assert(passed == 1); /* a normal check: the client is let in after it, within the total */
            if (tidy_ms == 5000 && gap == 0) assert(passed == 2);  /* a check that cannot fit: the client is not held past the total */
        }
    }
    assert(audcap_settle_wait_ms(50, 4294967000u, 2000, 3000) == 1654); /* the clock wrapped */

return 0;
}
