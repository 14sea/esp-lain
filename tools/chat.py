#!/usr/bin/env python3
"""Talk to the esp-lain firmware over its USB serial port.

The firmware holds no credentials. After each reset of the board, this tool sends the
Wi-Fi credentials and the API key over the serial port, where they stay in RAM only.
The tool never prints credentials or network names.

    chat.py [options] [message ...]

Without messages: interactive (type a line, Ctrl-C interrupts the current turn, Ctrl-D quits).
With messages: sends each one, prints the answer, and exits.

The board can be on a different computer: run tools/relay.py there and give its address
as the port, for example --port socket://127.0.0.1:15556 (see relay.py). The credential
files stay on this computer.

Bluetooth: with --ble, the port is a second board with the firmware/blebridge firmware,
which talks to the esp-lain board over Bluetooth LE. The first time, the esp-lain
board shows a 6-digit pairing code on its own USB console; type it when this tool asks
(or give --passkey). Everything else works as over USB.

Wi-Fi file (default: secret/wifi.txt; wifi.example.txt shows the format): "SSID: ..." and
"Password: ..." lines for a home network; "eap_ssid: ...", "eap_identity: ...", "eap_password: ..."
(or three bare lines) for WPA2-Enterprise. The file can hold one of the two or both.
Key file (default: secret/claude_api.txt): any text that contains one sk-ant-... key.

Needs pyserial.
"""
import argparse
import glob
import os
import re
import sys
import threading
import time

import serial

HERE = os.path.dirname(os.path.abspath(__file__))
TAG = "[lain] "      # the start of each status line of the firmware


def parse_wifi(path):
    """Returns (home, eap): home = (ssid, password) or None, eap = (ssid, identity, password) or None."""
    def q(s):
        s = s.strip()
        return s[1:-1] if len(s) >= 2 and s[0] == s[-1] == '"' else s
    text = open(path, encoding="utf-8").read()
    fields = {}
    for line in text.splitlines():
        m = re.match(r"^\s*([^:=]+)\s*[:=]\s*(.*?)\s*$", line)
        if m:
            fields[m.group(1).strip().lower()] = m.group(2)
    eap = [q(fields.get(k, "")) for k in ("eap_ssid", "eap_identity", "eap_password")]
    bare = [q(l) for l in text.splitlines() if l.strip() and not re.match(r"^\s*(ssid|password|eap_\w+)\s*[:=]", l, re.I)]
    if not eap[0] and len(bare) >= 3:
        eap = bare[:3]
    ssid, pw = q(fields.get("ssid", "")), q(fields.get("password", ""))
    return ((ssid, pw) if ssid else None), (tuple(eap) if all(eap) else None)


def read_key(path):
    m = re.search(r"sk-ant-[A-Za-z0-9_-]+", open(path, encoding="utf-8", errors="replace").read())
    return m.group(0) if m else None


def hx(s):
    return s.encode("utf-8").hex()


