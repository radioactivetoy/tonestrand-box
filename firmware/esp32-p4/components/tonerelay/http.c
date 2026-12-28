#include "tonerelay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "tr_http"
#define CMD_MAX (512 * 1024)

char *hxbridge_handle_json(const char *json, int json_len);
char *hxbridge_handle_limited_json(const char *json, int json_len, bool on_setup_network);
void hxbridge_free(char *p);

void tonerelay_relay_register(httpd_handle_t srv);
bool tonerelay_relay_token_ok(httpd_req_t *req);
void tonerelay_relay_on_close(httpd_handle_t hd, int fd);
bool tonerelay_origin_allowed(httpd_req_t *req); /* relay.c: no Origin, or the page this box served */

/* /api/cmd and /ws carry no token (the Wi-Fi setup page has none to send). A browser on another web page must still not be
 * able to drive them (a cross-site POST is a "simple request" and needs no permission), so a request that names a foreign Origin is refused. */
static bool foreign_page(httpd_req_t *req)
{
    if (tonerelay_origin_allowed(req)) {
        return false;
    }
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"origin_not_allowed\"}");
    return true;
}

static const char *FALLBACK =
    "<!DOCTYPE html><html><head><meta charset=utf-8>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>ToneRelay</title>"
    "<style>body{font-family:sans-serif;background:#05070a;color:#d7f0ea;margin:1.5rem}"
    "input,button{font:inherit;min-height:44px;width:100%;margin:.4rem 0;box-sizing:border-box}"
    "button{background:#00e8c4;border:0;font-weight:700}</style></head><body>"
    "<h1>ToneRelay</h1><p>Connect this board to Wi-Fi. Open network <b>ToneRelay</b>."
    " GUI files were not embedded; this form still joins a network.</p>"
    "<input id=s placeholder=SSID><input id=p type=password placeholder=Password>"
    "<button onclick=\"fetch('/api/cmd',{method:'POST',headers:{'Content-Type':'application/json'},"
    "body:JSON.stringify({op:'wifi_join',ssid:document.getElementById('s').value,"
    "password:document.getElementById('p').value})}).then(r=>r.json()).then(j=>{"
    "document.getElementById('m').textContent=JSON.stringify(j)})\">Join Wi-Fi</button>"
    "<pre id=m></pre></body></html>";

static esp_err_t send_json(httpd_req_t *req, const char *cmd)
{
    char *out = hxbridge_handle_json(cmd, (int)strlen(cmd));
    if (!out) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"no reply\"}");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, out);
    hxbridge_free(out);
    return err;
}

static esp_err_t api_info(httpd_req_t *req)
{
    return send_json(req, "{\"op\":\"info\"}");
}

/* USB counters only. Does not take the Rust Bridge mutex, so it still
 * answers while get_state / list_presets hold the session. */
