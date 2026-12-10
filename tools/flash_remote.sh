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
HOST="${1:?usage: $0 user@host [serial port] [application file]}"
PORT="${2:-}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="${3:-$ROOT/firmware/agent/build/esp_lain.bin}"
[ -f "$BIN" ] || { echo "no $BIN: run idf.py build first"; exit 1; }
NAME="$(basename "$BIN")"
# These three values go into commands that the shell of the other computer reads. Permit only characters that have
# no special function there, and no "-" at the start (ssh and rsync would read that as an option).
safe() { case "$2" in -* | *[!A-Za-z0-9_./:@+-]*) echo "$1 has a character that is not permitted: $2"; exit 1 ;; esac; }
safe "the host" "$HOST"
safe "the name of the application file" "$NAME"
[ -z "$PORT" ] || safe "the serial port" "$PORT"
rsh() { ssh -o BatchMode=yes -o ConnectTimeout=8 "$HOST" "$@"; }

# shellcheck disable=SC1091
. "${IDF_PATH:-$HOME/esp/esp-idf}/export.sh" >/dev/null
SITE="$(python -c 'import esptool, os; print(os.path.dirname(os.path.dirname(esptool.__file__)))')"

if [ -z "$PORT" ]; then
    PORT="$(rsh 'ls /dev/serial/by-id/' | grep 'Espressif_USB_JTAG' || true)"
    [ "$(echo "$PORT" | grep -c .)" = 1 ] || { echo "give the serial port: found these Espressif ports: $PORT"; exit 1; }
    PORT="/dev/serial/by-id/$PORT"
    safe "the serial port" "$PORT"
fi
echo "==> copy esptool and the firmware to $HOST"
# A new directory that only this user can read: a different user of that computer cannot put Python code into it,
# and cannot read the application file (it can contain secrets of its project). It is removed at the end.
DIR="$(rsh 'mktemp -d /tmp/lain-flash.XXXXXXXX')"
case "$DIR" in /tmp/lain-flash.????????) ;; *) echo "cannot make a temporary directory on $HOST: $DIR"; exit 1 ;; esac
trap 'rsh "rm -rf $DIR" || true' EXIT
trap 'exit 130' INT TERM
rsync -a --chmod=D700,F600 --exclude __pycache__ "$SITE/esptool" "$SITE/intelhex" "$HOST:$DIR/"
rsync -a --chmod=F600 "$BIN" "$HOST:$DIR/"
echo "==> write the application to $PORT"
rsh "cd $DIR && PYTHONPATH=$DIR python3 -m esptool --chip esp32s3 -p $PORT --after hard_reset write_flash 0x10000 $NAME" \
    | grep -E "MAC:|Wrote|Hash of data verified|rror|fatal|Hard resetting|not found|No such|denied"
