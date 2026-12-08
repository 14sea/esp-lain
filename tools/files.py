#!/usr/bin/env python3
"""Copy the files in the flash of the board to a directory, and back.

  python tools/files.py pull DIR            # all files of the board -> DIR (the names keep their '/')
  python tools/files.py push DIR            # all files in DIR -> the board (a file with the same name is replaced)
  python tools/files.py --port socket://127.0.0.1:5555 pull DIR

Use this before a change of the partition table, which erases the files: pull, write the new table, push.
The program uses /run scripts, so the model is not necessary and no credentials go to the board.
The board must be idle. The data goes as hexadecimal text, because a line of the console cannot contain all bytes.
"""
import argparse
import glob
import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import chat  # noqa: E402

CHUNK = 1500        # bytes of a file in one script: 3000 characters of hexadecimal, below the limits of a line and of the output
HEX = '(s:gsub(".", function(c) return string.format("%02x", c:byte()) end))'
UNHEX = '(h:gsub("%x%x", function(x) return string.char(tonumber(x, 16)) end))'


def run(b, code, timeout=30):
    """Runs a script and returns the lines of its output. Stops the program if the script failed."""
    b.send("/run " + code)
    got = []
    for line in b.lines(timeout):
        if line == chat.TAG + "done":
            return got
        if line == chat.TAG + "failed" or line.startswith(chat.TAG + "busy") or line.startswith(chat.TAG + "error"):
            sys.exit("the board refused or the script failed: %s\n%s" % (line, "\n".join(got)))
        if not line.startswith(chat.TAG):
            got.append(line)
    sys.exit("no answer from the board")


def quote(name):
    if not all(32 < ord(c) < 127 and c not in '"\\' for c in name):
        sys.exit("cannot copy the file name %r" % name)
    return '"' + name + '"'


def pull(b, root):
    names = [n for n in run(b, 'for _, n in ipairs(fs.list()) do print(n, fs.size(n)) end') if n.strip()]
    total = 0
    for entry in names:
        name, size = entry.rsplit("\t", 1)
        size = int(size)
        data = b""
        while len(data) < size:
            out = run(b, 'local s = fs.read(%s, %d, %d) print(%s)' % (quote(name), len(data), CHUNK, HEX))
            piece = bytes.fromhex("".join(out).strip())
            if not piece:
                sys.exit("%s: the board gave no data at offset %d" % (name, len(data)))
            data += piece
        path = os.path.join(root, *name.split("/"))
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
        total += len(data)
        print("%-40s %7d bytes  sha256 %s" % (name, len(data), hashlib.sha256(data).hexdigest()[:16]))
    print("%d files, %d bytes -> %s" % (len(names), total, root))


def push(b, root):
    paths = sorted(p for p in glob.glob(os.path.join(root, "**"), recursive=True) if os.path.isfile(p))
    total = 0
    for path in paths:
        name = os.path.relpath(path, root).replace(os.sep, "/")
        with open(path, "rb") as f:
            data = f.read()
        tmp = name + ".part"            # the file gets its name when it is complete
        if len(tmp) > 56:
            sys.exit("%s: the name is too long for the board (56 characters with the suffix .part)" % name)
        run(b, 'fs.remove(%s) assert(fs.write(%s, ""))' % (quote(tmp), quote(tmp)))
        for i in range(0, len(data), CHUNK):
            run(b, 'local h = "%s" assert(fs.append(%s, %s))' % (data[i:i + CHUNK].hex(), quote(tmp), UNHEX))
        out = run(b, 'assert(fs.size(%s) == %d, "size") assert(fs.rename(%s, %s)) print(fs.size(%s))'
                  % (quote(tmp), len(data), quote(tmp), quote(name), quote(name)))
        if "".join(out).strip() != str(len(data)):
            sys.exit("%s: the board has a different size: %s" % (name, out))
        total += len(data)
        print("%-40s %7d bytes  sha256 %s" % (name, len(data), hashlib.sha256(data).hexdigest()[:16]))
    print("%d files, %d bytes -> the board" % (len(paths), total))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="serial port, or socket://host:port of tools/relay.py (default: the only Espressif USB-JTAG port)")
    ap.add_argument("action", choices=("pull", "push"))
    ap.add_argument("dir")
    args = ap.parse_args()
    if not args.port:
        ports = glob.glob("/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_*")
        if len(ports) != 1:
            sys.exit("give --port: found %d Espressif USB-JTAG ports" % len(ports))
        args.port = ports[0]
    if args.action == "push" and not os.path.isdir(args.dir):
        sys.exit("no directory %s" % args.dir)
    b = chat.Board(args.port)
    if chat.wait_ready(b) is None:
        sys.exit("the board does not answer /status")
    (pull if args.action == "pull" else push)(b, args.dir)


if __name__ == "__main__":
    main()
