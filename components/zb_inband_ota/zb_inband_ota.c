/*
 * zb_inband_ota.c -- serve a Zigbee OTA image to one device from a non-coordinator node.
 * SPDX-License-Identifier: MIT
 *
 * See include/zb_inband_ota.h for what this is and why it works.
 */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "esp_zigbee.h"       /* esp_zigbee_lock_acquire / _release */
#include "ezbee/aps.h"        /* ezb_apsde_data_request, indication hook */
#include "ezbee/nwk.h"        /* ezb_nwk_(get|set)_keepalive_interval */
#include "ezbee/bdb.h"        /* ezb_bdb_dev_joined */

#include "zb_inband_ota.h"
#include "zb_scan.h"

static const char *TAG = "zb_inband_ota";

#define OTA_CLUSTER     0x0019
#define HA_PROFILE      0x0104
#define OTA_FILE_MAGIC  0x0BEEF11EU
#define BLOCK_MAX       48            /* max image-block payload a Telink client takes */
#define KA_FAST_MS      250           /* poll interval during a transfer */
#define KA_SLOW_MS      500           /* poll interval for read/notify */
#define IDLE_END_S      180           /* end a session after this much silence */
#define DONE_LINGER_S   20            /* keep the session this long after UpgradeEnd */

/* OTA cluster command ids */
#define CMD_IMAGE_NOTIFY 0x00
#define CMD_QUERY_REQ    0x01
#define CMD_QUERY_RSP    0x02
#define CMD_BLOCK_REQ    0x03
#define CMD_END_REQ      0x06
#define CMD_END_RSP      0x07

static struct {
    bool     inited;
    uint8_t  src_ep;
    volatile bool active;
    uint16_t addr;
    uint8_t  ep;
    uint8_t  seq;
    uint32_t saved_ka;

    const esp_partition_t *part;
    uint32_t off;
    volatile bool armed;
    uint32_t size;
    uint16_t manu, type;
    uint32_t ver;

    uint32_t rx, tx, tx_err, blocks, rereq;
    uint32_t last_off;
    uint32_t peer_ver;
    int64_t  start_us, last_rx_us, done_us, offer_us, op_us;
    uint32_t cur_ver;             /* target's CurrentFileVersion, from a Read */
    bool     cur_ver_valid;
    int      end_status;

    esp_timer_handle_t timer;
    char     log[ZB_INBAND_OTA_LOG_LINES][ZB_INBAND_OTA_LOG_LEN];
    uint32_t log_n;
} s = { .end_status = -1 };

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...)
{
    char line[ZB_INBAND_OTA_LOG_LEN];
    int n = snprintf(line, sizeof(line), "%lus ", (unsigned long)(esp_timer_get_time() / 1000000));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);
    portENTER_CRITICAL(&s_mux);
    memcpy(s.log[s.log_n % ZB_INBAND_OTA_LOG_LINES], line, ZB_INBAND_OTA_LOG_LEN);
    s.log_n++;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "%s", line);
}

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* Byte length of a ZCL value by its data type tag (enough for OTA attributes). */
static int zcl_vlen(uint8_t t)
{
    switch (t) {
    case 0x10: case 0x18: case 0x20: case 0x28: case 0x30: return 1;
    case 0x19: case 0x21: case 0x29: case 0x31: return 2;
    case 0x22: case 0x2a: return 3;
    case 0x23: case 0x2b: case 0x39: return 4;
    case 0x25: case 0x2d: return 6;
    case 0x27: case 0x2f: case 0xf0: case 0xf1: return 8;
    default: return -1;
    }
}

#ifdef CONFIG_ZB_INBAND_PINNED_TOOLS
/* DEBUG: NWK source aliasing for pinned-server delivery (see Kconfig). */
static bool     s_impers_on;
static uint16_t s_impers_addr;
static uint8_t  s_impers_seq;
#endif

