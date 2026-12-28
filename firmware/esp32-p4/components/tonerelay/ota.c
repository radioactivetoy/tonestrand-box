/*
 * Updates over Wi-Fi: POST /api/update takes a new application image, checks it, writes it to the other app slot and restarts into it.
 * GET /api/update says which version runs and whether an update can be taken now. docs/ota-protocol.md describes the protocol.
 *
 * What must be true before the Box switches to the new image (nothing changes on the flash that matters until all of it holds):
 *   - the pairing token, and no foreign Origin (like every other command);
 *   - no client holds the pedal, no recording or check runs, memory is not low;
 *   - the image is an ESP32-P4 application of this project, not older than the running version, and fits the slot;
 *   - the image's SHA-256 is the one the client announced, and esp_ota_end accepts it (its own checksum and hash);
 *   - the announced SHA-256 carries a valid ECDSA P-256 signature of the key built into this firmware (ota_pubkey.pem).
 * The new version then starts as "pending" and must prove itself healthy (see trial_task) before it confirms. A crash, a watchdog reset, a power
 * loss, or a trial that never gets healthy makes the bootloader go back to the old slot (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE).
 */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include <errno.h>
#include "lwip/sockets.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

#include "ota_core.h"
#include "ota_sig.h"
#include "tonerelay.h"

#define TAG "tr_ota"
#define CHUNK 4096
#define TRIAL_WDT_S 20 /* during the trial a hung core resets the Box after this long (afterwards the normal setting, which only warns) */
#define TRIAL_POLL_MS 5000
#define NVS_NS "otastate"
#define MIN_FREE_INTERNAL (48 * 1024)
#define SIG_MAX 80 /* a DER ECDSA P-256 signature is at most 72 bytes */

extern const char ota_pubkey_pem_start[] asm("_binary_ota_pubkey_pem_start");
extern const char ota_pubkey_pem_end[] asm("_binary_ota_pubkey_pem_end");

bool tonerelay_relay_token_ok(httpd_req_t *req);
void tonerelay_relay_token(char *out, size_t cap);
bool tonerelay_origin_allowed(httpd_req_t *req);

static atomic_bool s_busy;
static volatile bool s_restarting;

const char *tonerelay_ota_version(void)
{
    static char v[33];
    if (!v[0]) {
        const esp_app_desc_t *d = esp_ota_get_app_description();
        size_t i = 0;
        for (; d && i < 32 && d->version[i]; i++) {
            char c = d->version[i];
            v[i] = (c < 0x20 || c > 0x7e || c == '"' || c == '\\') ? '_' : c;
        }
        v[i] = 0;
        if (!v[0]) {
            strcpy(v, "0.0.0");
        }
    }
    return v;
}

static const char *project_name(void)
{
    const esp_app_desc_t *d = esp_ota_get_app_description();
    return d ? d->project_name : "";
}

static esp_err_t reply(httpd_req_t *req, const char *status, const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

/* A refusal before the body has been read: the connection is closed so the unread body does not confuse the next request. */
static esp_err_t refuse(httpd_req_t *req, const char *status, const char *error)
{
    char b[200];
    snprintf(b, sizeof(b), "{\"ok\":false,\"error\":\"%s\"}", error);
    httpd_resp_set_hdr(req, "Connection", "close");
    return reply(req, status, b);
}

static bool hdr(httpd_req_t *req, const char *name, char *out, size_t cap)
{
    size_t n = httpd_req_get_hdr_value_len(req, name);
    if (n == 0 || n >= cap) {
        return false;
    }
    return httpd_req_get_hdr_value_str(req, name, out, cap) == ESP_OK;
}

/* The signature of the SHA-256 digest of the whole image, against the key that is built in. */
static bool signature_ok(const uint8_t digest[32], const uint8_t *sig, size_t sig_len)
{
    size_t pem_len = (size_t)(ota_pubkey_pem_end - ota_pubkey_pem_start);
    return ota_signature_ok(ota_pubkey_pem_start, pem_len, digest, sig, sig_len);
}

static void restart_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(800)); /* the answer is on its way to the client */
#if CONFIG_TONERELAY_AUDIO
    tonerelay_audcap_prepare_restart(); /* close the session on the pedal first, as every restart the Box starts itself does */
#endif
    ESP_LOGW(TAG, "restarting into the new version");
    esp_restart();
}

