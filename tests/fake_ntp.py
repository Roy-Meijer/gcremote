#!/usr/bin/env python3
"""Tiny NTP server for tests: answers with the UTC time stored in <file> (seconds since 1970)."""
import socket, struct, sys
port, timefile = int(sys.argv[1]), sys.argv[2]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("127.0.0.1", port))
while True:
    q, addr = s.recvfrom(512)
    if len(q) < 48:
        continue
    t = int(open(timefile).read().strip())
    r = bytearray(48)
    r[0] = 0x24                                    # version 4, server
    r[1] = 2
    struct.pack_into(">II", r, 40, t + 2208988800, 0)
    s.sendto(bytes(r), addr)
