#include "tonerelay.h"

#include "sdkconfig.h"

#if CONFIG_TONERELAY_AUDIO

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <sys/socket.h>
#include <string.h>
#include <strings.h>

#include "audcap_core.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "usb/usb_host.h"

/*
 * USB audio capture TEST (not a feature): can the box record the HX Stomp's USB audio, and does the recording stay complete while the
 * pedal is being edited? See docs/dev/audio-test.md.
 *
 * It records a few seconds of the pedal's recording stream (USB Audio Class 2.0, all 8 channels, 24-bit in 4-byte slots, 48 kHz) into
 * PSRAM, counts every microframe that did not deliver audio, and serves the result over HTTP (/api/audiotest/*, bearer token like
 * /api/relay) so a PC can fetch it as WAV. It is a separate USB client that touches only the audio streaming interface (and, with
 * play=1, the playback one): the editing session (interface 0) is not involved, and nothing is written to the pedal.
 * Nothing runs until POST /api/audiotest/start. IDF's host library does not send SET_INTERFACE when an interface is claimed; this file does.
 */

#define TAG "audcap"
#define VID 0x0E41
#define RATE 48000
#define NXFER 4                /* transfers in flight on each endpoint */
#define PKTS 32                /* microframes (125 us) in each: 4 ms; the host controller's list holds at most 61 at interval 1 */
#define DEF_SECONDS 5
#define MAX_SECONDS 10
#define NO_AUDIO_MS 1500       /* nothing but empty packets for this long: give up */
#define NCH_MAX 8
/* The test signal (docs/audio-capture-protocol.md): the same sweep as ToneStrand's own, played into USB channels 5/6 */
#define SIG_MAX_DB (-24.0)       /* the box's own hard limit: never louder, whatever is asked */
#define SIG_MIN_DB (-90.0)
#define SIG_LEAD_S 1
#define SIG_SWEEP_S 4
#define SIG_FADE_S 0.25
#define SIG_FROM_HZ 60.0
#define SIG_TO_HZ 14000.0
#define SIG_MIN_SECONDS 6        /* 1 s silence, 4 s sweep, 1 s silence */
#define SIG_DEADMAN_US 6000000   /* no authorised request for this long: the signal is muted */
/* The live level meter (docs/audio-capture-protocol.md, revision 3): no clip is kept, 100 ms blocks of peak and level per kept channel. */
#define METER_BLOCK_FRAMES 4800
#define METER_MAX_SECONDS 1800   /* a meter that nobody stops ends by itself after half an hour */
#define METER_DEADMAN_US 6000000 /* ... and when the app has not asked for 6 s */

typedef struct {
    bool found;
    uint8_t iface, alt, ep, interval, nch, slot, bits;
    uint16_t mps;
} stream_t;

typedef enum { ST_IDLE = 0, ST_RUNNING, ST_DONE, ST_ERROR } state_t;

static volatile state_t s_state;
static volatile bool s_leaked;   /* a run could not get its transfers back: nothing else is safe until the box restarts */
static char s_err[160];
static const char *s_code = "";   /* machine-readable reason of the last failure (docs: audio-capture-protocol.md) */
static stream_t s_rec, s_play;
static char s_speed[4];
static uint32_t s_seconds;
static bool s_play_on;
static uint32_t s_id;                    /* names the current recording (docs/audio-capture-protocol.md) */
static int s_clock_mode;                 /* 0 nothing, 1 read the clock's rate and validity, 2 also set 48000 (what Linux does before it starts a stream) */
static bool s_rec_first;                 /* SET_INTERFACE for recording before playback (default: playback first) */
static uint32_t s_settle_ms;             /* wait after the SET_INTERFACE requests, before the transfers go in */
static uint8_t s_ac_iface, s_clock_id;   /* the audio control interface and its clock source entity */
typedef struct {
    bool tried;
    int status;      /* usb_transfer_status_t, or -1 if it could not be sent */
    uint32_t value;
} ctl_res_t;
static ctl_res_t s_get_rate, s_get_valid, s_set_rate;
static struct {
    uint8_t iface, alt;
    int status;
} s_si[6];
static int s_si_n;

static audcap_store_t s_store;
static audcap_stats_t s_stats;
#if CONFIG_TONERELAY_AUDIO_TEST
static audcap_align_t s_align; /* what the end-of-clip check saw: reported by the test status only, nothing is decoded with it */
#endif
/* The HX Stomp's 24 bits are always the top three bytes of a slot (checked sample by sample on real takes). The end-of-clip check cannot tell
 * that from "right-justified" when the music is quiet, so decoding by its answer made a quiet clip differ from the same clip fetched live. */
#define DECODE_ALIGN AUDCAP_ALIGN_LEFT
#if CONFIG_TONERELAY_AUDIO_TEST
static uint32_t s_align_low, s_align_top;
#endif
static audcap_level_t s_lv[NCH_MAX];
static uint32_t s_nch;
/* Which channels the next recording keeps (docs/audio-capture-protocol.md, revision 3): bit 0 is channel 1. Everything (0xFF) unless the client asks. */
static uint32_t s_want_mask = 0xFF;
static bool s_want_levels = true;  /* the Box's own level measurement over the whole clip; a client that measures itself can switch it off */
static uint8_t s_sel[NCH_MAX];     /* the channels kept, as indexes of the pedal's frame, ascending */
static uint32_t s_nsel;            /* how many of them */
static bool s_sel_active;          /* fewer channels than the pedal sends are kept: the store's frame is s_nsel slots, not all of them */
static uint32_t s_nlv;             /* entries of s_lv in use */
static bool s_meter_on;            /* this run is the live meter, not a clip */
static audcap_meter_t s_meter;
static volatile bool s_probe_busy; /* the editing-channel probe has the pedal (see run_probe) */

static uint32_t s_wall_ms;
static uint32_t s_setup_ms, s_stop_ms, s_levels_ms; /* timing of the phases around the recording (status quality) */
static int64_t s_task_t0_us, s_loop_end_us;
static uint32_t s_cb_count, s_xfer_fail, s_submit_fail, s_max_cb_gap_us, s_out_bad;
static int64_t s_last_cb_us;
static int s_min_in_flight;
static bool s_ran;                       /* the recording transfers were started: the counters below mean something */
static uint32_t s_pkt_status[8];         /* per microframe, by usb_transfer_status_t */
static uint32_t s_xfer_status[8];        /* per whole transfer that did not complete, by usb_transfer_status_t */
static bool s_edit_open;                 /* an editing session (interface 0) was open when the recording started */
static uint32_t s_edit_in, s_edit_out;   /* editing packets that went by during the recording */

static usb_host_client_handle_t s_client;
static usb_device_handle_t s_dev;
static usb_transfer_t *s_in[NXFER];
static usb_transfer_t *s_out[NXFER];
static volatile int s_in_flight, s_out_flight;
static volatile bool s_stop, s_gone;
/* While no editing session is open the pedal's editing channel (interface 0, bulk IN 0x81) would be left unread for the whole recording.
 * The pedal answers no editing handshake afterwards until it is replugged (seen on a real HX Stomp), so the recording reads and drops
 * what the pedal sends there. */
#define CTL_IFACE 0
#define CTL_EP_IN 0x81
#define CTL_MPS 512
#define CTL_URBS 2
static usb_transfer_t *s_ctl[CTL_URBS];
static volatile int s_ctl_flight;
static bool s_ctl_drain;               /* this recording drains interface 0 */
static bool s_ctl_enabled = true;      /* diagnostic switch: record?drain=0 leaves the editing channel unread, as the first builds did */
static uint32_t s_ctl_bytes;           /* what it read and dropped */
static int32_t *s_sig;                   /* the sweep, mono, right-justified 24-bit in a 32-bit word; NULL = silence */
static uint32_t s_sig_frames;
static double s_sig_db;                  /* level actually used */
static bool s_sig_on;                    /* this recording plays a signal */
static volatile uint32_t s_play_pos;     /* playback frames sent so far */
static volatile bool s_sig_muted;        /* the dead-man switch or a stop silenced it */
static volatile bool s_user_stop;
static volatile int64_t s_last_auth_us;  /* last authorised request: while a signal plays, the app must keep asking */
static uint16_t s_mirror[PKTS];          /* bytes the last IN transfer delivered per microframe: what implicit feedback asks to send back */

static void set_err(const char *msg)
{
    snprintf(s_err, sizeof(s_err), "%s", msg);
}

/* -- descriptors ------------------------------------------------------------------------------ */

/* Fills `rec` (isochronous IN) and `play` (isochronous OUT) from the first audio streaming interface alternate setting that has such
 * an endpoint, and reads the channel count and sample format from its class-specific descriptors (UAC 2.0 layout). */
static void find_streams(const usb_config_desc_t *cfg, stream_t *rec, stream_t *play)
{
    const uint8_t *p = (const uint8_t *)cfg;
    int total = cfg->wTotalLength;
    uint8_t iface = 0, alt = 0, nch = 0, slot = 0, bits = 0;
    bool as = false;
    memset(rec, 0, sizeof(*rec));
    memset(play, 0, sizeof(*play));
    for (int i = 0; i + 2 <= total;) {
        uint8_t len = p[i], type = p[i + 1];
        if (len < 2 || i + len > total) {
            break;
        }
        if (type == USB_B_DESCRIPTOR_TYPE_INTERFACE && len >= 9) {
            iface = p[i + 2];
            alt = p[i + 3];
            as = p[i + 5] == 0x01 && p[i + 6] == 0x02; /* audio, streaming */
            if (p[i + 5] == 0x01 && p[i + 6] == 0x01) {
                s_ac_iface = p[i + 2]; /* audio control */
            }
            nch = slot = bits = 0;
        } else if (type == 0x24 && !as && len >= 8 && p[i + 2] == 0x0A) { /* CLOCK_SOURCE of the audio control interface */
            s_clock_id = p[i + 3];
        } else if (type == 0x24 && as && len >= 11 && p[i + 2] == 0x01) { /* AS_GENERAL */
            nch = p[i + 10];
        } else if (type == 0x24 && as && len >= 6 && p[i + 2] == 0x02) { /* FORMAT_TYPE */
            slot = p[i + 4];
            bits = p[i + 5];
        } else if (type == USB_B_DESCRIPTOR_TYPE_ENDPOINT && as && alt > 0 && len >= 7 && (p[i + 3] & 0x03) == 0x01) {
            stream_t *s = (p[i + 2] & 0x80) ? rec : play;
            if (!s->found) {
                s->found = true;
                s->iface = iface;
                s->alt = alt;
                s->ep = p[i + 2];
                s->mps = (uint16_t)((p[i + 4] | (p[i + 5] << 8)) & 0x7FF);
                s->interval = p[i + 6];
                s->nch = nch ? nch : NCH_MAX;
                s->slot = slot ? slot : 4;
                s->bits = bits ? bits : 24;
            }
        }
        i += len;
    }
}

/* -- USB -------------------------------------------------------------------------------------- */

static void client_event(const usb_host_client_event_msg_t *msg, void *arg)
{
    (void)arg;
    if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE && s_dev && msg->dev_gone.dev_hdl == s_dev) {
        s_gone = true;
        s_stop = true;
    }
}

static void ctrl_cb(usb_transfer_t *x)
{
    *(volatile bool *)x->context = true;
}

/* A control request on endpoint 0. The caller's task is the one that delivers callbacks, so this pumps events instead of blocking.
 * Returns the usb_transfer_t status, or -1 if it could not be sent or did not come back. `data` is read (OUT) or filled (IN). */
static int ctrl_req(uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint8_t *data, uint16_t len)
{
    bool in = (type & 0x80) != 0;
    usb_transfer_t *x = NULL;
    if (usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + 64, 0, &x) != ESP_OK) {
        return -1;
    }
    volatile bool done = false;
    usb_setup_packet_t *s = (usb_setup_packet_t *)x->data_buffer;
    s->bmRequestType = type;
    s->bRequest = req;
    s->wValue = value;
    s->wIndex = index;
    s->wLength = len;
    if (!in && len) {
        memcpy(x->data_buffer + sizeof(usb_setup_packet_t), data, len);
    }
    x->num_bytes = (int)sizeof(usb_setup_packet_t) + (in ? 64 : len); /* an IN transfer is a whole number of endpoint 0 packets */
    x->device_handle = s_dev;
    x->bEndpointAddress = 0;
    x->callback = ctrl_cb;
    x->context = (void *)&done;
    x->timeout_ms = 1000;
    if (usb_host_transfer_submit_control(s_client, x) != ESP_OK) {
        usb_host_transfer_free(x);
        return -1;
    }
    for (int i = 0; i < 150 && !done; i++) {
        usb_host_client_handle_events(s_client, pdMS_TO_TICKS(10));
    }
    if (!done) {
        return -1; /* a transfer that never came back is left alone: freeing it would crash the host stack */
    }
    int st = (int)x->status;
    if (in && st == USB_TRANSFER_STATUS_COMPLETED && len) {
        memcpy(data, x->data_buffer + sizeof(usb_setup_packet_t), len);
    }
    usb_host_transfer_free(x);
    return st;
}

static bool set_interface(uint8_t iface, uint8_t alt)
{
    int st = ctrl_req(USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD | USB_BM_REQUEST_TYPE_RECIP_INTERFACE,
                      USB_B_REQUEST_SET_INTERFACE, alt, iface, NULL, 0);
    if (s_si_n < 6) {
        s_si[s_si_n].iface = iface;
        s_si[s_si_n].alt = alt;
        s_si[s_si_n].status = st;
        s_si_n++;
    }
    return st == USB_TRANSFER_STATUS_COMPLETED;
}

/* UAC2 clock source requests, as Linux's snd-usb-audio sends them before it starts a stream: the current sampling frequency
 * (GET_CUR), whether the clock is valid, and with mode 2 a SET_CUR of 48000. The pedal's descriptor says the clock has no controls, so
 * it may stall these; what it answers is part of the report. */
static void clock_requests(void)
{
    if (s_clock_mode == 0 || s_clock_id == 0) {
        return;
    }
    uint16_t index = (uint16_t)((s_clock_id << 8) | s_ac_iface);
    const uint8_t get = USB_BM_REQUEST_TYPE_DIR_IN | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    const uint8_t set = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    uint8_t d[4] = {0};
    s_get_rate.tried = true;
    s_get_rate.status = ctrl_req(get, 0x01 /* CUR */, 0x0100 /* sampling frequency */, index, d, 4);
    s_get_rate.value = (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24);
    uint8_t v[1] = {0};
    s_get_valid.tried = true;
    s_get_valid.status = ctrl_req(get, 0x01, 0x0200 /* clock valid */, index, v, 1);
    s_get_valid.value = v[0];
    if (s_clock_mode >= 2) {
        uint8_t r[4] = {RATE & 0xFF, (RATE >> 8) & 0xFF, (RATE >> 16) & 0xFF, 0};
        s_set_rate.tried = true;
        s_set_rate.status = ctrl_req(set, 0x01, 0x0100, index, r, 4);
        s_set_rate.value = RATE;
    }
}

static void out_submit(usb_transfer_t *x)
{
    x->context = (void *)1;
    s_out_flight++;
    if (usb_host_transfer_submit(x) != ESP_OK) {
        s_out_flight--;
        x->context = NULL;
    }
}

