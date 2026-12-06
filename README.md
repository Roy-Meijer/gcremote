# gcremote

Network access to a GameCube's SD cards, memory cards, discs and cartridges. Start it on the console, then open it in
Windows Explorer (SMB) or use any FTP, SFTP or SSH client.

![gcremote](package/hero.png)

## Install

You need a Broadband Adapter. Copy `apps/gcremote/` from the release zip to an SD card and start `default.dol` from
Swiss, the FlippyDrive menu or any other loader. The TV shows the address to connect to.

## Connect

| Protocol | Address | Login |
|----------|---------|-------|
| SMB (Windows Explorer) | `\\gamecube\gamecube` | user `gamecube`, password `gamecube` |
| FTP | `ftp://gamecube` | no password |
| SSH, SFTP and SCP | `ssh gamecube@gamecube` | no password |

`passwd` in the SSH shell sets one password for all of them. If your computer can't find `gamecube`, use the IP
address from the TV.

## Folders

| Folder | Device |
|--------|--------|
| `/disc` | the disc in the disc drive, as `<title> [<ID>].iso` (read only) |
| `/gcloader` | GC Loader |
| `/flippy` | FlippyDrive |
| `/memcard-a`, `/memcard-b` | memory card in slot A or B |
| `/sdcard-a`, `/sdcard-b` | SD card adapter (such as SD Gecko) in slot A or B |
| `/mmce-a`, `/mmce-b` | MMCE (such as MemCard PRO GC) in slot A or B; its current virtual card shows as `/memcard-a` or `/memcard-b` |
| `/sdcard-sp2`, `/mmce-sp2` | SD2SP2 or MMCE in serial port 2 |
| `/gbplayer` | a Game Boy or Game Boy Advance cartridge in the Game Boy Player (no Player disc needed) |
| `/gbalink-2` to `/gbalink-4` | a Game Boy Advance on the Game Boy Advance cable in controller port 2 to 4 |

## What you can do

- **Copy, move, rename and delete** on and between all devices. Interrupted transfers resume.
- **Rip discs:** download `/disc/<title> [<ID>].iso`, or copy it to an SD card on the console.
- **Memory card saves** are `.gci` files, as in Dolphin and Swiss. Upload a `.gci`, `.gcs` or `.sav` to restore one.
  `card.raw` is the whole card as a Dolphin image. A virtual memory card (`.raw`) on an SD card or the FlippyDrive gets a
  `<name>.raw.contents` folder that works like a real memory card.
- **Cartridges:** the folder shows the ROM and the save (`.sav`). The save is read when the cartridge goes in, so
  copying it is instant; copy a `.sav` into the folder to write it to the cartridge. The ROM is read from the cartridge
  every time you copy it.
  - Game Boy Player: put a Game Boy cartridge in after gcremote has started, when Status says `Insert cartridge`.
  - Game Boy Advance cable: switch the Game Boy Advance on with the cable in and no cartridge, then put the cartridge
    in. That carries a small risk for the save, so back it up first if it matters.
- **Backups:** before a save is replaced or deleted, a copy goes to `.gcremote/backups/` (the newest 20 of each save),
  and if you like to a PC or NAS share (`[backup] target`).
- **SSH shell** with the usual file commands (`ls`, `cp`, `mv`, `rm`, `cat`, `find`, `md5sum`, `vi`, `df`), `format`
  for SD cards (FAT32 or exFAT), `wget`, `zip`, `unzip`, `screenshot` and `update`. Type `help`, or `man <command>`.
- **Play over the network:** add `\\gamecube\gamecube\flippy\Games` (or any folder) as a game path in Dolphin, or load
  a ROM from the share in mGBA.

## On the TV

Home shows how to connect, the devices and what happens. X opens Status and then the full log, Y opens Setup, the D-pad
scrolls. START quits; if a transfer or a save write is running, gcremote waits for it (hold START for 5 seconds to quit
anyway). With a FlippyDrive, quitting restarts it as at power-on: hold X for its bootloader menu, or Left on the D-pad to
boot the disc in the drive.

