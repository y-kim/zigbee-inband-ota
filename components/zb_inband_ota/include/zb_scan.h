/*
 * zb_scan -- discover devices on the Zigbee network from a non-coordinator node.
 * SPDX-License-Identifier: MIT
 *
 * Walks neighbor tables with ZDO Mgmt_Lqi requests (coordinator first, then the
 * routers it reports, breadth-first with pagination). This finds mains-powered
 * devices (routers) and the coordinator's children; sleepy/battery end devices
 * may not appear. Results are a convenience for picking a target's Network ID --
 * the authoritative list is still the coordinator's (e.g. SmartThings' advanced page).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t addr;        /* 16-bit network address (Network ID) */
    uint8_t  type;        /* 0 = coordinator, 1 = router, 2 = end device */
    uint8_t  rx_on;       /* receiver on when idle (1 = mains/always-on) */
    uint8_t  lqi;         /* link quality (0..255) as last reported */
    uint8_t  ieee[8];     /* 64-bit IEEE address (little-endian bytes) */
    uint8_t  ota;         /* OTA cluster: 0 = unknown/no reply, 1 = yes, 2 = checked, none */
    uint8_t  ota_ep;      /* endpoint carrying the OTA cluster (valid if ota == 1) */
    uint16_t devid;       /* ZCL application device id from a simple descriptor (0 if none) */
    char     manuf[20];   /* ZCL Basic ManufacturerName (0x0004), "" if unread */
    char     model[28];   /* ZCL Basic ModelIdentifier (0x0005), "" if unread */
} zb_scan_dev_t;

/* Begin a scan (clears previous results). Safe to call from any task; the actual
 * Zigbee requests are issued from a timer. A no-op if a scan is already running.
 * `deep` keeps retrying each device far longer, to catch sleepy battery devices
 * when they next poll their parent (a normal scan gives up after a few seconds). */
void zb_scan_start(bool deep);

/* Abort a running scan. Discovered devices so far are kept. */
void zb_scan_stop(void);

/* True while a scan is in progress. */
bool zb_scan_running(void);

/* Copy up to `max` discovered devices into `out`. Optionally returns whether a
 * scan is running and seconds since it started. Returns the number copied. */
int  zb_scan_get(zb_scan_dev_t *out, int max, bool *running, long *elapsed_s);

/* Feed every incoming APS frame here (from the app's APS indication hook) so a
 * running scan can catch the Basic-cluster ReadAttributesResponse it is waiting
 * for. Ignores everything unless a name read is outstanding for `src_addr`. */
void zb_scan_sniff(uint16_t src_addr, uint16_t cluster_id, const uint8_t *asdu, int asdu_len);

#ifdef __cplusplus
}
#endif