static void out_cb(usb_transfer_t *x)
{
    s_out_flight--;
    x->context = NULL;
    if (x->status != USB_TRANSFER_STATUS_COMPLETED) {
        return;
    }
    for (int i = 0; i < x->num_isoc_packets; i++) {
        if (x->isoc_packet_desc[i].status != USB_TRANSFER_STATUS_COMPLETED) {
            s_out_bad++;
        }
    }
}

/* Writes the playback samples of the packets in `x` (their sizes are set): silence, or the signal on channels 5 and 6. For OUT transfers
 * the packets' data follow each other. */
static void out_fill(usb_transfer_t *x)
{
    uint32_t pfb = (uint32_t)s_rec.nch * s_rec.slot;
    uint8_t *p = x->data_buffer;
    bool sig = s_sig && s_play.nch >= 6 && s_play.nch * s_play.slot == pfb && s_play.slot == 4;
    if (sig && !s_sig_muted && esp_timer_get_time() - s_last_auth_us > SIG_DEADMAN_US) {
        s_sig_muted = true; /* the app is gone: silence from now on */
    }
    for (int i = 0; i < x->num_isoc_packets; i++) {
        uint32_t n = (uint32_t)x->isoc_packet_desc[i].num_bytes;
        if (!sig) {
            memset(p, 0, n);
            p += n;
            continue;
        }
        for (uint32_t f = 0; f < n / pfb; f++) {
            uint32_t pos = s_play_pos++;
            int32_t v = 0;
            if (!s_sig_muted && pos >= (uint32_t)SIG_LEAD_S * RATE && pos - (uint32_t)SIG_LEAD_S * RATE < s_sig_frames) {
                v = s_sig[pos - (uint32_t)SIG_LEAD_S * RATE];
            }
            int32_t w[NCH_MAX] = {0};
            w[4] = v;
            w[5] = v;
            memcpy(p, w, 8 * 4 <= pfb ? 8 * 4 : pfb);
            p += pfb;
        }
    }
}

/* The sweep, computed like ToneStrand's core/src/ears/signal.rs, with a ceiling of its own. */
static bool sig_build(double db)
{
    if (db > SIG_MAX_DB) {
        db = SIG_MAX_DB;
    }
    s_sig_db = db;
    s_sig_frames = (uint32_t)SIG_SWEEP_S * RATE;
    s_sig = heap_caps_malloc((size_t)s_sig_frames * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_sig) {
        return false;
    }
    double amp = pow(10.0, db / 20.0);
    double k = log(SIG_TO_HZ / SIG_FROM_HZ);
    uint32_t fade = (uint32_t)(SIG_FADE_S * RATE);
    uint32_t n = s_sig_frames;
    int32_t limit = (int32_t)(pow(10.0, SIG_MAX_DB / 20.0) * 8388607.0);
    for (uint32_t i = 0; i < n; i++) {
        double t = (double)i / RATE;
        double ph = 2.0 * M_PI * SIG_FROM_HZ * SIG_SWEEP_S / k * (exp(t * k / SIG_SWEEP_S) - 1.0);
        double ramp = i < fade ? 0.5 - 0.5 * cos(M_PI * i / fade) : i >= n - fade ? 0.5 - 0.5 * cos(M_PI * (n - 1 - i) / fade) : 1.0;
        int32_t v = (int32_t)lrint(amp * ramp * sin(ph) * 8388607.0);
        s_sig[i] = v > limit ? limit : v < -limit ? -limit : v;
    }
    return true;
}

/* The recording stream is the playback stream's clock (implicit feedback): each microframe sends back as many silent frames as the
 * pedal just delivered. */
static void mirror_out(void)
{
    uint32_t fb = (uint32_t)s_rec.nch * s_rec.slot;
    for (int k = 0; k < NXFER; k++) {
        usb_transfer_t *x = s_out[k];
        if (x->context) {
            continue;
        }
        int total = 0;
        for (int i = 0; i < PKTS; i++) {
            uint32_t n = s_mirror[i] / fb * fb;
            if (n > s_play.mps) {
                n = s_play.mps;
            }
            x->isoc_packet_desc[i].num_bytes = (int)n;
            total += (int)n;
        }
        if (total > 0) {
            x->num_bytes = total;
            out_fill(x);
            out_submit(x);
        }
        return;
    }
}

static void ctl_cb(usb_transfer_t *x)
{
    s_ctl_flight--;
    if (x->status == USB_TRANSFER_STATUS_COMPLETED) {
        if (x->actual_num_bytes > 0) {
            s_ctl_bytes += (uint32_t)x->actual_num_bytes;
        }
        if (!s_stop) {
            x->num_bytes = CTL_MPS;
            s_ctl_flight++;
            if (usb_host_transfer_submit(x) != ESP_OK) {
                s_ctl_flight--;
            }
        }
    }
}

static void in_cb(usb_transfer_t *x)
{
    s_in_flight--;
    int64_t now = esp_timer_get_time();
    if (s_last_cb_us && (uint32_t)(now - s_last_cb_us) > s_max_cb_gap_us) {
        s_max_cb_gap_us = (uint32_t)(now - s_last_cb_us);
    }
    s_last_cb_us = now;
    s_cb_count++;
    if (s_in_flight < s_min_in_flight) {
        s_min_in_flight = s_in_flight;
    }
    if (s_stop) {
        return; /* stopping: what comes back now is cancelled, not a dropout */
    }
    if (x->status != USB_TRANSFER_STATUS_COMPLETED) {
        s_xfer_fail++;
        if ((unsigned)x->status < 8) {
            s_xfer_status[x->status]++;
        }
        if (x->status == USB_TRANSFER_STATUS_NO_DEVICE) {
            s_gone = true;
            s_stop = true;
        }
        return;
    }
    uint32_t fb = (uint32_t)s_rec.nch * s_rec.slot;
    const bool sel = s_sel_active;
    for (int i = 0; i < x->num_isoc_packets; i++) {
        const usb_isoc_packet_desc_t *d = &x->isoc_packet_desc[i];
        bool ok = d->status == USB_TRANSFER_STATUS_COMPLETED;
        if ((unsigned)d->status < 8) {
            s_pkt_status[d->status]++;
        }
        uint32_t n = ok ? (uint32_t)d->actual_num_bytes : 0;
        audcap_stats_packet(&s_stats, ok, n, fb);
        if (n) {
            if (s_meter_on) {
                audcap_meter_feed(&s_meter, x->data_buffer + (size_t)i * s_rec.mps, n, fb);
            } else if (sel) {
                audcap_store_append_sel(&s_store, x->data_buffer + (size_t)i * s_rec.mps, n, fb, s_sel, s_nsel);
            } else {
                audcap_store_append(&s_store, x->data_buffer + (size_t)i * s_rec.mps, n);
            }
        }
        s_mirror[i] = (uint16_t)n;
    }
    if (s_store.full) {
        s_stop = true;
        return;
    }
    if (s_play_on) {
        mirror_out();
    }
    s_in_flight++;
    if (usb_host_transfer_submit(x) != ESP_OK) {
        s_in_flight--;
        s_submit_fail++;
    }
}

static usb_device_handle_t open_pedal(void)
{
    uint8_t addrs[8];
    int n = 0;
    if (usb_host_device_addr_list_fill(sizeof(addrs), addrs, &n) != ESP_OK) {
        return NULL;
    }
    for (int i = 0; i < n; i++) {
        usb_device_handle_t dev = NULL;
        if (usb_host_device_open(s_client, addrs[i], &dev) != ESP_OK) {
            continue;
        }
        const usb_device_desc_t *desc = NULL;
        const usb_config_desc_t *cfg = NULL;
        if (usb_host_get_device_descriptor(dev, &desc) == ESP_OK && desc->idVendor == VID &&
            usb_host_get_active_config_descriptor(dev, &cfg) == ESP_OK && cfg) {
            find_streams(cfg, &s_rec, &s_play);
            if (s_rec.found) {
                usb_device_info_t info;
                snprintf(s_speed, sizeof(s_speed), "?");
                if (usb_host_device_info(dev, &info) == ESP_OK) {
                    snprintf(s_speed, sizeof(s_speed), "%s", info.speed == USB_SPEED_HIGH ? "HS" : info.speed == USB_SPEED_FULL ? "FS" : "LS");
                }
                return dev;
            }
        }
        usb_host_device_close(s_client, dev);
    }
    return NULL;
}

static usb_transfer_t *alloc_iso(uint16_t mps)
{
    usb_transfer_t *x = NULL;
    if (usb_host_transfer_alloc((size_t)PKTS * mps, PKTS, &x) != ESP_OK) {
        return NULL;
    }
    x->device_handle = s_dev;
    x->callback = NULL;
    x->num_bytes = PKTS * mps;
    for (int i = 0; i < PKTS; i++) {
        x->isoc_packet_desc[i].num_bytes = mps;
    }
    return x;
}

static void fail(const char *code, const char *msg)
{
    ESP_LOGE(TAG, "%s: %s", code, msg);
    s_code = code;
    set_err(msg);
    s_state = ST_ERROR;
}

