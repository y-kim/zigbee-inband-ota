/*
 * ESP32-C6 "flash once, then a browser" firmware for zb_inband_ota.
 * SPDX-License-Identifier: MIT
 *
 * Flash this to a spare ESP32-C6, join it to your hub once (open "add device"),
 * then connect to its Wi-Fi hotspot and open http://192.168.4.1/ to upload a
 * firmware image and update any Zigbee device on the hub's network by its short
 * address — no rebuild, no source edits.
 *
 * The Zigbee bring-up mirrors a device running in production on esp-zigbee-lib
 * 2.1.0; on a different SDK version the join boilerplate may need small tweaks.
 * The zb_inband_ota_* calls are the stable part.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_partition.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"

#include "esp_zigbee.h"
#include "ezbee/bdb.h"
#include "ezbee/nwk.h"
#include "ezbee/af.h"
#include "ezbee/zha.h"

#include "zb_inband_ota.h"
#include "web.h"
#include "serial_ctrl.h"

#define MY_ENDPOINT        1
#define ALL_CHANNELS_MASK  0x07FFF800U   /* 2.4 GHz channels 11..26 */
#define AP_SSID            "zigbee-ota"
#define AP_PASS            "otaflash"      /* >= 8 chars; change to taste */

static const char *TAG = "app";

/* --- once we are on the Zigbee network --- */
static void on_joined(void)
{
    g_zb_addr = ezb_nwk_get_short_address();
    g_zb_ch = ezb_nwk_get_current_channel();
    g_zb_joined = true;
    ESP_LOGI(TAG, "joined: short 0x%04hx, channel %d", g_zb_addr, g_zb_ch);
    zb_inband_ota_init(MY_ENDPOINT);
    /* if an image was pre-baked into "otaimg" (firmware/image.ota), arm it so the
     * page shows it ready; a browser upload overwrites it. */
    const esp_partition_t *img = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "otaimg");
    if (img) {
        zb_inband_ota_set_image_auto(img, 0);
    }
}

/* --- Wi-Fi state --- */
/* The board always runs its own SoftAP (192.168.4.1) so the page is reachable
 * with no infrastructure. STA is an optional second leg: give it your home Wi-Fi
 * on the page and it also joins that network, so the page is reachable on the LAN
 * too. One radio serves AP+STA; both share the STA's channel once connected. */
volatile bool g_sta_enabled;
volatile bool g_sta_connected;
volatile int  g_sta_reason;
volatile int  g_sta_tries;
char          g_sta_ssid[33];
char          g_sta_ip[16];
char          g_sta_reason_str[48];

/* Wi-Fi and Zigbee share the C6's one 2.4 GHz radio. A join scan sweeps every
 * channel and would stall Wi-Fi, so we drop Wi-Fi for the few seconds of a scan
 * and bring it back between tries. Once joined there are no more scans, so Wi-Fi
 * stays up for good. The paused flag keeps pause/resume idempotent (ported from
 * lynnai-hub's hub_wifi_radio_pause/_resume). Config survives esp_wifi_stop, so
 * resume is just esp_wifi_start, which restarts AP (and STA, if configured). */
static bool s_radio_paused;
static bool s_wifi_up;                   /* false in serial-control mode (no Wi-Fi) */

static void radio_pause(void)
{
    if (!s_wifi_up || s_radio_paused) return;
    s_radio_paused = true;
    esp_wifi_stop();                     /* yield the radio to the scan */
}

static void radio_resume(void)
{
    if (!s_wifi_up || !s_radio_paused) return;
    s_radio_paused = false;
    esp_wifi_start();                    /* back to the saved AP/STA config */
}

/* copy a C string into a fixed Wi-Fi config field (not necessarily NUL-terminated
 * at the max length, which is how esp_wifi treats a full-length SSID/password) */
static void set_field(uint8_t *dst, size_t dsz, const char *src)
{
    size_t k = strnlen(src, dsz);
    memcpy(dst, src, k);
    if (k < dsz) dst[k] = 0;
}