/* Whether the router was joined when the update was taken, kept for the new version's trial (the old version writes it, the new one reads and erases it). */
static void save_sta_state(bool up)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "sta_up", up ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

static bool take_sta_state(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_get_u8(h, "sta_up", &v) == ESP_OK) {
            nvs_erase_key(h, "sta_up");
            nvs_commit(h);
        }
        nvs_close(h);
    }
    return v != 0;
}

/* Why the last trial ended, kept in the settings area so the version that runs afterwards (also the old one after a rollback) can report it in
 * GET /api/update (`last_trial`). The firmware has no log to read on the Box, so this is the evidence. */
static char s_last_trial[112];

static void save_trial_note(const char *note)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "trial", note);
        nvs_commit(h);
        nvs_close(h);
    }
    /* GET /api/update reads the copy in memory: keep it in step, or a note written after the start (confirmed, went back) only shows after the
     * next restart (it once stayed empty after a good update). */
    ota_note_copy(s_last_trial, sizeof(s_last_trial), note);
}

static void load_trial_note(void)
{
    nvs_handle_t h;
    size_t n = sizeof(s_last_trial);
    s_last_trial[0] = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_str(h, "trial", s_last_trial, &n) != ESP_OK) {
            s_last_trial[0] = 0;
        }
        nvs_close(h);
    }
    ota_note_copy(s_last_trial, sizeof(s_last_trial), s_last_trial);
}

/* A start-up fault. The chip sometimes panics about 50 ms after a start, before any of our code runs (esp-idf issue 19369), and then restarts
 * by itself. On the first start of a new image the bootloader counts that as a failed version and goes back to the old one. The old version
 * recognises it here: the slot the bootloader marked bad holds a version whose trial never wrote its "started" note, and the last reset was a
 * fault. It saves a note so ToneStrand can say plainly what happened and offer to send the update again. A version that is really broken
 * crashes or hangs AFTER it started, so it has a note of its own and is not mistaken for this. */
static void note_startup_fault(void)
{
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    if (!bad || esp_ota_get_partition_description(bad, &d) != ESP_OK || d.version[0] == 0) {
        return;
    }
    char v[sizeof(d.version) + 1];
    memcpy(v, d.version, sizeof(d.version));
    v[sizeof(d.version)] = 0;
    for (char *c = v; *c; c++) {
        if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20 || (unsigned char)*c > 0x7e) {
            *c = '_';
        }
    }
    esp_reset_reason_t r = esp_reset_reason();
    bool fault = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT || r == ESP_RST_BROWNOUT;
    if (!ota_startup_fault(v, tonerelay_ota_version(), s_last_trial, fault)) {
        return;
    }
    char note[112];
    snprintf(note, sizeof(note), "%s: restarted by itself before the new software started (reset %d)", v, (int)r);
    save_trial_note(note);
    snprintf(s_last_trial, sizeof(s_last_trial), "%s", note);
    ESP_LOGW(TAG, "%s went back at its first start (reset reason %d, before its own code ran)", v, (int)r);
}

