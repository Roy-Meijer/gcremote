# gcremote

Network access to a GameCube's SD cards, memory cards, discs and cartridges. Start it on the console, then open it in
Windows Explorer (SMB) or use any FTP, SFTP or SSH client.

You can find the [user manual here](docs/MANUAL.md).

![gcremote](package/hero.png)

## Install

With an ethernet adapter connected, copy `apps/gcremote/` from the release zip to an SD card and start
`default.dol` from a loader such as Swiss.

## Connect

| Protocol | Address | Login |
|----------|---------|-------|
| SMB (Windows Explorer) | `\\gamecube\gamecube` | user `gamecube`, password `gamecube` |
| FTP | `ftp://gamecube` | no password |
| SSH, SFTP and SCP | `ssh gamecube@gamecube` | no password |

If the host name `gamecube` doesn't work, use the IP address on the TV. `passwd` in the SSH shell sets one password for all protocols.

## Folders

| Folder | Device |
|--------|--------|
| `/disc` | the game disc in the disc drive, as `<title> [<ID>].iso` (read only) |
| `/gcloader` | GC Loader |
| `/flippy` | FlippyDrive |
| `/memcard-a`, `/memcard-b` | memory card in slot A or B |
| `/sdcard-a`, `/sdcard-b` | SD card adapter (such as SD Gecko) in slot A or B |
| `/mmce-a`, `/mmce-b` | MMCE (such as MemCard PRO GC) in slot A or B; its current virtual card shows as `/memcard-a` or `/memcard-b` |
| `/sdcard-sp2`, `/mmce-sp2` | SD2SP2 or MMCE in serial port 2 |
| `/gbplayer` | a Game Boy or Game Boy Advance cartridge in the Game Boy Player (no disc needed) |
| `/gbalink-2` to `/gbalink-4` | a Game Boy Advance connected by a GameCube Game Boy Advance Link Cable in controller port 2, 3 or 4 |

## What you can do

- **File transfers:** Copy files over the network with SMB (Windows network share) or FTP, or use `cp` in the SSH shell to copy between GameCube devices
- **Rip discs:** Copy an ISO from `/disc`, or copy it to an SD card
- **Memory cards:** Copy individual save files using the `.gci` file, or the whole memory card using `card.raw`. Emulated memory cards
  show the same structure in a folder called `<name>.raw.contents`
- **Game Boy cartridges:** Copy a ROM or save file from the cartridge. Copy a compatible save file back to write it to the cartridge
  - **Game Boy Player:** Insert the cartridge when the Status shows `Insert cartridge`, then a `/gbplayer` folder will appear. This supports Game Boy, Game Boy Color and Game Boy Advance games
  - **Game Boy Advance Link Cable:** With the cable connected, turn on the handheld with the slot empty, then when the Game Boy Advance screen says so, insert a Game Boy Advance cartridge. Then a `/gbalink-X` folder will be created. This only supports Game Boy Advance games
  - With the setting ROM caching on (default) a cartridge is read onto your SD card in the background as soon as it is inserted, so
    a copy later comes from the SD card
- **Backups:** With the setting Auto backup saves on (default), save file backups be created automatically on your SD card before writing it to the Memory Card or Game Boy cartridge, making sure you can always recover your old save files. By default, the last 20 save files are backed up
- **SSH shell:** Connect with your favourite SSH client and run `help` to see all commands


## On the TV
- **X** opens Status. Press **X** again to see the full log. **Y** opens Setup in which you can change settings
- **START** quits the app after active transfers and save writes finish.

![Home at 480p showing connection details, devices and recent activity.](docs/screenshots/home.png)

<details>
<summary>Setup and cartridge status screenshots</summary>

![Setup at 480p showing network, backup and display settings.](docs/screenshots/setup.png)

![Status at 480p showing the Game Boy Player reading a cartridge ROM during an FTP copy.](docs/screenshots/status-game-boy.png)

</details>

## Settings

You can change all settings in the Setup (**Y**) menu or by editing `.gcremote/config.ini`. [config-example.ini](package/config-example.ini) is the default config file, you can create a copy and change the settings to your preference before starting the app for the first time (if needed). If the tool cannot find any config file, it will create the default one. Some settings changes take effect after restarting the app.

## Speeds

Network speeds measured on a PAL GameCube with a Broadband Adapter, from a wired Linux PC on the same network:

| Protocol | Download from SD card | Upload to SD card | Download from FlippyDrive | Upload to FlippyDrive |
|----------|----------|--------|----------|--------|
| FTP | 1.83 MiB/s | 1.28 MiB/s | 2.16 MiB/s | 0.87 MiB/s |
| SMB | 1.76 MiB/s | 1.11 MiB/s | 2.08 MiB/s | 0.73 MiB/s |
| SFTP | 1.12 MiB/s | 0.70 MiB/s | 1.24 MiB/s | 0.72 MiB/s |
| SCP | 1.16 MiB/s | 0.82 MiB/s | 1.29 MiB/s | 1.03 MiB/s |

Device speeds on the console, reading into RAM and writing from RAM:

| Device | Reading | Writing |
|--------|---------|---------|
| FlippyDrive | 8 MiB/s | 4 MiB/s |
| SD card\* | 2.1 MiB/s | 2.5 MiB/s |
| Disc | 2 MiB/s | Read-only |
| Memory card | 190 blocks/s | 2.3 blocks/s |
| Game Boy Advance cartridge in the Game Boy Player | 136 KiB/s | 1 KiB/s |
| Game Boy cartridge in the Game Boy Player | 15.5 KiB/s | 0.8 KiB/s |
| Game Boy Advance on the GameCube Game Boy Advance Link Cable | 14 KiB/s | 0.6 KiB/s |

\* Uploads to an SD card in slot A reached 0.25 MiB/s in these tests. If an SD card in slot A and the Broadband Adapter are both connected, they share the same connection.

Game boy cartridge write speeds include save verification.

## Not yet tested on real hardware

- GC Loader and MMCE
- The disc drive without a FlippyDrive, and starting gcremote from a burned GameCube disc (miniDVD)
- Backups to a PC or NAS share
- Network adapters other than the Broadband Adapter

If someone tests one of these, I'm happy to learn about the result 🙂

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
