/*
 * web.c -- tiny SoftAP web UI that drives the zb_inband_ota component.
 * SPDX-License-Identifier: MIT
 *
 *   GET  /            the page (embedded index.html)
 *   GET  /status      JSON: join state + transfer status + recent log
 *   GET  /do?do=..&addr=..&ep=..   read | offer | notify | claim | stop
 *   POST /image       body = raw .ota, stored in the spare OTA slot ("otaimg" tail)
 */
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "esp_http_server.h"
#include "esp_partition.h"
#include "nvs.h"
#include "esp_log.h"
#include "zb_inband_ota.h"
#include "zb_scan.h"
#include "web.h"

static const char *TAG = "web";

/* last target the user acted on, kept in NVS so the page can pre-fill it next time
 * (a convenience default, not a lock — any new value overwrites it) */
static uint16_t s_last_addr;
static uint8_t  s_last_ep = 1;

static void last_target_load(void)
{
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READONLY, &h) != ESP_OK) return;
    nvs_get_u16(h, "addr", &s_last_addr);
    nvs_get_u8(h, "ep", &s_last_ep);
    nvs_close(h);
}

static void last_target_save(uint16_t addr, uint8_t ep)
{
    if (addr == s_last_addr && ep == s_last_ep) return;   /* no change — skip the write */
    s_last_addr = addr;
    s_last_ep = ep;
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u16(h, "addr", addr);
    nvs_set_u8(h, "ep", ep);
    nvs_commit(h);
    nvs_close(h);
}

/* "known devices": a short list the user can name and pick from, kept in NVS.
 * A Network ID is a joined device's short address and can change if it rejoins,
 * so these are convenience bookmarks, not permanent bindings. */
#define KNOWN_MAX  10
#define KDESC_MAX  25            /* bytes incl. NUL */
typedef struct { uint16_t addr; uint8_t ep; char desc[KDESC_MAX]; } known_t;
static known_t s_known[KNOWN_MAX];
static uint8_t s_known_n;

static void known_load(void)
{
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READONLY, &h) != ESP_OK) return;
    size_t sz = sizeof s_known;
    if (nvs_get_blob(h, "known", s_known, &sz) != ESP_OK) sz = 0;
    uint8_t n = 0;
    nvs_get_u8(h, "known_n", &n);
    s_known_n = (n <= KNOWN_MAX) ? n : 0;
    nvs_close(h);
}

static void known_store(void)
{
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "known", s_known, sizeof s_known);
    nvs_set_u8(h, "known_n", s_known_n);
    nvs_commit(h);
    nvs_close(h);
}

static const char *known_add(uint16_t addr, uint8_t ep, const char *desc)
{
    if (addr == 0x0000 || addr >= 0xfff8) return "enter a valid Network ID first";
    int idx = -1;
    for (int i = 0; i < s_known_n; i++) if (s_known[i].addr == addr) { idx = i; break; }
    if (idx < 0) {
        if (s_known_n >= KNOWN_MAX) return "known devices list is full";
        idx = s_known_n++;
    }
    s_known[idx].addr = addr;
    s_known[idx].ep = ep ? ep : 1;
    snprintf(s_known[idx].desc, sizeof s_known[idx].desc, "%s", desc ? desc : "");
    known_store();
    return "saved to known devices";
}

static const char *known_remove(uint16_t addr)
{
    for (int i = 0; i < s_known_n; i++) if (s_known[i].addr == addr) {
        for (int j = i; j + 1 < s_known_n; j++) s_known[j] = s_known[j + 1];
        s_known_n--;
        known_store();
        return "removed from known devices";
    }
    return "not in the list";
}

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[]   asm("_binary_index_html_end");

/* set by app_main on join */
volatile bool     g_zb_joined = false;
volatile uint16_t g_zb_addr   = 0;
volatile uint8_t  g_zb_ch     = 0;

static esp_err_t page_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1);
}

