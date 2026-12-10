/*
 * zb_scan -- discover Zigbee devices and tell which are OTA-updatable, from a
 * non-coordinator node. SPDX-License-Identifier: MIT
 *
 * One timer issues a single request at a time (callbacks only update state):
 *   1. DISCOVER -- Mgmt_Lqi neighbor-table walk -> {short addr, IEEE, type, lqi}.
 *   2. IDENTIFY -- per device: Active_EP (retried for sleepy ones), Simple_Desc
 *      per endpoint to find the OTA Upgrade cluster (0x0019) and its endpoint,
 *      then a ZCL Basic read for ManufacturerName/ModelIdentifier.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"

#include "esp_zigbee.h"
#include "ezbee/zdo.h"
#include "ezbee/nwk.h"
#include "ezbee/aps.h"


#include "zb_scan.h"

static const char *TAG = "zbscan";

#define SCAN_MAX_DEV    40
#define SCAN_MAX_NODES  10
#define REQ_TIMEOUT_MS  4500     /* client-side timeout for LQI/Simple_Desc/Basic */
#define AEP_TIMEOUT_MS  25000    /* Active_EP: let the stack's own ~15s give-up drive it */
#define MAX_AEP_TRIES   1        /* normal: one shot per device (fast) */
#define DEEP_AEP_TRIES  5        /* deep: keep retrying so a sleepy device gets caught on a poll */
#define TICK_MS         350
#define SCAN_MAX_MS     150000
#define DEEP_MAX_MS     420000
#define OTA_CLUSTER     0x0019
#define BASIC_CLUSTER   0x0000
#define ATTR_MANUF      0x0004
#define ATTR_MODEL      0x0005
#define MY_SRC_EP       1
#define MAX_EPS         16

enum { PH_DISCOVER, PH_IDENTIFY, PH_DONE };
enum { REQ_NONE, REQ_LQI, REQ_AEP, REQ_SDESC, REQ_BASIC };

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_timer;

static struct {
    bool     running;
    int      phase;
    int64_t  start_us;
    uint16_t self_addr;

    zb_scan_dev_t dev[SCAN_MAX_DEV];
    int      n;

    /* DISCOVER */
    uint16_t queue[SCAN_MAX_NODES];
    int      q_head, q_tail;
    uint16_t queried[SCAN_MAX_NODES];
    int      queried_n;
    bool     cur_valid;
    uint16_t cur;
    uint8_t  cur_index;

    /* IDENTIFY */
    int      id_i;
    bool     ep_fetched, ep_ok;
    uint8_t  eplist[MAX_EPS];
    int      ep_n, ep_i, aep_tries;
    bool     basic_done;

    /* shared */
    bool     pending;
    int      cur_req;
    uint16_t req_addr;
    uint8_t  req_ep;
    int64_t  last_tx_us;

    int      max_tries;          /* Active_EP retry budget (normal vs deep) */
    int64_t  max_us;             /* overall time cap */
} sc;

/* ---- helpers (mux held) ---- */
static bool seen_node(uint16_t a)
{
    for (int i = 0; i < sc.queried_n; i++) if (sc.queried[i] == a) return true;
    for (int i = sc.q_head; i < sc.q_tail; i++) if (sc.queue[i] == a) return true;
    return false;
}
static void enqueue(uint16_t a)
{
    if (a == 0xffff || a == sc.self_addr || seen_node(a)) return;
    if (sc.queried_n + (sc.q_tail - sc.q_head) >= SCAN_MAX_NODES || sc.q_tail >= SCAN_MAX_NODES) return;
    sc.queue[sc.q_tail++] = a;
}
static void add_dev(uint16_t addr, uint8_t type, uint8_t rx_on, uint8_t lqi, const uint8_t *ieee)
{
    if (addr == 0xffff || addr == sc.self_addr) return;
    for (int i = 0; i < sc.n; i++) if (sc.dev[i].addr == addr) {
        sc.dev[i].type = type; sc.dev[i].rx_on = rx_on; sc.dev[i].lqi = lqi;
        if (ieee) memcpy(sc.dev[i].ieee, ieee, 8);
        return;
    }
    if (sc.n >= SCAN_MAX_DEV) return;
    zb_scan_dev_t *d = &sc.dev[sc.n++];
    memset(d, 0, sizeof *d);
    d->addr = addr; d->type = type; d->rx_on = rx_on; d->lqi = lqi;
    if (ieee) memcpy(d->ieee, ieee, 8);
}
static void id_reset_dev(void)   /* per-device identify state */
{
    sc.ep_fetched = false; sc.ep_ok = false; sc.ep_n = 0; sc.ep_i = 0;
    sc.aep_tries = 0; sc.basic_done = false;
}
/* ---- DISCOVER: Mgmt_Lqi ---- */
static void lqi_cb(const ezb_zdo_nwk_mgmt_lqi_req_result_t *res, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&mux);
    sc.pending = false; sc.cur_req = REQ_NONE;
    if (res && res->error == 0 && res->rsp && res->rsp->status == 0) {
        const ezb_zdp_nwk_mgmt_lqi_rsp_field_t *r = res->rsp;
        for (int i = 0; i < r->neighbor_table_list_count; i++) {
            const ezb_zdp_nwk_mgmt_lqi_neighbor_table_entry_t *e = &r->neighbor_table_list[i];
            add_dev(e->nwk_addr, e->device_type, e->rx_on_when_idle, e->lqa, e->extended_addr.u8);
            if (e->device_type == 0 || e->device_type == 1) enqueue(e->nwk_addr);
        }
        int seen = r->start_index + r->neighbor_table_list_count;
        sc.cur_valid = (r->neighbor_table_list_count > 0 && seen < r->neighbor_table_entries);
        if (sc.cur_valid) sc.cur_index = (uint8_t)seen;
    } else {
        sc.cur_valid = false;
    }
    portEXIT_CRITICAL(&mux);
}

