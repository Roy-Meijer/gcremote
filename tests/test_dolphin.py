#!/usr/bin/env python3
"""Exercise Dolphin-style GCI reads, overwrite opens and archive renames over signed SMB."""
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time

import devnames as D
from smb_copy import signed_copy

BIN, PARENT = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
PORT = int(os.environ.get("FTP_PORT", "2121")) + 3


def smb(run, *cmds):
    p = subprocess.run(
        ["smbclient", "-p", str(PORT), "//127.0.0.1/gamecube", "-m", "SMB3",
         "-U", "gc%gamecube", "--client-protection=sign", "-c", "; ".join(cmds)],
        cwd=run, capture_output=True, timeout=20,
    )
    return (p.stdout + p.stderr).decode(errors="replace")


def gci(name, seed):
    hdr = bytearray(64)
    hdr[:6] = b"GMSP01"
    hdr[8:8 + len(name)] = name
    struct.pack_into(">IIHHBBHHHI", hdr, 0x28, 1, 0x40, 0x5555, 0xAAAA, 0x04, 0, 5, 1, 0xFFFF, 0x20)
    return hdr + bytes((seed + i * 3) & 0xFF for i in range(8192))


def exercise():
    with tempfile.TemporaryDirectory(prefix="dolphin.", dir=PARENT) as tmp:
        run = Path(tmp)
        state = run / "flippyroot" / ".gcremote"
        state.mkdir(parents=True)
        (state / "config.ini").write_text("[memcard]\ndolphin_gci = on\n[update]\nmode = off\n")
        sd = run / "sda:"
        sd.mkdir()
        (run / "mcb.present").touch()
        with (run / "server.log").open("w+") as log:
            with subprocess.Popen(
                [BIN], cwd=run, stdout=log, stderr=subprocess.STDOUT,
                env=dict(os.environ, TZ="UTC", LSAN_OPTIONS="suppressions=" + str(BIN.parent / "lsan.supp")),
            ) as proc:
                try:
                    for _ in range(100):
                        if proc.poll() is not None:
                            raise AssertionError("server exited before SMB was ready")
                        try:
                            socket.create_connection(("127.0.0.1", PORT), timeout=0.1).close()
                            break
                        except OSError:
                            time.sleep(0.1)
                    else:
                        raise AssertionError("SMB did not start")
                    test_cards(run, sd, state)
                finally:
                    if proc.poll() is None:
                        proc.terminate()
                        try:
                            proc.wait(timeout=10)
                        except subprocess.TimeoutExpired:
                            proc.kill()
                            proc.wait()
                    log.seek(0)
                    text = log.read()
                    if sys.exc_info()[0] is not None:
                        print(text[-6000:])
                    assert proc.returncode == 0 and "Sanitizer" not in text and "runtime error" not in text, text[-4000:]


def test_cards(run, sd, state):
    save = "01-GMSP-Dolphin.gci"
    original, updated = gci(b"Dolphin", 1), gci(b"Dolphin", 2)
    for file, data in (("new.gci", original), ("updated.gci", updated),
                       ("wrong.gci", gci(b"Another", 3)), ("broken.gci", updated[:-1])):
        (run / file).write_bytes(data)
    physical = D.MEMCARD_B
    image = D.SDCARD_A + r"\Dolphin.raw.contents"
    raw = sd / "Dolphin.raw"
    out = smb(run, f"get {physical}\\card.raw {raw}")
    assert raw.is_file(), out
    (sd / "new.gci").write_bytes(original)
    for card, exported in ((physical, "physical.gci"), (image, "image.gci")):
        eur, usa = card + r"\EUR", card + r"\USA"
        target = eur + "\\" + save
        out = smb(run, f"ls {card}\\*")
        assert all(f" {region} " in out for region in ("USA", "EUR", "JAP", "DEV")), out
        p, traffic = signed_copy(PORT, D.SDCARD_A + r"\new.gci", target)
        assert p.returncode == 0 and all(0 < n < 8192 for n in traffic), (p.stdout, p.stderr, traffic)
        out = smb(run, f"ls {eur}\\*", f"get {usa}\\{save} back.gci")
        assert save in out and "card.raw" not in out and (run / "back.gci").read_bytes()[64:] == original[64:], out
        out = smb(run, f"get {eur}\\card.raw hidden.raw", f"mkdir {eur}\\nested", f"mkdir {eur}\\USA")
        assert not (run / "hidden.raw").exists() and out.count("NT_STATUS_") == 3, out
        out = smb(run, f"put updated.gci {target}", f"get {card}\\{save} back.gci")
        p, traffic = signed_copy(PORT, usa + "\\" + save, D.SDCARD_A + "\\" + exported)
        assert p.returncode == 0 and all(0 < n < 8192 for n in traffic), (p.stdout, p.stderr, traffic)
        assert (sd / exported).read_bytes()[64:] == updated[64:]
        assert (run / "back.gci").read_bytes()[64:] == updated[64:], out
        for invalid in ("broken.gci", "wrong.gci"):
            out = smb(run, f"put {invalid} {target}", f"get {target} back.gci")
            assert "NT_STATUS_" in out and (run / "back.gci").read_bytes()[64:] == updated[64:], out
        out = smb(run, f"rename {target} {target}.renamed", f"get {target} back.gci")
        assert "NT_STATUS_ACCESS_DENIED" in out and (run / "back.gci").read_bytes()[64:] == updated[64:], out
        before = set((state / "backups").rglob("*.gci"))
        out = smb(run, f"rename {target} {target}.deleted", f"get {target} absent.gci")
        backups = set((state / "backups").rglob("*.gci")) - before
        assert not (run / "absent.gci").exists() and "OBJECT_NAME_NOT_FOUND" in out, out
        assert any(b.read_bytes()[64:] == updated[64:] for b in backups), (out, backups)
    out = smb(run, f"put new.gci {physical}\\EUR\\{save}")
    assert "NT_STATUS_" not in out, out
    (state / "backups").rename(state / "test-backups")
    (state / "backups").touch()
    target = physical + "\\EUR\\" + save
    out = smb(run, f"rename {target} {target}.deleted", f"get {target} back.gci")
    assert "NT_STATUS_ACCESS_DENIED" in out and (run / "back.gci").read_bytes()[64:] == original[64:], out


exercise()
print("Dolphin GCI folders: signed SMB lifecycle and backup protection passed")