static void send_status(httpd_req_t *req, const char *msg)
{
    zb_inband_ota_status_t st;
    zb_inband_ota_get_status(&st);
    /* sanitize the SSID for embedding in JSON (it is user-supplied) */
    char ssid[33];
    snprintf(ssid, sizeof ssid, "%s", g_sta_ssid);
    for (char *c = ssid; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
    char reason[48];
    snprintf(reason, sizeof reason, "%s", g_sta_reason_str);
    for (char *c = reason; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
    uint16_t impers_a = 0;
    int impers = zb_inband_ota_get_impersonate(&impers_a) ? (int)impers_a : -1;
    const char *pinned = zb_inband_ota_pinned_tools() ? "true" : "false";
    /* known-devices list as a JSON array */
    char kbuf[600];
    int kn = snprintf(kbuf, sizeof kbuf, "[");
    for (int i = 0; i < s_known_n && kn < (int)sizeof kbuf - 80; i++) {
        char d[KDESC_MAX];
        snprintf(d, sizeof d, "%s", s_known[i].desc);
        for (char *c = d; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
        kn += snprintf(kbuf + kn, sizeof kbuf - kn, "%s{\"addr\":\"%04x\",\"ep\":%u,\"desc\":\"%s\"}",
                       i ? "," : "", s_known[i].addr, s_known[i].ep, d);
    }
    snprintf(kbuf + kn, sizeof kbuf - kn, "]");
    char *b = malloc(4096);
    if (!b) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem"); return; }
    int n = snprintf(b, 4096,
        "{\"msg\":\"%s\",\"joined\":%s,\"self_addr\":%u,\"channel\":%u,"
        "\"active\":%s,\"addr\":\"%04x\",\"ep\":%u,"
        "\"last_addr\":\"%04x\",\"last_ep\":%u,\"known\":%s,"
        "\"sta_enabled\":%s,\"sta_connected\":%s,\"sta_ssid\":\"%s\",\"sta_ip\":\"%s\","
        "\"sta_reason\":%d,\"sta_tries\":%d,\"sta_reason_str\":\"%s\","
        "\"image\":{\"armed\":%s,\"size\":%lu,\"manu\":%u,\"type\":%u,\"ver\":%lu},"
        "\"blocks\":%lu,\"offset\":%lu,\"rereq\":%lu,\"tx_err\":%lu,"
        "\"end_status\":%d,\"elapsed_s\":%ld,\"offer_wait_s\":%ld,\"resp_wait_s\":%ld,"
        "\"cur_ver\":%lu,\"cur_ver_valid\":%s,"
        "\"pinned_tools\":%s,\"impers\":%d,\"log\":[",
        msg, g_zb_joined ? "true" : "false", g_zb_addr, g_zb_ch,
        st.active ? "true" : "false", st.addr, st.ep,
        s_last_addr, s_last_ep, kbuf,
        g_sta_enabled ? "true" : "false", g_sta_connected ? "true" : "false", ssid, g_sta_ip,
        g_sta_reason, g_sta_tries, reason,
        st.armed ? "true" : "false", (unsigned long)st.size, st.manu, st.type, (unsigned long)st.ver,
        (unsigned long)st.blocks, (unsigned long)st.offset, (unsigned long)st.rereq, (unsigned long)st.tx_err,
        st.end_status, st.elapsed_s, st.offer_wait_s, st.resp_wait_s,
        (unsigned long)st.cur_ver, st.cur_ver_valid ? "true" : "false",
        pinned, impers);
    for (uint32_t i = 0; i < st.log_count && n < 4096 - ZB_INBAND_OTA_LOG_LEN - 8; i++) {
        char line[ZB_INBAND_OTA_LOG_LEN];
        memcpy(line, st.log[i], sizeof(line));
        for (char *c = line; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
        n += snprintf(b + n, 4096 - n, "%s\"%s\"", i ? "," : "", line);
    }
    snprintf(b + n, 4096 - n, "]}");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, b);
    free(b);
}

static esp_err_t status_get(httpd_req_t *req)
{
    send_status(req, "ok");
    return ESP_OK;
}

static esp_err_t do_get(httpd_req_t *req)
{
    char qs[96] = "", v[16], op[12] = "";
    uint16_t addr = 0;
    uint8_t ep = 1;
    if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) == ESP_OK) {
        httpd_query_key_value(qs, "do", op, sizeof(op));
        if (httpd_query_key_value(qs, "addr", v, sizeof(v)) == ESP_OK) addr = (uint16_t)strtoul(v, NULL, 16);
        if (httpd_query_key_value(qs, "ep", v, sizeof(v)) == ESP_OK) ep = (uint8_t)atoi(v);
    }
    const char *msg = "ok";
    if (!strcmp(op, "stop")) {
        zb_inband_ota_stop();
    } else if (!strcmp(op, "reset")) {
        zb_inband_ota_clear_log();
        msg = "cleared";
    } else if (addr == 0x0000 || addr >= 0xfff8) {
        msg = "enter the Network ID (the device's hex id)";
    } else if (!strcmp(op, "read")) {
        msg = zb_inband_ota_read_attrs(addr, ep) == ESP_OK ? "read sent" : "send failed";
    } else if (!strcmp(op, "notify")) {
        msg = zb_inband_ota_notify(addr, ep) == ESP_OK ? "notify sent" : "send failed";
    } else if (!strcmp(op, "claim")) {
        msg = zb_inband_ota_claim_server(addr, ep) == ESP_OK ? "claim sent" : "send failed";
    } else if (!strcmp(op, "offer")) {
        esp_err_t e = zb_inband_ota_offer(addr, ep);
        msg = e == ESP_ERR_INVALID_STATE ? "load an image first"
            : e == ESP_OK ? "update started" : "send failed (joined?)";
    } else {
        msg = "unknown op";
    }
    /* remember a valid target so the page can offer it as the default next time */
    if (addr != 0x0000 && addr < 0xfff8 &&
        (!strcmp(op, "read") || !strcmp(op, "offer") || !strcmp(op, "notify") || !strcmp(op, "claim")))
        last_target_save(addr, ep);
    send_status(req, msg);
    return ESP_OK;
}

static esp_err_t image_post(httpd_req_t *req)
{
    const char *msg = "ok";
    int total = req->content_len, got = 0;
    /* the image lives in the dedicated "otaimg" data partition (see partitions.csv) */
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "otaimg");
    char *buf = NULL;
    zb_inband_ota_status_t st;
    zb_inband_ota_get_status(&st);

    if (st.active) {
        msg = "busy — stop the current transfer first";
    } else if (!part) {
        msg = "no 'otaimg' partition";
    } else if (total < 64 || total > (int)part->size) {
        msg = "bad size";
    } else if (!(buf = malloc(2048))) {
        msg = "no mem";
    } else {
        zb_inband_ota_clear_image();
        esp_err_t e = esp_partition_erase_range(part, 0, part->size);
        int idle = 0;
        while (e == ESP_OK && got < total) {
            int want = total - got < 2048 ? total - got : 2048;
            int r = httpd_req_recv(req, buf, want);
            if (r == HTTPD_SOCK_ERR_TIMEOUT && ++idle < 6) continue;
            idle = 0;
            if (r <= 0) { e = ESP_FAIL; break; }
            e = esp_partition_write(part, got, buf, r);
            got += r;
        }
        if (e != ESP_OK || got != total) msg = "receive/write failed";
        else if (zb_inband_ota_set_image_auto(part, 0) != ESP_OK) msg = "not a valid .ota file";
        else msg = "image loaded";
        free(buf);
    }
    send_status(req, msg);
    return ESP_OK;
}