/* --- home-Wi-Fi credentials in NVS (namespace "wifi") --- */
static bool wifi_creds_load(char *ssid, size_t sl, char *pass, size_t pl)
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) return false;
    ssid[0] = pass[0] = 0;
    size_t n = sl;
    bool ok = (nvs_get_str(h, "ssid", ssid, &n) == ESP_OK) && ssid[0];
    n = pl;
    if (nvs_get_str(h, "pass", pass, &n) != ESP_OK) pass[0] = 0;
    nvs_close(h);
    return ok;
}

static void wifi_creds_save(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "ssid", ssid);
    nvs_set_str(h, "pass", pass ? pass : "");
    nvs_commit(h);
    nvs_close(h);
}

static void wifi_creds_erase(void)
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_all(h);
    nvs_commit(h);
    nvs_close(h);
}

/* translate a disconnect reason code into a short line for the page */
static void sta_set_reason(int r)
{
    g_sta_reason = r;
    const char *s = NULL;
    switch (r) {
    case WIFI_REASON_NO_AP_FOUND:
        s = "network not found — check the name"; break;
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_MIC_FAILURE:
        s = "wrong password"; break;
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_CONNECTION_FAIL:
        s = "could not connect — move closer or retry"; break;
    case WIFI_REASON_BEACON_TIMEOUT:
        s = "signal lost"; break;
    default: break;
    }
    if (s) snprintf(g_sta_reason_str, sizeof g_sta_reason_str, "%s", s);
    else   snprintf(g_sta_reason_str, sizeof g_sta_reason_str, "disconnected (reason %d)", r);
}

/* every connection attempt goes through here so the page can show a try count */
static void sta_connect(void)
{
    g_sta_tries++;
    esp_wifi_connect();
}

/* retry the STA connection a few seconds after a drop (not in the event cb) */
static esp_timer_handle_t s_sta_retry;
static void sta_retry_cb(void *arg)
{
    (void)arg;
    if (g_sta_enabled && !s_radio_paused) sta_connect();
}
static void sta_reconnect_later(uint32_t ms)
{
    if (!s_sta_retry) {
        const esp_timer_create_args_t t = { .callback = sta_retry_cb, .name = "sta" };
        if (esp_timer_create(&t, &s_sta_retry) != ESP_OK) return;
    }
    esp_timer_stop(s_sta_retry);
    esp_timer_start_once(s_sta_retry, (uint64_t)ms * 1000);
}

static void on_wifi_evt(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (g_sta_enabled) sta_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *e = (wifi_event_sta_disconnected_t *)data;
        g_sta_connected = false;
        g_sta_ip[0] = 0;
        if (e) sta_set_reason(e->reason);
        if (g_sta_enabled && !s_radio_paused) sta_reconnect_later(4000);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        snprintf(g_sta_ip, sizeof g_sta_ip, IPSTR, IP2STR(&e->ip_info.ip));
        g_sta_connected = true;
        g_sta_reason = 0;
        g_sta_reason_str[0] = 0;
        g_sta_tries = 0;
        ESP_LOGI(TAG, "Wi-Fi STA got IP %s on '%s' — page also at http://%s/", g_sta_ip, g_sta_ssid, g_sta_ip);
    }
}

/* --- Wi-Fi bring-up: SoftAP always, plus STA if we have saved credentials --- */
static void wifi_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        on_wifi_evt, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        on_wifi_evt, NULL, NULL));
    wifi_config_t ap = {
        .ap = {
            .ssid = AP_SSID,
            .ssid_len = strlen(AP_SSID),
            .password = AP_PASS,
            .channel = 1,
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));

    char ssid[33], pass[65];
    if (wifi_creds_load(ssid, sizeof ssid, pass, sizeof pass)) {
        wifi_config_t sta = { 0 };
        set_field(sta.sta.ssid, sizeof sta.sta.ssid, ssid);
        set_field(sta.sta.password, sizeof sta.sta.password, pass);
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
        snprintf(g_sta_ssid, sizeof g_sta_ssid, "%s", ssid);
        g_sta_enabled = true;
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    } else {
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    /* Keep the default Wi-Fi modem sleep (MIN_MODEM): under Wi-Fi/802.15.4 coexistence
     * on the single 2.4 GHz radio, the DTIM-based wake windows let the coex scheduler
     * interleave Wi-Fi data with the router's always-on 15.4 RX. (Disabling PS makes
     * it worse — 15.4 then starves Wi-Fi data.) */
    s_wifi_up = true;
    ESP_LOGI(TAG, "Wi-Fi AP '%s' up (pass '%s') — browse http://192.168.4.1/%s",
             AP_SSID, AP_PASS, g_sta_enabled ? " (also joining home Wi-Fi)" : "");
}