/* Hold the Zigbee lock when calling. */
static bool send_frame(const uint8_t *zcl, uint16_t len)
{
    ezb_apsde_data_req_t req = {
        .dst_address = { .addr_mode = EZB_ADDR_MODE_SHORT, .u.short_addr = s.addr },
        .src_endpoint = s.src_ep,
        .dst_endpoint = s.ep,
        .cluster_id = OTA_CLUSTER,
        .profile_id = HA_PROFILE,
        .radius = 30,
        .tx_options = 0,
        .asdu_length = len,
        .asdu = (uint8_t *)zcl,
    };
#ifdef CONFIG_ZB_INBAND_PINNED_TOOLS
    if (s_impers_on) {                       /* appear to come from the device's server */
        req.tx_options |= EZB_APSDE_TX_OPT_USE_ALIAS;
        req.alias_src_addr = s_impers_addr;
        req.alias_seq_num = s_impers_seq++;
    }
#endif
    if (ezb_apsde_data_request(&req) != EZB_ERR_NONE) {
        s.tx_err++;
        return false;
    }
    s.tx++;
    return true;
}

/* server->client, cluster-specific, default response disabled */
static int cmd_hdr(uint8_t *b, uint8_t seq, uint8_t cmd)
{
    b[0] = 0x19;
    b[1] = seq;
    b[2] = cmd;
    return 3;
}

static int put_file_id(uint8_t *b)
{
    wr16(b, s.manu);
    wr16(b + 2, s.type);
    wr32(b + 4, s.ver);
    return 8;
}

static void send_query_rsp(uint8_t seq)
{
    uint8_t b[3 + 1 + 8 + 4];
    int n = cmd_hdr(b, seq, CMD_QUERY_RSP);
    b[n++] = 0x00;                 /* SUCCESS */
    n += put_file_id(b + n);
    wr32(b + n, s.size);
    n += 4;
    send_frame(b, (uint16_t)n);
}

static void on_block_req(uint8_t seq, const uint8_t *p, int len)
{
    if (len < 14) {
        return;
    }
    uint32_t off = rd32(p + 9);
    uint8_t want = p[13];
    if (!s.armed || rd16(p + 1) != s.manu || rd16(p + 3) != s.type || rd32(p + 5) != s.ver || off >= s.size) {
        uint8_t b[4];
        int n = cmd_hdr(b, seq, 0x05 /* block rsp */);
        b[n++] = 0x95;             /* ABORT */
        send_frame(b, (uint16_t)n);
        note("block req refused: off %lu (armed %d)", (unsigned long)off, s.armed);
        return;
    }
    uint32_t left = s.size - off;
    uint8_t sz = want < BLOCK_MAX ? want : BLOCK_MAX;
    if (sz > left) {
        sz = (uint8_t)left;
    }
    uint8_t b[3 + 1 + 8 + 4 + 1 + BLOCK_MAX];
    int n = cmd_hdr(b, seq, 0x05);
    b[n++] = 0x00;
    n += put_file_id(b + n);
    wr32(b + n, off);
    n += 4;
    b[n++] = sz;
    if (esp_partition_read(s.part, s.off + off, b + n, sz) != ESP_OK) {
        note("image read failed at off %lu", (unsigned long)off);
        return;
    }
    n += sz;
    send_frame(b, (uint16_t)n);
    if (s.blocks && off <= s.last_off) {
        s.rereq++;
    }
    if (s.blocks == 0) {
        s.offer_us = 0;                      /* a block arrived — the offer was taken */
        s.start_us = esp_timer_get_time();
        note("transfer start (first off %lu, req %u)", (unsigned long)off, want);
    }
    s.blocks++;
    s.last_off = off;
}

static void on_end_req(uint8_t seq, const uint8_t *p, int len)
{
    if (len < 9) {
        return;
    }
    s.end_status = p[0];
    s.done_us = esp_timer_get_time();
    note("UpgradeEnd: status 0x%02x ver 0x%08lx (blocks %lu, rereq %lu)", p[0],
         (unsigned long)rd32(p + 5), (unsigned long)s.blocks, (unsigned long)s.rereq);
    if (p[0] == 0x00 && s.armed) {
        uint8_t b[3 + 8 + 8];
        int n = cmd_hdr(b, seq, CMD_END_RSP);
        n += put_file_id(b + n);
        wr32(b + n, 0);            /* current time */
        wr32(b + n + 4, 0);        /* upgrade time = now */
        n += 8;
        send_frame(b, (uint16_t)n);
    }
}

