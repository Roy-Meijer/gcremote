#!/usr/bin/env python3
"""Play games that are on the GameCube's cards in Dolphin or mGBA on this PC.

The console is mounted with rclone (SMB) with a cache on disk: whatever the emulator reads is
kept, and the whole file is read in the background, so it soon plays from the cache. Next time
it plays from the cache straight away (it is used as long as the file on the console is unchanged).
Saves the emulator writes next to the game (mGBA's .sav) go back to the console.

  gcplay.py play <console> <path on the console> [--emulator "command {file}"]
  gcplay.py mount <console> <mount point>        mount only, until Ctrl-C

  <console>: IP address or name (gamecube). Path like /flippy/Games/Zelda.iso or /sdb/GBA/Game.gba.
Options: --password (default: gamecube), --cache <dir> (default: ~/.cache/gcremote), --no-prefetch.
Needs rclone (Windows: plus WinFsp) and the emulator.
"""
import argparse, os, shutil, subprocess, sys, tempfile, threading, time

EMULATORS = {
    (".iso", ".gcm", ".ciso", ".gcz", ".rvz", ".wia", ".tgc", ".dol"): (["dolphin-emu", "Dolphin", "Dolphin.exe"], ["-e", "{file}"]),
    (".gba", ".gb", ".gbc", ".agb", ".cgb"): (["mgba-qt", "mgba", "mGBA", "mGBA.exe"], ["{file}"]),
}


def find_emulator(game):
    for exts, (names, args) in EMULATORS.items():
        if game.lower().endswith(exts):
            for n in names:
                exe = shutil.which(n) or shutil.which(n, path="/usr/games")
                if exe:
                    return [exe] + args
    return None


def rclone_remote(console, password):
    obscured = subprocess.run(["rclone", "obscure", password], capture_output=True, text=True, check=True).stdout.strip()
    return ":smb,host=%s,user=gc,pass=%s:gc" % (console, obscured)


def mount(console, password, mountpoint, cache):
    os.makedirs(cache, exist_ok=True)
    args = ["rclone", "mount", rclone_remote(console, password), mountpoint,
            "--vfs-cache-mode", "full", "--vfs-cache-max-age", "8760h", "--vfs-cache-max-size", "100G",
            "--vfs-read-ahead", "64M", "--vfs-write-back", "2s", "--dir-cache-time", "10s",
            "--cache-dir", cache, "--no-checksum"]
    p = subprocess.Popen(args)
    for _ in range(100):
        if p.poll() is not None:
            sys.exit("rclone mount failed (exit %d)" % p.returncode)
        try:
            if os.listdir(mountpoint):
                return p
        except OSError:
            pass
        time.sleep(0.2)
    p.terminate()
    sys.exit("the console's share did not show up at " + mountpoint)


def unmount(p, mountpoint):
    if os.name != "nt":
        subprocess.run(["fusermount3" if shutil.which("fusermount3") else "fusermount", "-u", mountpoint], capture_output=True)
    p.terminate()
    try:
        p.wait(20)
    except subprocess.TimeoutExpired:
        p.kill()


def prefetch(path, stop, report):
    """reads the whole file once, so all of it ends up in the cache"""
    t0, done, size = time.time(), 0, os.path.getsize(path)
    with open(path, "rb") as f:
        while not stop.is_set():
            b = f.read(1 << 20)
            if not b:
                break
            done += len(b)
    if report and not stop.is_set():
        print("gcplay: %s is now completely in the cache (%.0f MB in %.0f s)" % (os.path.basename(path), size / 1e6, time.time() - t0))


def main():
    ap = argparse.ArgumentParser(usage=__doc__)
    ap.add_argument("cmd", choices=["play", "mount"])
    ap.add_argument("console")
    ap.add_argument("path")
    ap.add_argument("--emulator")
    ap.add_argument("--password", default="gamecube")
    ap.add_argument("--cache", default=os.path.join(os.path.expanduser("~"), ".cache", "gcremote"))
    ap.add_argument("--no-prefetch", action="store_true")
    a = ap.parse_args()
    if not shutil.which("rclone"):
        sys.exit("rclone is needed: https://rclone.org/downloads/")

    if a.cmd == "mount":
        p = mount(a.console, a.password, a.path, a.cache)
        print("mounted at", a.path, "(Ctrl-C to stop)")
        try:
            p.wait()
        except KeyboardInterrupt:
            unmount(p, a.path)
        return

    mnt = tempfile.mkdtemp(prefix="gcplay-") if os.name != "nt" else "G:"
    p = mount(a.console, a.password, mnt, a.cache)
    game = os.path.join(mnt, a.path.lstrip("/").replace("/", os.sep))
    stop = threading.Event()
    try:
        if not os.path.isfile(game):
            sys.exit("not on the console: " + a.path)
        cmd = a.emulator.split() if a.emulator else find_emulator(game)
        if not cmd:
            sys.exit("no emulator found for this file: install Dolphin or mGBA, or use --emulator \"command {file}\"")
        if not a.no_prefetch:
            threading.Thread(target=prefetch, args=(game, stop, True), daemon=True).start()
        subprocess.run([c.replace("{file}", game) for c in cmd])
    finally:
        stop.set()
        time.sleep(3)                       # let saves written at the end reach the console
        unmount(p, mnt)
        if os.name != "nt":
            os.rmdir(mnt)


if __name__ == "__main__":
    main()
