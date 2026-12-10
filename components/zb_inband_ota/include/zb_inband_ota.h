/*
 * zb_inband_ota -- act as a Zigbee OTA upgrade server for one device on a network
 * you are already joined to, without owning the coordinator.
 *
 * SPDX-License-Identifier: MIT
 *
 * Zigbee OTA is pull-based: the target device asks a server for the image in
 * small blocks. A Telink-based client (e.g. SONOFF plugs) trusts whoever answers
 * its "Query Next Image" with a success response, and then fetches every block
 * from that address -- it does not check that the responder is the coordinator.
 * This component uses that: from any node already on the network it answers the
 * OTA frames of ONE target and streams an image you placed in flash. It never
 * advertises the OTA cluster, so other devices are unaffected.
 *
 * Use it on your own network, with the official vendor image, to update a device
 * your coordinator will not update. The image stays encrypted/validated by the
 * device itself; a broken transfer leaves the old firmware running.
 *
 * Built against espressif/esp-zigbee-lib 2.1.0 (the ezbee API).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "esp_partition.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZB_INBAND_OTA_LOG_LINES 14
#define ZB_INBAND_OTA_LOG_LEN   96

typedef struct {
    bool     active;          /* a session is open (we are hooked to this target) */
    bool     armed;           /* an image is loaded and ready to serve */
    uint16_t addr;            /* target short address */
    uint8_t  ep;              /* target endpoint */
    uint16_t manu;            /* image: manufacturer code */
    uint16_t type;            /* image: image type */
    uint32_t ver;             /* image: file version */
    uint32_t size;            /* image: total size (bytes) */
    uint32_t rx, tx, tx_err;  /* frames received / sent / send failures */
    uint32_t blocks;          /* image-block responses sent */
    uint32_t rereq;           /* blocks the target asked for again */
    uint32_t offset;          /* last block offset served */
    uint32_t peer_ver;        /* current version the target reported */
    int      end_status;      /* -1 none; else UpgradeEnd status (0 = success) */
    long     elapsed_s;       /* transfer seconds (-1 before the first block) */
    long     idle_s;          /* seconds since last frame from target (-1 if idle) */
    long     offer_wait_s;    /* seconds since an offer with still no block (-1 = n/a);
                                 a large value means the device declined or ignored */
    long     resp_wait_s;     /* seconds since the last op with no reply (-1 = replied/idle);
                                 large = target never answered (wrong address / not there) */
    uint32_t cur_ver;         /* target's current firmware version (valid only if below) */
    bool     cur_ver_valid;   /* a Read got the target's CurrentFileVersion */
    uint32_t log_count;       /* number of valid lines in log[] (<= LOG_LINES) */
    char     log[ZB_INBAND_OTA_LOG_LINES][ZB_INBAND_OTA_LOG_LEN];  /* oldest..newest */
} zb_inband_ota_status_t;

/*
 * Call once, after the esp-zigbee stack has started and the node has joined.
 * `src_endpoint` is any endpoint your node owns; it is used as the source
 * endpoint of the OTA frames we send (1 is fine). Registers an APS indication
 * hook that passes everything through except the target's OTA frames while a
 * session is active.
 */
esp_err_t zb_inband_ota_init(uint8_t src_endpoint);

/*
 * Point the server at a ZCL OTA image already written to flash (the raw .ota
 * file, header and all). Manufacturer code, image type, file version and size
 * are read from the OTA header at (part, offset); the header's total-size field
 * must equal `size`. On success the server is "armed".
 */
esp_err_t zb_inband_ota_set_image(const esp_partition_t *part, uint32_t offset, uint32_t size);

/* Same, but take the size from the OTA header's total-size field — point it at a
 * partition you flashed a raw .ota into and you need not track the file length. */
esp_err_t zb_inband_ota_set_image_auto(const esp_partition_t *part, uint32_t offset);

void      zb_inband_ota_clear_image(void);

/* Clear the status log and the derived messages (device version, offer/decline state).
 * Does not touch the loaded image or an active transfer. */
void      zb_inband_ota_clear_log(void);

/* In the calls below, `addr` is the TARGET device's 16-bit short address (its NWK
 * address — on SmartThings the device's networkId, e.g. 0x0927), and `ep` is the
 * target's OTA endpoint (usually 1). Not to be confused with zb_inband_ota_init()'s
 * argument, which is THIS node's own endpoint. */

/* Read the target's OTA attributes (upgrade-server id, current version, status).
 * Changes nothing on the target; useful to confirm the two-way path works. */
esp_err_t zb_inband_ota_read_attrs(uint16_t addr, uint8_t ep);

/* Write the target's UpgradeServerID attribute to THIS node's EUI64, so a strict
 * client that only talks to a server it has been told about will query us on its
 * next periodic poll. Use this when neither offer nor notify starts a transfer. */
esp_err_t zb_inband_ota_claim_server(uint16_t addr, uint8_t ep);

/* Send an Image Notify. Many clients ignore a notify from a server they do not
 * already know; if so, use zb_inband_ota_offer() instead. */
esp_err_t zb_inband_ota_notify(uint16_t addr, uint8_t ep);

/* Send an unsolicited Query Next Image Response for the loaded image. A Telink
 * client accepts it and begins fetching blocks -- this starts the transfer.
 * Requires an armed image. */
esp_err_t zb_inband_ota_offer(uint16_t addr, uint8_t ep);

/* End the session (restores the node's normal poll interval). The image stays
 * loaded; call zb_inband_ota_clear_image() to drop it. */
void      zb_inband_ota_stop(void);

/* Snapshot counters and the recent log lines. */
void      zb_inband_ota_get_status(zb_inband_ota_status_t *out);

/* --- pinned-server delivery (DEBUG, CONFIG_ZB_INBAND_PINNED_TOOLS) ---
 * For clients that only accept their registered server, send our OTA frames with
 * an aliased NWK source address (e.g. 0x0000). Experimental; see Kconfig help and
 * the one-way limitation. All no-ops / report "unavailable" unless compiled in. */

/* True if the aliasing tools were compiled in. */
bool      zb_inband_ota_pinned_tools(void);
/* Turn source aliasing on/off and set the address to appear to come from. */
void      zb_inband_ota_set_impersonate(bool on, uint16_t alias_addr);
/* Current state: returns true if aliasing is active and sets *alias_addr. */
bool      zb_inband_ota_get_impersonate(uint16_t *alias_addr);

#ifdef __cplusplus
}
#endif