static bool on_aps(const ezb_apsde_data_ind_t *ind)
{
    /* let a running network scan catch its Basic-name ReadAttributesResponse */
    if (ind->src_address.addr_mode == EZB_ADDR_MODE_SHORT)
        zb_scan_sniff(ind->src_address.u.short_addr, ind->cluster_id, ind->asdu, ind->asdu_length);

    if (!s.active || ind->cluster_id != OTA_CLUSTER) {
        return false;              /* not ours: let the stack handle it */
    }
    if (ind->src_address.addr_mode == EZB_ADDR_MODE_SHORT && ind->src_address.u.short_addr != s.addr) {
        return false;              /* another device's OTA frame */
    }
    const uint8_t *a = ind->asdu;
    int ln = ind->asdu_length;
    if (!a || ln < 3) {
        return true;
    }
    s.rx++;
    s.last_rx_us = esp_timer_get_time();
    uint8_t fc = a[0];
    int h = (fc & 0x04) ? 5 : 3;   /* manufacturer code present -> +2 */
    if (ln < h) {
        return true;
    }
    uint8_t seq = a[h - 2], cmd = a[h - 1];
    const uint8_t *p = a + h;
    int pl = ln - h;
    if ((fc & 0x03) == 0) {        /* general command (read attr rsp, default rsp, ...) */
        if (cmd == 0x01) {        /* Read Attributes Response — pull CurrentFileVersion (0x0002) */
            int i = 0;
            while (i + 3 <= pl) {
                uint16_t aid = rd16(p + i);
                uint8_t st = p[i + 2];
                i += 3;
                if (st != 0x00) {           /* unsupported/failed record: no type+value */
                    continue;
                }
                if (i >= pl) break;
                int vlen = zcl_vlen(p[i++]);
                if (vlen < 0 || i + vlen > pl) break;
                if (aid == 0x0002 && vlen == 4) {
                    s.cur_ver = rd32(p + i);
                    s.cur_ver_valid = true;
                    note("device firmware ver 0x%08lx", (unsigned long)s.cur_ver);
                }
                i += vlen;
            }
        } else {
            note("general cmd 0x%02x (%d bytes)", cmd, pl);
        }
        return true;
    }
    if (fc & 0x08) {               /* server->client direction is not ours */
        return true;
    }
    switch (cmd) {
    case CMD_QUERY_REQ:
        if (pl >= 9) {
            s.peer_ver = rd32(p + 5);
            note("QueryNextImage: manu 0x%04x type %u cur 0x%08lx -> %s", rd16(p + 1), rd16(p + 3),
                 (unsigned long)s.peer_ver, s.armed ? "answered" : "no image");
            if (s.armed && rd16(p + 1) == s.manu && rd16(p + 3) == s.type && s.peer_ver != s.ver) {
                send_query_rsp(seq);
            }
        }
        break;
    case CMD_BLOCK_REQ:
        on_block_req(seq, p, pl);
        break;
    case CMD_END_REQ:
        on_end_req(seq, p, pl);
        break;
    default:
        note("cmd 0x%02x (%d bytes)", cmd, pl);
        break;
    }
    return true;
}

static void session_end_locked(const char *why)
{
    /* call with Zigbee lock held */
    if (!s.active) {
        return;
    }
    s.active = false;
    s.offer_us = 0;
    s.op_us = 0;
    ezb_nwk_set_keepalive_interval(s.saved_ka);
    note("session end: %s", why);
}

void zb_inband_ota_stop(void)
{
    if (!s.inited || !s.active) {
        return;
    }
    if (esp_zigbee_lock_acquire(pdMS_TO_TICKS(2000))) {
        session_end_locked("stop");
        esp_zigbee_lock_release();
    }
}

static void tick(void *arg)
{
    (void)arg;
    if (!s.active) {
        return;
    }
    int64_t now = esp_timer_get_time();
    const char *why = NULL;
    if (s.end_status >= 0 && now - s.done_us > (int64_t)DONE_LINGER_S * 1000000LL) {
        why = "done";
    } else if (now - s.last_rx_us > (int64_t)IDLE_END_S * 1000000LL) {
        why = "idle";
    }
    if (why && esp_zigbee_lock_acquire(pdMS_TO_TICKS(2000))) {
        session_end_locked(why);
        esp_zigbee_lock_release();
    }
}