static esp_err_t update_post(httpd_req_t *req)
{
    if (!tonerelay_origin_allowed(req)) {
        return refuse(req, "403 Forbidden", "origin_not_allowed");
    }
    if (!tonerelay_relay_token_ok(req)) {
        return refuse(req, "401 Unauthorized", "unauthorized");
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_busy, &expected, true)) {
        return refuse(req, "409 Conflict", "busy");
    }
    esp_err_t ret = ESP_OK;
    esp_ota_handle_t oh = 0;
    bool oh_open = false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    uint8_t *chunk = NULL;

    if (s_restarting) {
        ret = refuse(req, "409 Conflict", "restarting");
        goto done;
    }
    if (tonerelay_relay_client_active() || tonerelay_audcap_busy()) {
        ret = refuse(req, "409 Conflict", "busy_pedal"); /* ToneStrand closes its session first; a recording must finish */
        goto done;
    }
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < MIN_FREE_INTERNAL) {
        ret = refuse(req, "503 Service Unavailable", "low_memory");
        goto done;
    }

    char hash_hex[80], sig_hex[2 * SIG_MAX + 8];
    uint8_t want_hash[32], sig[SIG_MAX];
    if (!hdr(req, "X-Image-Sha256", hash_hex, sizeof(hash_hex)) || !ota_hex_decode(hash_hex, want_hash, 32)) {
        ret = refuse(req, "400 Bad Request", "no_hash");
        goto done;
    }
    size_t sig_len = 0;
    if (!hdr(req, "X-Signature", sig_hex, sizeof(sig_hex)) || (sig_len = ota_hex_len(sig_hex) / 2) < 8 || sig_len > SIG_MAX ||
        !ota_hex_decode(sig_hex, sig, sig_len)) {
        ret = refuse(req, "400 Bad Request", "no_signature");
        goto done;
    }
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next) {
        ret = refuse(req, "500 Internal Server Error", "no_slot");
        goto done;
    }
    size_t total = req->content_len;
    if (total < OTA_HEAD_BYTES) {
        ret = refuse(req, "400 Bad Request", "bad_size");
        goto done;
    }
    if (total > next->size) {
        ret = refuse(req, "413 Payload Too Large", "too_large");
        goto done;
    }
    chunk = heap_caps_malloc(CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!chunk) {
        ret = refuse(req, "503 Service Unavailable", "low_memory");
        goto done;
    }

    mbedtls_sha256_starts(&sha, 0);
    size_t got = 0;
    bool first = true;
    while (got < total) {
        size_t want = total - got < CHUNK ? total - got : CHUNK;
        int n = httpd_req_recv(req, (char *)chunk, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            n = httpd_req_recv(req, (char *)chunk, want); /* one more try */
        }
        if (n <= 0) {
            ESP_LOGW(TAG, "receive stopped at %u of %u", (unsigned)got, (unsigned)total);
            ret = ESP_FAIL; /* the client is gone: no answer to send */
            goto done;
        }
        if (first) {
            /* The first read must hold the head. Over TCP a first read of fewer bytes is possible: top it up. */
            size_t have = (size_t)n;
            while (have < OTA_HEAD_BYTES) {
                int m = httpd_req_recv(req, (char *)chunk + have, CHUNK - have < total - got - have ? CHUNK - have : total - got - have);
                if (m <= 0) {
                    ret = ESP_FAIL;
                    goto done;
                }
                have += (size_t)m;
            }
            n = (int)have;
            ota_head_t h;
            ota_head_result_t hr = ota_check_head(chunk, have, project_name(), &h);
            if (hr != OTA_HEAD_OK) {
                const char *e = hr == OTA_HEAD_WRONG_CHIP ? "wrong_chip" : hr == OTA_HEAD_OTHER_APP ? "other_app" : "not_an_image";
                ret = refuse(req, "422 Unprocessable Entity", e);
                goto done;
            }
            if (ota_version_cmp(h.version, tonerelay_ota_version()) < 0) {
                ret = refuse(req, "422 Unprocessable Entity", "older_version"); /* going back is done by cable */
                goto done;
            }
            if (esp_ota_begin(next, OTA_WITH_SEQUENTIAL_WRITES, &oh) != ESP_OK) {
                ret = refuse(req, "500 Internal Server Error", "begin_failed");
                goto done;
            }
            oh_open = true;
            ESP_LOGI(TAG, "update %s -> %s, %u bytes, into %s", tonerelay_ota_version(), h.version, (unsigned)total, next->label);
            first = false;
        }
        mbedtls_sha256_update(&sha, chunk, (size_t)n);
        if (esp_ota_write(oh, chunk, (size_t)n) != ESP_OK) {
            ret = reply(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"write_failed\"}");
            goto done;
        }
        got += (size_t)n;
    }

    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    if (memcmp(digest, want_hash, 32) != 0) {
        ret = reply(req, "422 Unprocessable Entity", "{\"ok\":false,\"error\":\"hash_mismatch\"}");
        goto done;
    }
    if (!signature_ok(digest, sig, sig_len)) {
        ESP_LOGW(TAG, "the signature does not match the built-in key: image refused");
        ret = reply(req, "422 Unprocessable Entity", "{\"ok\":false,\"error\":\"bad_signature\"}");
        goto done;
    }
    esp_err_t e = esp_ota_end(oh); /* checks the image's own checksum and hash; the handle is gone after this call */
    oh_open = false;
    if (e != ESP_OK) {
        ret = reply(req, "422 Unprocessable Entity", "{\"ok\":false,\"error\":\"image_invalid\"}");
        goto done;
    }
    if (esp_ota_set_boot_partition(next) != ESP_OK) {
        ret = reply(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"switch_failed\"}");
        goto done;
    }
    save_sta_state(tonerelay_wifi_sta_up()); /* the new version is judged against this: it must join the router if this one had */
    save_trial_note(""); /* so that a later note belongs to this update (see the start-up fault check in tonerelay_ota_start) */
    s_restarting = true;
    ret = reply(req, "200 OK", "{\"ok\":true,\"restarting\":true}");
    xTaskCreate(restart_task, "ota_restart", 6144, NULL, 5, NULL); /* runs the pedal-session close first: as big as the tidy task, which runs the same check */