/* The whole recording, in its own task. */
static void run_task(void *arg)
{
    (void)arg;
    s_task_t0_us = esp_timer_get_time();
    memset(s_in, 0, sizeof(s_in));
    memset(s_out, 0, sizeof(s_out));
    s_dev = NULL;
    s_client = NULL;
    s_stop = s_gone = false;
    s_user_stop = false;
    s_ctl_flight = 0;
    s_ctl_drain = false;
    s_ctl_bytes = 0;
    memset(s_ctl, 0, sizeof(s_ctl));
    s_sig = NULL;
    s_sig_muted = false;
    s_play_pos = 0;
    s_in_flight = s_out_flight = 0;
    s_min_in_flight = NXFER;
    s_last_cb_us = 0;
    s_cb_count = s_xfer_fail = s_submit_fail = s_max_cb_gap_us = s_out_bad = 0;
    s_ran = false;
    s_si_n = 0;
    s_ac_iface = s_clock_id = 0;
    memset(&s_get_rate, 0, sizeof(s_get_rate));
    memset(&s_get_valid, 0, sizeof(s_get_valid));
    memset(&s_set_rate, 0, sizeof(s_set_rate));
    memset(s_pkt_status, 0, sizeof(s_pkt_status));
    memset(s_xfer_status, 0, sizeof(s_xfer_status));
    memset(s_mirror, 0, sizeof(s_mirror));
    audcap_stats_reset(&s_stats);
    s_store.frames = 0; /* a failed start must not show the previous recording */
    s_nch = 0;
    s_nlv = 0;
    s_sel_active = false;
    s_err[0] = 0;
    s_code = "";
    bool claimed_rec = false, claimed_play = false, claimed_ctl = false;
    bool leaked = false;

    usb_host_client_config_t ccfg = {
        .is_synchronous = false,
        .max_num_event_msg = 5,
        .async = {.client_event_callback = client_event, .callback_arg = NULL},
    };
    if (usb_host_client_register(&ccfg, &s_client) != ESP_OK) {
        s_client = NULL;
        fail("usb_failed", "could not register a USB client");
        goto out;
    }
    s_dev = open_pedal();
    if (!s_dev) {
        fail("no_pedal", "no pedal with a USB audio recording stream found");
        goto out;
    }
    s_nch = s_rec.nch > NCH_MAX ? NCH_MAX : s_rec.nch;
    uint32_t fb = (uint32_t)s_rec.nch * s_rec.slot;
    ESP_LOGI(TAG, "recording: if %u alt %u ep 0x%02x mps %u interval %u, %u ch, %u-byte slots, %u bits, %s", s_rec.iface, s_rec.alt, s_rec.ep,
             s_rec.mps, s_rec.interval, s_rec.nch, s_rec.slot, s_rec.bits, s_speed);
    if (s_rec.slot != 4 || s_rec.interval != 1 || s_rec.mps < fb || s_rec.mps > 1024) {
        fail("usb_failed", "the recording stream is not the one this test is written for (4-byte slots, interval 1)");
        goto out;
    }
    if (s_play_on && !s_play.found) {
        fail("usb_failed", "play=1 asked for, but the pedal has no playback stream");
        goto out;
    }

    /* memory for the frames */
    heap_caps_free(s_store.data);
    memset(&s_store, 0, sizeof(s_store));
    s_nsel = 0;
    for (uint32_t c = 0; c < s_nch; c++) {
        if (s_want_mask & (1u << c)) {
            s_sel[s_nsel++] = (uint8_t)c;
        }
    }
    /* none of the asked-for channels exist (a pedal with fewer channels): keep all, the client sees which in status "channels" */
    s_sel_active = s_nsel > 0 && s_nsel < s_nch && s_nch == s_rec.nch;
    s_store.frame_bytes = s_sel_active ? s_nsel * 4 : fb;
    s_store.cap_frames = s_seconds * RATE;
    if (s_meter_on) { /* the meter keeps no audio: it measures the channels asked for (all if none of them exist) as the frames arrive */
        if (!s_sel_active) {
            s_nsel = s_nch;
            for (uint32_t c = 0; c < s_nch; c++) {
                s_sel[c] = (uint8_t)c;
            }
        }
        audcap_meter_init(&s_meter, METER_BLOCK_FRAMES, s_sel, s_nsel);
        s_store.cap_frames = 0;
    } else {
        s_store.data = heap_caps_malloc((size_t)s_store.cap_frames * s_store.frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_meter_on && !s_store.data) {
        fail("no_memory", "not enough memory for the recording");
        goto out;
    }

    if (s_sig_on) {
        if (!s_play.found || s_play.nch < 6 || s_play.slot != 4 || !sig_build(s_sig_db)) {
            fail(s_play.found ? "no_memory" : "usb_failed", "cannot prepare the test signal");
            goto out;
        }
    }

    s_edit_open = helix_usb_claimed();
    uint32_t drops0, in0, tx0, parked0, queued0;
    int32_t ln0, ls0;
    helix_usb_stats(&drops0, &in0, &tx0, &ln0, &ls0, &parked0, &queued0);

    if (usb_host_interface_claim(s_client, s_dev, s_rec.iface, s_rec.alt) != ESP_OK) {
        fail("usb_failed", "could not claim the recording interface");
        goto out;
    }
    claimed_rec = true;
    if (s_play_on) {
        if (usb_host_interface_claim(s_client, s_dev, s_play.iface, s_play.alt) != ESP_OK) {
            fail("usb_failed", "could not claim the playback interface");
            goto out;
        }
        claimed_play = true;
    }
    if (s_ctl_enabled && !helix_usb_claimed() && usb_host_interface_claim(s_client, s_dev, CTL_IFACE, 0) == ESP_OK) {
        claimed_ctl = true;
        s_ctl_drain = true;
        for (int i = 0; i < CTL_URBS; i++) {
            if (usb_host_transfer_alloc(CTL_MPS, 0, &s_ctl[i]) != ESP_OK) {
                s_ctl[i] = NULL;
                continue;
            }
            s_ctl[i]->device_handle = s_dev;
            s_ctl[i]->bEndpointAddress = CTL_EP_IN;
            s_ctl[i]->callback = ctl_cb;
            s_ctl[i]->num_bytes = CTL_MPS;
            s_ctl[i]->timeout_ms = 0;
            s_ctl_flight++;
            if (usb_host_transfer_submit(s_ctl[i]) != ESP_OK) {
                s_ctl_flight--;
            }
        }
    }
    for (int i = 0; i < NXFER; i++) {
        s_in[i] = alloc_iso(s_rec.mps);
        if (!s_in[i]) {
            fail("no_memory", "out of memory for transfers");
            goto out;
        }
        s_in[i]->bEndpointAddress = s_rec.ep;
        s_in[i]->callback = in_cb;
        if (s_play_on) {
            s_out[i] = alloc_iso(s_play.mps);
            if (!s_out[i]) {
                fail("no_memory", "out of memory for transfers");
                goto out;
            }
            s_out[i]->bEndpointAddress = s_play.ep;
            s_out[i]->callback = out_cb;
            memset(s_out[i]->data_buffer, 0, (size_t)PKTS * s_play.mps); /* silence */
        }
    }
    clock_requests();
    for (int step = 0; step < 2; step++) {
        bool rec_step = s_rec_first ? step == 0 : step == 1;
        if (rec_step) {
            if (!set_interface(s_rec.iface, s_rec.alt)) {
                fail("usb_failed", "SET_INTERFACE for recording failed");
                goto out;
            }
        } else if (s_play_on && !set_interface(s_play.iface, s_play.alt)) {
            fail("usb_failed", "SET_INTERFACE for playback failed");
            goto out;
        }
    }
    if (s_settle_ms) {
        vTaskDelay(pdMS_TO_TICKS(s_settle_ms));
    }
    if (s_play_on) {
        /* start the playback stream at the nominal 6 frames a microframe; after the first recording packets it follows the pedal */
        for (int k = 0; k < NXFER; k++) {
            int total = 0;
            for (int i = 0; i < PKTS; i++) {
                int n = 6 * (int)fb;
                if (n > s_play.mps) {
                    n = s_play.mps;
                }
                s_out[k]->isoc_packet_desc[i].num_bytes = n;
                total += n;
            }
            s_out[k]->num_bytes = total;
            out_fill(s_out[k]);
            out_submit(s_out[k]);
        }
    }

    int64_t t0 = esp_timer_get_time();
    s_setup_ms = (uint32_t)((t0 - s_task_t0_us) / 1000);
    for (int i = 0; i < NXFER; i++) {
        s_in_flight++;
        if (usb_host_transfer_submit(s_in[i]) != ESP_OK) {
            s_in_flight--;
            s_submit_fail++;
        }
    }
    if (s_in_flight == 0) {
        fail("usb_failed", "the host controller refused the recording transfers");
        goto out;
    }
    s_ran = true;

    const char *why = NULL, *why_code = "";
    while (!s_stop) {
        usb_host_client_handle_events(s_client, pdMS_TO_TICKS(20));
        int64_t el = (esp_timer_get_time() - t0) / 1000;
        if (s_stats.frames >= (uint64_t)s_seconds * RATE) {
            break;
        }
        if (s_meter_on && esp_timer_get_time() - s_last_auth_us > METER_DEADMAN_US) {
            break; /* nobody is watching the meter any more */
        }
        if (s_stats.good == 0 && el > NO_AUDIO_MS) {
            why_code = s_stats.bad > s_stats.zero_len ? "usb_failed" : "pedal_no_audio";
            why = s_stats.bad > s_stats.zero_len
                      ? "no audio packets reached the box: the host controller skipped or failed them (see packet_status and transfer_status)"
                      : s_play_on ? "the pedal sent no audio (only empty packets), even with the playback stream running"
                                  : "the pedal sent no audio (only empty packets); try play=1: its recording stream may need the playback stream to run";
            break;
        }
        if (el > (int64_t)s_seconds * 1000 + 4000) {
            why_code = "usb_failed";
            why = "the recording took much longer than its length";
            break;
        }
        if (s_in_flight == 0) {
            why_code = "usb_failed";
            why = "every recording transfer ended early";
            break;
        }
    }
    s_loop_end_us = esp_timer_get_time();
    s_wall_ms = (uint32_t)((s_loop_end_us - t0) / 1000);
    if (s_user_stop && !why) {
        why_code = "stopped";
        why = "stopped by the app";
    }
    if (s_gone) {
        why_code = "device_gone";
        why = "the pedal was unplugged during the recording";
    }
    s_stop = true;
    uint32_t drops1, in1, tx1, parked1, queued1;
    int32_t ln1, ls1;
    helix_usb_stats(&drops1, &in1, &tx1, &ln1, &ls1, &parked1, &queued1);
    s_edit_in = in1 - in0;
    s_edit_out = tx1 - tx0;

    /* give the transfers back: halt and flush cancel what is in flight, and their callbacks then run */
    usb_host_endpoint_halt(s_dev, s_rec.ep);
    usb_host_endpoint_flush(s_dev, s_rec.ep);
    if (s_play_on) {
        usb_host_endpoint_halt(s_dev, s_play.ep);
        usb_host_endpoint_flush(s_dev, s_play.ep);
    }
    if (claimed_ctl) {
        usb_host_endpoint_halt(s_dev, CTL_EP_IN);
        usb_host_endpoint_flush(s_dev, CTL_EP_IN);
    }
    for (int i = 0; i < 100 && (s_in_flight > 0 || s_out_flight > 0 || s_ctl_flight > 0); i++) {
        usb_host_client_handle_events(s_client, pdMS_TO_TICKS(10));
    }
    if (s_in_flight > 0 || s_out_flight > 0 || s_ctl_flight > 0) {
        leaked = true; /* freeing a transfer the host stack still owns crashes it: leave everything as it is */
        s_leaked = true;
        fail("restart_needed", "transfers did not come back after the recording: restart the box before the next test");
        goto out;
    }
    if (!s_gone) {
        set_interface(s_rec.iface, 0); /* back to the alternate setting without an endpoint: the pedal stops streaming */
        if (s_play_on) {
            set_interface(s_play.iface, 0);
        }
    }

    int64_t t_lv = esp_timer_get_time();
    s_stop_ms = (uint32_t)((t_lv - s_loop_end_us) / 1000);
    if (s_store.frames > 0) {
#if CONFIG_TONERELAY_AUDIO_TEST
        /* A whole extra pass over the clip in PSRAM, for the bench status only: the recording is always decoded as DECODE_ALIGN */
        s_align = audcap_detect_align(s_store.data, s_store.frames, s_rec.nch, &s_align_low, &s_align_top);
#endif
        if (s_want_levels) {
            s_nlv = s_sel_active ? s_nsel : s_nch;
            audcap_levels(s_store.data, s_store.frames, s_nlv, DECODE_ALIGN, s_lv);
        }
    }
    s_levels_ms = (uint32_t)((esp_timer_get_time() - t_lv) / 1000);
    if (s_meter_on && !s_gone && (!why || s_user_stop)) { /* a meter that was stopped, or ran out of time, ended as it should */
        s_code = "";
        s_err[0] = 0;
        s_state = ST_IDLE;
    } else if (why) {
        s_code = why_code;
        set_err(why);
        s_state = s_store.frames > 0 ? ST_DONE : ST_ERROR;
    } else {
        s_state = ST_DONE;
    }
    ESP_LOGI(TAG, "packets %lu good %lu empty %lu bad %lu; packet status [ok %lu err %lu timeout %lu cancel %lu stall %lu overflow %lu skipped %lu nodev %lu]",
             (unsigned long)s_stats.packets, (unsigned long)s_stats.good, (unsigned long)s_stats.zero_len, (unsigned long)s_stats.bad,
             (unsigned long)s_pkt_status[0], (unsigned long)s_pkt_status[1], (unsigned long)s_pkt_status[2], (unsigned long)s_pkt_status[3],
             (unsigned long)s_pkt_status[4], (unsigned long)s_pkt_status[5], (unsigned long)s_pkt_status[6], (unsigned long)s_pkt_status[7]);
    ESP_LOGI(TAG, "done: %lu frames, %lu gaps, wall %lu ms", (unsigned long)s_stats.frames, (unsigned long)s_stats.gap_events,
             (unsigned long)s_wall_ms);

out:
    if (!leaked) {
        heap_caps_free(s_sig);
        s_sig = NULL;
        for (int i = 0; i < NXFER; i++) {
            if (s_in[i]) {
                usb_host_transfer_free(s_in[i]);
                s_in[i] = NULL;
            }
            if (s_out[i]) {
                usb_host_transfer_free(s_out[i]);
                s_out[i] = NULL;
            }
        }
        for (int i = 0; i < CTL_URBS; i++) {
            if (s_ctl[i]) {
                usb_host_transfer_free(s_ctl[i]);
                s_ctl[i] = NULL;
            }
        }
        if (s_dev) {
            if (claimed_ctl) {
                usb_host_endpoint_clear(s_dev, CTL_EP_IN); /* the pipe was halted to stop the reads: ready again for the editing session */
                usb_host_interface_release(s_client, s_dev, CTL_IFACE);
            }
            if (claimed_play) {
                usb_host_interface_release(s_client, s_dev, s_play.iface);
            }
            if (claimed_rec) {
                usb_host_interface_release(s_client, s_dev, s_rec.iface);
            }
            usb_host_device_close(s_client, s_dev);
            s_dev = NULL;
        }
        if (s_client) {
            usb_host_client_deregister(s_client);
            s_client = NULL;
        }
    }
    if (s_state == ST_RUNNING) {
        s_state = ST_ERROR;
    }
    vTaskDelete(NULL);
}

/* -- HTTP ------------------------------------------------------------------------------------- */

static bool authorized(httpd_req_t *req)
{
    char token[40], v[64];
    tonerelay_relay_token(token, sizeof(token));
    size_t n = httpd_req_get_hdr_value_len(req, "Authorization");
    if (n == 0 || n >= sizeof(v) || httpd_req_get_hdr_value_str(req, "Authorization", v, sizeof(v)) != ESP_OK ||
        strncasecmp(v, "Bearer ", 7) != 0) {
        return false;
    }
    const char *t = v + 7;
    size_t tl = strlen(t), kl = strlen(token);
    unsigned char diff = tl != kl;
    for (size_t i = 0; i < kl; i++) {
        diff |= (unsigned char)((i < tl ? t[i] : 0) ^ token[i]);
    }
    if (diff == 0) {
        s_last_auth_us = esp_timer_get_time();
    }
    return diff == 0;
}

static esp_err_t reply(httpd_req_t *req, const char *status, const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

static int query_int(httpd_req_t *req, const char *key, int def)
{
    char q[128], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, key, v, sizeof(v)) == ESP_OK) {
        return atoi(v);
    }
    return def;
}

/* Starts a recording. Returns NULL, or the HTTP status of the refusal with its error code and message. */
static const char *begin(uint32_t secs, bool play, int clock, bool recfirst, uint32_t settle, bool meter, const char **code, const char **msg)
{
    if (s_leaked) {
        *code = "restart_needed";
        *msg = "an earlier recording left USB transfers behind: restart the Box";
        return "409 Conflict";
    }
    if (s_state == ST_RUNNING) {
        *code = "busy";
        *msg = "a recording is running";
        return "409 Conflict";
    }
    if (!helix_usb_present()) {
        *code = "no_pedal";
        *msg = "no pedal on the Box's USB port";
        return "409 Conflict";
    }
    s_seconds = secs;
    s_meter_on = meter;
    s_play_on = play;
    s_clock_mode = clock;
    s_rec_first = recfirst;
    s_settle_ms = settle;
    s_id++;
    s_state = ST_RUNNING;
    if (xTaskCreate(run_task, "audcap", 8192, NULL, 13, NULL) != pdPASS) {
        s_state = ST_ERROR;
        s_code = "no_memory";
        set_err("could not start the recording task");
        *code = "no_memory";
        *msg = "could not start the recording task";
        return "500 Internal Server Error";
    }
    return NULL;
}

/* ,"wifi":{...}: how often the box lost its router since boot and why the last time (reason codes: esp_wifi_types.h) */
static int wifi_json(char *out, size_t cap)
{
    uint32_t cnt, ago;
    int reason;
    tonerelay_wifi_diag(&cnt, &reason, &ago);
    int chan = 0, rssi = tonerelay_wifi_rssi(&chan);
    return snprintf(out, cap,
                    ",\"wifi\":{\"disconnects\":%lu,\"last_reason\":%d,\"last_s_ago\":%lu,\"rssi\":%d,\"channel\":%d,\"ps\":%d},"
                    "\"heap\":{\"internal_free\":%lu,\"internal_min\":%lu,\"uptime_s\":%lu}",
                    (unsigned long)cnt, reason, (unsigned long)ago, rssi, chan, tonerelay_wifi_ps(),
                    (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                    (unsigned long)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                    (unsigned long)(esp_timer_get_time() / 1000000));
}

/* Where channel `ch` (index from 0) sits in a stored frame, or -1 when this recording did not keep it. */
static int stored_idx(uint32_t ch)
{
    if (!s_sel_active) {
        return ch < s_nch ? (int)ch : -1;
    }
    for (uint32_t k = 0; k < s_nsel; k++) {
        if (s_sel[k] == ch) {
            return (int)k;
        }
    }
    return -1;
}

/* "pairs":[...],"channels":[...] of the current clip: the stereo pairs that can be fetched and the channels kept. */
static const char *stored_json(char *out, size_t cap)
{
    if (!s_sel_active) { /* everything the pedal sends, as before revision 3 */
        snprintf(out, cap, "\"pairs\":[\"12\",\"34\",\"56\",\"78\"],\"channels\":[1,2,3,4,5,6,7,8]");
        return out;
    }
    int n = snprintf(out, cap, "\"pairs\":[");
    bool first = true;
    for (uint32_t ch = 0; ch < 8; ch += 2) {
        if (stored_idx(ch) >= 0 && stored_idx(ch + 1) == stored_idx(ch) + 1) {
            n += snprintf(out + n, cap - n, "%s\"%u%u\"", first ? "" : ",", (unsigned)ch + 1, (unsigned)ch + 2);
            first = false;
        }
    }
    n += snprintf(out + n, cap - n, "],\"channels\":[");
    first = true;
    for (uint32_t ch = 0; ch < 8; ch++) {
        if (stored_idx(ch) >= 0) {
            n += snprintf(out + n, cap - n, "%s%u", first ? "" : ",", (unsigned)ch + 1);
            first = false;
        }
    }
    snprintf(out + n, cap - n, "]");
    return out;
}

static esp_err_t err_reply(httpd_req_t *req, const char *status, const char *code, const char *msg)
{
    char out[200];
    snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"%s\",\"message\":\"%s\"}", code, msg);
    return reply(req, status, out);
}

#if CONFIG_TONERELAY_AUDIO_TEST
static esp_err_t start_api(httpd_req_t *req)
{
    if (!authorized(req)) {
        return reply(req, "401 Unauthorized", "{\"ok\":false,\"error\":\"unauthorized\"}");
    }
    int secs = query_int(req, "seconds", DEF_SECONDS);
    secs = secs < 1 ? 1 : secs > MAX_SECONDS ? MAX_SECONDS : secs;
    int settle = query_int(req, "settle", 0);
    settle = settle < 0 ? 0 : settle > 2000 ? 2000 : settle;
    const char *code, *msg;
    s_want_mask = 0xFF; /* the bench build records and measures everything */
    s_want_levels = true;
    const char *st = begin((uint32_t)secs, query_int(req, "play", 0) != 0, query_int(req, "clock", 0), query_int(req, "recfirst", 0) != 0,
                           (uint32_t)settle, false, &code, &msg);
    if (st) {
        return err_reply(req, st, code, msg);
    }
    char out[160];
    snprintf(out, sizeof(out), "{\"ok\":true,\"seconds\":%d,\"play\":%s,\"clock\":%d,\"recfirst\":%s,\"settle\":%lu}", secs,
             s_play_on ? "true" : "false", s_clock_mode, s_rec_first ? "true" : "false", (unsigned long)s_settle_ms);
    return reply(req, "200 OK", out);
}
#endif