/* decode application/x-www-form-urlencoded in place ('+' -> space, %XX -> byte) */
static void url_decode(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '+') {
            *o++ = ' ';
        } else if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            char h[3] = { p[1], p[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            p += 2;
        } else {
            *o++ = *p;
        }
    }
    *o = 0;
}

/* POST /wifi   body: ssid=..&pass=..  (sets the home-Wi-Fi client leg)
 *              body: do=forget        (drops back to AP-only) */
static esp_err_t wifi_post(httpd_req_t *req)
{
    char buf[320];
    int len = req->content_len, got = 0;
    if (len <= 0 || len >= (int)sizeof buf) { send_status(req, "bad request"); return ESP_OK; }
    while (got < len) {
        int r = httpd_req_recv(req, buf + got, len - got);
        if (r <= 0) { send_status(req, "receive failed"); return ESP_OK; }
        got += r;
    }
    buf[len] = 0;
    char doo[12] = "", ssid[96] = "", pass[128] = "";
    httpd_query_key_value(buf, "do", doo, sizeof doo);
    httpd_query_key_value(buf, "ssid", ssid, sizeof ssid);
    httpd_query_key_value(buf, "pass", pass, sizeof pass);
    url_decode(ssid);
    url_decode(pass);
    const char *msg;
    if (!strcmp(doo, "forget")) {
        wifi_sta_forget();
        msg = "home Wi-Fi forgotten — AP only";
    } else if (ssid[0]) {
        wifi_sta_apply(ssid, pass);
        msg = "connecting to home Wi-Fi…";
    } else {
        msg = "enter a Wi-Fi name";
    }
    send_status(req, msg);
    return ESP_OK;
}

/* POST /known  body: addr=..&ep=..&desc=..  (add/update)  |  do=remove&addr=..  */
static esp_err_t known_post(httpd_req_t *req)
{
    char buf[256];
    int len = req->content_len, got = 0;
    if (len <= 0 || len >= (int)sizeof buf) { send_status(req, "bad request"); return ESP_OK; }
    while (got < len) {
        int r = httpd_req_recv(req, buf + got, len - got);
        if (r <= 0) { send_status(req, "receive failed"); return ESP_OK; }
        got += r;
    }
    buf[len] = 0;
    char doo[12] = "", av[16] = "", ev[8] = "", desc[64] = "";
    httpd_query_key_value(buf, "do", doo, sizeof doo);
    httpd_query_key_value(buf, "addr", av, sizeof av);
    httpd_query_key_value(buf, "ep", ev, sizeof ev);
    httpd_query_key_value(buf, "desc", desc, sizeof desc);
    url_decode(desc);
    uint16_t addr = (uint16_t)strtoul(av, NULL, 16);
    uint8_t ep = ev[0] ? (uint8_t)atoi(ev) : 1;
    send_status(req, !strcmp(doo, "remove") ? known_remove(addr) : known_add(addr, ep, desc));
    return ESP_OK;
}

