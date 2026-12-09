# zigbee-inband-ota

**English** · [한국어](README.ko.md)

Act as a Zigbee **OTA upgrade server** for one device on a network you are already
joined to — **without owning the coordinator**. An ESP-IDF component for
[esp-zigbee-lib](https://components.espressif.com/components/espressif/esp-zigbee-lib).

It exists for one real problem: a Zigbee hub (SmartThings, for example) will only
offer firmware images that *it* has. If your coordinator has no newer image for a
device, the device is stuck — even when the vendor has published one. This lets any
other node you control on the same network hand that device the official image
directly, without un-pairing it.

The server side here is plain **ZCL OTA Upgrade** — standard, not tied to any
vendor. It works with any OTA client that will take an image from us; the component
gives you three ways to get a client to start (see
[Will it work with my device?](#will-it-work-with-my-device)). SONOFF/Telink is the
worked example below because that is what was tested, not a limit.

> Tested in production on an ESP32-C6 hub to update a **SONOFF S60ZBTPF** plug from
> firmware 2.0.2 to 2.1.3 (the version that fixes energy reporting), over the live
> SmartThings Zigbee network, while the plug stayed paired to SmartThings.

## How it works

Zigbee OTA (ZCL cluster `0x0019`) is **pull-based**. The server does not push
firmware; the device asks for it, block by block:

```
server → device   Image Notify            "I may have a new image"
device → server   Query Next Image Req     "I'm version X — anything for me?"
server → device   Query Next Image Rsp     "yes: this version, this size"
device → server   Image Block Req (×N)     "give me 48 bytes at offset K"
server → device   Image Block Rsp (×N)     <the bytes>
device → server   Upgrade End Req          "got it, CRC ok"
server → device   Upgrade End Rsp          "apply now"   → device reboots
```

Every step is a standard ZCL OTA frame, so serving is vendor-neutral. The one thing
that varies between devices is **what makes a client start**. The loosest clients —
including **Telink-based** ones (the SoC in SONOFF and many other Zigbee devices) —
**treat whoever answers their Query Next Image with a success response as the
server** and fetch every block from that address, without checking that it is the
coordinator or trust centre. See
[`telink_zigbee_sdk` `ota.c`](https://github.com/telink-semi/telink_zigbee_sdk/blob/master/tl_zigbee_sdk/stack/zigbee/ota/ota.c)
(`ota_queryNextImageRspHandler` sets the server from the response source;
`ota_imageBlockRspHandler` streams from it).

So from any node already on the network this component:

1. hooks the APS layer and watches for the **one target's** `0x0019` frames
   (everything else passes straight through to the stack — other devices are
   untouched);
2. answers an unsolicited **Query Next Image Response** for an image you placed in
   flash — which is what makes the client start fetching;
3. serves each **Image Block Request** by reading from flash, and acknowledges the
   **Upgrade End**.

It never advertises the OTA cluster on an endpoint, so no device ever picks it as a
server by match-descriptor; it only ever talks to the address you name.

### Why it is safe to try

- The vendor image stays **encrypted and CRC-checked by the device itself** (the
  Telink AES sub-element, tag `0xF000`). This component just moves bytes; it never
  needs the key and never modifies the image.
- A broken or interrupted transfer **leaves the old firmware running** — the device
  only switches after it has the whole image and the CRC matches.
- If the device reboots mid-transfer it may remember your node as its OTA server in
  NV; re-running `offer` resumes, and a successful upgrade clears it.

## Will it work with my device?

The serving side is standard, so the question is only whether your client will start
a transfer from us. There are three triggers, from least to most forceful — try them
in order with `zb_inband_ota_read_attrs()` / the `GET /zbota` status to watch what
the device does:

| Trigger | Call | Starts a transfer when… |
|---|---|---|
| **Offer** | `zb_inband_ota_offer()` | the client accepts an unsolicited Query Next Image Response (Telink/SONOFF and other lenient stacks). |
| **Notify** | `zb_inband_ota_notify()` | the client, after an Image Notify, sends us a Query Next Image Request (many spec-following clients, if they have no server set yet). |
| **Claim** | `zb_inband_ota_claim_server()` | the client only talks to a server named in its `UpgradeServerID`; this writes that attribute to our EUI64, and the client queries us on its next poll (≈ every 5 min on Telink). |

`read_attrs` shows the device's current `UpgradeServerID`, version and OTA status —
use it first to confirm the two-way path and to see whether a server is already set.
A transfer has started once `blocks` climbs and ends when `end_status` is `0`.

What this does **not** do: it does not handle Image **Page** requests (only Block
requests — the common case), and it cannot help a client whose OTA is disabled or
whose image is signed to reject non-vendor servers (the image itself is still the
vendor's, but some stacks refuse an unknown server outright). If none of the three
triggers moves `blocks`, your device is in that last group.

## Use responsibly

Use this on **your own network**, to install the **official vendor image**, on a
device you own. It needs you to already be joined to the network (you need the
network key). It is an interoperability tool for home automation, not a way to reach
devices you do not control. Pushing an image that is not the correct signed vendor
build for the exact model can brick the device.

## Install

```yaml
# your project's main/idf_component.yml
dependencies:
  y-kim/zb_inband_ota:
    git: https://github.com/y-kim/zigbee-inband-ota.git
    path: components/zb_inband_ota
```

or copy `components/zb_inband_ota/` into your project's `components/`.

## Use

```c
#include "zb_inband_ota.h"

// once, after the Zigbee stack has started and the node has joined:
zb_inband_ota_init(/* any endpoint your node owns */ 1);

// point it at a raw .ota file you have written to flash (header and all):
zb_inband_ota_set_image(partition, offset, size);

// start the transfer to the target's short address (see "Will it work with my
// device?" for notify / claim if offer alone does not move it):
zb_inband_ota_offer(0xABCD, /* target endpoint */ 1);

// poll progress:
zb_inband_ota_status_t st;
zb_inband_ota_get_status(&st);   // st.blocks, st.offset, st.end_status (0 = success) ...
```

`examples/http_api.c` is a drop-in `esp_http_server` wrapper (upload the `.ota`
over `POST /zbota`, then `GET /zbota?do=offer&addr=abcd`, and poll `GET /zbota`).
**It has no auth — add your own**; these endpoints push firmware.

**[`examples/esp32c6_minimal/`](examples/esp32c6_minimal/)** is a complete, tiny
ESP32-C6 project you can `idf.py set-target esp32c6 flash monitor`: it joins a
network, then serves an image (flashed into an `otaimg` partition) to the device
you name. Its README walks through choosing the device and the firmware.

### Getting the image

This repo does **not** bundle vendor firmware. The community OTA index
[Koenkk/zigbee-OTA](https://github.com/Koenkk/zigbee-OTA) hosts official `.ota` files
for many vendors (for the example device,
`images/Sonoff/SN-TLSR8656-S60-01-v2.1.3.ota`); vendor sites and hub update caches
are other sources. Feed the raw `.ota` file straight in — header, sub-elements and
all. The component reads the manufacturer code, image type and version from the
file's standard OTA header, so no per-device configuration is needed.

## Scope / limits

- Built against **esp-zigbee-lib 2.1.0** (the `ezbee/*` API) on ESP32-C6.
- Vendor-neutral serving; the client just has to accept one of the three triggers
  above. Verified end to end on Telink/SONOFF; other stacks are untested but follow
  the same standard frames.
- Serves **one** target at a time.
- Image **Block** requests only — Image **Page** requests are not handled.
- Known client quirk: the Telink v2.1.3 image for the S60 has 2 trailing bytes after
  its sub-element; a strict server that stops before the file's declared total size
  will fail. This component serves exactly `size` bytes from the OTA header, which is
  what the device expects — see
  [Koenkk/zigbee-herdsman-converters#13884](https://github.com/Koenkk/zigbee-herdsman-converters/issues/13884).

## License

MIT — see [LICENSE](LICENSE). Not affiliated with Espressif, Telink, SONOFF or
SmartThings; those names are referenced only to say what this interoperates with.