done:
    if (oh_open) {
        esp_ota_abort(oh);
    }
    mbedtls_sha256_free(&sha);
    free(chunk);
    atomic_store(&s_busy, false);
    if (s_restarting) {
        atomic_store(&s_busy, true); /* no second update while the restart is on its way */
    }
    return ret;
}

static esp_err_t update_get(httpd_req_t *req)
{
    if (!tonerelay_relay_token_ok(req)) {
        return reply(req, "401 Unauthorized", "{\"ok\":false,\"error\":\"unauthorized\"}");
    }
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    if (run) {
        esp_ota_get_state_partition(run, &st);
    }
    /* "new" after an update means the bootloader has no rollback (flashed with espflash's own bootloader instead of the release's): the update
     * works, but a version that fails to start is not undone. */
    const char *state = st == ESP_OTA_IMG_NEW ? "new" : st == ESP_OTA_IMG_PENDING_VERIFY ? "pending" : st == ESP_OTA_IMG_VALID ? "valid"
                        : st == ESP_OTA_IMG_INVALID ? "invalid" : st == ESP_OTA_IMG_ABORTED ? "aborted" : "undefined";
    /* A slot the bootloader marked bad (a version that did not confirm itself): which version it held. */
    char failed[40] = "";
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t bad_desc;
    if (bad && esp_ota_get_partition_description(bad, &bad_desc) == ESP_OK) {
        for (size_t i = 0; i < sizeof(failed) - 1 && i < sizeof(bad_desc.version) && bad_desc.version[i]; i++) {
            char c = bad_desc.version[i];
            failed[i] = (c < 0x20 || c > 0x7e || c == '"' || c == '\\') ? '_' : c;
        }
    }
    char b[640];
    snprintf(b, sizeof(b),
             "{\"ok\":true,\"version\":1,\"fw\":\"%s\",\"slot\":\"%s\",\"state\":\"%s\",\"pending\":%s,\"max_bytes\":%u,\"can_update\":%s,\"signed\":true,"
             "\"last_trial\":\"%s\",\"last_failed_version\":\"%s\",\"startup_fault\":%s}",
             tonerelay_ota_version(), run ? run->label : "", state, st == ESP_OTA_IMG_PENDING_VERIFY ? "true" : "false",
             next ? (unsigned)next->size : 0u,
             (!s_restarting && !tonerelay_relay_client_active() && !tonerelay_audcap_busy() && next) ? "true" : "false", s_last_trial, failed,
             strstr(s_last_trial, "before the new software started") ? "true" : "false");
    return reply(req, "200 OK", b);
}

void tonerelay_ota_register(void *handle)
{
    httpd_handle_t srv = (httpd_handle_t)handle;
    const httpd_uri_t post = {.uri = "/api/update", .method = HTTP_POST, .handler = update_post};
    const httpd_uri_t get = {.uri = "/api/update", .method = HTTP_GET, .handler = update_get};
    httpd_register_uri_handler(srv, &post);
    httpd_register_uri_handler(srv, &get);
}

/* A freshly installed version is "pending verify" and on trial. It confirms itself only when it has been healthy, not merely when it has run:
 * every few seconds the web server's own task must run a job we queue, and the router must be joined if it was when the update was taken (a router
 * that is off during the update does not count against a good version). After OTA_CONFIRM_AFTER_S seconds and a few healthy reports in a row it
 * confirms; if it has not got there after OTA_GIVE_UP_S, it marks itself bad and the bootloader returns to the old version. During the trial the
 * task watchdog also resets the Box when a core hangs (in normal running it only warns), and a reset before confirming goes back to the old version. */
static volatile bool s_probe_ran;