class Board:
    def __init__(self, port, bridge=False):
        self.bridge = bridge    # the port is a blebridge board; its own lines start with "@"
        self.link = None        # bridge only: is the Bluetooth link up?
        s = serial.serial_for_url(port, do_not_open=True)      # a device path, or a URL such as socket://host:port
        s.baudrate = 115200
        s.timeout = 0.2
        # Opening the port must not reset the board: the credentials are in its RAM.
        # The kernel raises DTR and RTS together on open. The board resets on "RTS on, DTR off",
        # so drop RTS first and DTR second; pyserial alone would drop DTR first.
        s.dtr = True
        s.rts = False
        s.open()
        s.dtr = False
        self.s = s
        self.buf = b""

    def send(self, line):
        if self.bridge and line.startswith("@"):    # the bridge keeps "@" lines for itself; this one is for the board
            line = " " + line
        self.s.write(line.encode("utf-8") + b"\n")
        self.s.flush()

    def raw_lines(self, timeout):
        """Yields complete lines (str, without the line end) until timeout seconds pass with no complete line."""
        end = time.time() + timeout
        while time.time() < end:
            self.buf += self.s.read(4096)
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                yield line.decode("utf-8", "replace").rstrip("\r")
                end = time.time() + timeout

    def lines(self, timeout):
        """The lines of the esp-lain board. Over a bridge: ends early when the Bluetooth link goes down."""
        for line in self.raw_lines(timeout):
            if self.bridge and line.startswith("@"):
                if line.startswith("@up"):
                    self.link = True
                    print("(bluetooth: connected)", flush=True)
                elif line.startswith("@down"):
                    self.link = False
                    print("(bluetooth: the link went down; what the board sends until it is up again is lost)", flush=True)
                    return
                elif line.startswith("@err") or line.startswith("@hold"):
                    print("(bridge: %s)" % line[1:], flush=True)
                continue
            yield line

    def bridge_ask(self, cmd, until, timeout=3.0):
        """Sends a command to the bridge itself and returns its answer line, or None."""
        self.s.write(cmd.encode("ascii") + b"\n")
        self.s.flush()
        for line in self.raw_lines(timeout):
            if line.startswith(until):
                return line
        return None

    def link_up(self, passkey=None, timeout=60):
        """Bridge only: waits until the bridge has an encrypted link to the board; pairs if that is needed."""
        st = self.bridge_ask("@status", "@status")
        if st is None:
            sys.exit("the bridge does not answer @status: is the blebridge firmware on this port?")
        kv = dict(p.split("=", 1) for p in st.split()[1:] if "=" in p)
        if kv.get("ready") == "1":
            self.link = True
            print("bluetooth: connected to %s, interval %s ms" % (kv.get("peer"), kv.get("itvl")))
            return
        print("bluetooth: looking for the board ...", flush=True)
        if kv.get("hold") == "1":
            self.bridge_ask("@scan", "@ok")
        want_code = kv.get("passkey") == "1"
        end = time.time() + timeout
        while time.time() < end:
            if want_code:
                code = passkey or input("pairing code (the board shows it on its own USB console): ").strip()
                self.bridge_ask("@passkey " + code, "@")
                want_code, passkey = False, None
                end = time.time() + timeout
            for line in self.raw_lines(1.0):
                if line.startswith("@up"):
                    self.link = True
                    kv = dict(p.split("=", 1) for p in line.split()[1:] if "=" in p)
                    print("bluetooth: connected to %s, interval %s ms" % (kv.get("peer"), kv.get("itvl")))
                    return
                if line == "@passkey?":
                    want_code = True
                    break
                if line.startswith("@hold"):
                    sys.exit("bluetooth: the bridge stopped trying; see the line above.\n"
                             "  - a wrong or missing code: start again\n"
                             "  - 'refused_by_board': on the USB console of the board send /ble forget (it holds old keys\n"
                             "    for this bridge) or /ble pair (it is locked after failed pairings), then start again\n"
                             "  - 'stored_keys_do_not_work': delete the pairing on both sides (tools/chat.py --ble --unpair,\n"
                             "    and /ble forget on the USB console of the board), then start again")
                if line.startswith("@err"):
                    print("bridge: " + line[5:], flush=True)
        sys.exit("bluetooth: no link to the board within %d s (is it powered, in range, and is /ble on?)" % timeout)

    def ask(self, cmd, until, timeout=5.0):
        """Sends a command and returns the status lines up to the one that starts with `until`."""
        self.send(cmd)
        got = []
        for line in self.lines(timeout):
            if line.startswith(TAG):
                got.append(line[len(TAG):])
                if got[-1].startswith(until):
                    return got
        return got

    def status(self):
        for line in self.ask("/status", "status "):
            if line.startswith("status "):
                return dict(kv.split("=", 1) for kv in line.split()[1:] if "=" in kv)
        return None