static esp_err_t api_usb(httpd_req_t *req)
{
    uint32_t drops = 0;
    uint32_t in_ok = 0;
    uint32_t tx_ok = 0;
    uint32_t parked = 0;
    uint32_t queued = 0;
    int32_t last_n = 0;
    int32_t last_st = 0;
    helix_usb_stats(&drops, &in_ok, &tx_ok, &last_n, &last_st, &parked, &queued);
    char buf[384];
    int n = snprintf(
        buf,
        sizeof(buf),
        "{\"ok\":true,\"present\":%s,\"claimed\":%s,\"pid\":\"%04x\",\"enum_gen\":%u,"
        "\"drops\":%u,\"in_ok\":%u,\"tx_ok\":%u,\"parked\":%u,\"queued\":%u,"
        "\"last_in_n\":%d,\"last_in_status\":%d}",
        helix_usb_present() ? "true" : "false",
        helix_usb_claimed() ? "true" : "false",
        (unsigned)helix_usb_pid(),
        (unsigned)helix_usb_enum_gen(),
        (unsigned)drops,
        (unsigned)in_ok,
        (unsigned)tx_ok,
        (unsigned)parked,
        (unsigned)queued,
        (int)last_n,
        (int)last_st
    );
    if (n < 0 || n >= (int)sizeof(buf)) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t json_error(httpd_req_t *req, const char *status, const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t unauthorized(httpd_req_t *req)
{
    return json_error(req, "401 Unauthorized", "{\"ok\":false,\"error\":\"unauthorized\"}");
}

/* The IPv4 address of a socket address, in network byte order like lwIP keeps it; false for anything else (an IPv4 client of a
 * dual-stack socket shows up as an IPv4-mapped IPv6 address). */
static bool sockaddr_v4(const struct sockaddr_storage *sa, uint32_t *out)
{
    if (sa->ss_family == AF_INET) {
        *out = ((const struct sockaddr_in *)sa)->sin_addr.s_addr;
        return true;
    }
#if LWIP_IPV6
    if (sa->ss_family == AF_INET6) {
        static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        const uint8_t *a = (const uint8_t *)&((const struct sockaddr_in6 *)sa)->sin6_addr;
        if (memcmp(a, mapped, sizeof(mapped)) == 0) {
            memcpy(out, a + 12, 4);
            return true;
        }
    }
#endif
    return false;
}

/* Did this request come in on the box's own Wi-Fi network (the setup network)? The client is then within radio range and, once the
 * network has a password, knows it. Both ends of the connection are checked: the box's address on that network, and a client address
 * inside its subnet (a client on the home network cannot complete a connection from an address that is routed to the other side). */
static bool request_on_setup_network(httpd_req_t *req)
{
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    esp_netif_ip_info_t ip;
    if (!ap || esp_netif_get_ip_info(ap, &ip) != ESP_OK || ip.ip.addr == 0) {
        return false;
    }
    int fd = httpd_req_to_sockfd(req);
    struct sockaddr_storage peer;
    struct sockaddr_storage local;
    socklen_t peer_len = sizeof(peer);
    socklen_t local_len = sizeof(local);
    uint32_t peer_ip = 0;
    uint32_t local_ip = 0;
    if (getpeername(fd, (struct sockaddr *)&peer, &peer_len) != 0 ||
        getsockname(fd, (struct sockaddr *)&local, &local_len) != 0 ||
        !sockaddr_v4(&peer, &peer_ip) || !sockaddr_v4(&local, &local_ip)) {
        return false;
    }
    return local_ip == ip.ip.addr && peer_ip != ip.ip.addr &&
           (peer_ip & ip.netmask.addr) == (ip.ip.addr & ip.netmask.addr);
}

/* A browser page from another site can send a "simple" POST to this box without asking first; JSON in the Content-Type forces the
 * browser to ask (a preflight), which the box never answers. The setup page and native clients send it. */
static bool content_type_json(httpd_req_t *req)
{
    char v[64];
    size_t n = httpd_req_get_hdr_value_len(req, "Content-Type");
    if (n == 0 || n >= sizeof(v) || httpd_req_get_hdr_value_str(req, "Content-Type", v, sizeof(v)) != ESP_OK) {
        return false;
    }
    return strncasecmp(v, "application/json", 16) == 0;
}

static esp_err_t api_cmd(httpd_req_t *req)
{
    if (foreign_page(req)) {
        return ESP_OK;
    }
    /* Who may send what (firmware/docs/raw-relay-protocol.md, section 12): the token, everything; no token, only what hxbridge_handle_limited_json allows. */
    if (!content_type_json(req)) {
        return json_error(req, "415 Unsupported Media Type", "{\"ok\":false,\"error\":\"content type must be application/json\"}");
    }
    bool full = tonerelay_relay_token_ok(req);
    bool on_setup = !full && request_on_setup_network(req);
    int len = req->content_len;
    if (len <= 0 || len > CMD_MAX) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"bad body\"}");
    }
    char *body = heap_caps_malloc((size_t)len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body) {
        body = malloc((size_t)len + 1);
    }
    if (!body) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
    }
    int got = 0;
    while (got < len) {
        int n = httpd_req_recv(req, body + got, (size_t)(len - got));
        if (n <= 0) {
            free(body);
            return ESP_FAIL;
        }
        got += n;
    }
    body[len] = 0;
    char *out = full ? hxbridge_handle_json(body, len) : hxbridge_handle_limited_json(body, len, on_setup);
    free(body);
    if (!out) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no reply");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, out);
    hxbridge_free(out);
    return err;
}

static esp_err_t static_get(httpd_req_t *req)
{
    /* A profile may bring a front page of its own (a product's setup and status page) in place of the stock one. */
    const tonerelay_profile_t *profile = tonerelay_profile();
    if ((strcmp(req->uri, "/") == 0 || strcmp(req->uri, "/index.html") == 0) && profile->setup_page) {
        size_t len = 0;
        const char *html = profile->setup_page(&len);
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        if (req->method == HTTP_HEAD) {
            return httpd_resp_send(req, NULL, (ssize_t)len);
        }
        return httpd_resp_send(req, html, (ssize_t)len);
    }
    if (strcmp(req->uri, "/") == 0 || strcmp(req->uri, "/index.html") == 0) {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        if (req->method == HTTP_HEAD) {
            return httpd_resp_send(req, NULL, (ssize_t)strlen(FALLBACK));
        }
        return httpd_resp_sendstr(req, FALLBACK);
    }
    httpd_resp_set_status(req, "404 Not Found");
    if (req->method == HTTP_HEAD) {
        return httpd_resp_send(req, NULL, 0);
    }
    return httpd_resp_sendstr(req, "not found");
}

