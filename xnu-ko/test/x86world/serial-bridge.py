#!/usr/bin/env python3
# SPDX-License-Identifier: APSL-2.0
"""Bridge the terminal to a QEMU serial port on a unix socket (run-vm.sh INTERACTIVE=1).

Usage: serial-bridge.py SOCKET

Listens on SOCKET, which QEMU connects to as its serial port, puts the terminal in raw mode and copies bytes both ways.
Ctrl-] leaves, and so does the guest's end of the socket; the terminal is restored either way. Exit status 0 on either,
1 when the terminal or the socket fails.
"""
import os
import select
import socket
import sys
import termios
import tty

LEAVE = b"\x1d"  # Ctrl-]


def main(path):
    if os.path.exists(path):
        os.unlink(path)
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(path)
    srv.listen(1)
    fd_in, fd_out = sys.stdin.fileno(), sys.stdout.fileno()
    conn, _ = srv.accept()
    saved = termios.tcgetattr(fd_in) if os.isatty(fd_in) else None
    try:
        if saved:
            tty.setraw(fd_in)
        while True:
            ready, _, _ = select.select([fd_in, conn], [], [])
            if conn in ready:
                data = conn.recv(4096)
                if not data:
                    return 0  # the guest's end closed
                os.write(fd_out, data)
            if fd_in in ready:
                data = os.read(fd_in, 4096)
                if not data:
                    return 0  # the terminal's input ended
                if LEAVE in data:
                    data = data[: data.index(LEAVE)]
                    if data:
                        conn.sendall(data)
                    return 0
                conn.sendall(data)
    finally:
        if saved:
            termios.tcsetattr(fd_in, termios.TCSADRAIN, saved)
        conn.close()
        srv.close()
        os.unlink(path)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1]))