/* dB with one decimal and no floating-point printf: -12.3 */
static int fmt_db(char *out, size_t cap, double db)
{
    int t = (int)(db * 10.0 + (db < 0 ? -0.5 : 0.5));
    return snprintf(out, cap, "%s%d.%d", t < 0 ? "-" : "", (t < 0 ? -t : t) / 10, (t < 0 ? -t : t) % 10);
}

#if CONFIG_TONERELAY_AUDIO_TEST
/* Bench for the sending speed (docs/dev/audio-test.md): sends `kb` KiB of a test pattern and nothing else, to see which stage limits it.
 *   mode=sock   send() straight on the socket (no HTTP chunking)       src=int  from a buffer in internal RAM
 *   mode=chunk  httpd_resp_send_chunk, like /api/audio/chunk           src=psram from a buffer in PSRAM
 * `blk` is the size of each send (bytes, default 12288). The time is measured by the client. */
static esp_err_t blast_api(httpd_req_t *req)
{
    if (!authorized(req)) {
        return reply(req, "401 Unauthorized", "{\"ok\":false,\"error\":\"unauthorized\"}");
    }
    char q[96], mode[8] = "sock", src[8] = "int";
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "mode", mode, sizeof(mode));
        httpd_query_key_value(q, "src", src, sizeof(src));
    }
    int kb = query_int(req, "kb", 1024), blk = query_int(req, "blk", 12288);
    kb = kb < 1 ? 1 : kb > 8192 ? 8192 : kb;
    blk = blk < 512 ? 512 : blk > 65536 ? 65536 : blk;
    bool psram = strcmp(src, "psram") == 0, sock = strcmp(mode, "sock") == 0;
    uint8_t *buf = heap_caps_malloc((size_t)blk, psram ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!buf) {
        return err_reply(req, "500 Internal Server Error", "no_memory", "out of memory");
    }
    for (int i = 0; i < blk; i++) {
        buf[i] = (uint8_t)(i * 7);
    }
    size_t total = (size_t)kb * 1024, sent = 0;
    int fd = httpd_req_to_sockfd(req);
    esp_err_t e = ESP_OK;
    if (sock) {
        char hdr[128];
        int hl = snprintf(hdr, sizeof(hdr), "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %lu\r\nConnection: keep-alive\r\n\r\n",
                          (unsigned long)total);
        send(fd, hdr, (size_t)hl, 0);
    } else {
        httpd_resp_set_type(req, "application/octet-stream");
    }
    while (sent < total && e == ESP_OK) {
        size_t n = total - sent > (size_t)blk ? (size_t)blk : total - sent;
        if (sock) {
            size_t off = 0;
            while (off < n) {
                int r = send(fd, buf + off, n - off, 0);
                if (r <= 0) {
                    e = ESP_FAIL;
                    break;
                }
                off += (size_t)r;
            }
        } else {
            e = httpd_resp_send_chunk(req, (const char *)buf, (ssize_t)n);
        }
        sent += n;
    }
    if (!sock && e == ESP_OK) {
        e = httpd_resp_send_chunk(req, NULL, 0);
    }
    heap_caps_free(buf);
    return e;
}
#endif

#if CONFIG_TONERELAY_AUDIO_TEST
static esp_err_t status_api(httpd_req_t *req)
{
    if (!authorized(req)) {
        return reply(req, "401 Unauthorized", "{\"ok\":false,\"error\":\"unauthorized\"}");
    }
    static const char *names[] = {"idle", "running", "done", "error"};
    state_t st = s_state;
    char *b = malloc(4096);
    if (!b) {
        return reply(req, "500 Internal Server Error", "{\"ok\":false}");
    }
    int n = snprintf(b, 4096,
                     "{\"ok\":true,\"state\":\"%s\",\"error\":\"%s\",\"leaked\":%s,\"pedal\":%s,\"uptime_s\":%lu,\"reset_reason\":%d,"
                     "\"free_internal\":%lu,\"min_free_internal\":%lu,\"free_psram_now\":%lu",
                     names[st], s_err, s_leaked ? "true" : "false", helix_usb_present() ? "true" : "false",
                     (unsigned long)(esp_timer_get_time() / 1000000), (int)esp_reset_reason(),
                     (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned long)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    n += wifi_json(b + n, 4096 - n);
    n += snprintf(b + n, 4096 - n, ",\"stream\":{\"found\":%s,\"speed\":\"%s\",\"interface\":%u,\"alt\":%u,\"endpoint\":%u,\"mps\":%u,\"interval\":%u,"
                  "\"channels\":%u,\"slot_bytes\":%u,\"bits\":%u,\"playback_found\":%s}",
                  s_rec.found ? "true" : "false", s_speed, s_rec.iface, s_rec.alt, s_rec.ep, s_rec.mps, s_rec.interval, s_rec.nch, s_rec.slot,
                  s_rec.bits, s_play.found ? "true" : "false");
    n += snprintf(b + n, 4096 - n,
                  ",\"setup\":{\"play\":%s,\"clock_mode\":%d,\"rec_first\":%s,\"settle_ms\":%lu,\"ac_interface\":%u,\"clock_id\":%u,"
                  "\"get_rate\":{\"tried\":%s,\"status\":%d,\"hz\":%lu},\"get_valid\":{\"tried\":%s,\"status\":%d,\"value\":%lu},"
                  "\"set_rate\":{\"tried\":%s,\"status\":%d},\"set_interface\":[",
                  s_play_on ? "true" : "false", s_clock_mode, s_rec_first ? "true" : "false", (unsigned long)s_settle_ms, s_ac_iface,
                  s_clock_id, s_get_rate.tried ? "true" : "false", s_get_rate.status, (unsigned long)s_get_rate.value,
                  s_get_valid.tried ? "true" : "false", s_get_valid.status, (unsigned long)s_get_valid.value,
                  s_set_rate.tried ? "true" : "false", s_set_rate.status);
    for (int i = 0; i < s_si_n; i++) {
        n += snprintf(b + n, 4096 - n, "%s{\"interface\":%u,\"alt\":%u,\"status\":%d}", i ? "," : "", s_si[i].iface, s_si[i].alt,
                      s_si[i].status);
    }
    n += snprintf(b + n, 4096 - n, "]}");
    if (st == ST_RUNNING) {
        n += snprintf(b + n, 4096 - n, ",\"frames\":%lu}", (unsigned long)s_stats.frames);
    } else if ((st == ST_DONE || st == ST_ERROR) && s_ran) {
        const audcap_stats_t *s = &s_stats;
        uint32_t audio_ms = (uint32_t)(s->frames * 1000 / RATE);
        n += snprintf(b + n, 4096 - n,
                      ",\"seconds\":%lu,\"play\":%s,\"editing_session_open\":%s,\"editing_in_packets\":%lu,\"editing_out_packets\":%lu,"
                      "\"wall_ms\":%lu,\"audio_ms\":%lu,\"missing_ms\":%ld,\"frames\":%lu,\"alignment\":\"%s\",\"align_low_nonzero\":%lu,\"align_top_bad\":%lu,"
                      "\"packets\":%lu,\"good\":%lu,\"empty\":%lu,\"not_received\":%lu,\"misaligned\":%lu,\"min_packet_bytes\":%lu,"
                      "\"max_packet_bytes\":%lu,\"gap_events\":%lu,\"gap_microframes\":%lu,\"max_gap_microframes\":%lu,"
                      "\"callbacks\":%lu,\"max_callback_gap_us\":%lu,\"min_transfers_in_flight\":%d,\"transfer_failures\":%lu,"
                      "\"submit_failures\":%lu,\"playback_bad_packets\":%lu,\"free_psram\":%lu,"
                      "\"packet_status\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu],\"transfer_status\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu],"
                      "\"status_order\":\"completed,error,timed_out,canceled,stall,overflow,skipped,no_device\",\"gaps\":[",
                      (unsigned long)s_seconds, s_play_on ? "true" : "false", s_edit_open ? "true" : "false", (unsigned long)s_edit_in,
                      (unsigned long)s_edit_out, (unsigned long)s_wall_ms, (unsigned long)audio_ms, (long)s_wall_ms - (long)audio_ms,
                      (unsigned long)s->frames, audcap_align_name(s_align), (unsigned long)s_align_low, (unsigned long)s_align_top, (unsigned long)s->packets, (unsigned long)s->good,
                      (unsigned long)s->zero_len, (unsigned long)s->bad, (unsigned long)s->misaligned, (unsigned long)s->min_bytes,
                      (unsigned long)s->max_bytes, (unsigned long)s->gap_events, (unsigned long)s->gap_uframes, (unsigned long)s->max_gap_run,
                      (unsigned long)s_cb_count, (unsigned long)s_max_cb_gap_us, s_min_in_flight, (unsigned long)s_xfer_fail,
                      (unsigned long)s_submit_fail, (unsigned long)s_out_bad,
                      (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                      (unsigned long)s_pkt_status[0], (unsigned long)s_pkt_status[1], (unsigned long)s_pkt_status[2],
                      (unsigned long)s_pkt_status[3], (unsigned long)s_pkt_status[4], (unsigned long)s_pkt_status[5],
                      (unsigned long)s_pkt_status[6], (unsigned long)s_pkt_status[7], (unsigned long)s_xfer_status[0],
                      (unsigned long)s_xfer_status[1], (unsigned long)s_xfer_status[2], (unsigned long)s_xfer_status[3],
                      (unsigned long)s_xfer_status[4], (unsigned long)s_xfer_status[5], (unsigned long)s_xfer_status[6],
                      (unsigned long)s_xfer_status[7]);
        uint32_t shown = s->gap_events < AUDCAP_MAX_GAPS ? s->gap_events : AUDCAP_MAX_GAPS;
        for (uint32_t i = 0; i < shown; i++) {
            n += snprintf(b + n, 4096 - n, "%s{\"at_ms\":%lu,\"microframes\":%lu}", i ? "," : "",
                          (unsigned long)(s->gap_at_frame[i] * 1000ULL / RATE), (unsigned long)s->gap_len[i]);
        }
        n += snprintf(b + n, 4096 - n, "],\"levels\":[");
        for (uint32_t c = 0; c < s_nlv && s_store.frames > 0; c++) {
            char pk[16], rm[16];
            fmt_db(pk, sizeof(pk), s_lv[c].peak_db);
            fmt_db(rm, sizeof(rm), s_lv[c].rms_db);
            n += snprintf(b + n, 4096 - n, "%s{\"channel\":%lu,\"peak_db\":%s,\"rms_db\":%s,\"clipped\":%lu}", c ? "," : "",
                          (unsigned long)(c + 1), pk, rm, (unsigned long)s_lv[c].clipped);
        }
        n += snprintf(b + n, 4096 - n, "]}");
    } else {
        n += snprintf(b + n, 4096 - n, "}");
    }
    esp_err_t e = reply(req, "200 OK", b);
    free(b);
    return e;
}

/* GET /api/audiotest/wav?pair=12|34|56|78: two of the eight channels as a 32-bit stereo WAV (the 24 bits left-justified). */
static esp_err_t wav_api(httpd_req_t *req)
{
    if (!authorized(req)) {
        return reply(req, "401 Unauthorized", "{\"ok\":false,\"error\":\"unauthorized\"}");
    }
    if (s_state == ST_RUNNING || !s_store.data || s_store.frames == 0) {
        return reply(req, "409 Conflict", "{\"ok\":false,\"error\":\"no recording\"}");
    }
    int pair = query_int(req, "pair", 12);
    uint32_t ch = pair == 12 ? 0 : pair == 34 ? 2 : pair == 56 ? 4 : pair == 78 ? 6 : 99;
    if (ch + 1 >= s_nch || s_sel_active) {
        return reply(req, "400 Bad Request", "{\"ok\":false,\"error\":\"pair must be 12, 34, 56 or 78\"}");
    }
    enum { CHUNK = 2048 };
    uint8_t *buf = malloc(CHUNK * 8);
    if (!buf) {
        return reply(req, "500 Internal Server Error", "{\"ok\":false}");
    }
    httpd_resp_set_type(req, "audio/wav");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    uint8_t hdr[44];
    audcap_wav_header(hdr, 2, RATE, 32, s_store.frames * 8);
    esp_err_t e = httpd_resp_send_chunk(req, (const char *)hdr, sizeof(hdr));
    for (uint32_t i = 0; e == ESP_OK && i < s_store.frames; i += CHUNK) {
        uint32_t m = s_store.frames - i < CHUNK ? s_store.frames - i : CHUNK;
        audcap_pair_chunk(buf, s_store.data, i, m, s_rec.nch, ch, DECODE_ALIGN);
        e = httpd_resp_send_chunk(req, (const char *)buf, m * 8);
    }
    if (e == ESP_OK) {
        e = httpd_resp_send_chunk(req, NULL, 0);
    }
    free(buf);
    return e;
}

#endif /* CONFIG_TONERELAY_AUDIO_TEST */

/* -- the app's interface: docs/audio-capture-protocol.md ------------------------------------- */

static bool have_clip(void)
{
    return s_store.data && s_store.frames > 0 && s_state != ST_RUNNING;
}

static esp_err_t api_record(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    int secs = query_int(req, "seconds", DEF_SECONDS);
    if (secs < 1 || secs > MAX_SECONDS) {
        return err_reply(req, "400 Bad Request", "bad_request", "seconds must be 1 to 10");
    }
    char q[128], sig[16] = "none", lv[16] = "", chs[12] = "", lvl[4] = "1";
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "signal", sig, sizeof(sig));
        httpd_query_key_value(q, "level_db", lv, sizeof(lv));
        httpd_query_key_value(q, "channels", chs, sizeof(chs));
        httpd_query_key_value(q, "levels", lvl, sizeof(lvl));
    }
    /* revision 3: `channels=1256` keeps only those channels (less memory and work, the same bytes for the ones asked for); `levels=0` leaves out the
     * Box's own measurement over the whole clip. Both are left out by an older app, which gets everything as before. */
    uint32_t want = 0xFF;
    if (chs[0]) {
        want = audcap_channel_mask(chs);
        if (want == 0) {
            return err_reply(req, "400 Bad Request", "bad_request", "channels must be digits 1 to 8, for example 1256");
        }
    }
    bool sweep = strcmp(sig, "sweep") == 0;
    if (!sweep && strcmp(sig, "none") != 0) {
        return err_reply(req, "400 Bad Request", "bad_request", "signal must be none or sweep");
    }
    double db = -34.0;
    if (lv[0]) {
        char *end;
        db = strtod(lv, &end);
        if (end == lv || !(db == db) || db < SIG_MIN_DB) {
            return err_reply(req, "400 Bad Request", "bad_request", "level_db must be a number from -90 up (it is limited to -24)");
        }
    }
    if (sweep && secs < SIG_MIN_SECONDS) {
        return err_reply(req, "400 Bad Request", "bad_request", "a sweep needs seconds of at least 6");
    }
    if (s_state == ST_RUNNING || s_probe_busy) {
        return err_reply(req, "409 Conflict", "busy", s_probe_busy ? "the editing channel is being checked, try again in a few seconds"
                                                                : "a recording is running"); /* its signal settings stay as they are */
    }
    s_ctl_enabled = query_int(req, "drain", 1) != 0; /* diagnostic: drain=0 reproduces the stuck editing channel */
    s_want_mask = want;
    s_want_levels = lvl[0] != '0';
    s_sig_on = sweep;
    s_sig_db = db > SIG_MAX_DB ? SIG_MAX_DB : db;
    const char *code, *msg;
    const char *st = begin((uint32_t)secs, true, 0, true, 0, false, &code, &msg); /* the start-up order that works on the HX Stomp */
    if (st) {
        return err_reply(req, st, code, msg);
    }
    char out[120], lvs[16];
    fmt_db(lvs, sizeof(lvs), s_sig_db);
    if (sweep) {
        snprintf(out, sizeof(out), "{\"ok\":true,\"id\":%lu,\"seconds\":%d,\"signal\":{\"kind\":\"sweep\",\"level_db\":%s}}",
                 (unsigned long)s_id, secs, lvs);
    } else {
        snprintf(out, sizeof(out), "{\"ok\":true,\"id\":%lu,\"seconds\":%d}", (unsigned long)s_id, secs);
    }
    return reply(req, "200 OK", out);
}

