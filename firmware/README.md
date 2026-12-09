# firmware/

Drop the vendor `.ota` image you want to serve here, named **`image.ota`**:

```
examples/esp32c6_minimal/firmware/image.ota
```

Then `idf.py -p <PORT> flash` writes it into the `otaimg` partition automatically,
together with the app — no separate `parttool.py` step. The build reads the size
and version from the file's header, so there is nothing else to configure.

No firmware is committed to this repo (it is the vendor's to distribute, not ours),
and `*.ota` is git-ignored, so your image stays local. Get the official image for
your exact model from the vendor or a community index such as
[Koenkk/zigbee-OTA](https://github.com/Koenkk/zigbee-OTA).

If you leave this folder empty, the example still builds — just flash the image
yourself afterwards with `parttool.py ... write_partition --partition-name=otaimg`.
