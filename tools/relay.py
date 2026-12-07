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
open between clients. If the port goes away (the board was flashed), the relay opens it again;
that can reset the board one time.

Needs pyserial.
"""
import select
import socket
import sys
import time

import serial


def open_serial(path):
    while True:
        try:
            s = serial.Serial()
            s.port = path
            s.baudrate = 115200
            s.timeout = 0
            # Same sequence as chat.py: the kernel raises DTR and RTS on open, and the board
            # resets on "RTS on, DTR off". So drop RTS first and DTR second.
            s.dtr = True
            s.rts = False
            s.open()
            s.dtr = False
            return s
        except (serial.SerialException, OSError):
            time.sleep(0.5)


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
    print("READY %s -> 127.0.0.1:%d" % (path, port), flush=True)
    while True:
        cli, _ = srv.accept()
        cli.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        try:
            ser.reset_input_buffer()        # output that nobody read is not for the next client
        except (serial.SerialException, OSError):
            ser = open_serial(path)
        while True:
            try:
                r, _, _ = select.select([cli, ser], [], [], 1.0)
            except (OSError, ValueError):
                r = [ser]                   # the serial port is gone: the read below finds out
            if cli in r:
                try:
                    d = cli.recv(4096)
                except OSError:
                    d = b""
                if not d:
                    break
                try:
                    ser.write(d)
                except (serial.SerialException, OSError):
                    ser.close()
                    ser = open_serial(path)
            if ser in r:
                try:
                    d = ser.read(4096)
                except (serial.SerialException, OSError):
                    ser.close()
                    ser = open_serial(path)
                    continue
                if d:
                    try:
                        cli.sendall(d)
                    except OSError:
                        break
        cli.close()


if __name__ == "__main__":
    main()