## Settings

Settings are in `.gcremote/config.ini` on the card gcremote was started from, or else on the first card that has a
`.gcremote` folder. Change them in Setup (Y), with `config <section>.<key> <value>` in the shell, or in the file;
`config-example.ini` next to it explains every setting. Most take effect after a restart.

- **Video:** the analog and the digital AV port each have their own mode: Analog AV `auto` is 240p, or 288p on a PAL
  console; Digital AV is 480p. gcremote switches when something is plugged into the digital AV port or taken out.
  If the TV shows nothing, run `config screen.analog auto` over SSH.
- **Margins:** each AV port has one; raise it in Setup if the TV cuts off the edges. X on a margin row shows a test picture.
- **Updates:** gcremote looks for a new release every day and asks before installing it; `update install` in the shell
  installs it at once.

## Speeds

Measured on a PAL GameCube with a Broadband Adapter. Over the network the console is the limit, not the network:

| Protocol | Download | Upload |
|----------|----------|--------|
| FTP | 18 Mbps | 12 Mbps |
| SMB | 18 Mbps | 9 Mbps |
| SFTP and SCP | 7 Mbps | 6 Mbps |

| Device | Reading | Writing | Note |
|--------|---------|---------|------|
| FlippyDrive | 8 MiB/s | 4 MiB/s | uploads to it are slower: SMB 1.0, FTP 0.8, SFTP 0.14 MiB/s |
| SD card | 2.1 MiB/s | 2.5 MiB/s | in slot A uploads reach only 0.25 MiB/s: slot A shares its bus with the network adapter |
| Disc | 2 MiB/s | | |
| Memory card | 190 blocks/s | 2.3 blocks/s | |
| Game Boy Advance cartridge in the Game Boy Player | 136 KiB/s | 1 KiB/s | an 8 KiB EEPROM save |
| Game Boy cartridge in the Game Boy Player | 15.5 KiB/s | 0.8 KiB/s | a 32 KiB save |
| Game Boy Advance on the Game Boy Advance cable | 14 KiB/s | 0.6 KiB/s | an 8 KiB EEPROM save |

Devices measured on the console itself (`bench`, copies between devices). A cartridge is only written as a save, which is then read back and compared (in the speed). 1 KiB is 1024 bytes, 1 MiB is 1024 KiB; 1 Mbps is a million bits per second.

## Not tested on a console yet

- GC Loader and MMCE (formatting them is refused for now); the disc drive without a FlippyDrive
- Windows 11 Explorer (tested with smbclient and the Linux SMB client)
- `update` on the console, backups to a PC or NAS share
- Network adapters other than the Broadband Adapter

## Developing

Build instructions, the tests and the developer tools are in [DEVELOPING.md](DEVELOPING.md).

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).

TV font: font8x8 by Daniel Hepper (public domain), based on the IBM VGA font.

The ethernet icon in the banner is from Bootstrap Icons (https://icons.getbootstrap.com), Copyright (c) 2019-2024 The Bootstrap Authors, used under the MIT License. The icon was modified to a square frame (square corners instead of rounded ones).

Uses code from [Swiss](https://github.com/emukidid/swiss-gc) (FlippyDrive file API, GPL-2.0-or-later),
[wolfSSL](https://github.com/wolfSSL/wolfssl) and [wolfSSH](https://github.com/wolfSSL/wolfssh) (GPL-3.0),
[libsmb2](https://github.com/sahlberg/libsmb2) (LGPL-2.1).
Game Boy Advance cable protocol and save code after [FIX94's GBA Link Cable Dumper](https://github.com/FIX94/gba-link-cable-dumper) (MIT)
and libSave from SendSave by Chishm.
Root certificates from the Mozilla CA list (`tools/make_cacerts.py`).
Game Boy Player register layout from [Dolphin](https://github.com/dolphin-emu/dolphin), the multiboot protocol from [GBATEK](https://problemkaputt.de/gbatek.htm).
