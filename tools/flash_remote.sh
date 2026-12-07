#!/usr/bin/env bash
# Flash firmware/agent to a board that is connected to a different Linux computer, through SSH.
#
#   tools/flash_remote.sh user@host [serial port on that computer] [application file]
#
# The default application file is the build of firmware/agent. Give firmware/blebridge/build/lain_blebridge.bin
# to make a second board the Bluetooth bridge. Give "" as the port to find the only Espressif port.
# Writes the application only (0x10000). The partition table, the files in flash and NVS stay.
# The other computer needs python3 and pyserial; esptool is copied there from ESP-IDF, because the
# esptool of a Linux distribution can be too old for the ESP32-S3. Stop tools/relay.py there first:
# it holds the serial port.
set -euo pipefail
HOST="${1:?usage: $0 user@host [serial port]}"
PORT="${2:-}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="${3:-$ROOT/firmware/agent/build/esp_lain.bin}"
[ -f "$BIN" ] || { echo "no $BIN: run idf.py build first"; exit 1; }
rsh() { ssh -o BatchMode=yes -o ConnectTimeout=8 "$HOST" "$@"; }

# shellcheck disable=SC1091
. "${IDF_PATH:-$HOME/esp/esp-idf}/export.sh" >/dev/null
SITE="$(python -c 'import esptool, os; print(os.path.dirname(os.path.dirname(esptool.__file__)))')"

if [ -z "$PORT" ]; then
    PORT="$(rsh 'ls /dev/serial/by-id/' | grep 'Espressif_USB_JTAG' || true)"
    [ "$(echo "$PORT" | grep -c .)" = 1 ] || { echo "give the serial port: found these Espressif ports: $PORT"; exit 1; }
    PORT="/dev/serial/by-id/$PORT"
fi
echo "==> copy esptool and the firmware to $HOST"
# The copy of the application is removed again: an application file can contain secrets of its project.
trap 'rsh "rm -f /tmp/lain-flash/$(basename "$BIN")" || true' EXIT
rsh "mkdir -p /tmp/lain-flash/esptool-idf"
rsync -a --exclude __pycache__ "$SITE/esptool" "$SITE/intelhex" "$HOST:/tmp/lain-flash/esptool-idf/"
rsync -a "$BIN" "$HOST:/tmp/lain-flash/"
echo "==> write the application to $PORT"
rsh "cd /tmp/lain-flash && PYTHONPATH=/tmp/lain-flash/esptool-idf python3 -m esptool --chip esp32s3 -p '$PORT' --after hard_reset write_flash 0x10000 '$(basename "$BIN")'" \
    | grep -E "MAC:|Wrote|Hash of data verified|rror|fatal|Hard resetting"