/* ---- editing-channel probe -------------------------------------------------------------------------------------------------------
 * One opening handshake on the editing channel, the same bytes ToneStrand sends first (core/src/session/transport.rs open_service: a HELLO
 * on the control channel, flag 0x28), then ToneStrand's closing message, then the interface is released again. It shows whether the pedal's
 * editing channel answers at all, without a client. It writes nothing to the pedal. It never runs while a client or a recording has the
 * pedal; a client that connects during the second or so it takes is refused with "box_session_open" and the app asks again. */
static audcap_probe_t s_probe;

static int probe_json(char *out, size_t cap, bool leading_comma)
{
    return audcap_probe_json(out, cap, &s_probe, leading_comma);
}

/* frame: u24 length 12, flags 0x28, to 0x1001, from 0x03ef; channel header seq 0, type HELLO, field 0x21000100; tail 00 10 00 00 */
static const uint8_t PROBE_HELLO[20] = {0x0c, 0x00, 0x00, 0x28, 0x01, 0x10, 0xef, 0x03, 0x00, 0x00, 0x00, 0x02,
                                        0x00, 0x01, 0x00, 0x21, 0x00, 0x10, 0x00, 0x00};

/* Bench frame log: every transfer of the last check, in order (T = sent, R = received, D = drained before sending), with the time in ms since
 * the check began, the length of the transfer and its first 32 bytes in hex. Read it from "tidy"."frames" (GET /api/audio/status). */
#if CONFIG_TONERELAY_AUDIO_TEST
#define FLOG_N 40
#else
#define FLOG_N 16 /* a release keeps the last check short: the drained transfers are only counted */
#endif
static struct {
    char dir;
    uint32_t ms;
    uint16_t len;
    uint8_t b[32];
} s_flog[FLOG_N];
static int s_flog_n;
static int64_t s_flog_t0;
static uint32_t s_flog_lost;
static volatile bool s_probe_abort; /* a client is waiting: stop waiting for the pedal, send what is left and let go */
static bool s_real_answer; /* a received frame came from the control channel 0x1001 (a true handshake answer) */

static uint32_t s_dr_n, s_dr_bytes;
#if CONFIG_TONERELAY_AUDIO_TEST
static struct {
    char dir;
    uint32_t ms;
    uint16_t len;
    uint8_t b[32];
} s_fail_flog[40];
static int s_fail_n;
static uint32_t s_fail_at_s, s_fail_dr;
static bool s_fail_aborted;
#endif /* drained transfers (not listed one by one) */
static uint32_t s_dr_src[3];        /* ... by sender: 0x1001, 0x1002, 0x1080 */
static uint8_t s_dr_last[32];
static uint16_t s_dr_last_len;

static void flog(char dir, const uint8_t *d, size_t len)
{
    if (dir == 'D') {
        s_dr_n++;
        s_dr_bytes += (uint32_t)len;
        for (size_t at = 0; at + 8 <= len;) {
            uint32_t fl = d[at] | (d[at + 1] << 8) | (d[at + 2] << 16);
            uint16_t src = (uint16_t)(d[at + 6] | (d[at + 7] << 8));
            s_dr_src[src == 0x1001 ? 0 : src == 0x1002 ? 1 : 2]++;
            at += (8 + fl + 3) & ~3u;
        }
        s_dr_last_len = (uint16_t)len;
        memcpy(s_dr_last, d, len < 32 ? len : 32);
        if (s_dr_n > 2) {
            return;
        }
    }
    if (s_flog_n >= FLOG_N) {
        s_flog_lost++;
        return;
    }
    s_flog[s_flog_n].dir = dir;
    s_flog[s_flog_n].ms = (uint32_t)((esp_timer_get_time() - s_flog_t0) / 1000);
    s_flog[s_flog_n].len = (uint16_t)len;
    memcpy(s_flog[s_flog_n].b, d, len < 32 ? len : 32);
    s_flog_n++;
    if (dir == 'R') {
        for (size_t at = 0; at + 8 <= len;) { /* frame sources: u24 length, flags, dst, src */
            uint32_t fl = d[at] | (d[at + 1] << 8) | (d[at + 2] << 16);
            if ((d[at + 6] | (d[at + 7] << 8)) == 0x1001) {
                s_real_answer = true;
            }
            at += (8 + fl + 3) & ~3u;
        }
    }
}

/* Reads and logs whatever arrives for at most max_ms (a pedal with a live session never goes quiet, so a gap alone must not end it). */
static void fdrain(char dir, uint32_t max_ms, uint32_t gap_ms)
{
    uint8_t b[512];
    size_t n = 0;
    int64_t end = esp_timer_get_time() + (int64_t)max_ms * 1000;
    while (!s_probe_abort && esp_timer_get_time() < end && helix_usb_recv(b, sizeof(b), &n, gap_ms) == 0 && n > 0) {
        flog(dir, b, n);
    }
}

static int ftx(const uint8_t *d, size_t len, uint32_t to)
{
    flog('T', d, len);
    return helix_usb_send(d, len, to);
}

/* ToneStrand's close of a service on one channel (sequence 2, type HELLO, nothing acknowledged): length 8, flags 0x18. c: 0 control, 1 events, 2 data. */
static void close_chan(int c)
{
    static const uint16_t dv[3] = {0x1001, 0x1002, 0x1080};
    static const uint16_t hs[3] = {0x03ef, 0x03f0, 0x03ed};
    uint8_t cl[16] = {0x08, 0x00, 0x00, 0x18, (uint8_t)dv[c], (uint8_t)(dv[c] >> 8), (uint8_t)hs[c], (uint8_t)(hs[c] >> 8),
                      0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00};
    ftx(cl, sizeof(cl), 300);
}

static volatile bool s_boot_close = false; /* the start-up check closes all three channels before its first handshake (POST /api/audio/tidy?boot=0|1) */
static struct {
    uint32_t done;     /* start-up checks that sent the closes first */
    uint32_t answered; /* ... whose handshake was answered afterwards */
} s_boot_st;
static struct {
    uint32_t calls;    /* restarts the Box started itself that closed the session first */
    uint32_t ran;      /* ... whose check ran */
    uint32_t dropped;  /* ... that had to drop a connected client first */
    uint32_t at_s;
    uint32_t took_ms;
} s_rst_st;
/* The restart-close result survives the restart it prepares (RTC memory, not cleared by esp_restart), and is shown once, after boot, as restart_close_prev. */
#define RST_MAGIC 0x52535432u
static RTC_NOINIT_ATTR uint32_t s_rst_magic;
static RTC_NOINIT_ATTR uint32_t s_rst_rtc[7]; /* ran, dropped, took_ms, refused_during, answered, closed */
static bool s_rst_prev_have;
static uint32_t s_rst_prev[7];
static volatile bool s_rst_close = true; /* close the session before a restart the Box starts itself (POST /api/audio/tidy?restart_close=0|1). Off: B (RESET connected) worked, C (this close, then restart) did not. */
/* The switches (boot, restart_close, on) survive a software restart, so a test can set them and restart. A power-on or a RESET press clears them to the defaults. */
#define SW_MAGIC 0x53575431u
static RTC_NOINIT_ATTR uint32_t s_sw_magic;
static RTC_NOINIT_ATTR uint32_t s_sw[4]; /* tidy, tidy_full, boot_close, restart_close */
static void sw_save(void);
static volatile uint32_t s_rst_wait_ms = 3000; /* after the close, before esp_restart: time for the pedal to finish tearing the session down (POST /api/audio/tidy?restart_wait=ms) */
static volatile bool s_tidy_hold; /* a restart is closing the session: the tidy of the client that was dropped stays out of it */

/* Sends the handshake once and waits for any answer. */
static bool probe_hello(int wait_ms, uint32_t *ms, uint32_t *bytes, char *head)
{
    uint8_t buf[512];
    size_t n = 0;
    int64_t t0 = esp_timer_get_time();
    if (ftx(PROBE_HELLO, sizeof(PROBE_HELLO), 500) != 0) {
        return false;
    }
    int64_t end = t0 + (int64_t)wait_ms * 1000;
    while (!s_probe_abort && esp_timer_get_time() < end) {
        int left = (int)((end - esp_timer_get_time()) / 1000);
        if (left < 1) {
            break;
        }
        if (helix_usb_recv(buf, sizeof(buf), &n, (uint32_t)left) == 0 && n > 0) {
            flog('R', buf, n);
            *ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
            *bytes = (uint32_t)n;
            for (size_t i = 0; i < n && i < 24; i++) {
                snprintf(head + i * 2, 3, "%02x", buf[i]);
            }
            return true;
        }
    }
    return false;
}

static void probe_stage(const char *name, bool ok)
{
    audcap_probe_stage(&s_probe, name, ok);
}

/* recover=true: when the plain handshake is not answered, tries in turn (each followed by another handshake) a resend of the handshake, a
 * SET_INTERFACE of the editing interface (it resets the endpoints' data toggles), CLEAR_FEATURE ENDPOINT_HALT on both endpoints, and the
 * closing message on all three channels. The stage that gets an answer is in `stages`. Nothing here writes to the pedal's presets. */
/* When the pedal last had our session traffic (a client's session ended, or a check closed channels), in ms, never 0. A new client waits
 * until SETTLE_MS after it: a handshake sent while the pedal is still tearing the old session down gets no answer (it answers again by itself
 * after about 10 s). */
#define SETTLE_MS 1000 /* after the end of the check that closed the old session */
#define YIELD_TOTAL_MS 4000 /* the most a new client is held: the app's hello read timeout is 5 s */
#define TIDY_DELAY_MS 100 /* from the client leaving to the start of the check */
static volatile uint32_t s_last_traffic_ms;
static volatile bool s_tidy_pending; /* a client left and its check has not finished (or been skipped) yet */
static void mark_traffic(void)
{
    s_last_traffic_ms = (uint32_t)(esp_timer_get_time() / 1000) | 1u;
}
static volatile bool s_tidy_full = true; /* tidy?on=2: the tidy also closes the events and data channels */
static const char *s_probe_skip = ""; /* why the last run_probe refused to run (read by the tidy status) */

static int run_probe(bool boot, bool recover)
{
    if (s_probe_busy || s_state == ST_RUNNING || helix_usb_claimed() || !helix_usb_present()) {
        s_probe_skip = s_probe_busy ? "another_check_running" : s_state == ST_RUNNING ? "recording" : helix_usb_claimed() ? "a_client_has_the_pedal" : "pedal_not_present";
        return -1;
    }
    s_probe_skip = "";
    s_probe_abort = false;
    s_probe_busy = true;
    s_probe.stages[0] = 0;
    uint16_t pid = 0;
    int rc = helix_usb_open(&pid);
    bool ok = false, closed = false;
    uint32_t ms = 0, bytes = 0;
    char head[49] = "";
    if (rc == 0) {
        /* ToneStrand's close_service after a handshake (sequence 2, type HELLO, nothing acknowledged): length 8, flags 0x18 */
        uint8_t bye[16] = {0x08, 0x00, 0x00, 0x18, 0x01, 0x10, 0xef, 0x03, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00};
        uint8_t buf[512];
        size_t n = 0;
        s_flog_n = 0;
        s_flog_lost = 0;
        s_real_answer = false;
        s_flog_t0 = esp_timer_get_time();
        s_dr_n = s_dr_bytes = 0;
        s_dr_src[0] = s_dr_src[1] = s_dr_src[2] = 0;
        s_dr_last_len = 0;
        /* what the pedal still sends from an earlier session: at most 600 ms, so a session that never goes quiet cannot hold the check */
        while (!s_probe_abort && esp_timer_get_time() - s_flog_t0 < 600000 && helix_usb_recv(buf, sizeof(buf), &n, 100) == 0 && n > 0) {
            flog('D', buf, n);
        }
        bool bclosed = false;
        if (boot && s_boot_close) { /* a session of an earlier run may still be live on the pedal: close its three channels first */
            for (int c = 2; c >= 0 && !s_probe_abort; c--) {
                close_chan(c);
                fdrain('R', 150, 50);
            }
            bclosed = true;
            s_boot_st.done++;
            probe_stage("bootclose", true);
        }
        ok = probe_hello(1500, &ms, &bytes, head);
        if (bclosed && ok) {
            s_boot_st.answered++;
        }
        probe_stage("hello", ok);
        if (!ok && recover) {
            for (int i = 0; i < 2 && !ok; i++) {
                ok = probe_hello(700, &ms, &bytes, head);
                probe_stage("resend", ok);
            }
            if (!ok) {
                int st = helix_usb_control(USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD | USB_BM_REQUEST_TYPE_RECIP_INTERFACE,
                                           USB_B_REQUEST_SET_INTERFACE, 0, 0);
                char nm[16];
                snprintf(nm, sizeof(nm), "setif%d", st);
                ok = probe_hello(900, &ms, &bytes, head);
                probe_stage(nm, ok);
            }
            if (!ok) {
                helix_usb_clear_endpoints();
                ok = probe_hello(900, &ms, &bytes, head);
                probe_stage("clearhalt", ok);
            }
            if (!ok) { /* unconfigure and configure again: the pedal drops all its endpoint state, as after a replug of the data lines */
                const uint8_t dev_out = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD | USB_BM_REQUEST_TYPE_RECIP_DEVICE;
                int s0 = helix_usb_control(dev_out, USB_B_REQUEST_SET_CONFIGURATION, 0, 0);
                vTaskDelay(pdMS_TO_TICKS(100));
                int s1 = helix_usb_control(dev_out, USB_B_REQUEST_SET_CONFIGURATION, 1, 0);
                vTaskDelay(pdMS_TO_TICKS(100));
                helix_usb_clear_endpoints();
                ok = probe_hello(1200, &ms, &bytes, head);
                char nm[24];
                snprintf(nm, sizeof(nm), "config%d%d", s0 == 0, s1 == 0);
                probe_stage(nm, ok);
            }
#if CONFIG_TONERELAY_AUDIO_TEST /* bench only: see the PR */
            if (!ok) { /* a frame cut in half by the restart would swallow the next bytes as its rest: 9 KB of zeros (padding, never a frame) flush it */
                static const uint8_t zeros[512];
                for (int z = 0; z < 18; z++) {
                    ftx(zeros, sizeof(zeros), 200);
                }
                fdrain('R', 300, 100);
                ok = probe_hello(1200, &ms, &bytes, head);
                probe_stage("flush", ok);
            }
#endif
            if (!ok) {
                static const uint16_t dev[3] = {0x1001, 0x1002, 0x1080};
                static const uint16_t host[3] = {0x03ef, 0x03f0, 0x03ed};
                for (int c = 0; c < 3; c++) {
                    for (int sq = 0; sq < 4; sq += 2) {
                        uint8_t cl[16] = {0x08, 0x00, 0x00, 0x18, (uint8_t)dev[c], (uint8_t)(dev[c] >> 8), (uint8_t)host[c], (uint8_t)(host[c] >> 8),
                                          0x00, (uint8_t)sq, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00};
                        ftx(cl, sizeof(cl), 300);
                        vTaskDelay(pdMS_TO_TICKS(50));
                    }
                }
                fdrain('R', 300, 100);
                ok = probe_hello(1200, &ms, &bytes, head);
                probe_stage("closeall", ok);
            }
        }
        if (ok || s_probe_abort) {
            fdrain('D', 300, 100); /* anything else it sent first */
            if (ftx(bye, sizeof(bye), 500) == 0 && helix_usb_recv(buf, sizeof(buf), &n, s_probe_abort ? 40 : 500) == 0 && n > 0) {
                flog('R', buf, n);
                closed = true;
            }
            if (s_tidy_full && !boot) { /* also close the events and data channels, which ToneStrand opened too */
                static const uint16_t dv[2] = {0x1002, 0x1080};
                static const uint16_t hs[2] = {0x03f0, 0x03ed};
                for (int c = 0; c < 2; c++) {
                    uint8_t cl[16] = {0x08, 0x00, 0x00, 0x18, (uint8_t)dv[c], (uint8_t)(dv[c] >> 8), (uint8_t)hs[c], (uint8_t)(hs[c] >> 8),
                                      0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00};
                    ftx(cl, sizeof(cl), 300);
                    fdrain('R', 250, 150);
                }
            }
        }
        helix_usb_close();
    }
    s_probe.runs++;
    if (ok) {
        s_probe.answered++;
    }
    s_probe.have = true;
    s_probe.answered_last = ok;
    s_probe.closed_last = closed;
    s_probe.boot_last = boot;
    s_probe.ms = ms;
    s_probe.bytes = bytes;
    s_probe.open_rc = rc;
    s_probe.at_s = (uint32_t)(esp_timer_get_time() / 1000000);
    memcpy(s_probe.head, head, sizeof(s_probe.head));
    ESP_LOGI(TAG, "editing probe%s: open %d, answered %s (%lu ms, %lu bytes), closed %s, stages %s", boot ? " (start-up)" : "", rc, ok ? "yes" : "NO",
             (unsigned long)ms, (unsigned long)bytes, closed ? "yes" : "no", s_probe.stages);
#if CONFIG_TONERELAY_AUDIO_TEST
    if (!ok && rc == 0 && !s_probe_abort) { /* keep the log of the last check that got no answer: the next check overwrites the live one */
        memcpy(s_fail_flog, s_flog, sizeof(s_flog));
        s_fail_n = s_flog_n;
        s_fail_at_s = (uint32_t)(esp_timer_get_time() / 1000000);
        s_fail_dr = s_dr_n;
        s_fail_aborted = s_probe_abort;
    }
#endif
    if (rc == 0) {
        mark_traffic();
    }
    s_probe_busy = false;
    s_probe_abort = false;
    return 0;
}

