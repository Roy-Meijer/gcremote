# Developing gcremote

## Build

Needs [devkitPPC](https://devkitpro.org) with [libogc2](https://github.com/extremscorner/libogc2), and devkitARM for the program sent to the GBA.

```
git clone --recursive https://github.com/Roy-Meijer/gcremote
cd gcremote
make
```

`tests/run.sh <temp dir>` builds a Linux version with emulated cards and runs the protocol tests
(needs gcc, python3, the OpenSSH client, sshpass and smbclient).
`tools/deploy.py` installs a new build on a running console over FTP and only replaces the
working copy once the new build answers.

The default config.ini is one file, `package/config-example.ini`: the Makefile builds it into the program (and into the release zip), `tests/run.sh` does the same for the host build.

A release is tagged `v<VERSION>` (the `VERSION` in `source/main.c`) and carries the two files `make dist` makes:
`gcremote-<VERSION>.zip` and `gcremote.dol` (the one `update` downloads).

## Device names

`source/devnames.h` is the single place with the device folder names (`disc`, `gcloader`, `flippy`, `memcard-a`, `sdcard-a`, ...),
their labels and the order they are listed in (TV screen, status, `cards`, `df`, the root folder over FTP/SFTP/SMB/SSH).
main.c, shell_impl.h, gba_impl.h, memcard_impl.h and `tests/test_tvscreen.c` include it; the Python tests read it through
`tests/devnames.py` (it parses the header, nothing is copied). There are no aliases: only the names in the header work in paths.
The GBA is one device that is listed last, in the place of `gbplayer`: its folder is `gbplayer` (Game Boy Player) or `gbalink-2` to `gbalink-4` (`DEVN_GBALINK_FMT`, one per controller port; only the port that has a GBA shows, and `gbalink-N` is shown everywhere the other folders are: the TV Devices row and status page, `cards`, `df`, the root of FTP/SFTP/SMB/SSH).
The array `devices[]` in main.c keeps its fixed indexes (some are used by number, see the comment there); the displayed order is
`dev_order[]`, built from `DEVN_ORDER`. A rename or a new device must be changed by hand in what cannot include the header:
`README.md` (the folder table and the examples), `package/config-example.ini` (comments), `local/TODO.md`, and
`tests/golden/tv-*.txt` (run `UPDATE_GOLDEN=1 tests/check_tvscreen.sh <dir>` and read the diff). Also the internal SD mount names
in `devices[]` ("sda", ...) and the host test directories named after them (`sda:`, `mcb.present`, ...) are not folder names and stay.

## Tests

- `tests/run.sh <temp dir>`: the Linux build with emulated cards, a fake Game Boy Player and fake cartridges,
  and the protocol tests (FTP, SFTP, SSH, SMB, shell, memory cards, GBA and Game Boy cartridges, clock, config).
- `gb/emutest/run.sh`: runs the Game Boy program (`gb/gbdump.asm`) in the PyBoy emulator: reads whole cartridges
  (ROM only, MBC1, 2, 3, 5) through the picture, writes saves through the keys and reads them back, and tries the
  failure cases. Needs [RGBDS](https://rgbds.gbdev.io), PyBoy and numpy.

## On a running console

- `tools/deploy.py <ip> gcremote.dol try <path>` starts a build next to the installed one; `promote` replaces it.
- In a shell: `run <file.dol>` (over FTP: `SITE RUN`) starts another program, `restart` starts gcremote again (these, `stop`, `reboot` and the FTP `SITE EXIT`, `REBOOT`, `RESTART`, `RUN` are refused while a transfer or a save write runs; add `force`, in FTP `FORCE`; `update install` and the SSH login answer y are refused the same way, `update install force` goes ahead; only a transfer that moved data in the last 30 seconds counts),
  `screenshot` (`SITE SCREENSHOT`) saves the TV picture as a PNG, `log` shows the console log, `gbp` shows the Game Boy Player registers.

## Game Boy Player

The Player's GBA is reached through registers on the Hi-Speed Port, written with 32-byte ARAM DMAs (`source/gbplink.c`,
layout after Dolphin and the Player disc). A GBA cartridge is handled by a small GBA program sent over the Player's
serial port (`gba/sio.c`). A Game Boy cartridge cannot be reached that way: the Player's serial port is cut off as soon
as one is in the slot. So the GBA switches to Game Boy Color mode with the slot empty and runs `gb/gbdump.asm`
(`gb/build.sh` makes the 2 KB blob with RGBDS). Once a cartridge is put in, that program shows its save and then its ROM,
block by block, as a picture (2 bits per pixel, a CRC-32 per 2 KB block), which `source/gbdecode.c` reads from the
Player's video register. A save is written the other way through the keys: the key register is a 4-bit data nibble plus a
clock, and each byte goes straight into the cartridge's RAM (`write_mode` in `gbdump.asm`, `gbpl_gb_save_write` in
`gbplink.c`). A write is only accepted after the whole save has been read back through the picture and compared.
