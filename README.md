# gcremote

Network access to a GameCube's SD cards, memory cards, discs and cartridges. Start it on the console, then open it in
Windows Explorer (SMB) or use any FTP, SFTP or SSH client.

GC Loader and memory card emulators such as MemCard PRO GC (MMCE) have not yet been tested on a console.

![gcremote](package/hero.png)

## Install

You can use a Broadband Adapter or another compatible network adapter. Only the Broadband Adapter has been tested.
Copy `apps/gcremote/` from the release zip to an SD card and start `default.dol` from Swiss, the FlippyDrive menu
or another loader. The TV shows the address to connect to.

## Connect

These are the defaults:

| Protocol | Address | Login |
|----------|---------|-------|
| SMB (Windows Explorer) | `\\gamecube\gamecube` | user `gamecube`, password `gamecube` |
| FTP | `ftp://gamecube` | no password |
| SSH, SFTP and SCP | `ssh gamecube@gamecube` | no password |

Change the host name with `hostname` in the SSH shell or `[network] name` in the settings. `passwd` sets one password
for all protocols. If your computer can't find `gamecube`, use the IP address from the TV.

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

- **File transfers:** use SSH (shell, SFTP or SCP), SMB or FTP to copy files between the GameCube and a computer,
  phone or other device on the network. Use the SSH shell to copy or move files between GameCube devices, or to
  rename and delete them where supported. Use a client that supports resuming to continue interrupted transfers.
  SMB clients that request CopyChunk keep the file data on the GameCube when copying within the share, including
  cartridge ROMs and saves, memory card files, and disc images. Save imports still need the whole file and follow
  the same validation and backup rules. An uncached cartridge read can take minutes and the client can time out.
  Use `cp "/gbplayer/Game.gb" /sdcard-sp2/` in gcremote's SSH shell to copy an uncached ROM locally without an SMB timeout.
  **ROM caching** speeds up subsequent copies.
  Clients that don't request CopyChunk can still relay data through the PC; use the SSH shell to guarantee a local copy.
  gcremote refuses direct CopyChunk requests from `/disc` to `/flippy` because they share the disc bus.
  Copy to an SD card first, then move the completed image to FlippyDrive in the SSH shell:
  `cp /disc/X.iso /sdcard-sp2/ && mv /sdcard-sp2/X.iso /flippy/` (replace `X.iso` with the disc's filename).
- **Rip discs:** download `/disc/<title> [<ID>].iso`, or copy it to an SD card on the console.
- **Memory cards:** download individual save files as `.gci`, as used by Dolphin and Swiss. To restore an individual
  save file, copy its `.gci` into `/memcard-a` or `/memcard-b`. Older GameCube memory card formats (`.gcs` and `.sav`)
  can also be imported; cartridge `.sav` files are a different format. `card.raw` is the whole memory card as a Dolphin image.
  A supported memory card image named `<name>.raw` on FlippyDrive or mounted FAT storage (including GC Loader and
  MMCE) appears with a `<name>.raw.contents` folder for accessing individual save files. This does not apply to optical discs:
  `/disc` exposes the disc as an ISO, not the files inside it.
  To use a save in Dolphin's **GCI Folder** mode, stop emulation and copy the `.gci` into
  `GC/<region>/Card A` (or `Card B`) under Dolphin's user folder. Use the region of the game you're running:
  `USA`, `EUR`, or `JAP`. Copy updated `.gci` files back to the GameCube after stopping emulation.
  To use a **live** card over SMB instead, turn on **Dolphin GCI** in the GameCube's Setup (**Y**) and
  choose **Save and restart**. You can also set `[memcard] dolphin_gci = on` in `config.ini` and restart gcremote.
  In Dolphin, choose **GCI Folder** for the slot and select a region folder, for example
  `\\gamecube\gamecube\memcard-a\EUR` or `\\gamecube\gamecube\flippy\saves\Game.raw.contents\EUR`.
  The region folders (`USA`, `EUR`, `JAP`, `DEV`) on each card all refer to the **same saves**, not separate cards.
  Use only one client per card at a time. Dolphin's `.gci.deleted` rename puts the old save in
  `.gcremote/backups/`; deletion through the region folders is refused if backups are disabled or fail.
- **Game Boy Cartridges:** the folder shows the ROM and the save file (`.sav`), if the cartridge has one. gcremote reads
  the save file when the cartridge is plugged in, so you can copy it without reading the cartridge again. To write it
  back, copy a compatible `.sav` into the cartridge folder. With `[backup] cache_roms` off (the default), copies read
  the ROM from the cartridge. Turn it on to store and reuse a ROM copy.
  - With **Auto backup saves** on, closing a new SMB cartridge save waits for a local SD card to store it, not for
    the cartridge write. Leave the cartridge inserted while Status shows a save being written. If the write fails or the power goes out,
    gcremote keeps the new `.sav` in `.gcremote/pending-saves` on the SD card and shows a warning. When it next
    detects the matching game, press **A: retry** on the TV to write the save to the original cartridge, or
    **B: later** to leave it pending. **X: keep** moves only that save into `.gcremote/pending-saves/kept` on the
    same SD card, so it won't prompt again or block future saves. It never retries by itself. To recover without
    the TV, move a still-pending `.sav` out of `pending-saves` first, then copy the saved file into the matching cartridge folder.
    When backups are on, SMB refuses the upload if there is no writable SD card.
    With backups off, nothing is staged on SD and SMB waits for the cartridge write and verification.
  - Game Boy Player: put a Game Boy cartridge in after gcremote has started, when Status says `Insert cartridge`.
  - GameCube Game Boy Advance Link Cable: switch the Game Boy Advance on with the cable connected and no cartridge,
    then plug the cartridge in. That carries a small risk for the save file, so back it up first if it matters.
- **Backups:** before a save file is replaced or deleted, a backup is copied to `.gcremote/backups/` by default.
  gcremote keeps the newest 20 backups per save file by default and can also copy them to a PC or NAS share
  (`[backup] target`).
- **SSH shell:** manage files with commands like `ls`, `cp`, `mv`, `rm`, `find` and `vi`. Use `df` to check free space,
  `md5sum` to verify a copy, `wget` to download a file to the console, `zip` and `unzip` to work with archives, and
  `screenshot` to save the TV picture. `format` erases an SD card and sets it up as FAT32 or exFAT. Type `help` for
  the full list or `man <command>` for examples.

Something fun to try: add `\\gamecube\gamecube\flippy\Games` as a game path in Dolphin, without copying the games to
your computer first.

## On the TV

- **Home** shows how to connect, which devices are available and recent activity.
- **X** opens Status. Press X again for the full log.
- **Y** opens Setup. Use the **D-pad** to move or scroll.
- **START** quits. If a transfer or save write is running, gcremote waits for it to finish. Press **B** to cancel
  quitting, or hold **START** for 5 seconds to quit anyway.
- With a **FlippyDrive**, quitting restarts it as at power-on. Hold **X** for its bootloader menu or **Left** on the
  D-pad to boot the disc in the drive.

## Settings

On first boot, gcremote creates `.gcremote/config.ini` if writable storage is available. It looks for existing
settings first, starting with the device it was launched from. The generated file and
[config-example.ini](package/config-example.ini) explain the settings. Change them in Setup (**Y**), in the file,
or with `config <section>.<key> <value>` in the SSH shell. Most changes take effect after a restart.

## Speeds

Network speeds measured on a PAL GameCube with a Broadband Adapter:

| Protocol | Download | Upload |
|----------|----------|--------|
| FTP | 18 Mbps | 12 Mbps |
| SMB | 18 Mbps | 9 Mbps |
| SFTP and SCP | 7 Mbps | 6 Mbps |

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

Device speeds were measured on the console with `bench` and local copies. Cartridge write speeds are for save files
only and include reading them back to verify the write. 1 KiB is 1024 bytes, 1 MiB is 1024 KiB, and 1 Mbps is a
million bits per second.

## Not tested on a console yet

- GC Loader and MMCE
- The disc drive without a FlippyDrive, and starting gcremote from a burned GameCube disc (miniDVD)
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