/* While true the relay does not open the pedal for a client: the start-up check (which closes a session left live by an earlier run) goes first.
 * A client that arrives meanwhile waits in tonerelay_audcap_yield. Cleared when the check has run, or has given up. */
#if CONFIG_TONERELAY_AUDIO_BOOT_PROBE
static volatile bool s_boot_gate = false; /* the start-up close is off by default (see boot_close), so no client waits for it */
#else
static volatile bool s_boot_gate = false;
#endif
static uint32_t s_boot_gate_waits; /* clients that waited for the start-up check */
static uint32_t s_boot_gate_max_ms;

#if CONFIG_TONERELAY_AUDIO_BOOT_PROBE
static void probe_boot_task(void *arg)
{
    (void)arg;
    for (int i = 0; i < 120 && !helix_usb_present(); i++) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    vTaskDelay(pdMS_TO_TICKS(1000)); /* the pedal has just enumerated: a moment to settle, not seconds, before an app can get in first */
    for (int tries = 0; tries < 5; tries++) {
        if (run_probe(true, false) == 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    s_boot_gate = false;
    vTaskDelete(NULL);
}

#endif /* CONFIG_TONERELAY_AUDIO_BOOT_PROBE */

/* Called before a restart the Box starts itself (update, factory reset, this bench restart): drops a connected client, then runs the same
 * check as the tidy (handshake, closes of all three channels), so the old session is not left live on the pedal. Takes up to about 3 s. */
static void restart_deadline_cb(void *arg)
{
    (void)arg;
    esp_restart(); /* the close hung: the restart still happens */
}

bool tonerelay_audcap_busy(void)
{
    return s_state == ST_RUNNING || s_probe_busy;
}

void tonerelay_audcap_prepare_restart(void)
{
    int64_t t0 = esp_timer_get_time();
    s_rst_st.calls++;
    memset(s_rst_rtc, 0, sizeof(s_rst_rtc));
    s_rst_rtc[6] = 1; /* stage reached: 1 started, 2 clients refused, 3 client dropped, 4 check done, 5 waited (a restart that shows less crashed on the way) */
    s_rst_magic = RST_MAGIC;
    /* Whatever happens below, the chip restarts within 10 s of here. */
    static esp_timer_handle_t deadline;
    const esp_timer_create_args_t dargs = {.callback = restart_deadline_cb, .name = "rst_deadline"};
    if (esp_timer_create(&dargs, &deadline) == ESP_OK) {
        esp_timer_start_once(deadline, 10 * 1000000);
    }
    s_tidy_hold = true;
    tonerelay_relay_refuse_new(true); /* a client that comes back now would open a new session on the pedal just before the restart */
    s_rst_rtc[6] = 2;
    if (!s_rst_close) {
        s_rst_rtc[3] = tonerelay_relay_refused_count();
        s_rst_rtc[6] = 5;
        return;
    }
    uint32_t dropped = 0;
    if (helix_usb_claimed()) {
        dropped = 1;
        tonerelay_relay_drop_client();
        s_rst_rtc[6] = 3;
        s_rst_st.dropped++;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (s_probe_busy) { /* a running tidy: it gives way when asked */
        s_probe_abort = true;
        for (int i = 0; i < 10 && s_probe_busy; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    int prc = run_probe(false, false);
    if (prc == 0) {
        s_rst_st.ran++;
    }
    s_rst_st.at_s = (uint32_t)(esp_timer_get_time() / 1000000);
    s_rst_st.took_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    s_rst_rtc[6] = 4;
    if (prc == 0 && s_rst_wait_ms) { /* the pedal needs a moment to finish tearing the session down before the bus goes down */
        vTaskDelay(pdMS_TO_TICKS(s_rst_wait_ms > 5000 ? 5000 : s_rst_wait_ms));
    }
    s_rst_rtc[6] = 5;
    s_rst_rtc[0] = prc == 0;
    s_rst_rtc[1] = dropped;
    s_rst_rtc[2] = s_rst_st.took_ms;
    s_rst_rtc[3] = tonerelay_relay_refused_count();
    s_rst_rtc[4] = s_probe.answered_last;
    s_rst_rtc[5] = s_probe.closed_last;
    s_rst_magic = RST_MAGIC;
    ESP_LOGI(TAG, "restart: session closed first (check %s, %lu ms)", prc == 0 ? "ran" : "did not run", (unsigned long)s_rst_st.took_ms);
}

#if CONFIG_TONERELAY_AUDIO_TEST
/* Diagnostic (bench): restarts the Box (esp_restart, like a power-on reset of the chip but not of the pedal's 5 V), so a test can restart it without a
 * serial line or an install. Refused while a recording runs. */
static void restart_task(void *arg)
{
    bool orderly = arg != NULL;
    vTaskDelay(pdMS_TO_TICKS(500));
    if (orderly) {
        /* The USB host's port is switched off (the pedal sees the host go away, as in usb_reset) before the chip restarts. */
        esp_err_t e = usb_host_lib_set_root_port_power(false);
        ESP_LOGW(TAG, "orderly restart: port power off %s, waiting 1.5 s", esp_err_to_name(e));
        vTaskDelay(pdMS_TO_TICKS(1500));
    }
    tonerelay_audcap_prepare_restart();
    esp_restart();
}
#endif /* CONFIG_TONERELAY_AUDIO_TEST */

/* Bench experiment (off until switched on with POST /api/audio/tidy?on=1): about half a second after a client has gone, runs the same
 * check as POST /api/audio/probe, which sends the handshake and, when it is answered, the closing message. ToneStrand ends a session
 * with neither, and a restart after one such session left the pedal not answering, while a restart after a probe was not tried yet. */
static volatile bool s_tidy = true; /* bench builds tidy by default: all three channels are closed after a client leaves */
static struct {
    uint32_t calls;         /* clients that went away (the relay asked) */
    uint32_t calls_off;     /* ... while the tidy was switched off */
    uint32_t started;       /* tidy tasks that began */
    uint32_t ran;           /* ... whose check ran */
    uint32_t skipped;       /* ... whose check refused to run */
    uint32_t last_at_s;     /* uptime of the last start */
    char last[40];          /* "ran" or "skipped: reason" */
    uint32_t last_end_s;    /* uptime when the last check finished */
    uint32_t last_ms;       /* how long the last check took (task start to end) */
    uint32_t max_ms;        /* the longest */
    uint32_t client_waited; /* clients that had to wait for the pedal */
    uint32_t client_wait_max_ms;
    uint32_t gave_up;       /* checks cut short because a client waited too long */
} s_tidy_st;

static void tidy_task(void *arg)
{
    (void)arg;
    s_tidy_st.started++;
    s_tidy_st.last_at_s = (uint32_t)(esp_timer_get_time() / 1000000);
    uint32_t t0 = (uint32_t)(esp_timer_get_time() / 1000);
    vTaskDelay(pdMS_TO_TICKS(TIDY_DELAY_MS));
    if (s_tidy_hold) {
        s_tidy_st.skipped++;
        snprintf(s_tidy_st.last, sizeof(s_tidy_st.last), "skipped: restart closing");
        s_tidy_pending = false;
        vTaskDelete(NULL);
    }
    int rc = run_probe(false, false);
    if (rc == 0) {
        s_tidy_st.ran++;
        snprintf(s_tidy_st.last, sizeof(s_tidy_st.last), "ran");
    } else {
        s_tidy_st.skipped++;
        snprintf(s_tidy_st.last, sizeof(s_tidy_st.last), "skipped: %s", s_probe_skip);
    }
    s_tidy_st.last_end_s = (uint32_t)(esp_timer_get_time() / 1000000);
    s_tidy_st.last_ms = (uint32_t)(esp_timer_get_time() / 1000) - t0;
    if (s_tidy_st.last_ms > s_tidy_st.max_ms) {
        s_tidy_st.max_ms = s_tidy_st.last_ms;
    }
    ESP_LOGI(TAG, "tidy after the session: %s, %lu ms", s_tidy_st.last, (unsigned long)s_tidy_st.last_ms);
    s_tidy_pending = false;
    vTaskDelete(NULL);
}

/* relay.c, before it opens the pedal for a client: a running check stops waiting for the pedal, sends what is left and lets go, so the
 * client is not refused. Waits up to max_ms for that. Returns true when the pedal is free. */
bool tonerelay_audcap_yield(uint32_t max_ms)
{
#if CONFIG_TONERELAY_AUDIO_TEST
    if (s_boot_gate && helix_usb_present()) { /* the start-up check has not run yet: the client waits for it (up to 8 s) */
        int64_t g0 = esp_timer_get_time();
        s_boot_gate_waits++;
        for (int i = 0; i < 800 && s_boot_gate && helix_usb_present(); i++) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        uint32_t w = (uint32_t)((esp_timer_get_time() - g0) / 1000);
        if (w > s_boot_gate_max_ms) {
            s_boot_gate_max_ms = w;
        }
    }
#endif
    /* The check that closes the old session is allowed to finish: the pedal needs that close before a new session (after a write the new
     * handshake got no answer when the check was cut short, or never ran). The client waits for it, then for a short settle, and at most
     * YIELD_TOTAL_MS (the app's hello read timeout is 5 s). Only when that runs out is the check stopped. */
    uint32_t t0 = (uint32_t)(esp_timer_get_time() / 1000);
    for (;;) {
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        audcap_gate_t g = audcap_gate_step(now, t0, s_probe_busy || s_tidy_pending, s_last_traffic_ms, SETTLE_MS, YIELD_TOTAL_MS);
        if (g == AUDCAP_GATE_GO) {
            break;
        }
        if (g == AUDCAP_GATE_GIVE_UP) {
            s_probe_abort = true; /* too slow for the client: cut the check short */
            s_tidy_st.gave_up++;
            ESP_LOGW(TAG, "check still running after %d ms: cut short for the new client", YIELD_TOTAL_MS);
            for (int w = 0; w < 500 && s_probe_busy; w += 10) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    uint32_t waited = (uint32_t)(esp_timer_get_time() / 1000) - t0;
    if (waited > 40) {
        ESP_LOGI(TAG, "new client waited %lu ms for the pedal", (unsigned long)waited);
        s_tidy_st.client_waited++;
        if (waited > s_tidy_st.client_wait_max_ms) {
            s_tidy_st.client_wait_max_ms = waited;
        }
    }
    return !s_probe_busy;
}

void tonerelay_audcap_session_ended(void)
{
    mark_traffic();
    s_tidy_st.calls++;
    if (!s_tidy) {
        s_tidy_st.calls_off++;
        return;
    }
    s_tidy_pending = true;
    if (xTaskCreate(tidy_task, "audtidy", 6144, NULL, 4, NULL) != pdPASS) {
        snprintf(s_tidy_st.last, sizeof(s_tidy_st.last), "no task (memory)");
        s_tidy_pending = false;
    }
}

#if CONFIG_TONERELAY_AUDIO_TEST
/* "tidy":{...} for /api/audio/status and the tidy switch: the result of the last tidy is also in editing_probe.last (boot false, at_s). */
static int tidy_json(char *out, size_t cap, bool leading_comma)
{
    char rcp[170] = "null";
    if (s_rst_prev_have) {
        snprintf(rcp, sizeof(rcp), "{\"check_ran\":%lu,\"dropped_client\":%lu,\"took_ms\":%lu,\"clients_refused\":%lu,\"answered\":%lu,\"closed\":%lu,\"stage\":%lu}",
                 (unsigned long)s_rst_prev[0], (unsigned long)s_rst_prev[1], (unsigned long)s_rst_prev[2], (unsigned long)s_rst_prev[3],
                 (unsigned long)s_rst_prev[4], (unsigned long)s_rst_prev[5], (unsigned long)s_rst_prev[6]);
    }
    int n = snprintf(out, cap,
                     "%s\"tidy\":{\"on\":%s,\"full\":%s,\"clients_gone\":%lu,\"while_off\":%lu,\"started\":%lu,\"ran\":%lu,\"skipped\":%lu,"
                     "\"last\":\"%s\",\"last_started_s\":%lu,\"last_finished_s\":%lu,\"reset_reason\":%d,\"boot_close\":{\"on\":%s,\"done\":%lu,\"answered_after\":%lu,\"gate_open\":%s,\"clients_waited\":%lu,\"longest_wait_ms\":%lu},\"restart_close\":{\"on\":%s,\"wait_ms\":%lu,\"calls\":%lu,\"ran\":%lu,\"dropped_client\":%lu,\"at_s\":%lu,\"took_ms\":%lu},\"restart_close_prev\":%s,\"real_answer\":%s,\"frames_lost\":%lu,\"drained\":{\"n\":%lu,\"bytes\":%lu,\"from_1001\":%lu,\"from_1002\":%lu,\"from_1080\":%lu,\"last\":\"",
                     leading_comma ? "," : "", s_tidy ? "true" : "false", s_tidy_full ? "true" : "false", (unsigned long)s_tidy_st.calls,
                     (unsigned long)s_tidy_st.calls_off, (unsigned long)s_tidy_st.started, (unsigned long)s_tidy_st.ran,
                     (unsigned long)s_tidy_st.skipped, s_tidy_st.last, (unsigned long)s_tidy_st.last_at_s, (unsigned long)s_tidy_st.last_end_s,
                     (int)esp_reset_reason(), s_boot_close ? "true" : "false", (unsigned long)s_boot_st.done, (unsigned long)s_boot_st.answered, s_boot_gate ? "false" : "true", (unsigned long)s_boot_gate_waits, (unsigned long)s_boot_gate_max_ms, s_rst_close ? "true" : "false", (unsigned long)s_rst_wait_ms, (unsigned long)s_rst_st.calls,
                     (unsigned long)s_rst_st.ran, (unsigned long)s_rst_st.dropped, (unsigned long)s_rst_st.at_s, (unsigned long)s_rst_st.took_ms,
                     rcp, s_real_answer ? "true" : "false", (unsigned long)s_flog_lost, (unsigned long)s_dr_n, (unsigned long)s_dr_bytes,
                     (unsigned long)s_dr_src[0], (unsigned long)s_dr_src[1], (unsigned long)s_dr_src[2]);
    for (int k = 0; k < 32 && k < s_dr_last_len; k++) {
        n += snprintf(out + n, cap - n, "%02x", s_dr_last[k]);
    }
    n += snprintf(out + n, cap - n, "\"},\"frames\":[");
    for (int i = 0; i < s_flog_n && (size_t)n + 110 < cap; i++) {
        n += snprintf(out + n, cap - n, "%s\"%c +%lums len %u ", i ? "," : "", s_flog[i].dir, (unsigned long)s_flog[i].ms, s_flog[i].len);
        for (int k = 0; k < 32 && k < s_flog[i].len; k++) {
            n += snprintf(out + n, cap - n, "%02x", s_flog[i].b[k]);
        }
        n += snprintf(out + n, cap - n, "\"");
    }
    n += snprintf(out + n, cap - n, "],\"unanswered\":{\"at_s\":%lu,\"drained\":%lu,\"cut_short\":%s,\"frames\":[", (unsigned long)s_fail_at_s,
                  (unsigned long)s_fail_dr, s_fail_aborted ? "true" : "false");
    for (int i = 0; i < s_fail_n && (size_t)n + 110 < cap; i++) {
        n += snprintf(out + n, cap - n, "%s\"%c +%lums len %u ", i ? "," : "", s_fail_flog[i].dir, (unsigned long)s_fail_flog[i].ms, s_fail_flog[i].len);
        for (int k = 0; k < 32 && k < s_fail_flog[i].len; k++) {
            n += snprintf(out + n, cap - n, "%02x", s_fail_flog[i].b[k]);
        }
        n += snprintf(out + n, cap - n, "\"");
    }
    return n + snprintf(out + n, cap - n, "]}}");
}

static void sw_save(void)
{
    s_sw[0] = s_tidy;
    s_sw[1] = s_tidy_full;
    s_sw[2] = s_boot_close;
    s_sw[3] = s_rst_close;
    s_sw_magic = SW_MAGIC;
}

static esp_err_t api_tidy(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    char q[40], on[4] = "", bo[4] = "";
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "on", on, sizeof(on)) == ESP_OK) {
            s_tidy = on[0] == '1' || on[0] == '2';
            s_tidy_full = on[0] == '2';
        }
        char rc[4] = "";
        if (httpd_query_key_value(q, "restart_close", rc, sizeof(rc)) == ESP_OK) {
            s_rst_close = rc[0] == '1';
        }
        char rw[8] = "";
        if (httpd_query_key_value(q, "restart_wait", rw, sizeof(rw)) == ESP_OK) {
            s_rst_wait_ms = (uint32_t)atoi(rw);
        }
        if (httpd_query_key_value(q, "boot", bo, sizeof(bo)) == ESP_OK) {
            s_boot_close = bo[0] != '0';
        }
    }
    sw_save();
    char *out = heap_caps_malloc(10240, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); /* not internal RAM: a poll must not dent the heap minimum */
    if (!out) {
        out = malloc(10240);
    }
    if (!out) {
        return err_reply(req, "500 Internal Server Error", "memory", "no memory");
    }
    int n = snprintf(out, 10240, "{\"ok\":true,");
    n += tidy_json(out + n, 10240 - n, false);
    snprintf(out + n, 10240 - n, "}");
    esp_err_t r = reply(req, "200 OK", out);
    free(out);
    return r;
}

static esp_err_t api_restart(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    if (s_state == ST_RUNNING || s_probe_busy) {
        return err_reply(req, "409 Conflict", "busy", "a recording or a check is running");
    }
    char q[24], orderly[4] = "";
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "orderly", orderly, sizeof(orderly));
    }
    esp_err_t e = reply(req, "200 OK", "{\"ok\":true,\"restarting\":true}");
    xTaskCreate(restart_task, "audrestart", 8192, orderly[0] == '1' ? (void *)1 : NULL, 5, NULL);
    return e;
}

#else
/* Release: a short "tidy" object for support. The check's own result is in editing_probe (boot false). */
static int tidy_json(char *out, size_t cap, bool leading_comma)
{
    return snprintf(out, cap, "%s\"tidy\":{\"clients_gone\":%lu,\"ran\":%lu,\"skipped\":%lu,\"last\":\"%s\",\"last_ms\":%lu,\"max_ms\":%lu,\"client_waited\":%lu,\"client_wait_max_ms\":%lu,\"gave_up\":%lu,\"restart_closes\":%lu}", leading_comma ? "," : "",
                    (unsigned long)s_tidy_st.calls, (unsigned long)s_tidy_st.ran, (unsigned long)s_tidy_st.skipped, s_tidy_st.last,
                    (unsigned long)s_tidy_st.last_ms, (unsigned long)s_tidy_st.max_ms, (unsigned long)s_tidy_st.client_waited,
                    (unsigned long)s_tidy_st.client_wait_max_ms, (unsigned long)s_tidy_st.gave_up, (unsigned long)s_rst_st.ran);
}
#endif /* CONFIG_TONERELAY_AUDIO_TEST */

static esp_err_t api_probe(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    char q[40], rec[4] = "0";
#if CONFIG_TONERELAY_AUDIO_TEST /* the recovery steps are for the bench: a release only checks */
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "recover", rec, sizeof(rec));
    }
#else
    (void)q;
#endif
    if (run_probe(false, rec[0] == '1') != 0) {
        return err_reply(req, "409 Conflict", "busy", "a client, a recording or another check has the pedal, or the pedal is not there");
    }
    char out[440];
    int n = snprintf(out, sizeof(out), "{\"ok\":true,");
    n += probe_json(out + n, sizeof(out) - n, false);
    snprintf(out + n, sizeof(out) - n, "}");
    return reply(req, "200 OK", out);
}