/* Called from the /wifi handler: switch on / reconfigure the home-Wi-Fi leg. */
void wifi_sta_apply(const char *ssid, const char *pass)
{
    if (!ssid || !ssid[0]) return;
    wifi_creds_save(ssid, pass);
    wifi_config_t sta = { 0 };
    set_field(sta.sta.ssid, sizeof sta.sta.ssid, ssid);
    set_field(sta.sta.password, sizeof sta.sta.password, pass ? pass : "");
    esp_wifi_set_config(WIFI_IF_STA, &sta);
    snprintf(g_sta_ssid, sizeof g_sta_ssid, "%s", ssid);
    g_sta_enabled = true;
    g_sta_connected = false;
    g_sta_ip[0] = 0;
    g_sta_reason = 0;
    g_sta_reason_str[0] = 0;
    g_sta_tries = 0;
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (!s_radio_paused) {
        esp_wifi_disconnect();
        sta_connect();
    }
    ESP_LOGI(TAG, "Wi-Fi STA set to '%s' — connecting", ssid);
}

/* Called from the /wifi handler: forget the home network, back to AP-only. */
void wifi_sta_forget(void)
{
    wifi_creds_erase();
    g_sta_enabled = false;
    g_sta_connected = false;
    g_sta_ip[0] = 0;
    g_sta_ssid[0] = 0;
    g_sta_reason = 0;
    g_sta_reason_str[0] = 0;
    g_sta_tries = 0;
    if (!s_radio_paused) esp_wifi_disconnect();
    esp_wifi_set_mode(WIFI_MODE_AP);
    ESP_LOGI(TAG, "Wi-Fi STA forgotten — AP only");
}

static void steer(void)
{
    if (!g_zb_joined) {
        radio_pause();
    }
    ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
}

/* Run steer() from a timer, not from inside the signal handler — starting
 * commissioning (and stopping Wi-Fi) must not block the zboss callback. */
static esp_timer_handle_t s_retry;
static void retry_cb(void *arg) { (void)arg; steer(); }
static void schedule_steer(uint32_t ms)
{
    if (!s_retry) {
        const esp_timer_create_args_t t = { .callback = retry_cb, .name = "steer" };
        if (esp_timer_create(&t, &s_retry) != ESP_OK) return;
    }
    esp_timer_stop(s_retry);
    esp_timer_start_once(s_retry, (uint64_t)ms * 1000);
}

/* --- Zigbee stack --- */
static bool signal_handler(const ezb_app_signal_t *sig)
{
    ezb_app_signal_type_t t = ezb_app_signal_get_type(sig);
    switch (t) {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP:
        ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_INITIALIZATION);
        break;
    case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case EZB_BDB_SIGNAL_DEVICE_REBOOT: {
        ezb_bdb_comm_status_t st = *((ezb_bdb_comm_status_t *)ezb_app_signal_get_params(sig));
        if (st == EZB_BDB_STATUS_SUCCESS) {
            if (ezb_bdb_is_factory_new()) {
                ESP_LOGI(TAG, "not joined yet — steering (open 'add device' on your hub)");
                schedule_steer(200);
            } else {
                on_joined();
            }
        } else {
            ESP_LOGW(TAG, "stack start failed (0x%02x) — retrying steering in 5s", st);
            schedule_steer(5000);
        }
    } break;
    case EZB_BDB_SIGNAL_STEERING: {
        ezb_bdb_comm_status_t st = *((ezb_bdb_comm_status_t *)ezb_app_signal_get_params(sig));
        if (st == EZB_BDB_STATUS_SUCCESS) {
            on_joined();
            radio_resume();              /* scans done — AP back for good */
        } else {
            radio_resume();              /* bring the AP up during the wait */
            ESP_LOGW(TAG, "join failed (0x%02x) — is the hub in 'add device' mode? retry in 10s", st);
            schedule_steer(10000);
        }
    } break;
    default:
        ESP_LOGI(TAG, "zb signal %s (0x%02x)", ezb_app_signal_to_string(t), t);
        break;
    }
    return true;
}