def wait_ready(b, timeout=90):
    """Waits until the board has finished its start-up (or the current turn). Returns the status, or None."""
    end = time.time() + timeout
    st = b.status()
    while st is not None and st.get("busy") == "1" and time.time() < end:
        time.sleep(1)
        st = b.status()
    return st


def provision(b, args, key=True):
    st = wait_ready(b)
    if st is None:
        sys.exit("the board does not answer /status: is the esp-lain firmware running on %s?" % args.port)
    print("board: firmware %s, wifi %s, key %s%s" % (st.get("version"), st.get("wifi"), st.get("key"),
                                                    ", SAFE MODE (boot scripts did not run)" if st.get("safe") == "1" else ""))
    if st.get("wifi") == "none":
        if not os.path.exists(args.wifi_file):
            sys.exit("no Wi-Fi file at %s: copy wifi.example.txt to secret/wifi.txt and put your values in it,\n"
                     "or give a file with --wifi-file" % os.path.normpath(args.wifi_file))
        home, eap = parse_wifi(args.wifi_file)
        mode = args.wifi
        if mode == "auto":
            seen = {}
            for line in b.ask("/scan", "scan done", timeout=15):
                p = line.split()
                if p[0] == "ap" and len(p) == 4:
                    seen[p[1]] = p[3]
            home_seen = bool(home) and hx(home[0]) in seen
            eap_seen = bool(eap) and hx(eap[0]) in seen
            print("scan: %d networks; home network visible: %s; enterprise network visible: %s"
                  % (len(seen), "yes" if home_seen else "no", "yes" if eap_seen else "no"))
            mode = "home" if home_seen else "eap" if eap_seen else None
            if mode is None:
                sys.exit("none of the networks in the Wi-Fi file is in range")
        if mode == "home":
            if not home:
                sys.exit("no home network in the Wi-Fi file")
            b.ask("/wifi %s %s" % (hx(home[0]), hx(home[1])), "wifi credentials")
        else:
            if not eap:
                sys.exit("no enterprise network in the Wi-Fi file")
            b.ask("/eap %s %s %s" % (hx(eap[0]), hx(eap[1]), hx(eap[2])), "wifi credentials")
        print("wifi credentials sent (%s network)" % mode)
    if key and st.get("key") == "none":
        key = read_key(args.key_file)
        if not key:
            sys.exit("no sk-ant-... key in %s" % args.key_file)
        got = b.ask("/key " + key, "api key stored")
        print("api key sent" if got and got[-1].startswith("api key stored") else "the board did not confirm the key")
    for name, val in (("model", args.model), ("effort", args.effort), ("cap", args.cap)):
        if key and val and st.get(name) != val:
            b.ask("/set %s %s" % (name, val), "setting changed")
    for _ in range(40):
        st = b.status() or {}
        if st.get("wifi") == "up":
            print("wifi up, signal %s dBm; model %s, effort %s, cap $%s" % (st.get("rssi"), st.get("model"), st.get("effort"), st.get("cap")))
            return
        time.sleep(1)
    sys.exit("wifi did not come up within 40 s")


def show(line):
    if line.startswith(TAG + "ap "):     # scan results carry network names
        return
    print(line, flush=True)


def one_turn(b, text, timeout):
    b.send(text.replace("\r", " ").replace("\n", " "))
    while True:
        for line in b.lines(timeout):
            show(line)
            if line in (TAG + "done", TAG + "failed"):
                return line.endswith("done")
            if line.startswith(TAG + "error:") or line.startswith(TAG + "busy"):
                return False
        if b.link is not False:
            print("(no output for %d s; giving up)" % timeout)
            return False
        b.link = None       # the Bluetooth link went down: the board goes on, and the bridge connects again by itself


