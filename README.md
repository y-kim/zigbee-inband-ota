# zigbee-inband-ota

**English** · [한국어](README.ko.md)

Update a Zigbee device to a newer **official** firmware **while it stays paired to
your hub** — even when the hub (SmartThings, for example) refuses to offer that
image. All its routines, automations and device id survive, because you never
un-pair it.

This repo is two things:

- **A ready-to-flash ESP32-C6 firmware** (this project) — the easy path. Flash a
  spare ESP32-C6, join it to your hub once, and it serves the image to the device
  you name.
- **A portable ESP-IDF component** ([`components/zb_inband_ota`](components/zb_inband_ota))
  you can drop into your own esp-zigbee project.

> Proven in the field: an ESP32-C6 on a live SmartThings network updated a
> **SONOFF S60ZBTPF** plug from firmware 2.0.2 to 2.1.3 (the version that fixes
> energy reporting) without un-pairing the plug.

## Why an extra device is needed

The device you want to update speaks only **Zigbee**, and your hub only serves
images it has. So *something you control, on the same Zigbee network,* has to hand
it the image. That is the ESP32-C6 here. Joining it to your hub is one "add device"
tap; it is a normal Zigbee node while it works, and you can remove it afterward.
(If you run your own coordinator with **Zigbee2MQTT or ZHA**, you do not need this —
those have built-in OTA; drop the `.ota` into their index and update.)

## How it works

Zigbee OTA (ZCL cluster `0x0019`) is **pull-based** — the device fetches the image
block by block from a "server":

```
server → device   Image Notify            "I may have a new image"
device → server   Query Next Image Req     "I'm version X — anything for me?"
server → device   Query Next Image Rsp     "yes: this version, this size"
device → server   Image Block Req (×N)     "give me 48 bytes at offset K"
server → device   Image Block Rsp (×N)     <the bytes>
device → server   Upgrade End Req          "got it, CRC ok"
server → device   Upgrade End Rsp          "apply now"   → device reboots
```