static void create_device(void)
{
    ezb_af_device_desc_t dev = ezb_af_create_device_desc();
    ezb_zha_temperature_sensor_config_t cfg = EZB_ZHA_TEMPERATURE_SENSOR_CONFIG();
    ezb_af_ep_desc_t ep = ezb_zha_create_temperature_sensor(MY_ENDPOINT, &cfg);
    ESP_ERROR_CHECK(ezb_af_device_add_endpoint_desc(dev, ep));
    ESP_ERROR_CHECK(ezb_af_device_desc_register(dev));
}

static void zb_task(void *arg)
{
    (void)arg;
    /* Router on the native 15.4 radio, credentials in the "zb_storage" partition.
     * (Espressif's examples hide this behind ESP_ZIGBEE_DEFAULT_CONFIG(), which lives in
     * their example_common, not in esp-zigbee-lib — so we spell it out here.) */
    esp_zigbee_config_t config = {
        .device_config = {
            .device_type = EZB_NWK_DEVICE_TYPE_ROUTER,   /* router: always-on, can route and be a parent */
            .install_code_policy = false,
            .zczr_config = { .max_children = 10 },
        },
        .platform_config = {
            .storage_partition_name = "zb_nvs",   /* zboss datasets live here (must be nvs-type) */
            .radio_config = { .radio_mode = ESP_ZIGBEE_RADIO_MODE_NATIVE },
        },
    };
    ESP_ERROR_CHECK(esp_zigbee_init(&config));
    ESP_ERROR_CHECK(ezb_bdb_set_primary_channel_set(ALL_CHANNELS_MASK));
    ESP_ERROR_CHECK(ezb_app_signal_add_handler(signal_handler));
    create_device();
#if CONFIG_ZB_ZED
    ezb_set_rx_on_when_idle(false);          /* end device: poll the parent */
    ezb_nwk_set_keepalive_interval(2000);
#else
    ezb_set_rx_on_when_idle(true);           /* router: always listening (can be a parent) */
#endif
    ESP_ERROR_CHECK(esp_zigbee_start(false));
    esp_zigbee_launch_mainloop();
    esp_zigbee_deinit();
    vTaskDelete(NULL);
}

static void nvs_init_partition_or_erase(const char *name)
{
    esp_err_t e = nvs_flash_init_partition(name);
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase_partition(name));
        e = nvs_flash_init_partition(name);
    }
    ESP_ERROR_CHECK(e);
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    /* zboss keeps its network credentials in "zb_nvs"; it must be opened before the
     * Zigbee stack starts, or ezb_plat_datasets_init() aborts. */
    nvs_init_partition_or_erase("zb_nvs");
#if CONFIG_ZB_INBAND_SERIAL_CTRL
    /* Router + USB-serial control: no Wi-Fi, so the 802.15.4 radio is uncontended. */
    xTaskCreate(zb_task, "zb", 6144, NULL, 5, NULL);
    serial_ctrl_start();
    ESP_LOGI(TAG, "serial control ready (no Wi-Fi) — type 'help' on the console");
#else
    wifi_start();
    web_start();
    /* As a router the 802.15.4 radio is on continuously and contends with Wi-Fi on
     * the one 2.4 GHz radio, which can starve the STA's DHCP exchange. Let the STA
     * get its IP first (radio is Wi-Fi-only until Zigbee starts); maintaining an
     * established link under coexistence is far easier than establishing one.
     * Bounded wait so a missing/!home-Wi-Fi board still starts Zigbee. */
    if (g_sta_enabled) {
        for (int i = 0; i < 120 && !g_sta_connected; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));   /* up to ~12 s */
        }
        ESP_LOGI(TAG, "STA %s before starting Zigbee", g_sta_connected ? "has IP" : "wait timed out");
    }
    xTaskCreate(zb_task, "zb", 6144, NULL, 5, NULL);
#endif
}