def interactive(b):
    stop = threading.Event()

    def reader():
        while not stop.is_set():
            for line in b.lines(0.3):
                show(line)
            if b.link is False:     # the bridge connects again by itself; b.lines() reports it
                b.link = None
    t = threading.Thread(target=reader, daemon=True)
    t.start()
    print("type a message; /status /stats /reset /wipe /stop; Ctrl-C interrupts a turn, Ctrl-D quits")
    while True:
        try:
            text = input()
        except KeyboardInterrupt:
            b.s.write(b"\x03")
            continue
        except EOFError:
            break
        if text.strip():
            b.send(text)
    stop.set()
    t.join(1)


def main():
    ap = argparse.ArgumentParser(description="Talk to the esp-lain firmware over serial.")
    ap.add_argument("--port", help="serial port, or socket://host:port of tools/relay.py (default: the only Espressif USB-JTAG port)")
    ap.add_argument("--ble", action="store_true", help="the port is a board with the blebridge firmware: talk over Bluetooth LE")
    ap.add_argument("--unpair", action="store_true", help="with --ble: delete the pairing keys in the bridge and exit")
    ap.add_argument("--passkey", help="with --ble: the 6-digit pairing code that the esp-lain board shows on its USB console")
    ap.add_argument("--wifi", choices=("auto", "home", "eap"), default="auto")
    ap.add_argument("--wifi-file", default=os.path.join(HERE, "..", "secret", "wifi.txt"),
                    help="default: secret/wifi.txt; wifi.example.txt shows the format")
    ap.add_argument("--key-file", default=os.path.join(HERE, "..", "secret", "claude_api.txt"))
    ap.add_argument("--model")
    ap.add_argument("--effort")
    ap.add_argument("--cap", help="spending cap in dollars, for example 1.00")
    ap.add_argument("--timeout", type=int, default=180, help="seconds without output before a turn is given up")
    ap.add_argument("--status", action="store_true", help="print the board status and exit; send nothing else")
    ap.add_argument("--run", action="append", metavar="SCRIPT", default=[],
                    help="run a sal script on the board without the model (no Wi-Fi, no key, no cost); can be repeated")
    ap.add_argument("--net", action="store_true", help="with --run: send the Wi-Fi credentials first, for scripts that use the network")
    ap.add_argument("--reboot", action="store_true", help="restart the board (this erases the credentials in its RAM) and exit")
    ap.add_argument("--reset", action="store_true", help="clear the conversation first (the memory files in flash stay)")
    ap.add_argument("--wipe", action="store_true", help="delete the memory files of the model in flash, clear the conversation, and exit")
    ap.add_argument("message", nargs="*")
    args = ap.parse_args()
    if not args.port:
        ports = glob.glob("/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_*")
        if len(ports) != 1:
            sys.exit("give --port: found %d Espressif USB-JTAG ports" % len(ports))
        args.port = ports[0]
    b = Board(args.port, bridge=args.ble)
    if args.unpair:
        print(b.bridge_ask("@unpair", "@ok") or "the bridge did not answer")
        return
    if args.ble:
        b.link_up(args.passkey)
    if args.status:
        print(b.status())
        return
    if args.reboot:
        b.ask("/reboot", "restarting")
        time.sleep(2)
        if args.ble:
            b.link_up()
        print(wait_ready(b))
        return
    if args.wipe:
        if wait_ready(b) is None:
            sys.exit("the board does not answer /status")
        got = b.ask("/wipe", "memory erased")
        print(got[-1] if got else "the board did not answer")
        return
    if args.run:
        if args.net:
            provision(b, args, key=False)
        elif wait_ready(b) is None:
            sys.exit("the board does not answer /status")
        ok = True
        for code in args.run:
            ok = one_turn(b, "/run " + code, args.timeout) and ok
        sys.exit(0 if ok else 1)
    provision(b, args)
    if args.reset:
        b.ask("/reset", "conversation cleared")
        print("conversation cleared")
    if args.message:
        ok = True
        for m in args.message:
            print("> " + m)
            ok = one_turn(b, m, args.timeout) and ok
        for line in b.ask("/stats", "stats"):
            show(TAG + line)
        sys.exit(0 if ok else 1)
    interactive(b)


if __name__ == "__main__":
    main()