static void probe_job(void *arg)
{
    (void)arg;
    s_probe_ran = true;
}

static bool http_answers(void)
{
    httpd_handle_t h = (httpd_handle_t)tonerelay_http_handle();
    if (!h) {
        return false;
    }
    s_probe_ran = false;
    if (httpd_queue_work(h, probe_job, NULL) != ESP_OK) {
        return false;
    }
    for (int i = 0; i < 30 && !s_probe_ran; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return s_probe_ran;
}

/* The app talks to the Box over the web socket at /ws, so "the web server answers a queued job" is not enough. ESP-IDF 5.5.5 stopped calling
 * the handler for the upgrade request, and a version that skipped our checks after the upgrade still answered 101 and stayed open. So this tests
 * the behaviour, on the loopback address (no pedal, no relay): with the Box's own token an {"op":"ping"} must be answered with a pong; with a
 * wrong token the Box must NOT answer it (it closes the socket). Both together prove that our post-handshake check runs and decides. */
static bool ws_try(const char *token, bool *answered)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return false;
    }
    struct timeval tv = {.tv_sec = 1, .tv_usec = 500000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(80)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    *answered = false;
    bool upgraded = false;
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) {
        char req[256];
        int n = snprintf(req, sizeof(req),
                         "GET /ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                         "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n"
                         "Authorization: Bearer %s\r\n\r\n",
                         token);
        char resp[400];
        int got = 0;
        if (send(fd, req, n, 0) == n) {
            /* a masked text frame with a zero mask key: the payload is then sent as is */
            static const char ping[] = "{\"op\":\"ping\"}";
            uint8_t frame[6 + sizeof(ping)];
            size_t plen = sizeof(ping) - 1;
            frame[0] = 0x81;
            frame[1] = 0x80 | (uint8_t)plen;
            memset(frame + 2, 0, 4);
            memcpy(frame + 6, ping, plen);
            for (int round = 0; round < 3; round++) {
                int r = recv(fd, resp + got, sizeof(resp) - 1 - got, 0);
                if (r <= 0) {
                    break; /* closed or nothing more */
                }
                got += r;
                resp[got] = 0;
                if (!upgraded && strstr(resp, " 101 ") != NULL) {
                    upgraded = true;
                    send(fd, frame, 6 + plen, 0);
                }
                if (upgraded && strstr(resp, "pong") != NULL) {
                    *answered = true;
                    break;
                }
            }
        }
    }
    close(fd);
    return upgraded;
}

static bool ws_answers(void)
{
    char token[40];
    tonerelay_relay_token(token, sizeof(token));
    bool good_answered = false, bad_answered = false;
    bool good_up = ws_try(token, &good_answered);
    memset(token, 0, sizeof(token));
    bool bad_up = ws_try("00000000000000000000000000000000", &bad_answered);
    (void)bad_up; /* a refused token may close before or after the 101; only an answer is wrong */
    return good_up && good_answered && !bad_answered;
}

static void set_task_wdt(uint32_t seconds, bool panic)
{
    const esp_task_wdt_config_t c = {.timeout_ms = seconds * 1000, .idle_core_mask = (1u << portNUM_PROCESSORS) - 1, .trigger_panic = panic};
    esp_err_t e = esp_task_wdt_reconfigure(&c);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "task watchdog setting (%u s, panic %d): %s", (unsigned)seconds, (int)panic, esp_err_to_name(e));
    }
}