/* IDF's httpd_ws_send_frame does one send() for the whole payload and treats a
 * short write as success. get_state JSON is tens to hundreds of KB, so the
 * browser never sees a complete frame and waits until "timeout waiting for
 * get_state". HTTP responses already loop via httpd_send_all; WS did not. */
#define WS_CHUNK 2048

static esp_err_t sock_send_all(httpd_req_t *req, const uint8_t *buf, size_t len)
{
    int fd = httpd_req_to_sockfd(req);
    while (len > 0) {
        int n = httpd_socket_send(req->handle, fd, (const char *)buf, len, 0);
        if (n < 0) {
            return ESP_FAIL;
        }
        if (n == 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        buf += (size_t)n;
        len -= (size_t)n;
    }
    return ESP_OK;
}

static esp_err_t ws_send_text(httpd_req_t *req, const char *text)
{
    size_t total = strlen(text);
    size_t off = 0;
    if (total == 0) {
        uint8_t hdr[2] = {0x81, 0x00};
        return sock_send_all(req, hdr, 2);
    }
    while (off < total) {
        size_t n = total - off;
        if (n > WS_CHUNK) {
            n = WS_CHUNK;
        }
        int first = off == 0;
        int last = off + n >= total;
        uint8_t hdr[4];
        size_t hlen;
        hdr[0] = (uint8_t)((last ? 0x80U : 0) | (first ? 0x01U : 0x00U));
        if (n <= 125) {
            hdr[1] = (uint8_t)n;
            hlen = 2;
        } else {
            hdr[1] = 126;
            hdr[2] = (uint8_t)(n >> 8);
            hdr[3] = (uint8_t)n;
            hlen = 4;
        }
        if (sock_send_all(req, hdr, hlen) != ESP_OK) {
            return ESP_FAIL;
        }
        if (sock_send_all(req, (const uint8_t *)text + off, n) != ESP_OK) {
            return ESP_FAIL;
        }
        off += n;
    }
    return ESP_OK;
}

/* Runs once, right after the upgrade (ESP-IDF 5.5.5+ no longer calls the handler for the handshake request). Needs
 * CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y; without it nothing would check origin or token here. */
static int s_ws_authed[10];

static bool ws_is_authed(int fd)
{
    for (size_t i = 0; i < sizeof(s_ws_authed) / sizeof(s_ws_authed[0]); i++) {
        if (s_ws_authed[i] == fd) {
            return true;
        }
    }
    return false;
}

static void ws_set_authed(int fd)
{
    size_t n = sizeof(s_ws_authed) / sizeof(s_ws_authed[0]);
    for (size_t i = 0; i < n; i++) {
        if (s_ws_authed[i] == 0 || s_ws_authed[i] == fd) {
            s_ws_authed[i] = fd;
            return;
        }
    }
    s_ws_authed[0] = fd;
}

static esp_err_t ws_post_handshake(httpd_req_t *req)
{
#if CONFIG_TONERELAY_OTA_BROKEN_TEST == 5
    /* Bench only: skips the origin and token checks, like a build whose callback never ran. The update trial must see it and go back. */
    ws_set_authed(httpd_req_to_sockfd(req));
    return ESP_OK;
#endif
    {
        if (!tonerelay_origin_allowed(req)) {
            httpd_resp_set_status(req, "403 Forbidden");
            httpd_resp_set_type(req, "application/json");
            httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"origin_not_allowed\"}");
            return ESP_FAIL;
        }
        /* The upgrade: the token is needed (a browser cannot send it on a WebSocket, so only native tools can use /ws). The
         * handshake has been answered by now, so a refusal is a closed socket. */
        if (!tonerelay_relay_token_ok(req)) {
            ESP_LOGW(TAG, "/ws refused: no token");
            return ESP_FAIL;
        }
        ws_set_authed(httpd_req_to_sockfd(req));
        return ESP_OK;
    }
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        return ESP_OK; /* handshake: checked in ws_post_handshake */
    }
    if (!ws_is_authed(httpd_req_to_sockfd(req))) {
        return ESP_FAIL; /* belt and braces: never run a command from a socket that did not pass the checks */
    }
    httpd_ws_frame_t frame = {0};
    esp_err_t err = httpd_ws_recv_frame(req, &frame, 0);
    if (err != ESP_OK) {
        return err;
    }
    if (frame.len == 0 || frame.len > CMD_MAX) {
        return ESP_OK;
    }
    uint8_t *buf = heap_caps_malloc(frame.len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = malloc(frame.len + 1);
    }
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    frame.payload = buf;
    err = httpd_ws_recv_frame(req, &frame, frame.len);
    if (err != ESP_OK) {
        free(buf);
        return err;
    }
    buf[frame.len] = 0;
    {
        const char *p = strstr((char *)buf, "\"op\"");
        if (p && (p = strchr(p + 4, '"')) != NULL) {
            p++;
            const char *end = strchr(p, '"');
            if (end && end - p > 0 && end - p <= 32) {
                ESP_LOGI(TAG, "ws op=%.*s", (int)(end - p), p);
            }
        }
    }
    char *out = hxbridge_handle_json((const char *)buf, (int)frame.len);
    free(buf);
    if (!out) {
        return ESP_FAIL;
    }
    size_t out_len = strlen(out);
    if (out_len > 4096) {
        ESP_LOGI(TAG, "ws reply %u bytes", (unsigned)out_len);
    }
    err = ws_send_text(req, out);
    hxbridge_free(out);
    return err;
}

