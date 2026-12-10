#!/usr/bin/env python3
"""Serial port to TCP relay, for a board that is connected to a different computer.

On the computer with the board:
    python3 relay.py <serial port> [tcp port, default 5556]
On the computer with the credential files:
    ssh -N -L 15556:127.0.0.1:5556 user@host
    chat.py --port socket://127.0.0.1:15556 ...

The relay listens on 127.0.0.1 only, so the SSH tunnel is the only way in. It copies bytes
and looks at nothing: the Wi-Fi credentials and the API key go through it to the board and
are not stored on this computer. One client at a time.

The serial port is opened one time, in a sequence that does not reset the board, and stays
open between clients. If the port goes away (the board was flashed), the relay closes the
client and opens the port again; that can reset the board one time. What the board sends
while no client is connected is read and dropped.

Limit: each user of the computer with the board can connect to 127.0.0.1. Use the relay only
on a computer where you trust the other users.

Needs pyserial.
"""
import select
import socket
import sys
import time

import serial


def open_serial(path):
    while True:
        s = serial.Serial()
        try:
            s.port = path
            s.baudrate = 115200
            s.timeout = 0
            s.write_timeout = 2         # a board that does not read must not stop the relay
            # Same sequence as chat.py: the kernel raises DTR and RTS on open, and the board
            # resets on "RTS on, DTR off". So drop RTS first and DTR second.
            s.dtr = True
            s.rts = False
            s.open()
            s.dtr = False
            return s
        except (serial.SerialException, OSError):
            close(s)
            time.sleep(0.5)


def close(x):
    try:
        x.close()
    except (serial.SerialException, OSError):
        pass


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    path = sys.argv[1]
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 5556
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(1)
    ser = open_serial(path)
    cli = None
    print("READY %s -> 127.0.0.1:%d" % (path, port), flush=True)
    while True:
        try:
            r, _, _ = select.select([cli or srv, ser], [], [], 1.0)
        except (OSError, ValueError):
            # One of the two is not usable. Find out which one, and do not loop on it.
            try:
                select.select([ser], [], [], 0)
            except (OSError, ValueError):
                close(ser)
                ser = open_serial(path)
            if cli:
                close(cli)
                cli = None
            continue
        if srv in r:
            cli, _ = srv.accept()
            cli.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            cli.settimeout(5)               # a client that does not read is closed, and does not stop the relay
        if cli and cli in r:
            try:
                d = cli.recv(4096)
            except OSError:
                d = b""
            if not d:
                close(cli)
                cli = None
            else:
                try:
                    ser.write(d)
                except serial.SerialTimeoutException:
                    pass                    # the board did not take the bytes: they are lost
                except (serial.SerialException, OSError):
                    close(ser)
                    ser = open_serial(path)
                    close(cli)              # the client must know that the board was away
                    cli = None
        if ser in r:
            try:
                d = ser.read(4096)
            except (serial.SerialException, OSError):
                close(ser)
                ser = open_serial(path)
                if cli:
                    close(cli)
                    cli = None
                continue
            if d and cli:                   # with no client, the output is dropped
                try:
                    cli.sendall(d)
                except OSError:
                    close(cli)
                    cli = None


if __name__ == "__main__":
    main()
