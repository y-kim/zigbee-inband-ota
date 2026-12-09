# ESP32-C6 minimal example

**English** · [한국어](README.ko.md)

A complete, tiny ESP32-C6 app: it joins an existing Zigbee network as an end
device, then serves a firmware image to one device on that network and logs the
transfer. No Wi-Fi — you drive and watch it over the serial monitor.

## Prerequisites

- ESP-IDF **5.2+**, and an ESP32-C6 board (it has a native 802.15.4 radio, so no
  external Zigbee dongle is needed).
- The board must be able to **join the same Zigbee network as the device you want
  to update** — i.e. the hub that device is paired to will admit this C6 as a new
  device.
- The official vendor `.ota` image for your target device (e.g. from
  [Koenkk/zigbee-OTA](https://github.com/Koenkk/zigbee-OTA)). This repo does not
  ship firmware.

## 1. Choose the device and the firmware

- **Device:** edit `main/app_main.c` and set `TARGET_SHORT_ADDR` (the target's
  16-bit short address) and `TARGET_ENDPOINT` (usually `1`).
  Where to find the short address: your hub's or Z2M's device page lists it; on
  SmartThings it is the device's `networkId` (e.g. `0a1b` → `0x0a1b`).
- **Firmware:** the image is whatever you flash into the `otaimg` partition in
  step 3. The app reads its size and version straight from the `.ota` header, so
  there is nothing else to set.

## 2. Build and flash the app

```sh
cd examples/esp32c6_minimal
idf.py set-target esp32c6
idf.py build
idf.py -p <PORT> flash monitor
```

## 3. Flash the firmware image into `otaimg`

With the board still connected, write the raw `.ota` file into the `otaimg`
partition (this is separate from the app):

```sh
parttool.py --port <PORT> write_partition --partition-name=otaimg --input vendor-fw.ota
```

(Or look up the `otaimg` offset in the printed partition table and
`esptool.py --port <PORT> write_flash <offset> vendor-fw.ota`.) Re-run this any
time to serve a different image.

## 4. Join and watch

On the **first** boot the C6 has no network, so open **"add device"** on your hub;
the C6 joins and the monitor prints its short address and channel. Once joined it
loads the image from `otaimg`, offers it to the target, and logs progress:

```
I (…) example: joined: short 0x1a2b, channel 20
I (…) example: firmware: manu 0x1286 type 11 ver 0x00002103 size 148864 bytes
I (…) example: offering to 0xabcd ep 1
I (…) example: blocks=512 offset=24528 rereq=0 tx_err=0 end=-1 elapsed=140s
…
I (…) example: transfer finished, device status 0 (0 = success)
```

`end=0` means the device accepted the image and will reboot into it. On later boots
the C6 rejoins automatically from stored credentials and serves again.

## If the device does not start fetching

`blocks` staying at 0 means the target did not accept the offer. In `app_main.c`,
after `zb_inband_ota_offer(...)`, try `zb_inband_ota_notify(...)` and then
`zb_inband_ota_claim_server(...)` — see the top-level README's
"Will it work with my device?".

## Notes

- This mirrors a device running in production on esp-zigbee-lib 2.1.0. If your SDK
  version differs, the Zigbee join boilerplate in `app_main.c` may need small
  tweaks; the `zb_inband_ota_*` calls are the stable part.
- Only on your own network, only the official vendor image for the exact model.