static httpd_handle_t s_http_srv;

void *tonerelay_http_handle(void)
{
    return s_http_srv;
}

static void ws_on_close(httpd_handle_t hd, int fd)
{
    for (size_t i = 0; i < sizeof(s_ws_authed) / sizeof(s_ws_authed[0]); i++) {
        if (s_ws_authed[i] == fd) {
            s_ws_authed[i] = 0;
        }
    }
    tonerelay_relay_on_close(hd, fd);
}

void tonerelay_http_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 24576;
    cfg.task_priority = 16;
    cfg.max_uri_handlers = 20;
#if CONFIG_TONERELAY_AUDIO
    cfg.max_uri_handlers = 40; /* audio capture adds eight, the audio test four more */
#endif
    /* Default is 7 sockets with 3 reserved: only 4 HTTP clients. LRU purge
     * then drops the WebSocket when the SPA fetches JS/CSS/fonts. */
    cfg.lru_purge_enable = false;
    cfg.max_open_sockets = 10;
    cfg.recv_wait_timeout = 60;
    /* The server is one task: a client that stops reading holds every other request, the pedal's /raw frames included (the relay drops a client
     * after 6 s of silence). Nothing the Box sends needs more than a few seconds per send; an update is a receive. */
    cfg.send_wait_timeout = 10;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.server_port = 80;
    cfg.close_fn = ws_on_close;
    httpd_handle_t srv = NULL;
    if (httpd_start(&srv, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed");
        return;
    }
    s_http_srv = srv;

    const httpd_uri_t info = {
        .uri = "/api/info",
        .method = HTTP_GET,
        .handler = api_info,
    };
    const httpd_uri_t usb = {
        .uri = "/api/usb",
        .method = HTTP_GET,
        .handler = api_usb,
    };
    const httpd_uri_t cmd = {
        .uri = "/api/cmd",
        .method = HTTP_POST,
        .handler = api_cmd,
    };
    const httpd_uri_t ws = {
        .uri = "/ws",
        .method = HTTP_GET,
        .handler = ws_handler,
        .is_websocket = true,
        .ws_post_handshake_cb = ws_post_handshake,
    };
    const httpd_uri_t any = {
        .uri = "/*",
        .method = HTTP_GET,
        .handler = static_get,
    };
    const httpd_uri_t any_head = {
        .uri = "/*",
        .method = HTTP_HEAD,
        .handler = static_get,
    };
    httpd_register_uri_handler(srv, &info);
    httpd_register_uri_handler(srv, &usb);
    httpd_register_uri_handler(srv, &cmd);
    httpd_register_uri_handler(srv, &ws);
    tonerelay_relay_register(srv); /* before the /* wildcard so /raw and /api/relay match first */
    tonerelay_audcap_register(srv); /* nothing unless the audio test is built in */
    tonerelay_diag_register(srv);
    tonerelay_ota_register(srv);
    httpd_register_uri_handler(srv, &any);
    httpd_register_uri_handler(srv, &any_head);
    ESP_LOGI(TAG, "HTTP on :80");
}
