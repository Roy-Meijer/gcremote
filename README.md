# gcremote

Network access to a GameCube's SD cards, memory cards, discs and cartridges. Start it on the console, then open it in
Windows Explorer (SMB) or use any FTP, SFTP or SSH client.

New to this? Read the [user manual](docs/MANUAL.md).

![gcremote](package/hero.png)

## Install

With a Broadband Adapter connected, copy `apps/gcremote/` from the release zip to an SD card and start
`default.dol` from a loader such as Swiss.

## Connect

| Protocol | Address | Login |
|----------|---------|-------|
| SMB (Windows Explorer) | `\\gamecube\gamecube` | user `gamecube`, password `gamecube` |
| FTP | `ftp://gamecube` | no password |
| SSH, SFTP and SCP | `ssh gamecube@gamecube` | no password |

If `gamecube` doesn't work, use the IP address on the TV. `passwd` in the SSH shell sets one password for all protocols.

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
| `/gbalink-2` to `/gbalink-4` | a Game Boy Advance connected by a GameCube Game Boy Advance Link Cable in controller port 2, 3 or 4 |

## What you can do

- **File transfers:** Copy files over the network, or use `cp` in the SSH shell to copy between GameCube devices.
- **Rip discs:** Download an ISO from `/disc`, or copy it to an SD card. Copied to the FlippyDrive, it goes through an SD card by itself (the disc is read there in one go, then moved).
- **Memory cards:** Copy `.gci` saves in or out, or download `card.raw` for the whole card. Supported card images
  show their saves in `<name>.raw.contents`.
- **Game Boy cartridges:** Copy the ROM or `.sav` from the cartridge folder. Copy a compatible `.sav` back to restore it.
  - **Game Boy Player:** Insert the cartridge when Status says `Insert cartridge`.
  - **Game Boy Advance Link Cable:** Back up your save first. With the cable connected, turn on the handheld with
    the slot empty, then insert the cartridge.
  - Leave the cartridge in until the save finishes writing.
  - With ROM caching on (the default) a cartridge is read onto the card in the background as soon as it is in, so
    a copy later comes from the card. A copy started meanwhile follows the same read.
- **Backups:** By default, gcremote keeps the last 20 backups per save in `.gcremote/backups/`.
- **SSH shell:** Run `help` for commands or `man <command>` for details.

## On the TV

- **X** opens Status; press it again for the full log. **Y** opens Setup. Navigate with the **D-pad**.
- **START** quits after active transfers and save writes finish. **B** cancels quitting.

![Home at 480p showing connection details, devices and recent activity.](docs/screenshots/home.png)

<details>
<summary>Setup and cartridge status screenshots</summary>

![Setup at 480p showing network, backup and display settings.](docs/screenshots/setup.png)

![Status at 480p showing the Game Boy Player reading a cartridge ROM during an FTP copy.](docs/screenshots/status-game-boy.png)

</details>

## Settings

Use Setup (**Y**) or edit `.gcremote/config.ini`. See [config-example.ini](package/config-example.ini) for options.
Most changes take effect after a restart.

## Speeds

Network speeds measured on a PAL GameCube with a Broadband Adapter, from a wired Linux PC on the same network
(24 MiB files, every transfer checked with md5, 10 December 2026):

| Protocol | Download from SD card | Upload to SD card | Download from FlippyDrive | Upload to FlippyDrive |
|----------|----------|--------|----------|--------|
| FTP | 1.83 MiB/s | 1.28 MiB/s | 2.16 MiB/s | 0.87 MiB/s |
| SMB | 1.76 MiB/s | 1.11 MiB/s | 2.08 MiB/s | 0.73 MiB/s |
| SFTP | 1.12 MiB/s | 0.70 MiB/s | 1.24 MiB/s | 0.72 MiB/s |
| SCP | 1.16 MiB/s | 0.82 MiB/s | 1.29 MiB/s | 1.03 MiB/s |

The SD card is the one in the SD2SP2. A whole disc downloads over FTP at 2.1 MiB/s. Copied to the FlippyDrive on the
console (SMB from Explorer, or FTP `SITE CPFR`/`CPTO`) a 1.4 GiB disc takes about 40 minutes: about 14 to read it to
an SD card, the rest to write it to the FlippyDrive. Over Wi-Fi a PC gets less, mostly for uploads.

The FlippyDrive hardware can return a wrong byte now and then (about once per 3 GiB); the server re-reads such bytes, but large downloads are best checked with md5.

| Device | Reading | Writing |
|--------|---------|---------|
| FlippyDrive | 8 MiB/s | 4 MiB/s |
| SD card\* | 2.1 MiB/s | 2.5 MiB/s |
| Disc | 2 MiB/s | Read-only |
| Memory card | 190 blocks/s | 2.3 blocks/s |
| Game Boy Advance cartridge in the Game Boy Player | 136 KiB/s | 1 KiB/s |
| Game Boy cartridge in the Game Boy Player | 15.5 KiB/s | 0.8 KiB/s |
| Game Boy Advance on the GameCube Game Boy Advance Link Cable | 14 KiB/s | 0.6 KiB/s |

\* Uploads to an SD card in slot A reached 0.25 MiB/s in these tests. Slot A shares its bus with the Broadband Adapter.

Device speeds were measured on the console. Cartridge write speeds include save verification.

## Not tested on a console yet

- GC Loader and MMCE
- The disc drive without a FlippyDrive, and starting gcremote from a burned GameCube disc (miniDVD)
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
