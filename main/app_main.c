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

/* --- Wi-Fi SoftAP (hosts the web UI) --- */
static void wifi_ap_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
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
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Wi-Fi AP '%s' up (pass '%s') — browse http://192.168.4.1/", AP_SSID, AP_PASS);
}

/* Wi-Fi and Zigbee share the C6's one 2.4 GHz radio. A join scan sweeps every
 * channel and would stall the SoftAP, so we drop the AP for the few seconds of a
 * scan and bring it back between tries. Once joined there are no more scans, so the
 * AP stays up for good. The paused flag keeps pause/resume idempotent (ported from
 * lynnai-hub's hub_wifi_radio_pause/_resume). Config survives esp_wifi_stop, so
 * resume is just esp_wifi_start. */
static bool s_radio_paused;

static void radio_pause(void)
{
    if (s_radio_paused) return;
    s_radio_paused = true;
    esp_wifi_stop();                     /* yield the radio to the scan */
}

static void radio_resume(void)
{
    if (!s_radio_paused) return;
    s_radio_paused = false;
    esp_wifi_start();                    /* back to the saved AP config */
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
    /* End device on the native 15.4 radio, credentials in the "zb_storage" partition.
     * (Espressif's examples hide this behind ESP_ZIGBEE_DEFAULT_CONFIG(), which lives in
     * their example_common, not in esp-zigbee-lib — so we spell it out here.) */
    esp_zigbee_config_t config = {
        .device_config = {
            .device_type = EZB_NWK_DEVICE_TYPE_END_DEVICE,
            .install_code_policy = false,
            .zed_config = { .ed_timeout = EZB_NWK_ED_TIMEOUT_64MIN, .keep_alive = 4000 },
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
    wifi_ap_start();
    web_start();
    xTaskCreate(zb_task, "zb", 6144, NULL, 5, NULL);
}
