/*
 * http_api.c -- illustrative HTTP wrapper around the zb_inband_ota component.
 * SPDX-License-Identifier: MIT
 *
 * Drop these two handlers into your existing esp_http_server and register them:
 *
 *     httpd_uri_t g = { .uri = "/zbota", .method = HTTP_GET,  .handler = zbota_http_get };
 *     httpd_uri_t p = { .uri = "/zbota", .method = HTTP_POST, .handler = zbota_http_post };
 *     httpd_register_uri_handler(server, &g);
 *     httpd_register_uri_handler(server, &p);
 *
 * and call zb_inband_ota_init(1) once after your Zigbee node has joined.
 *
 *   GET  /zbota                     status (JSON)
 *   GET  /zbota?do=read&addr=abcd   read the target's OTA attributes (changes nothing)
 *   GET  /zbota?do=notify&addr=abcd send Image Notify
 *   GET  /zbota?do=claim&addr=abcd  point the device's UpgradeServerID at us
 *   GET  /zbota?do=offer&addr=abcd  start the transfer (needs an uploaded image)
 *   GET  /zbota?do=stop             end the session
 *   POST /zbota   (body = .ota file) store the image in the spare OTA slot and arm
 *
 * ADD YOUR OWN AUTH. These handlers push firmware to a device -- gate them behind
 * whatever your project uses (here: none). The upload is stored in the tail of the
 * partition returned by esp_ota_get_next_update_partition(); it is forgotten on
 * reboot, and a hub OTA overwrites it.
 *
 * This file is a reference snippet, not a standalone component.
 */
#include <stdlib.h>
#include <string.h>
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "zb_inband_ota.h"

#define IMG_AREA 0x40000U    /* reserve the last 256 KB of the spare app slot for the image */

static void send_status(httpd_req_t *req, const char *msg)
{
    zb_inband_ota_status_t st;
    zb_inband_ota_get_status(&st);
    char *b = malloc(2600);
    if (!b) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem");
        return;
    }
    int n = snprintf(b, 2600,
        "{\"msg\":\"%s\",\"active\":%s,\"addr\":\"%04x\",\"ep\":%u,"
        "\"image\":{\"armed\":%s,\"size\":%lu,\"manu\":%u,\"type\":%u,\"ver\":%lu},"
        "\"rx\":%lu,\"tx\":%lu,\"tx_err\":%lu,\"blocks\":%lu,\"rereq\":%lu,\"offset\":%lu,"
        "\"peer_ver\":%lu,\"end_status\":%d,\"elapsed_s\":%ld,\"idle_s\":%ld,\"log\":[",
        msg, st.active ? "true" : "false", st.addr, st.ep,
        st.armed ? "true" : "false", (unsigned long)st.size, st.manu, st.type, (unsigned long)st.ver,
        (unsigned long)st.rx, (unsigned long)st.tx, (unsigned long)st.tx_err, (unsigned long)st.blocks,
        (unsigned long)st.rereq, (unsigned long)st.offset, (unsigned long)st.peer_ver, st.end_status,
        st.elapsed_s, st.idle_s);
    for (uint32_t i = 0; i < st.log_count && n < 2600 - ZB_INBAND_OTA_LOG_LEN - 8; i++) {
        char line[ZB_INBAND_OTA_LOG_LEN];
        memcpy(line, st.log[i], sizeof(line));
        for (char *c = line; *c; c++) {
            if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
        }
        n += snprintf(b + n, 2600 - n, "%s\"%s\"", i ? "," : "", line);
    }
    snprintf(b + n, 2600 - n, "]}");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, b);
    free(b);
}

esp_err_t zbota_http_get(httpd_req_t *req)
{
    char q[96] = "", v[16], op[12] = "";
    uint16_t addr = 0;
    uint8_t ep = 1;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "do", op, sizeof(op));
        if (httpd_query_key_value(q, "addr", v, sizeof(v)) == ESP_OK) addr = (uint16_t)strtoul(v, NULL, 16);
        if (httpd_query_key_value(q, "ep", v, sizeof(v)) == ESP_OK) ep = (uint8_t)atoi(v);
    }
    const char *msg = "ok";
    if (!op[0]) {
        /* status only */
    } else if (!strcmp(op, "stop") || !strcmp(op, "clear")) {
        zb_inband_ota_stop();
        if (!strcmp(op, "clear")) zb_inband_ota_clear_image();
    } else if (addr == 0x0000 || addr >= 0xfff8) {
        msg = "need addr=<hex short address>";
    } else if (!strcmp(op, "read")) {
        msg = zb_inband_ota_read_attrs(addr, ep) == ESP_OK ? "read sent" : "send failed";
    } else if (!strcmp(op, "notify")) {
        msg = zb_inband_ota_notify(addr, ep) == ESP_OK ? "notify sent" : "send failed";
    } else if (!strcmp(op, "claim")) {
        msg = zb_inband_ota_claim_server(addr, ep) == ESP_OK ? "claim sent" : "send failed";
    } else if (!strcmp(op, "offer")) {
        esp_err_t e = zb_inband_ota_offer(addr, ep);
        msg = e == ESP_ERR_INVALID_STATE ? "no image loaded" : e == ESP_OK ? "offer sent" : "send failed";
    } else {
        msg = "unknown do=";
    }
    send_status(req, msg);
    return ESP_OK;
}

esp_err_t zbota_http_post(httpd_req_t *req)
{
    const char *msg = "ok";
    int total = req->content_len, got = 0;
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    char *buf = NULL;
    zb_inband_ota_status_t st;
    zb_inband_ota_get_status(&st);

    if (st.active) {
        msg = "busy: stop the session first (do=stop)";
    } else if (!part || part == esp_ota_get_running_partition() || part->size < IMG_AREA) {
        msg = "no spare partition to store the image";
    } else if (total < 64 || total > (int)IMG_AREA) {
        msg = "bad size (64 bytes .. 256 KB)";
    } else if (!(buf = malloc(2048))) {
        msg = "no mem";
    } else {
        uint32_t base = part->size - IMG_AREA;
        zb_inband_ota_clear_image();
        esp_err_t e = esp_partition_erase_range(part, base, IMG_AREA);
        int idle = 0;
        while (e == ESP_OK && got < total) {
            int want = total - got < 2048 ? total - got : 2048;
            int r = httpd_req_recv(req, buf, want);
            if (r == HTTPD_SOCK_ERR_TIMEOUT && ++idle < 6) continue;
            idle = 0;
            if (r <= 0) { e = ESP_FAIL; break; }
            e = esp_partition_write(part, base + got, buf, r);
            got += r;
        }
        if (e != ESP_OK || got != total) {
            msg = "receive/write failed";
        } else if (zb_inband_ota_set_image(part, base, (uint32_t)total) != ESP_OK) {
            msg = "not a .ota file, or header size mismatch";
        } else {
            msg = "image stored";
        }
        free(buf);
    }
    send_status(req, msg);
    return ESP_OK;
}