/* GET /scan  → current scan results;  POST /scan → start a scan, then results */
static void send_scan(httpd_req_t *req)
{
    zb_scan_dev_t d[40];
    bool running = false;
    long el = 0;
    int n = zb_scan_get(d, 40, &running, &el);
    char *b = malloc(5200);
    if (!b) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem"); return; }
    int p = snprintf(b, 5200, "{\"running\":%s,\"elapsed_s\":%ld,\"devs\":[",
                     running ? "true" : "false", el);
    for (int i = 0; i < n && p < 5200 - 200; i++) {
        char manuf[20], model[28];
        snprintf(manuf, sizeof manuf, "%s", d[i].manuf);
        snprintf(model, sizeof model, "%s", d[i].model);
        for (char *c = manuf; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
        for (char *c = model; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
        p += snprintf(b + p, 5200 - p,
            "%s{\"addr\":\"%04x\",\"type\":%u,\"rx\":%u,\"lqi\":%u,"
            "\"ota\":%u,\"ota_ep\":%u,\"devid\":%u,\"manuf\":\"%s\",\"model\":\"%s\","
            "\"ieee\":\"%02x%02x%02x%02x%02x%02x%02x%02x\"}",
            i ? "," : "", d[i].addr, d[i].type, d[i].rx_on, d[i].lqi,
            d[i].ota, d[i].ota_ep, d[i].devid, manuf, model,
            d[i].ieee[7], d[i].ieee[6], d[i].ieee[5], d[i].ieee[4],
            d[i].ieee[3], d[i].ieee[2], d[i].ieee[1], d[i].ieee[0]);
    }
    snprintf(b + p, 5200 - p, "]}");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, b);
    free(b);
}

static esp_err_t scan_get(httpd_req_t *req)
{
    send_scan(req);
    return ESP_OK;
}

static esp_err_t scan_post(httpd_req_t *req)
{
    char qs[48] = "", op[12] = "", dv[4] = "";
    if (httpd_req_get_url_query_str(req, qs, sizeof qs) == ESP_OK) {
        httpd_query_key_value(qs, "do", op, sizeof op);
        httpd_query_key_value(qs, "deep", dv, sizeof dv);
    }
    if (!strcmp(op, "stop")) zb_scan_stop();
    else if (g_zb_joined) zb_scan_start(dv[0] == '1');
    send_scan(req);
    return ESP_OK;
}

/* POST /impers?on=1&addr=0000  — DEBUG: alias our OTA source as the device's server
 * (only effective if built with CONFIG_ZB_INBAND_PINNED_TOOLS). */
static esp_err_t impers_post(httpd_req_t *req)
{
    char qs[64] = "", onv[4] = "", av[8] = "";
    if (httpd_req_get_url_query_str(req, qs, sizeof qs) == ESP_OK) {
        httpd_query_key_value(qs, "on", onv, sizeof onv);
        httpd_query_key_value(qs, "addr", av, sizeof av);
    }
    const char *msg;
    if (!zb_inband_ota_pinned_tools()) {
        msg = "unavailable — build with CONFIG_ZB_INBAND_PINNED_TOOLS";
    } else if (onv[0] == '1') {
        zb_inband_ota_set_impersonate(true, (uint16_t)strtoul(av, NULL, 16));
        msg = "impersonation on";
    } else {
        zb_inband_ota_set_impersonate(false, 0);
        msg = "impersonation off";
    }
    send_status(req, msg);
    return ESP_OK;
}

void web_start(void)
{
    last_target_load();
    known_load();
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = 12;
    cfg.lru_purge_enable = true;
    httpd_handle_t srv = NULL;
    if (httpd_start(&srv, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed");
        return;
    }
    const httpd_uri_t routes[] = {
        { .uri = "/",       .method = HTTP_GET,  .handler = page_get },
        { .uri = "/status", .method = HTTP_GET,  .handler = status_get },
        { .uri = "/do",     .method = HTTP_GET,  .handler = do_get },
        { .uri = "/image",  .method = HTTP_POST, .handler = image_post },
        { .uri = "/wifi",   .method = HTTP_POST, .handler = wifi_post },
        { .uri = "/known",  .method = HTTP_POST, .handler = known_post },
        { .uri = "/scan",   .method = HTTP_GET,  .handler = scan_get },
        { .uri = "/scan",   .method = HTTP_POST, .handler = scan_post },
        { .uri = "/impers", .method = HTTP_POST, .handler = impers_post },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(srv, &routes[i]);
    }
    ESP_LOGI(TAG, "web UI at http://192.168.4.1/");
}
