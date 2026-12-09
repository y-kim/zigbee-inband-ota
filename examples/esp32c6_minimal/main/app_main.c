/*
 * Minimal ESP32-C6 example for the zb_inband_ota component.
 * SPDX-License-Identifier: MIT
 *
 * It joins an existing Zigbee network as a plain end device, then serves a
 * firmware image to ONE device on that network and watches the transfer.
 *
 *   >>> WHICH DEVICE:   TARGET_SHORT_ADDR / TARGET_ENDPOINT below.
 *   >>> WHICH FIRMWARE: whatever raw .ota file you flash into the "otaimg"
 *                       partition (see this folder's README).
 *
 * On boot it joins (open "add device" on your hub the first time), and once
 * joined it loads the image from "otaimg" and offers it to the target, logging
 * progress. See the README for the flash + join steps.
 *
 * The Zigbee bring-up here mirrors a device running in production on
 * esp-zigbee-lib 2.1.0; if your SDK version differs, the join boilerplate may
 * need small tweaks (the esp-zigbee-sdk HA examples are the reference). The
 * zb_inband_ota_* calls are the stable part.
 */
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "nvs_flash.h"

#include "esp_zigbee.h"
#include "ezbee/bdb.h"
#include "ezbee/nwk.h"
#include "ezbee/af.h"
#include "ezbee/zha.h"

#include "zb_inband_ota.h"

/* ===== set these for YOUR update ===== */
#define TARGET_SHORT_ADDR  0xABCD   /* the device to update (its 16-bit short address) */
#define TARGET_ENDPOINT    1        /* the device's OTA endpoint (usually 1) */
/* firmware = whatever you flash into the "otaimg" partition (see README) */
/* ===================================== */

#define MY_ENDPOINT        1
#define ALL_CHANNELS_MASK  0x07FFF800U   /* 2.4 GHz channels 11..26 */

static const char *TAG = "example";
static volatile bool s_joined;

/* --- once we are on the network: start serving --- */
static void on_joined(void)
{
    ESP_LOGI(TAG, "joined: short 0x%04hx, channel %d", ezb_nwk_get_short_address(),
             ezb_nwk_get_current_channel());
    zb_inband_ota_init(MY_ENDPOINT);
    s_joined = true;
}

static void ota_task(void *arg)
{
    (void)arg;
    while (!s_joined) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    vTaskDelay(pdMS_TO_TICKS(3000));          /* let the network settle */

    const esp_partition_t *img = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                          ESP_PARTITION_SUBTYPE_ANY, "otaimg");
    if (!img) {
        ESP_LOGE(TAG, "no 'otaimg' partition");
        vTaskDelete(NULL);
    }
    if (zb_inband_ota_set_image_auto(img, 0) != ESP_OK) {
        ESP_LOGE(TAG, "no valid .ota in 'otaimg' — flash one first (see README)");
        vTaskDelete(NULL);
    }

    zb_inband_ota_status_t st;
    zb_inband_ota_get_status(&st);
    ESP_LOGI(TAG, "firmware: manu 0x%04x type %u ver 0x%08lx size %lu bytes",
             st.manu, st.type, (unsigned long)st.ver, (unsigned long)st.size);
    ESP_LOGI(TAG, "offering to 0x%04x ep %u", TARGET_SHORT_ADDR, TARGET_ENDPOINT);
    zb_inband_ota_offer(TARGET_SHORT_ADDR, TARGET_ENDPOINT);
    /* if the device does not react, try zb_inband_ota_notify() then
       zb_inband_ota_claim_server() — see the top-level README. */

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        zb_inband_ota_get_status(&st);
        ESP_LOGI(TAG, "blocks=%lu offset=%lu rereq=%lu tx_err=%lu end=%d elapsed=%lds",
                 (unsigned long)st.blocks, (unsigned long)st.offset, (unsigned long)st.rereq,
                 (unsigned long)st.tx_err, st.end_status, st.elapsed_s);
        if (st.end_status >= 0) {
            ESP_LOGI(TAG, "transfer finished, device status %d (0 = success)", st.end_status);
            break;
        }
    }
    vTaskDelete(NULL);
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
                ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
            } else {
                on_joined();
            }
        } else {
            ESP_LOGW(TAG, "stack start failed (0x%02x) — retrying steering in 5s", st);
            vTaskDelay(pdMS_TO_TICKS(5000));
            ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
        }
    } break;
    case EZB_BDB_SIGNAL_STEERING: {
        ezb_bdb_comm_status_t st = *((ezb_bdb_comm_status_t *)ezb_app_signal_get_params(sig));
        if (st == EZB_BDB_STATUS_SUCCESS) {
            on_joined();
        } else {
            ESP_LOGW(TAG, "join failed (0x%02x) — is the hub in 'add device' mode? retry in 10s", st);
            vTaskDelay(pdMS_TO_TICKS(10000));
            ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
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
    esp_zigbee_config_t config = ESP_ZIGBEE_DEFAULT_CONFIG();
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

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    xTaskCreate(zb_task, "zb", 6144, NULL, 5, NULL);
    xTaskCreate(ota_task, "ota", 4096, NULL, 4, NULL);
}