static esp_err_t api_status(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    state_t st = s_state;
    bool partial_error = st == ST_DONE && s_code[0];
    const char *state = st == ST_RUNNING ? "recording" : st == ST_ERROR || partial_error ? "error" : st == ST_DONE ? "ready" : "idle";
    if (st == ST_DONE && !s_store.data) {
        state = "idle";
    }
    char *b = heap_caps_malloc(12288, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); /* PSRAM: the buffers below 16 KB would otherwise come from internal RAM */
    if (!b) {
        b = malloc(12288);
    }
    if (!b) {
        return err_reply(req, "500 Internal Server Error", "no_memory", "out of memory");
    }
    uint32_t frames = (st == ST_RUNNING) ? (uint32_t)s_stats.frames : s_store.data ? s_store.frames : 0;
    char chlist[96];
    int n = snprintf(b, 12288,
                     "{\"ok\":true,\"version\":1,\"state\":\"%s\",\"id\":%lu,\"seconds\":%lu,\"rate\":%d,\"format\":\"s24le\","
                     "\"frames\":%lu,%s",
                     state, (unsigned long)s_id, (unsigned long)s_seconds, RATE, (unsigned long)frames, stored_json(chlist, sizeof(chlist)));
    if ((st == ST_DONE || st == ST_ERROR) && s_ran && s_store.data && s_store.frames > 0) {
        const audcap_stats_t *a = &s_stats;
        uint32_t audio_ms = (uint32_t)(a->frames * 1000 / RATE);
        n += snprintf(b + n, 12288 - n,
                      ",\"quality\":{\"setup_ms\":%lu,\"stop_ms\":%lu,\"levels_ms\":%lu,\"audio_ms\":%lu,\"wall_ms\":%lu,\"missing_ms\":%ld,\"dropouts\":%lu,\"longest_dropout_us\":%lu,"
                      "\"editing_session_open\":%s,\"edit_channel_read\":%s,\"edit_channel_bytes\":%lu},\"levels\":[",
                      (unsigned long)s_setup_ms, (unsigned long)s_stop_ms, (unsigned long)s_levels_ms,
                      (unsigned long)audio_ms, (unsigned long)s_wall_ms, (long)s_wall_ms - (long)audio_ms, (unsigned long)a->gap_events,
                      (unsigned long)a->max_gap_run * 125UL, s_edit_open ? "true" : "false", s_ctl_drain ? "true" : "false", (unsigned long)s_ctl_bytes);
        for (uint32_t c = 0; c < s_nlv; c++) {
            char pk[16], rm[16];
            fmt_db(pk, sizeof(pk), s_lv[c].peak_db);
            fmt_db(rm, sizeof(rm), s_lv[c].rms_db);
            n += snprintf(b + n, 12288 - n, "%s{\"channel\":%lu,\"peak_db\":%s,\"rms_db\":%s,\"clipped\":%lu}", c ? "," : "",
                          (unsigned long)(s_sel_active ? s_sel[c] + 1 : c + 1), pk, rm, (unsigned long)s_lv[c].clipped);
        }
        n += snprintf(b + n, 12288 - n, "]");
    }
    {
        char lvs[16];
        fmt_db(lvs, sizeof(lvs), s_sig_db);
        if (s_sig_on) {
            n += snprintf(b + n, 12288 - n, ",\"signal\":{\"kind\":\"sweep\",\"level_db\":%s,\"played\":%s,\"muted\":%s}", lvs,
                          s_play_pos > (uint32_t)SIG_LEAD_S * RATE ? "true" : "false", s_sig_muted ? "true" : "false");
        } else {
            n += snprintf(b + n, 12288 - n, ",\"signal\":{\"kind\":\"none\",\"played\":false}");
        }
    }
    n += wifi_json(b + n, 12288 - n);
    n += probe_json(b + n, 12288 - n, true);
    n += tidy_json(b + n, 12288 - n, true);
    if (st == ST_ERROR || partial_error) {
        n += snprintf(b + n, 12288 - n, ",\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}", s_code[0] ? s_code : "usb_failed", s_err);
    } else {
        n += snprintf(b + n, 12288 - n, ",\"error\":null}");
    }
    esp_err_t e = reply(req, "200 OK", b);
    free(b);
    return e;
}

static esp_err_t api_chunk(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    /* While the recording runs, frames already captured can be fetched ("live"); asking beyond them answers 409 not_yet */
    bool live = s_state == ST_RUNNING;
    int id = query_int(req, "id", -1), pair = query_int(req, "pair", 0), offset = query_int(req, "offset", -1);
    int frames = query_int(req, "frames", 2048);
    /* pair 12/34/56/78: stereo (6 bytes a frame); channel 1..8: that one channel alone (3 bytes a frame) */
    bool mono = pair >= 1 && pair <= 8;
    uint32_t ch = mono ? (uint32_t)(pair - 1) : pair == 12 ? 0 : pair == 34 ? 2 : pair == 56 ? 4 : pair == 78 ? 6 : 99;
    if (live ? (!s_store.data || id != (int)s_id) : (!have_clip() || id != (int)s_id)) {
        return err_reply(req, "404 Not Found", "no_such_recording", "no recording with that id");
    }
    __sync_synchronize();
    uint32_t avail = s_store.frames; /* data below this count is final */
    /* The HX Stomp's 24 bits are in the TOP three bytes of each 4-byte slot (the lowest byte holds other bits, so the end-of-clip check
     * reports "mixed"). audcap_sample() takes the top bytes for everything but RIGHT, so a live piece uses LEFT and is byte for byte the
     * same as the same frames fetched after the end; only a pedal that really sent right-justified data (never seen) changes the whole clip. */
    audcap_align_t align = DECODE_ALIGN;
    if (live && (offset < 0 || frames < 1 || (int64_t)offset + frames > (int64_t)avail)) {
        if (offset >= 0 && frames >= 1) {
            return err_reply(req, "409 Conflict", "not_yet", "those frames are not recorded yet; ask again shortly");
        }
    }
    int si = ch < 8 ? stored_idx(ch) : -1; /* where it sits in a stored frame; a stereo pair needs both its channels kept */
    if (si < 0 || (!mono && stored_idx(ch + 1) != si + 1) || offset < 0 || offset > (int)avail || frames < 1 || frames > (int)(MAX_SECONDS * RATE)) {
        return err_reply(req, "400 Bad Request", "bad_request", "pair 12/34/56/78 or channel 1..8 (kept in this recording), offset within the clip, frames 1 to the whole clip");
    }
    uint32_t n = avail - (uint32_t)offset;
    if (n > (uint32_t)frames) {
        n = (uint32_t)frames;
    }
    /* httpd keeps the pointer it is given for a header until the answer is sent, so each value needs a buffer of its own */
    char h_id[16], h_off[16], h_frames[16], h_total[16], h_bytes[16];
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    snprintf(h_id, sizeof(h_id), "%lu", (unsigned long)s_id);
    httpd_resp_set_hdr(req, "X-Audio-Id", h_id);
    snprintf(h_off, sizeof(h_off), "%d", offset);
    httpd_resp_set_hdr(req, "X-Audio-Offset", h_off);
    snprintf(h_frames, sizeof(h_frames), "%lu", (unsigned long)n);
    httpd_resp_set_hdr(req, "X-Audio-Frames", h_frames);
    snprintf(h_total, sizeof(h_total), "%lu", (unsigned long)(live ? (uint32_t)s_seconds * RATE : s_store.frames));
    httpd_resp_set_hdr(req, "X-Audio-Total", h_total);
    snprintf(h_bytes, sizeof(h_bytes), "%lu", (unsigned long)(n * (mono ? 3 : 6)));
    httpd_resp_set_hdr(req, "X-Audio-Bytes", h_bytes);
    httpd_resp_set_hdr(req, "X-Audio-Rate", "48000");
    httpd_resp_set_hdr(req, "X-Audio-Format", "s24le");
    /* sent in blocks of 2048 frames as one chunked answer: a long piece needs no memory for itself */
    /* PSRAM, not the scarce internal heap that the Wi-Fi, USB and editing relay need (min free was 7.6 KB once) */
    uint8_t *buf = heap_caps_malloc(2048 * 6, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        return err_reply(req, "500 Internal Server Error", "no_memory", "out of memory");
    }
    esp_err_t e = ESP_OK;
    for (uint32_t done = 0; done < n && e == ESP_OK;) {
        uint32_t k = n - done > 2048 ? 2048 : n - done;
        const uint32_t stride = s_sel_active ? s_nsel : (uint32_t)s_rec.nch;
        size_t len = k * (mono ? 3 : 6);
        if (mono) {
            audcap_mono_chunk24(buf, s_store.data, (uint32_t)offset + done, k, stride, (uint32_t)si, align);
        } else {
            audcap_pair_chunk24(buf, s_store.data, (uint32_t)offset + done, k, stride, (uint32_t)si, align);
        }
        e = httpd_resp_send_chunk(req, (const char *)buf, (ssize_t)len);
        done += k;
    }
    if (e == ESP_OK) {
        e = httpd_resp_send_chunk(req, NULL, 0);
    }
    heap_caps_free(buf);
    return e;
}