/* ---- IDENTIFY: Active_EP ---- */
static void aep_cb(const ezb_zdo_active_ep_req_result_t *res, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&mux);
    sc.pending = false; sc.cur_req = REQ_NONE;
    if (res && res->error == 0 && res->rsp && res->rsp->status == 0 && res->rsp->active_ep_list) {
        int c = res->rsp->active_ep_count;
        if (c > MAX_EPS) c = MAX_EPS;
        for (int i = 0; i < c; i++) sc.eplist[i] = res->rsp->active_ep_list[i];
        sc.ep_n = c; sc.ep_i = 0; sc.ep_ok = true; sc.ep_fetched = true;   /* got endpoints */
    } else if (++sc.aep_tries >= sc.max_tries) {
        sc.ep_fetched = true; sc.ep_ok = false; sc.ep_n = 0; sc.ep_i = 0;  /* gave up */
    }                                                                      /* else: retry next tick */
    portEXIT_CRITICAL(&mux);
}

/* ---- IDENTIFY: Simple_Desc ---- */
static void sdesc_cb(const ezb_zdo_simple_desc_req_result_t *res, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&mux);
    sc.pending = false; sc.cur_req = REQ_NONE;
    if (res && res->error == 0 && res->rsp && res->rsp->status == 0 && sc.id_i < sc.n) {
        const ezb_af_simple_desc_t *d = &res->rsp->desc;
        int total = d->app_input_cluster_count + d->app_output_cluster_count;
        zb_scan_dev_t *dd = &sc.dev[sc.id_i];
        if (d->app_device_id) dd->devid = d->app_device_id;
        if (d->app_cluster_list)
            for (int i = 0; i < total; i++)
                if (d->app_cluster_list[i] == OTA_CLUSTER) { dd->ota = 1; dd->ota_ep = sc.req_ep; break; }
    }
    sc.ep_i++;
    portEXIT_CRITICAL(&mux);
}

/* ---- IDENTIFY: catch the Basic ReadAttributesResponse in the raw APS stream ----
 * The stack will not route a Basic response to our ZCL handler (our endpoint does
 * not host that cluster), so the app's APS hook feeds every frame here instead. */
void zb_scan_sniff(uint16_t src, uint16_t cluster, const uint8_t *a, int ln)
{
    if (!a || ln < 3 || cluster != BASIC_CLUSTER) return;
    portENTER_CRITICAL(&mux);
    bool want = sc.running && sc.phase == PH_IDENTIFY && sc.cur_req == REQ_BASIC && src == sc.req_addr;
    portEXIT_CRITICAL(&mux);
    if (!want) return;

    uint8_t fc = a[0];
    int h = (fc & 0x04) ? 5 : 3;
    if (ln < h) return;
    uint8_t cmd = a[h - 1];
    if ((fc & 0x03) != 0 || cmd != 0x01) return;   /* must be a general Read Attributes Response */
    const uint8_t *p = a + h;
    int pl = ln - h, i = 0;
    char manuf[20] = "", model[28] = "";
    while (i + 3 <= pl) {
        uint16_t aid = p[i] | (p[i + 1] << 8);
        uint8_t st = p[i + 2];
        i += 3;
        if (st != 0) continue;                     /* failed record: no type/value follows */
        if (i >= pl) break;
        uint8_t ty = p[i++];
        if (ty != 0x42 && ty != 0x41) break;       /* only char/octet strings expected */
        if (i >= pl) break;
        int slen = p[i];
        if (i + 1 + slen > pl) break;
        char *dst = NULL; int cap = 0;
        if (aid == ATTR_MANUF) { dst = manuf; cap = sizeof manuf; }
        else if (aid == ATTR_MODEL) { dst = model; cap = sizeof model; }
        if (dst) {
            int k = slen < cap - 1 ? slen : cap - 1;
            memcpy(dst, p + i + 1, k); dst[k] = 0;
            for (int j = 0; j < k; j++) if ((unsigned char)dst[j] < 0x20) dst[j] = ' ';
        }
        i += 1 + slen;
    }
    portENTER_CRITICAL(&mux);
    if (sc.running && sc.cur_req == REQ_BASIC && sc.id_i < sc.n && sc.dev[sc.id_i].addr == src) {
        if (manuf[0]) snprintf(sc.dev[sc.id_i].manuf, sizeof sc.dev[sc.id_i].manuf, "%s", manuf);
        if (model[0]) snprintf(sc.dev[sc.id_i].model, sizeof sc.dev[sc.id_i].model, "%s", model);
        sc.basic_done = true; sc.pending = false; sc.cur_req = REQ_NONE;
    }
    portEXIT_CRITICAL(&mux);
}