static void trial_task(void *arg)
{
    bool sta_was_up = arg != NULL;
    set_task_wdt(TRIAL_WDT_S, true);
    int64_t t0 = esp_timer_get_time();
    ota_trial_t trial = {0};
    char why[72] = "";
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TRIAL_POLL_MS));
        uint32_t secs = (uint32_t)((esp_timer_get_time() - t0) / 1000000);
        bool http_ok = http_answers();
        bool ws_ok = http_ok && ws_answers();
        bool sta_up = tonerelay_wifi_sta_up();
        bool healthy = ota_healthy(ws_ok, sta_was_up, sta_up);
        if (!healthy) {
            snprintf(why, sizeof(why), "%s: %s%s%s at %us", tonerelay_ota_version(), ws_ok ? "" : http_ok ? "web socket not answering" : "web server not answering",
                     (!ws_ok && sta_was_up && !sta_up) ? ", " : "", (sta_was_up && !sta_up) ? "router not joined" : "", (unsigned)secs);
            ESP_LOGW(TAG, "trial at %u s: not healthy (web server %s, router joined %s, was joined before the update: %s)", (unsigned)secs,
                     ws_ok ? "ok" : http_ok ? "web socket NOT answering" : "NOT answering", sta_up ? "yes" : "no", sta_was_up ? "yes" : "no");
        }
        ota_trial_verdict_t v = ota_trial_step(&trial, healthy, secs);
        if (v == OTA_TRIAL_CONFIRM) {
            esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
            set_task_wdt(CONFIG_ESP_TASK_WDT_TIMEOUT_S, false);
            char note[72];
            snprintf(note, sizeof(note), "%s: confirmed after %us", tonerelay_ota_version(), (unsigned)secs);
            save_trial_note(note);
            ESP_LOGI(TAG, "new version healthy for %u s: confirmed (%s)", (unsigned)secs, esp_err_to_name(e));
            vTaskDelete(NULL);
        }
        if (v == OTA_TRIAL_ROLLBACK) {
            char note[72];
            snprintf(note, sizeof(note), "went back, %s", why[0] ? why : "not healthy");
            save_trial_note(note);
            ESP_LOGE(TAG, "new version not healthy after %u s: going back to the old one", (unsigned)secs);
#if CONFIG_TONERELAY_AUDIO
            tonerelay_audcap_prepare_restart();
#endif
            esp_ota_mark_app_invalid_rollback_and_reboot();
            esp_restart(); /* only when the call above could not */
        }
    }
}

#if CONFIG_TONERELAY_OTA_BROKEN_TEST
static void hang_forever(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void broken_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(8000));
#if CONFIG_TONERELAY_OTA_BROKEN_TEST == 1
    ESP_LOGE(TAG, "OTA test: crashing on purpose");
    abort();
#elif CONFIG_TONERELAY_OTA_BROKEN_TEST == 2
    ESP_LOGE(TAG, "OTA test: one core hangs on purpose (the task watchdog resets the Box)");
    for (;;) {
        __asm__ volatile("nop");
    }
#elif CONFIG_TONERELAY_OTA_BROKEN_TEST == 3
    ESP_LOGE(TAG, "OTA test: the web server's task hangs on purpose (the trial sees no answer)");
    httpd_queue_work((httpd_handle_t)tonerelay_http_handle(), hang_forever, NULL);
    vTaskDelete(NULL);
#elif CONFIG_TONERELAY_OTA_BROKEN_TEST == 5
    ESP_LOGE(TAG, "OTA test: the web socket callback skips its checks on purpose (the trial sees a wrong token answered)");
    vTaskDelete(NULL);
#else
    ESP_LOGE(TAG, "OTA test: Wi-Fi switched off on purpose (the trial sees no router)");
    esp_wifi_stop();
    vTaskDelete(NULL);
#endif
}
#endif

void tonerelay_ota_start(void)
{
    bool sta_was_up = take_sta_state(); /* always erased, so an old note never judges a later version */
    load_trial_note();
    note_startup_fault();
#if CONFIG_TONERELAY_OTA_BROKEN_TEST
    ESP_LOGE(TAG, "THIS BUILD IS BROKEN ON PURPOSE (mode %d): it must not stay installed", CONFIG_TONERELAY_OTA_BROKEN_TEST);
    xTaskCreate(broken_task, "ota_broken", 3072, NULL, configMAX_PRIORITIES - 1, NULL);
#endif
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_NEW) {
        ESP_LOGW(TAG, "%s started as NEW: the bootloader has no rollback (flash with the release's bootloader.bin)", tonerelay_ota_version());
    }
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        /* Proof that our code got this far: a version that went back WITHOUT this note died before it (see note_startup_fault). */
        char started[72];
        snprintf(started, sizeof(started), "%s: started, on trial", tonerelay_ota_version());
        save_trial_note(started);
        ESP_LOGW(TAG, "%s is a new version on trial: it confirms itself after %d s if it stays healthy, or the Box goes back to the old one",
                 tonerelay_ota_version(), OTA_CONFIRM_AFTER_S);
        xTaskCreate(trial_task, "ota_trial", 6144, sta_was_up ? (void *)1 : NULL, 3, NULL); /* calls the pedal-session close before a rollback: as big as the tidy task */
    }
}
