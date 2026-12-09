#!/usr/bin/env sh
# One-command flasher for the ESP32-C6 firmware.
#
#   ./flash.sh                 # asks for the port
#   PORT=/dev/ttyACM0 ./flash.sh
#
# Builds and flashes the firmware. The target device and the image are chosen
# later in the browser (the board hosts a Wi-Fi hotspot + web page), so nothing
# else to configure. You may optionally pre-load an image now. Needs ESP-IDF 5.2+
# loaded in this shell.
set -eu

cd "$(dirname "$0")"

if ! command -v idf.py >/dev/null 2>&1; then
    echo "ESP-IDF not found. Load it first, e.g.:  . \$HOME/esp/esp-idf/export.sh" >&2
    exit 1
fi

PORT="${PORT:-}"
if [ -z "$PORT" ]; then
    printf 'Serial port of the C6 (e.g. /dev/ttyACM0, /dev/ttyUSB0, COM5): '
    read -r PORT
fi

printf 'Optional: path to a vendor .ota to pre-load (blank = upload it in the browser): '
read -r OTA
if [ -n "$OTA" ]; then
    [ -f "$OTA" ] || { echo "no such file: $OTA" >&2; exit 1; }
    cp "$OTA" firmware/image.ota
    echo "copied $OTA -> firmware/image.ota (baked into 'otaimg')"
fi

idf.py set-target esp32c6
idf.py -p "$PORT" flash monitor

cat <<'EOF'

Next:
  1. open "add device" on your hub so the C6 joins (first boot only; it keeps
     retrying until it joins, so do this soon after flashing)
  2. connect a phone/PC to the Wi-Fi network  zigbee-ota  (password: otaflash)
     - on Android, allow the browser's "Nearby devices" permission, else it
       cannot reach 192.168.4.1
  3. open  http://192.168.4.1/  → upload the .ota, enter the device's short
     address, press Update.
EOF