/* Open/refresh a session and send one frame. */
static esp_err_t session_send(uint16_t addr, uint8_t ep, const uint8_t *zcl, uint16_t len, bool fast)
{
    if (!s.inited) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!esp_zigbee_lock_acquire(pdMS_TO_TICKS(5000))) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t r = ESP_FAIL;
    if (ezb_bdb_dev_joined()) {
        if (!s.active || s.addr != addr) {
            s.rx = s.tx = s.tx_err = s.blocks = s.rereq = 0;
            s.end_status = -1;
            s.start_us = 0;
            s.cur_ver_valid = false;          /* new target — forget its version */
        }
        if (!s.active) {
            s.saved_ka = ezb_nwk_get_keepalive_interval();
        }
        s.addr = addr;
        s.ep = ep;
        s.op_us = s.last_rx_us = esp_timer_get_time();   /* op sent; a reply makes last_rx_us > op_us */
        s.active = true;
        ezb_nwk_set_keepalive_interval(fast ? KA_FAST_MS : KA_SLOW_MS);
        r = send_frame(zcl, len) ? ESP_OK : ESP_FAIL;
    }
    esp_zigbee_lock_release();
    return r;
}

esp_err_t zb_inband_ota_init(uint8_t src_endpoint)
{
    if (s.inited) {
        return ESP_OK;
    }
    s.src_ep = src_endpoint ? src_endpoint : 1;
    ezb_apsde_data_indication_handler_register(on_aps);
    const esp_timer_create_args_t t = { .callback = tick, .name = "zbota" };
    if (esp_timer_create(&t, &s.timer) == ESP_OK) {
        esp_timer_start_periodic(s.timer, 5 * 1000000ULL);
    }
    s.inited = true;
    ESP_LOGI(TAG, "ready (src endpoint %u)", s.src_ep);
    return ESP_OK;
}

esp_err_t zb_inband_ota_set_image(const esp_partition_t *part, uint32_t offset, uint32_t size)
{
    if (!part || size < 64) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t hdr[56];
    if (esp_partition_read(part, offset, hdr, sizeof(hdr)) != ESP_OK) {
        return ESP_FAIL;
    }
    if (rd32(hdr) != OTA_FILE_MAGIC || rd32(hdr + 52) != size) {
        return ESP_ERR_INVALID_ARG;   /* not an .ota file, or size mismatch with header */
    }
    s.part = part;
    s.off = offset;
    s.size = size;
    s.manu = rd16(hdr + 10);
    s.type = rd16(hdr + 12);
    s.ver = rd32(hdr + 14);
    s.armed = true;
    note("image set: %lu bytes manu 0x%04x type %u ver 0x%08lx", (unsigned long)size, s.manu, s.type,
         (unsigned long)s.ver);
    return ESP_OK;
}

esp_err_t zb_inband_ota_set_image_auto(const esp_partition_t *part, uint32_t offset)
{
    if (!part) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t hdr[56];
    if (esp_partition_read(part, offset, hdr, sizeof(hdr)) != ESP_OK) {
        return ESP_FAIL;
    }
    if (rd32(hdr) != OTA_FILE_MAGIC) {
        return ESP_ERR_INVALID_ARG;       /* no .ota file flashed here */
    }
    return zb_inband_ota_set_image(part, offset, rd32(hdr + 52));
}

void zb_inband_ota_clear_image(void)
{
    s.armed = false;
}

void zb_inband_ota_clear_log(void)
{
    portENTER_CRITICAL(&s_mux);
    s.log_n = 0;
    portEXIT_CRITICAL(&s_mux);
    s.end_status = -1;
    s.offer_us = 0;
    s.cur_ver_valid = false;
}

esp_err_t zb_inband_ota_read_attrs(uint16_t addr, uint8_t ep)
{
    /* general read-attributes (fc 0x00, server->client): upgrade-server id (0x0001),
       file offset (0x0002), current version (0x0006), status (0x0007), manu (0x0008) */
    uint8_t b[3 + 10] = { 0x10, ++s.seq, 0x00, 0x01, 0x00, 0x02, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00 };
    return session_send(addr, ep, b, sizeof(b), false);
}

esp_err_t zb_inband_ota_claim_server(uint16_t addr, uint8_t ep)
{
    /* general Write Attributes (fc 0x10, server->client): UpgradeServerID (0x0000),
       type 0xF0 (IEEE address) = our EUI64, stored little-endian */
    ezb_extaddr_t ea;
    ezb_nwk_get_extended_address(&ea);
    uint8_t b[3 + 2 + 1 + 8];
    int n = 0;
    b[n++] = 0x10;
    b[n++] = ++s.seq;
    b[n++] = 0x02;                 /* Write Attributes */
    wr16(b + n, 0x0000);
    n += 2;
    b[n++] = 0xF0;                 /* IEEE address */
    memcpy(b + n, ea.u8, 8);
    n += 8;
    return session_send(addr, ep, b, (uint16_t)n, false);
}