/* ---- the timer ---- */
static void scan_tick(void *arg)
{
    (void)arg;
    if (!sc.running) return;
    int64_t now = esp_timer_get_time();
    int action = REQ_NONE;
    uint16_t dst = 0;
    uint8_t ep = 0, idx = 0;
    bool finish = false;

    portENTER_CRITICAL(&mux);
    int to_ms = (sc.cur_req == REQ_AEP) ? AEP_TIMEOUT_MS : REQ_TIMEOUT_MS;
    if (now - sc.start_us > sc.max_us) {
        finish = true;
    } else if (sc.pending && now - sc.last_tx_us > (int64_t)to_ms * 1000) {
        if (sc.cur_req == REQ_LQI) sc.cur_valid = false;
        else if (sc.cur_req == REQ_AEP) {
            if (++sc.aep_tries >= sc.max_tries) { sc.ep_fetched = true; sc.ep_ok = false; sc.ep_n = 0; sc.ep_i = 0; }
        } else if (sc.cur_req == REQ_SDESC) sc.ep_i++;
        else if (sc.cur_req == REQ_BASIC) sc.basic_done = true;
        sc.pending = false; sc.cur_req = REQ_NONE;
    }
    if (!finish && !sc.pending) {
        if (sc.phase == PH_DISCOVER) {
            if (sc.cur_valid) { action = REQ_LQI; dst = sc.cur; idx = sc.cur_index; }
            else if (sc.q_head < sc.q_tail) {
                sc.cur = sc.queue[sc.q_head++];
                if (sc.queried_n < SCAN_MAX_NODES) sc.queried[sc.queried_n++] = sc.cur;
                sc.cur_index = 0; sc.cur_valid = true;
                action = REQ_LQI; dst = sc.cur; idx = 0;
            } else {
                sc.phase = PH_IDENTIFY; sc.id_i = 0; id_reset_dev();
            }
        }
        if (action == REQ_NONE && sc.phase == PH_IDENTIFY) {
            for (int guard = 0; guard < 128 && action == REQ_NONE; guard++) {
                if (sc.id_i >= sc.n) { finish = true; break; }
                zb_scan_dev_t *dd = &sc.dev[sc.id_i];
                if (dd->type == 0) { sc.id_i++; id_reset_dev(); }
                else if (!sc.ep_fetched) { action = REQ_AEP; dst = dd->addr; }
                else if (sc.ep_i < sc.ep_n && dd->ota != 1) { action = REQ_SDESC; dst = dd->addr; ep = sc.eplist[sc.ep_i]; }
                else if (!sc.basic_done) {
                    ep = (dd->ota == 1) ? dd->ota_ep : (sc.ep_n > 0 ? sc.eplist[0] : 1);
                    action = REQ_BASIC; dst = dd->addr;
                } else {
                    if (sc.ep_ok && dd->ota == 0) dd->ota = 2;
                    sc.id_i++; id_reset_dev();
                }
            }
        }
    }
    if (action != REQ_NONE) { sc.pending = true; sc.cur_req = action; sc.req_addr = dst; sc.req_ep = ep; sc.last_tx_us = now; }
    if (finish) sc.running = false;
    portEXIT_CRITICAL(&mux);

    if (finish) { esp_timer_stop(s_timer); ESP_LOGI(TAG, "scan done: %d device(s)", sc.n); return; }
    if (action == REQ_NONE) return;

    bool ok = false;
    if (esp_zigbee_lock_acquire(pdMS_TO_TICKS(2000))) {
        if (action == REQ_LQI) {
            ezb_zdo_nwk_mgmt_lqi_req_t r = { .dst_nwk_addr = dst, .field = { .start_index = idx }, .cb = lqi_cb };
            ok = (ezb_zdo_nwk_mgmt_lqi_req(&r) == 0);
        } else if (action == REQ_AEP) {
            ezb_zdo_active_ep_req_t r = { .dst_nwk_addr = dst, .field = { .nwk_addr_of_interest = dst }, .cb = aep_cb };
            ok = (ezb_zdo_active_ep_req(&r) == 0);
        } else if (action == REQ_SDESC) {
            ezb_zdo_simple_desc_req_t r = { .dst_nwk_addr = dst,
                .field = { .nwk_addr_of_interest = dst, .endpoint = ep }, .cb = sdesc_cb };
            ok = (ezb_zdo_simple_desc_req(&r) == 0);
        } else { /* REQ_BASIC: raw ZCL Read Attributes (bypasses local cluster checks) */
            static uint8_t seq;
            uint8_t frame[7];
            frame[0] = 0x00;            /* ZCL fc: profile-wide, client->server, default rsp enabled */
            frame[1] = seq++;
            frame[2] = 0x00;            /* command: Read Attributes */
            frame[3] = ATTR_MANUF & 0xff; frame[4] = ATTR_MANUF >> 8;
            frame[5] = ATTR_MODEL & 0xff; frame[6] = ATTR_MODEL >> 8;
            ezb_apsde_data_req_t r = {
                .dst_address = { .addr_mode = EZB_ADDR_MODE_SHORT, .u.short_addr = dst },
                .src_endpoint = MY_SRC_EP, .dst_endpoint = ep,
                .cluster_id = BASIC_CLUSTER, .profile_id = 0x0104, .radius = 30,
                .asdu_length = 7, .asdu = frame,
            };
            ok = (ezb_apsde_data_request(&r) == EZB_ERR_NONE);
        }
        esp_zigbee_lock_release();
    }
    if (!ok) {
        portENTER_CRITICAL(&mux);
        sc.pending = false; sc.cur_req = REQ_NONE;
        if (action == REQ_LQI) sc.cur_valid = false;
        else if (action == REQ_AEP) { if (++sc.aep_tries >= sc.max_tries) { sc.ep_fetched = true; sc.ep_ok = false; sc.ep_n = 0; sc.ep_i = 0; } }
        else if (action == REQ_SDESC) sc.ep_i++;
        else sc.basic_done = true;
        portEXIT_CRITICAL(&mux);
    }
}