Every frame is standard ZCL OTA, so serving is vendor-neutral. The opening used is
that the loosest clients — **Telink-based** ones (the SoC in SONOFF and many Zigbee
devices) — **treat whoever answers their Query Next Image with a success response as
the server** and fetch every block from there, without checking it is the
coordinator (see
[`telink_zigbee_sdk/…/ota.c`](https://github.com/telink-semi/telink_zigbee_sdk/blob/master/tl_zigbee_sdk/stack/zigbee/ota/ota.c)).
This node answers the target's OTA frames and streams an image you supply. It never
advertises the OTA cluster, so no other device is affected.

**Safe to try:** the vendor image stays encrypted and CRC-checked by the device
itself; an interrupted transfer leaves the old firmware running. Going back to an
older version afterward is usually not possible, so pick the image deliberately.

## A — Flash the firmware (easy path)

### What you need

- An **ESP32-C6** board + USB cable (Zigbee radio is built in — no dongle).
- **ESP-IDF 5.2+** loaded in your shell (`. $HOME/esp/esp-idf/export.sh`), or grab a
  prebuilt binary from the repo's build artifacts / releases.
- Your hub set to **accept a new device** (one tap).
- The vendor **`.ota`** image for your device (e.g. from
  [Koenkk/zigbee-OTA](https://github.com/Koenkk/zigbee-OTA); not included here).

### Flash once, then use a browser

```sh
. $HOME/esp/esp-idf/export.sh      # load ESP-IDF
./flash.sh                         # asks only for the serial port
```

(Or flash a prebuilt binary from the build artifacts with `esptool`.) After that you
never rebuild — the board hosts everything:

1. On the **first** boot, open "add device" on your hub so the C6 joins (one tap).
2. Connect a phone/PC to the board's Wi-Fi network **`zigbee-ota`** (password
   `otaflash`). On **Android**, allow the browser's **Nearby devices** permission
   (Settings → Apps → your browser → Permissions) — without it the browser cannot
   reach the board at `192.168.4.1`. Android may also warn the network "has no
   internet"; stay connected.
3. Open **`http://192.168.4.1/`** → upload the `.ota`, type the target device's
   **short address** (its 16-bit id — on SmartThings this is the device's
   `networkId`, e.g. `0a1b` → `0x0a1b`). The phone app does not show it; find it at
   **https://my.smartthings.com/advanced** (your devices are listed with their
   Network ID). Then press **Update**.

The page shows join state, block progress and a log. The target keeps working during
the transfer and reboots into the new firmware at the end. To update another device
or serve another image, just use the page again — no reflash.

**Optional — reach the page over your home Wi-Fi.** The board always keeps its own
hotspot, but under *"Also reach this page over my home Wi-Fi"* you can give it your
home network name and password. It then also joins that network and shows a LAN
address (e.g. `http://192.168.1.42/`) you can open from any device at home, no hotspot
switching. The credentials are saved and reused on every boot; **Forget** clears them.
(One radio serves both, so right after it joins, the hotspot briefly drops and comes
back on the router's channel — reconnect to `zigbee-ota` if needed.)

If **blocks** never climbs, the device did not take the offer — use the page's
**Notify**, then **Claim server**; see
[Will it work with my device?](#will-it-work-with-my-device).

(Prefer the terminal? You can still pre-bake an image at `firmware/image.ota` and drive
it over serial — the component API is in part B.)

## B — Use as a component (your own project)

The server logic is a self-contained ESP-IDF component. Add it with the component
manager:

```yaml
# main/idf_component.yml
dependencies:
  zb_inband_ota:
    git: https://github.com/y-kim/zigbee-inband-ota.git
    path: components/zb_inband_ota
```

Then, after your node has joined a network:

```c
#include "zb_inband_ota.h"

zb_inband_ota_init(/* any endpoint your node owns */ 1);
zb_inband_ota_set_image_auto(partition, offset);   // a raw .ota already in flash
zb_inband_ota_offer(0x0927,  /* target's short address (its networkId; here the S60) */
                    1);      /* target's OTA endpoint (usually 1) */

zb_inband_ota_status_t st;
zb_inband_ota_get_status(&st);   // st.blocks, st.offset, st.end_status (0 = success)
```

[`examples/http_api.c`](examples/http_api.c) is a drop-in `esp_http_server` wrapper
(upload the `.ota` over `POST`, then `GET …?do=offer&addr=abcd`, and poll). The full
API is in [`components/zb_inband_ota/include/zb_inband_ota.h`](components/zb_inband_ota/include/zb_inband_ota.h).

## Will it work with my device?

Serving is standard; the only question is whether your client starts a transfer.
Three triggers, least to most forceful — the firmware tries them, or call them
yourself:

| Trigger | Call | Starts a transfer when… |
|---|---|---|
| **Offer** | `zb_inband_ota_offer()` | the client accepts an unsolicited Query Next Image Response (Telink/SONOFF and other lenient stacks). |
| **Notify** | `zb_inband_ota_notify()` | the client, after an Image Notify, sends a Query Next Image Request (many spec-following clients with no server set yet). |
| **Claim** | `zb_inband_ota_claim_server()` | the client only talks to a server named in its `UpgradeServerID`; this writes that attribute to our EUI64, and it queries us on its next poll. |

`zb_inband_ota_read_attrs()` shows the device's current server, version and status.
A transfer has started once `blocks` climbs; it ends when `end_status` is `0`.

Not handled: Image **Page** requests (Block requests only — the common case), and a
client whose OTA is disabled or which refuses an unknown server outright.

## Scope / notes

- Built against **esp-zigbee-lib 2.1.0** (the `ezbee/*` API) on ESP32-C6. CI
  compile-checks every change and publishes the binary as an artifact.
- The Zigbee join code in `main/` mirrors a device running in production on 2.1.0;
  on a different SDK version it may need small tweaks. The `zb_inband_ota_*` calls
  are the stable part.
- Serves one target at a time.
- Use only on **your own** network, with the **official vendor image**, on a device
  you own. Not affiliated with Espressif, Telink, SONOFF or SmartThings.

## License

MIT — see [LICENSE](LICENSE).
