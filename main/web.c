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
#include "esp_http_server.h"
#include "esp_partition.h"
#include "esp_log.h"
#include "zb_inband_ota.h"
#include "web.h"

static const char *TAG = "web";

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
    char *b = malloc(2800);
    if (!b) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem"); return; }
    int n = snprintf(b, 2800,
        "{\"msg\":\"%s\",\"joined\":%s,\"self_addr\":%u,\"channel\":%u,"
        "\"active\":%s,\"addr\":\"%04x\",\"ep\":%u,"
        "\"image\":{\"armed\":%s,\"size\":%lu,\"manu\":%u,\"type\":%u,\"ver\":%lu},"
        "\"blocks\":%lu,\"offset\":%lu,\"rereq\":%lu,\"tx_err\":%lu,"
        "\"end_status\":%d,\"elapsed_s\":%ld,\"offer_wait_s\":%ld,\"resp_wait_s\":%ld,"
        "\"cur_ver\":%lu,\"cur_ver_valid\":%s,\"log\":[",
        msg, g_zb_joined ? "true" : "false", g_zb_addr, g_zb_ch,
        st.active ? "true" : "false", st.addr, st.ep,
        st.armed ? "true" : "false", (unsigned long)st.size, st.manu, st.type, (unsigned long)st.ver,
        (unsigned long)st.blocks, (unsigned long)st.offset, (unsigned long)st.rereq, (unsigned long)st.tx_err,
        st.end_status, st.elapsed_s, st.offer_wait_s, st.resp_wait_s,
        (unsigned long)st.cur_ver, st.cur_ver_valid ? "true" : "false");
    for (uint32_t i = 0; i < st.log_count && n < 2800 - ZB_INBAND_OTA_LOG_LEN - 8; i++) {
        char line[ZB_INBAND_OTA_LOG_LEN];
        memcpy(line, st.log[i], sizeof(line));
        for (char *c = line; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
        n += snprintf(b + n, 2800 - n, "%s\"%s\"", i ? "," : "", line);
    }
    snprintf(b + n, 2800 - n, "]}");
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
        msg = "need a target short address";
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

void web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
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
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(srv, &routes[i]);
    }
    ESP_LOGI(TAG, "web UI at http://192.168.4.1/");
}