void zb_scan_start(bool deep)
{
    if (sc.running) return;
    portENTER_CRITICAL(&mux);
    sc.max_tries = deep ? DEEP_AEP_TRIES : MAX_AEP_TRIES;
    sc.max_us    = (int64_t)(deep ? DEEP_MAX_MS : SCAN_MAX_MS) * 1000;
    memset(&sc.dev, 0, sizeof sc.dev);
    sc.n = 0; sc.phase = PH_DISCOVER;
    sc.q_head = sc.q_tail = 0; sc.queried_n = 0;
    sc.cur_valid = false; sc.pending = false; sc.cur_req = REQ_NONE;
    sc.id_i = 0; id_reset_dev();
    sc.self_addr = ezb_nwk_get_short_address();
    sc.queue[sc.q_tail++] = 0x0000;
    sc.start_us = esp_timer_get_time();
    sc.running = true;
    portEXIT_CRITICAL(&mux);

    if (!s_timer) {
        const esp_timer_create_args_t t = { .callback = scan_tick, .name = "zbscan" };
        if (esp_timer_create(&t, &s_timer) != ESP_OK) { sc.running = false; return; }
    }
    esp_timer_stop(s_timer);
    esp_timer_start_periodic(s_timer, (uint64_t)TICK_MS * 1000);
    ESP_LOGI(TAG, "network scan started");
}

void zb_scan_stop(void)
{
    portENTER_CRITICAL(&mux);
    sc.running = false; sc.pending = false; sc.cur_req = REQ_NONE;
    portEXIT_CRITICAL(&mux);
    if (s_timer) esp_timer_stop(s_timer);
    ESP_LOGI(TAG, "network scan stopped");
}

bool zb_scan_running(void) { return sc.running; }

int zb_scan_get(zb_scan_dev_t *out, int max, bool *running, long *elapsed_s)
{
    portENTER_CRITICAL(&mux);
    int n = sc.n < max ? sc.n : max;
    if (out) memcpy(out, sc.dev, n * sizeof(zb_scan_dev_t));
    if (running) *running = sc.running;
    long el = sc.start_us ? (long)((esp_timer_get_time() - sc.start_us) / 1000000) : 0;
    portEXIT_CRITICAL(&mux);
    if (elapsed_s) *elapsed_s = el;
    return n;
}
