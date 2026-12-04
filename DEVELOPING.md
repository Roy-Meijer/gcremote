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

## Tests

- `tests/run.sh <temp dir>`: the Linux build with emulated cards, a fake Game Boy Player and fake cartridges,
  and the protocol tests (FTP, SFTP, SSH, SMB, shell, memory cards, GBA and Game Boy cartridges, clock, config).
- `gb/emutest/run.sh`: runs the Game Boy program (`gb/gbdump.asm`) in the PyBoy emulator: reads whole cartridges
  (ROM only, MBC1, 2, 3, 5) through the picture, writes saves through the keys and reads them back, and tries the
  failure cases. Needs [RGBDS](https://rgbds.gbdev.io), PyBoy and numpy.

## On a running console

- `tools/deploy.py <ip> gcremote.dol try <path>` starts a build next to the installed one; `promote` replaces it.
- In a shell: `run <file.dol>` (over FTP: `SITE RUN`) starts another program, `restart` starts gcremote again,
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
