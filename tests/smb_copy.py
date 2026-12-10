"""Signed SMB copy with a count of the actual traffic in both directions."""
from concurrent.futures import ThreadPoolExecutor
import selectors
import socket
import subprocess
import time


def signed_copy(port, source, target):
    received = [0, 0]

    def relay(listener):
        with listener.accept()[0] as client, socket.create_connection(("127.0.0.1", port), timeout=5) as server:
            with selectors.DefaultSelector() as ready:
                ready.register(client, selectors.EVENT_READ, (server, 0))
                ready.register(server, selectors.EVENT_READ, (client, 1))
                while True:
                    events = ready.select(timeout=10)
                    if not events:
                        raise TimeoutError("SMB test connection stalled")
                    for key, _ in events:
                        destination, direction = key.data
                        data = key.fileobj.recv(65536)
                        if not data:
                            return
                        received[direction] += len(data)
                        destination.sendall(data)

    with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as pool:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        proxy = pool.submit(relay, listener)
        result = subprocess.run(["smbclient", "-p", str(listener.getsockname()[1]), "//127.0.0.1/gamecube",
                                 "-U", "gc%gamecube", "-m", "SMB3", "--client-protection=sign",
                                 "-c", f'scopy "{source}" "{target}"'], capture_output=True, timeout=20)
        proxy.result()
    return result, received


def smb2_headers(stream):
    """The SMB2 headers in a server-to-client byte stream (4-byte length, then one or more compounded messages):
    a list of dicts with command, status, flags, message id and async id."""
    out, pos = [], 0
    while pos + 4 <= len(stream):
        n = int.from_bytes(stream[pos + 1:pos + 4], "big")
        frame, pos = stream[pos + 4:pos + 4 + n], pos + 4 + n
        off = 0
        while off + 64 <= len(frame) and frame[off:off + 4] == b"\xfeSMB":
            h = frame[off:off + 64]
            flags = int.from_bytes(h[16:20], "little")
            out.append({"command": int.from_bytes(h[12:14], "little"), "status": int.from_bytes(h[8:12], "little"),
                        "flags": flags, "mid": int.from_bytes(h[24:32], "little"),
                        "async": int.from_bytes(h[32:40], "little") if flags & 2 else None})
            nxt = int.from_bytes(h[20:24], "little")
            if not nxt: break
            off += nxt
    return out


def watched_smbclient(port, cmds, extra=(), timeout=60):
    """smbclient through a relay that keeps what the server sent: (result, the server's SMB2 headers)."""
    sent = bytearray()

    def relay(listener):
        with listener.accept()[0] as client, socket.create_connection(("127.0.0.1", port), timeout=5) as server:
            with selectors.DefaultSelector() as ready:
                ready.register(client, selectors.EVENT_READ, (server, 0))
                ready.register(server, selectors.EVENT_READ, (client, 1))
                while True:
                    events = ready.select(timeout=timeout)
                    if not events:
                        raise TimeoutError("SMB test connection stalled")
                    for key, _ in events:
                        destination, direction = key.data
                        try: data = key.fileobj.recv(65536)
                        except OSError: return
                        if not data:
                            return
                        if direction: sent.extend(data)
                        try: destination.sendall(data)
                        except OSError: return

    with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as pool:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        proxy = pool.submit(relay, listener)
        result = subprocess.run(["smbclient", "-p", str(listener.getsockname()[1]), "//127.0.0.1/gamecube",
                                 "-U", "gc%gamecube", "-m", "SMB3", "--client-protection=sign", "-c", cmds] + list(extra),
                                capture_output=True, timeout=timeout + 30)
        proxy.result()
    return result, smb2_headers(bytes(sent))


def timed_copy(port, source, target, stall=60):
    """smbclient scopy through a relay that notes when each SMB2 message from the server arrived:
    (result, [(seconds since the start, header dict)])"""
    t0 = time.monotonic()
    got, timed = bytearray(), []

    def take():
        pos = 0
        while pos + 4 <= len(got):
            n = int.from_bytes(got[pos + 1:pos + 4], "big")
            if pos + 4 + n > len(got): break
            pos += 4 + n
        if pos:
            now = time.monotonic() - t0
            timed.extend((now, h) for h in smb2_headers(bytes(got[:pos])))
            del got[:pos]

    def relay(listener):
        with listener.accept()[0] as client, socket.create_connection(("127.0.0.1", port), timeout=5) as server:
            with selectors.DefaultSelector() as ready:
                ready.register(client, selectors.EVENT_READ, (server, 0))
                ready.register(server, selectors.EVENT_READ, (client, 1))
                while True:
                    events = ready.select(timeout=stall)
                    if not events:
                        raise TimeoutError("SMB test connection stalled")
                    for key, _ in events:
                        destination, direction = key.data
                        try: data = key.fileobj.recv(65536)
                        except OSError: return
                        if not data:
                            return
                        if direction:
                            got.extend(data)
                            take()
                        try: destination.sendall(data)
                        except OSError: return

    with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as pool:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        proxy = pool.submit(relay, listener)
        result = subprocess.run(["smbclient", "-p", str(listener.getsockname()[1]), "//127.0.0.1/gamecube",
                                 "-U", "gc%gamecube", "-m", "SMB3", "--client-protection=sign",
                                 "-c", f'scopy "{source}" "{target}"'], capture_output=True, timeout=stall + 30)
        proxy.result()
    return result, timed
