"""Signed SMB copy with a count of the actual traffic in both directions."""
from concurrent.futures import ThreadPoolExecutor
import selectors
import socket
import subprocess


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
