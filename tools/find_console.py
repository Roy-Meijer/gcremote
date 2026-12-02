#!/usr/bin/env python3
"""Find a console running gcremote on the local network.

usage: find_console.py <subnet, e.g. 192.168.0> [seconds to keep looking, default 600]
"""
import socket, sys, time
from concurrent.futures import ThreadPoolExecutor

if len(sys.argv) < 2:
    sys.exit(__doc__)
NET = sys.argv[1].rstrip(".") + "."
deadline = time.time() + (float(sys.argv[2]) if len(sys.argv) > 2 else 600)


def probe(i):
    ip = NET + str(i)
    try:
        s = socket.create_connection((ip, 21), timeout=1.5)
    except OSError:
        return None
    try:
        s.settimeout(4)
        banner = s.recv(200)
        if b"gcremote" in banner:
            s.sendall(b"QUIT\r\n")
            return ip, banner.decode(errors="replace").strip()
    except OSError:
        pass
    finally:
        s.close()
    return None


while time.time() < deadline:
    with ThreadPoolExecutor(64) as ex:
        hits = [h for h in ex.map(probe, range(1, 255)) if h]
    for ip, banner in hits:
        print(ip, banner)
    if hits:
        sys.exit(0)
    time.sleep(10)
sys.exit("not found")
