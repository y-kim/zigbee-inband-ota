# ESP32-C6 minimal example — step by step

**English** · [한국어](README.ko.md)

This is a complete, tiny ESP32-C6 program that updates **one** Zigbee device for
you. You flash it onto a spare ESP32-C6 board, that board joins your Zigbee network
like any other device, and then it hands the firmware image to the device you point
it at — while that device stays paired to your hub. You drive and watch everything
over the USB serial monitor; no Wi-Fi, no web page.

If you have never built an ESP-IDF project before, that is fine — every command is
spelled out below.

## A few words first

- **Your hub / coordinator** is whatever runs your Zigbee network (a SmartThings
  hub, a Zigbee2MQTT/ZHA dongle, etc.). This example does **not** replace it; the
  C6 joins *alongside* it as an extra device.
- **Short address** is the 16-bit id your hub gives each joined device, written like
  `0x1a2b`. You will tell the example which device to update by this number.
- **Endpoint** is a sub-address inside a device; for these plugs it is `1`.
- **`.ota` file** is the official firmware image from the vendor. This repo does not
  include any — you download the correct one for your exact model.

## What you need

- [ ] An **ESP32-C6** board and a USB cable. (The C6 has Zigbee radio built in — no
      extra dongle.)
- [ ] **ESP-IDF 5.2 or newer** installed, with its environment loaded in your shell
      (`. $HOME/esp/esp-idf/export.sh`, or the "ESP-IDF Terminal" in VS Code).
- [ ] A hub/network that the device you want to update is already on, and that will
      let you **add a new device** to it.
- [ ] The vendor **`.ota` firmware file** for your device (e.g. from
      [Koenkk/zigbee-OTA](https://github.com/Koenkk/zigbee-OTA)).

> Replace `<PORT>` below with your board's serial port — `/dev/ttyUSB0` or
> `/dev/ttyACM0` on Linux, `COM5` on Windows, `/dev/cu.usbmodem…` on macOS.

## Step 1 — find the device's short address

Look it up on your hub:

- **SmartThings:** it is the device's `networkId` (e.g. `0a1b` → use `0x0a1b`).
- **Zigbee2MQTT / ZHA:** the device page shows a "network address" like `0x0a1b`.

Write it down; you need it in the next step.

## Step 2 — tell the example which device

Open `main/app_main.c` and edit the two lines near the top:

```c
#define TARGET_SHORT_ADDR  0xABCD   /* <- put your device's short address here */
#define TARGET_ENDPOINT    1        /* <- usually 1 */
```

That is the only code you need to touch.

## Step 3 — put the firmware into the project (recommended)

Drop your vendor `.ota` file in this example's `firmware/` folder, named
`image.ota`:

```
examples/esp32c6_minimal/firmware/image.ota
```

That is it — the next `idf.py flash` writes it into the board's `otaimg` area
together with the program. The size is read from the file, so there is nothing else
to set. (The file stays on your machine; it is never committed. See
[`firmware/README.md`](firmware/README.md).)

## Step 4 — build and flash

```sh
cd examples/esp32c6_minimal
idf.py set-target esp32c6     # once per project
idf.py -p <PORT> flash monitor
```

`flash` programs the board **and** the firmware image in one go; `monitor` then
shows the board's log. Leave this window open — you will watch the update here.
(Press `Ctrl-]` to quit the monitor.)

> **No `firmware/image.ota`?** The build still works — flash the image yourself any
> time (quit the monitor first with `Ctrl-]`):
> ```sh
> parttool.py --port <PORT> write_partition --partition-name=otaimg --input vendor-fw.ota
> ```
> To serve a different image later, replace `firmware/image.ota` and `idf.py flash`
> again, or re-run this `parttool.py` line.

## Step 5 — let the board join your network

On the **first** boot the board is not on any network yet. Open **"add device"**
(or "pair", "join") on your hub, the same way you add any Zigbee gadget. Within a
few seconds the monitor prints:

```
I (…) example: joined: short 0x1a2b, channel 20
```

That is the C6's own address — it is now a member of your network. (After this
first time it rejoins by itself on every boot; you only pair once.)

## Step 6 — watch the update

As soon as it has joined, the program loads your image and starts sending it:

```
I (…) example: firmware: manu 0x1286 type 11 ver 0x00002103 size 148864 bytes
I (…) example: offering to 0xabcd ep 1
I (…) example: blocks=512 offset=24528 rereq=0 tx_err=0 end=-1 elapsed=140s
…
I (…) example: transfer finished, device status 0 (0 = success)
```

- **`blocks` climbing** = the device is pulling the firmware. A typical 150 KB image
  takes 10–20 minutes.
- **`end=0`** = the device accepted the whole image, checked it, and will reboot into
  the new firmware. Done.

During the transfer the target keeps working normally; it only reboots at the very
end.

## If `blocks` stays at 0

That means the target did not take the offer. Some devices need a different nudge.
In `main/app_main.c`, right after `zb_inband_ota_offer(...)`, add and re-flash:

```c
zb_inband_ota_notify(TARGET_SHORT_ADDR, TARGET_ENDPOINT);   // try this first
// still nothing? try instead:
zb_inband_ota_claim_server(TARGET_SHORT_ADDR, TARGET_ENDPOINT);
```

The top-level [README](../../README.md#will-it-work-with-my-device) explains the
three nudges (offer → notify → claim).

## Trouble?

| You see | What it means / what to do |
|---|---|
| `join failed (0x…)` | The hub was not accepting new devices. Re-open "add device" and keep it open. |
| `no valid .ota in 'otaimg'` | You skipped Step 4, or wrote the wrong file. Re-run `write_partition`. |
| `no 'otaimg' partition` | The custom partition table was not applied — do a clean `idf.py build` and re-flash. |
| `blocks=0` and stays there | See the section above (notify / claim). |
| `tx_err` rising | Weak link to the target; move the C6 closer, then reset it. |
| nothing after `joined` | Check `TARGET_SHORT_ADDR` really matches the device you want. |

## Is it reversible?

The firmware must be the **official signed image for that exact model**. If the
transfer is interrupted, the device keeps its old firmware (it only switches after a
full, verified image). Going *back* to an older version afterwards is usually not
possible, so pick the image deliberately.

## Notes

- This mirrors a device running in production on esp-zigbee-lib 2.1.0. If your SDK
  version differs, the Zigbee join part of `app_main.c` may need small tweaks; the
  `zb_inband_ota_*` calls are the stable part.
- Use this only on **your own** network, with the **official vendor image**, on a
  device you own.