esp_err_t zb_inband_ota_notify(uint16_t addr, uint8_t ep)
{
    uint8_t b[3 + 2];
    int n = cmd_hdr(b, ++s.seq, CMD_IMAGE_NOTIFY);
    b[n++] = 0x00;                 /* payload type 0: jitter only */
    b[n++] = 100;                  /* query jitter */
    return session_send(addr, ep, b, (uint16_t)n, s.armed);
}

esp_err_t zb_inband_ota_offer(uint16_t addr, uint8_t ep)
{
    if (!s.armed) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t b[3 + 1 + 8 + 4];
    int n = cmd_hdr(b, ++s.seq, CMD_QUERY_RSP);
    b[n++] = 0x00;
    n += put_file_id(b + n);
    wr32(b + n, s.size);
    n += 4;
    esp_err_t e = session_send(addr, ep, b, (uint16_t)n, true);
    if (e == ESP_OK) {
        s.offer_us = esp_timer_get_time();   /* mark: offered, waiting for a block req */
    }
    return e;
}

void zb_inband_ota_get_status(zb_inband_ota_status_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    int64_t now = esp_timer_get_time();
    out->active = s.active;
    out->armed = s.armed;
    out->addr = s.addr;
    out->ep = s.ep;
    out->manu = s.manu;
    out->type = s.type;
    out->ver = s.ver;
    out->size = s.size;
    out->rx = s.rx;
    out->tx = s.tx;
    out->tx_err = s.tx_err;
    out->blocks = s.blocks;
    out->rereq = s.rereq;
    out->offset = s.last_off;
    out->peer_ver = s.peer_ver;
    out->end_status = s.end_status;
    out->elapsed_s = s.start_us ? (long)(((s.end_status >= 0 ? s.done_us : now) - s.start_us) / 1000000) : -1;
    out->idle_s = s.active ? (long)((now - s.last_rx_us) / 1000000) : -1;
    /* seconds since an offer that produced no block yet (-1 = n/a) — a stall here
     * means the device declined (already up to date / image not newer) or ignored us */
    out->offer_wait_s = (s.offer_us && s.blocks == 0) ? (long)((now - s.offer_us) / 1000000) : -1;
    /* seconds since the last op with NO reply yet (-1 = replied or idle): a large
     * value means the target never answered — wrong Network ID / device not there */
    out->resp_wait_s = (s.op_us && s.last_rx_us <= s.op_us) ? (long)((now - s.op_us) / 1000000) : -1;
    out->cur_ver = s.cur_ver;
    out->cur_ver_valid = s.cur_ver_valid;

    portENTER_CRITICAL(&s_mux);
    uint32_t total = s.log_n;
    uint32_t cnt = total > ZB_INBAND_OTA_LOG_LINES ? ZB_INBAND_OTA_LOG_LINES : total;
    uint32_t first = total - cnt;
    for (uint32_t i = 0; i < cnt; i++) {
        memcpy(out->log[i], s.log[(first + i) % ZB_INBAND_OTA_LOG_LINES], ZB_INBAND_OTA_LOG_LEN);
        out->log[i][ZB_INBAND_OTA_LOG_LEN - 1] = 0;
    }
    out->log_count = cnt;
    portEXIT_CRITICAL(&s_mux);
}

/* --- pinned-server delivery (DEBUG) --- */
bool zb_inband_ota_pinned_tools(void)
{
#ifdef CONFIG_ZB_INBAND_PINNED_TOOLS
    return true;
#else
    return false;
#endif
}

void zb_inband_ota_set_impersonate(bool on, uint16_t alias_addr)
{
#ifdef CONFIG_ZB_INBAND_PINNED_TOOLS
    s_impers_on = on;
    s_impers_addr = alias_addr;
    if (on) note("impersonating server 0x%04x (alias source)", alias_addr);
    else    note("impersonation off");
#else
    (void)on; (void)alias_addr;
#endif
}

bool zb_inband_ota_get_impersonate(uint16_t *alias_addr)
{
#ifdef CONFIG_ZB_INBAND_PINNED_TOOLS
    if (alias_addr) *alias_addr = s_impers_addr;
    return s_impers_on;
#else
    (void)alias_addr;
    return false;
#endif
}
