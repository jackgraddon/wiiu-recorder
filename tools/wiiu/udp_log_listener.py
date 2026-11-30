#!/usr/bin/env python3
"""Append wiiu-recorder WHB UDP log lines (port 4405) to a file, each prefixed with the PC's receive time.

Accepts packets from any source port: each Wii U process re-inits WHB UDP from a new port, so `nc -ul` (which
locks onto the first sender) loses everything after the first process.

    python3 tools/wiiu/udp_log_listener.py dist/udplog.txt
"""
import socket
import sys
import time

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("0.0.0.0", 4405))
with open(sys.argv[1], "a", buffering=1, errors="replace") as f:
    while True:
        data, _ = s.recvfrom(65535)
        stamp = time.strftime("%H:%M:%S") + f".{int(time.time() * 1000) % 1000:03d}"
        for line in data.decode("utf-8", "replace").splitlines():
            if line.strip():
                f.write(f"{stamp} {line}\n")