/* POST /api/audio/meter?channels=1256: starts the live level meter (no clip). GET /api/audio/meter?id=N&since=S: the finished 100 ms blocks from
 * number S on. Every authorised request keeps it going; it ends by POST /api/audio/stop, after 6 s without a request, or after 30 minutes. */
static esp_err_t api_meter_start(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    char q[64], chs[12] = "";
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "channels", chs, sizeof(chs));
    }
    uint32_t want = 0xFF;
    if (chs[0] && (want = audcap_channel_mask(chs)) == 0) {
        return err_reply(req, "400 Bad Request", "bad_request", "channels must be digits 1 to 8, for example 1256");
    }
    if (s_state == ST_RUNNING || s_probe_busy) {
        return err_reply(req, "409 Conflict", "busy", s_probe_busy ? "the editing channel is being checked, try again in a few seconds"
                                                                : "a recording or the meter is running");
    }
    s_ctl_enabled = true;
    s_want_mask = want;
    s_want_levels = false;
    s_sig_on = false;
    const char *code, *msg;
    const char *st = begin(METER_MAX_SECONDS, true, 0, true, 0, true, &code, &msg);
    if (st) {
        return err_reply(req, st, code, msg);
    }
    char out[80];
    snprintf(out, sizeof(out), "{\"ok\":true,\"id\":%lu,\"block_ms\":%d}", (unsigned long)s_id, METER_BLOCK_FRAMES * 1000 / RATE);
    return reply(req, "200 OK", out);
}

static esp_err_t api_meter_get(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    int id = query_int(req, "id", -1), since = query_int(req, "since", 0);
    if (!s_meter_on || id != (int)s_id || since < 0) {
        return err_reply(req, "404 Not Found", "no_such_recording", "no meter with that id");
    }
    enum { MAXB = 16 };
    audcap_meter_block_t blk[MAXB];
    uint32_t lost = 0;
    state_t st = s_state;
    uint32_t got = s_state == ST_IDLE || st == ST_RUNNING || st == ST_ERROR ? audcap_meter_read(&s_meter, (uint32_t)since, blk, MAXB, &lost) : 0;
    char *b = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        return err_reply(req, "500 Internal Server Error", "no_memory", "out of memory");
    }
    uint32_t nsel = s_meter.nsel;
    int n = snprintf(b, 4096, "{\"ok\":true,\"id\":%lu,\"running\":%s,\"block_ms\":%d,\"seq\":%lu,\"lost\":%lu,\"channels\":[", (unsigned long)s_id,
                     st == ST_RUNNING ? "true" : "false", METER_BLOCK_FRAMES * 1000 / RATE, (unsigned long)s_meter.done, (unsigned long)lost);
    for (uint32_t k = 0; k < nsel; k++) {
        n += snprintf(b + n, 4096 - n, "%s%u", k ? "," : "", (unsigned)s_meter.sel[k] + 1);
    }
    n += snprintf(b + n, 4096 - n, "],\"blocks\":[");
    for (uint32_t i = 0; i < got; i++) {
        n += snprintf(b + n, 4096 - n, "%s{\"seq\":%lu,\"peak\":[", i ? "," : "", (unsigned long)blk[i].seq);
        for (uint32_t k = 0; k < nsel; k++) {
            double pk, rm;
            char t[16];
            audcap_meter_db(&blk[i], k, &pk, &rm);
            fmt_db(t, sizeof(t), pk);
            n += snprintf(b + n, 4096 - n, "%s%s", k ? "," : "", t);
        }
        n += snprintf(b + n, 4096 - n, "],\"rms\":[");
        for (uint32_t k = 0; k < nsel; k++) {
            double pk, rm;
            char t[16];
            audcap_meter_db(&blk[i], k, &pk, &rm);
            fmt_db(t, sizeof(t), rm);
            n += snprintf(b + n, 4096 - n, "%s%s", k ? "," : "", t);
        }
        n += snprintf(b + n, 4096 - n, "]}");
    }
    if (st == ST_ERROR) {
        n += snprintf(b + n, 4096 - n, "],\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}", s_code[0] ? s_code : "usb_failed", s_err);
    } else {
        n += snprintf(b + n, 4096 - n, "],\"error\":null}");
    }
    esp_err_t e = reply(req, "200 OK", b);
    heap_caps_free(b);
    return e;
}

static esp_err_t api_discard(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    if (s_state == ST_RUNNING) {
        return err_reply(req, "409 Conflict", "busy", "a recording is running");
    }
    if (query_int(req, "id", -1) != (int)s_id || !s_store.data) {
        return err_reply(req, "404 Not Found", "no_such_recording", "no recording with that id");
    }
    heap_caps_free(s_store.data);
    memset(&s_store, 0, sizeof(s_store));
    s_ran = false;
    s_state = ST_IDLE;
    s_code = "";
    s_err[0] = 0;
    return reply(req, "200 OK", "{\"ok\":true}");
}

/* Ends a running recording (and its signal) at once; what was recorded stays, marked "stopped". */
static esp_err_t api_stop(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    if (s_state == ST_RUNNING) {
        s_sig_muted = true;
        s_user_stop = true;
        s_stop = true;
    }
    return reply(req, "200 OK", "{\"ok\":true}");
}

#if CONFIG_TONERELAY_AUDIO_TEST
/* Software "replug" for a pedal whose editing channel does not answer. Refused while a recording runs or an editing session is open (both
 * would be cut). The pedal's presets are not touched.
 *   mode=power  (default) switches the box's USB port power off for `ms` (200 to 15000, default 1500) and on again: the pedal enumerates again
 *   mode=config sends SET_CONFIGURATION 1 to the pedal: its interfaces and endpoints restart without a power cut
 *   mode=both   config first, then power */
static esp_err_t api_usb_reset(httpd_req_t *req)
{
    if (!authorized(req)) {
        return err_reply(req, "401 Unauthorized", "unauthorized", "missing or wrong token");
    }
    char cq[64], cl[4] = "0";
    if (httpd_req_get_url_query_str(req, cq, sizeof(cq)) == ESP_OK) {
        httpd_query_key_value(cq, "close", cl, sizeof(cl));
    }
    bool close_first = cl[0] == '1';
    if (close_first && s_state != ST_RUNNING) { /* the restart sequence without the restart: drop the client, close the session, wait, then the bus goes down */
        s_tidy_hold = true;
        tonerelay_relay_refuse_new(true);
        if (helix_usb_claimed()) {
            tonerelay_relay_drop_client();
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        for (int i = 0; i < 20 && s_probe_busy; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        int prc = run_probe(false, false);
        vTaskDelay(pdMS_TO_TICKS(s_rst_wait_ms > 15000 ? 15000 : s_rst_wait_ms));
        s_tidy_hold = false;
        tonerelay_relay_refuse_new(false);
        ESP_LOGI(TAG, "usb_reset close first: check %s", prc == 0 ? "ran" : "did not run");
    }
    if (s_state == ST_RUNNING || helix_usb_claimed()) {
        return err_reply(req, "409 Conflict", "busy", "a recording runs or an editing session is open");
    }
    if (s_leaked) {
        return err_reply(req, "409 Conflict", "restart_needed", "restart the Box first");
    }
    char q[64], mode[8] = "power";
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "mode", mode, sizeof(mode));
    }
    int ms = query_int(req, "ms", 1500);
    ms = ms < 200 ? 200 : ms > 15000 ? 15000 : ms;
    bool do_cfg = strcmp(mode, "config") == 0 || strcmp(mode, "both") == 0;
    bool do_pow = strcmp(mode, "power") == 0 || strcmp(mode, "both") == 0;
    int cfg_st = -9;
    esp_err_t e1 = ESP_OK, e2 = ESP_OK;
    if (do_cfg) {
        usb_host_client_config_t ccfg = {
            .is_synchronous = false,
            .max_num_event_msg = 5,
            .async = {.client_event_callback = client_event, .callback_arg = NULL},
        };
        if (usb_host_client_register(&ccfg, &s_client) == ESP_OK) {
            s_dev = open_pedal();
            if (s_dev) {
                cfg_st = ctrl_req(USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD | USB_BM_REQUEST_TYPE_RECIP_DEVICE,
                                  USB_B_REQUEST_SET_CONFIGURATION, 1, 0, NULL, 0);
                usb_host_device_close(s_client, s_dev);
                s_dev = NULL;
            }
            for (int i = 0; i < 20; i++) {
                usb_host_client_handle_events(s_client, pdMS_TO_TICKS(10));
            }
            usb_host_client_deregister(s_client);
            s_client = NULL;
        }
    }
    if (do_pow) {
        e1 = usb_host_lib_set_root_port_power(false);
        vTaskDelay(pdMS_TO_TICKS(ms));
        e2 = usb_host_lib_set_root_port_power(true);
    }
    bool ok = (!do_cfg || cfg_st == USB_TRANSFER_STATUS_COMPLETED) && e1 == ESP_OK && e2 == ESP_OK;
    char out[200];
    snprintf(out, sizeof(out), "{\"ok\":%s,\"mode\":\"%s\",\"ms\":%d,\"config_status\":%d,\"off\":\"%s\",\"on\":\"%s\"}", ok ? "true" : "false", mode, ms,
             cfg_st, esp_err_to_name(e1), esp_err_to_name(e2));
    return reply(req, ok ? "200 OK" : "500 Internal Server Error", out);
}

#endif

int tonerelay_audcap_probe_json(char *out, size_t cap)
{
    return probe_json(out, cap, false);
}

void tonerelay_audcap_register(void *handle)
{
    httpd_handle_t srv = handle;
    if (s_rst_magic == RST_MAGIC) {
        memcpy(s_rst_prev, s_rst_rtc, sizeof(s_rst_prev));
        s_rst_prev_have = true;
    }
    s_rst_magic = 0;
#if CONFIG_TONERELAY_AUDIO_TEST
    if (s_sw_magic == SW_MAGIC) {
        s_tidy = s_sw[0];
        s_tidy_full = s_sw[1];
        s_boot_close = s_sw[2];
        s_rst_close = s_sw[3];
    }
#if CONFIG_TONERELAY_AUDIO_BOOT_PROBE
    s_boot_gate = s_boot_close; /* only a start-up check that closes holds clients back */
#endif
#endif
    const httpd_uri_t record = {.uri = "/api/audio/record", .method = HTTP_POST, .handler = api_record};
    const httpd_uri_t astatus = {.uri = "/api/audio/status", .method = HTTP_GET, .handler = api_status};
    const httpd_uri_t chunk = {.uri = "/api/audio/chunk", .method = HTTP_GET, .handler = api_chunk};
    const httpd_uri_t discard = {.uri = "/api/audio/discard", .method = HTTP_POST, .handler = api_discard};
    httpd_register_uri_handler(srv, &record);
    httpd_register_uri_handler(srv, &astatus);
    httpd_register_uri_handler(srv, &chunk);
    httpd_register_uri_handler(srv, &discard);
    const httpd_uri_t astop = {.uri = "/api/audio/stop", .method = HTTP_POST, .handler = api_stop};
    httpd_register_uri_handler(srv, &astop);
    const httpd_uri_t meter_start = {.uri = "/api/audio/meter", .method = HTTP_POST, .handler = api_meter_start};
    const httpd_uri_t meter_get = {.uri = "/api/audio/meter", .method = HTTP_GET, .handler = api_meter_get};
    httpd_register_uri_handler(srv, &meter_start);
    httpd_register_uri_handler(srv, &meter_get);
#if CONFIG_TONERELAY_AUDIO_TEST
    const httpd_uri_t ureset = {.uri = "/api/audio/usb_reset", .method = HTTP_POST, .handler = api_usb_reset};
    httpd_register_uri_handler(srv, &ureset);
    const httpd_uri_t rst = {.uri = "/api/audio/restart", .method = HTTP_POST, .handler = api_restart};
    httpd_register_uri_handler(srv, &rst);
    const httpd_uri_t tidy = {.uri = "/api/audio/tidy", .method = HTTP_POST, .handler = api_tidy};
    httpd_register_uri_handler(srv, &tidy);
#endif
    const httpd_uri_t probe = {.uri = "/api/audio/probe", .method = HTTP_POST, .handler = api_probe};
    httpd_register_uri_handler(srv, &probe);
#if CONFIG_TONERELAY_AUDIO_BOOT_PROBE
    xTaskCreate(probe_boot_task, "audprobe", 4096, NULL, 3, NULL); /* one check of the editing channel a few seconds after start-up */
#endif
    ESP_LOGW(TAG, "audio capture: /api/audio/* is available (nothing runs until a record request)");
#if CONFIG_TONERELAY_AUDIO_TEST
    const httpd_uri_t start = {.uri = "/api/audiotest/start", .method = HTTP_POST, .handler = start_api};
    const httpd_uri_t status = {.uri = "/api/audiotest/status", .method = HTTP_GET, .handler = status_api};
    const httpd_uri_t wav = {.uri = "/api/audiotest/wav", .method = HTTP_GET, .handler = wav_api};
    httpd_register_uri_handler(srv, &start);
    httpd_register_uri_handler(srv, &status);
    httpd_register_uri_handler(srv, &wav);
    const httpd_uri_t blast = {.uri = "/api/audiotest/blast", .method = HTTP_GET, .handler = blast_api};
    httpd_register_uri_handler(srv, &blast);
    ESP_LOGW(TAG, "AUDIO TEST build: /api/audiotest/* is available (nothing runs until a start request)");
#endif
}

#else /* !CONFIG_TONERELAY_AUDIO */

void tonerelay_audcap_register(void *handle) { (void)handle; }

bool tonerelay_audcap_busy(void) { return false; }

int tonerelay_audcap_probe_json(char *out, size_t cap)
{
    if (cap) {
        out[0] = 0;
    }
    return 0;
}

#endif
