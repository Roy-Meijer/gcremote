# gcremote

Network access to a GameCube's SD cards and memory cards, over the Broadband Adapter.
Start it on the console, then open it in Windows Explorer (SMB) or use any FTP, SFTP or SSH client.

![gcremote](package/hero.png)

## What it does

- **SMB** (Windows file sharing): open `\\gamecube` in Explorer (it shows the share `gamecube`) or map `\\gamecube\gamecube` as a network drive.
  The user is `gamecube` (any name is accepted) and the password is `gamecube` until you set your own with `passwd`.
- **FTP** (port 21), **SFTP** and **SSH** (port 22, `ssh gamecube@gamecube`). No password needed until you set one; if you do, the user is `gamecube`.
- Every card shows up as a folder:

  | Folder | Device |
  |--------|--------|
  | `/disc` | the disc in the original drive, as `<title> [<ID>].iso` (read only) |
  | `/gcloader` | GC Loader SD card |
  | `/flippy` | FlippyDrive SD card |
  | `/memcard-a` | memory card in slot A |
  | `/sdcard-a` | SD Gecko (or compatible) in memory card slot A |
  | `/mmce-a` | the SD card inside an MMCE memory card emulator (such as the MemCard PRO GC) in slot A; its current virtual card also shows as `/memcard-a` |
  | `/sdcard-b` | SD Gecko (or compatible) in memory card slot B |
  | `/memcard-b` | memory card in slot B |
  | `/mmce-b` | like `/mmce-a`, in slot B (its virtual card shows as `/memcard-b`) |
  | `/sdcard-sp2` | SD2SP2 (serial port 2) |
  | `/mmce-sp2` | an MMCE in serial port 2 |
  | `/gbplayer` | a GBA, Game Boy or Game Boy Color cartridge in a Game Boy Player (no cable, no Player disc), see below |
  | `/gbalink-2` to `/gbalink-4` | a GBA on the GBA link cable in controller port 2 to 4 |

  This is also the order they are listed in (TV screen, `ls /`, FTP, SMB, `cards`). Only these names work in paths:
  there are no short names or older spellings.

- **scp and sftp** work too (`scp file gamecube@gamecube:/flippy/`, `scp -r`): both the SFTP-based scp of OpenSSH 9 and the classic protocol (`scp -O`, older clients). Wildcards in a remote path are not expanded
- Copy and move between cards, rename, delete, resume interrupted transfers
  In the SSH shell, unquoted `*` matches the final filename in `ls`, `cp`, `md5sum`, and `crc32`.
  Brackets in game IDs are literal; `rm` and `mv` don't expand wildcards. Long interactive copies
  show bytes and percentage as they are written.
- **Rip discs:** download `/disc/<title> [<ID>].iso`, or copy it to an SD card on the console (`cp /disc/*.iso /sdcard-b/`).
  Also with a FlippyDrive: the real drive is woken and read the way the FlippyDrive's own menu does it (`[disc] enabled`).
  FlippyDrive and the disc share one bus but both stay listed. A disc cannot be read while a FlippyDrive file is open,
  and FlippyDrive can't take the bus during a disc read.
- **Memory cards:** every save is a `.gci` file (the format Dolphin, Swiss and GCMM use).
  Download to back up, upload to restore. `.gcs` (GameShark) and `.sav` (MaxDrive / Action Replay)
  are converted on upload. Uploading a save that is already on the card replaces it.
  `card.raw` is the whole card as one Dolphin image; uploading a `.raw` imports every save in it.
  Virtual memory cards on FlippyDrive or SD also have a companion folder: for example,
  `MemoryCardB.EUR.raw.contents/` shows `card.raw` and one `.gci` per save. Copy a single `.gci` to
  `/memcard-a/` or `/memcard-b/` to restore just that save. Swiss still uses the original `.raw` path.
  Import or delete saves in the companion folder just like on a physical card, including automatic
  backups before replacement or deletion. Uploading a `.raw` merges its saves into the virtual card.
  Edits stream a temporary image to the same storage, so they need free space for one extra copy
  but do not keep an image cached in RAM. If a power loss interrupts the final rename and the original
  path is missing, rename the adjacent `.gcremote-old` recovery file back to the original `.raw` name.
- **Cartridges:** a GBA, Game Boy or Game Boy Color cartridge in a Game Boy Player (`/gbplayer`), or a GBA on
  the link cable (`/gbalink-2` to `-4`). The folder shows the cartridge as `<title>.gb` or `<title> [<ID>].gba`
  and its save as `.sav`; a GBA also shows `gba_bios.bin`.
  - **The save** is read when the cartridge goes in and kept in memory, so copying it is instant.
    Copy a `.sav` into the folder, under any name, and it is written to the cartridge (the size must match);
    deleting it clears it. The old save is backed up first, the new one is read back from the cartridge and
    compared, and if that goes wrong the old one is put back. Writing a save to a Game Boy cartridge runs at
    about 0.5 KB/s (a minute for 32 KB), so a copy may seem to hang at 100% for that long.
  - **The ROM** is read from the cartridge every time you copy it: about 160 KB/s in the Player (16 MB in under
    2 minutes), 14 KB/s over the cable and 7.3 KB/s for a Game Boy game. While the cartridge stays in, the last ROM read may
    stay in memory for the next copy. With `cache_roms = on` it is kept on the card gcremote was started from,
    so the next copy is fast.
  - **Game Boy cartridges** need the Player in Game Boy mode before the cartridge goes in: start gcremote
    with the slot empty, then put the cartridge in (a cartridge that was already in is read after taking it out
    and putting it in again). The Player detects Game Boy Advance cartridges automatically; there is no mode to choose.
    Wait for `Insert cartridge` in Status before inserting it. This means the reader has sent a valid picture.
    Status and the SSH `gbp` command
    show the percentage of blocks received once the header is known. If you see `Error: retry`, remove the cartridge
    and wait until the reader is ready before reinserting it.
  - **A GBA on the link cable** must be switched on with the cable in and no cartridge (the GBA only takes a
    program from the cable then). gcremote sends its program to the GBA, which shows `gcremote  Insert a
    cartridge` and waits for a cartridge at any time: about once a second it checks the slot, and a cartridge
    is used only after its header (logo and checksum) has been the same twice in a row, so one that is still
    being pushed in is never read. The GBA screen lists the cartridge's ROM and save filenames and shows progress
    for data moving over the link. A copy served from the GameCube's cache has no handheld progress bar.
    The folder follows without restarting the link (the cartridge appears and goes). **Putting a cartridge into a
    switched-on GBA carries a small risk for the cartridge's save battery and data** (contacts touch while
    the power is on); take the cartridge out and put it in gently, and back up the save first if it matters.
  - The Player's GBA is started by gcremote itself, with a small program sent over the Player's serial port.
    It is switched on only while it is needed (the first look at a GBA cartridge takes about 8 seconds) and off
    again after 20 seconds, so cartridges can be swapped while gcremote runs.
- **Save backups:** before a save (memory card, GBA or Game Boy cartridge) is deleted or replaced, a copy goes to
  `.gcremote/backups/` on the card gcremote was started from, one folder per kind (`memcard-a`, `memcard-b`,
  `gba`, `gb`). If that copy cannot be made, nothing is changed. A save that is the same as the newest backup
  is not copied again, and only the newest 20 backups of each save are kept.
  To restore, copy the file back to the memory card or cartridge folder.
  With `[backup] target = \\\\pc\\share\\folder` in `config.ini` every backup is also copied to a PC or NAS
  (tried again every 10 minutes while the PC is off; `backup now` tries at once).
- **Shell** (SSH): `ls cd cp mv rm mkdir cat head tail hexdump md5sum crc32 vi df cards
  format date hostname passwd config restart run reboot man help` and more, with `;`, `&&`, `||`,
  single and double quotes, history and tab completion. Remote command failures return a nonzero SSH exit status.
  Use `>` or `>>` to write output to a regular storage file on the console, e.g. `log 50 > /sdcard-a/log.txt`.
  Use `ls -lh`, `df -h`, or `du -sh` for readable sizes, `find . -name '*.sav'` to find saves,
  and `tail -f logfile` to watch a growing file in an interactive session (Ctrl-C stops it).
- **Format SD cards** (never the card gcremote was started from): `format sdcard-b sdcard-b` makes FAT32, which every
  GameCube program reads; add `exfat` for exFAT. FAT32 and exFAT cards both work in gcremote, Swiss and other programs
  built on libogc2. Older homebrew on the original libogc reads only FAT. A card it can't use (NTFS, for example)
  shows on the Status page as orange with the reason.
- **Remote restart and update:** upload a new `.dol` and start it with `run` or `SITE RUN`
- **Clock** set from the internet, **network name** (NetBIOS), so Windows finds it as `gamecube`
- **Internet:** `wget` (http and https, certificates checked), `zip`, `unzip` and `update`, which installs the newest gcremote release
  from GitHub: checksum checked, the new build started, and the old file replaced only after the new one has run a minute
- **Screenshots** of the TV picture as a 640x480 PNG (`screenshot`, or `SITE SCREENSHOT` over FTP); `screenshot small` / `SITE SCREENSHOT SMALL` is the same picture in at most 16 colours (a few KB, the file name ends in `-small.png`), `tiny` is also halved to 320x240 (`-tiny.png`): for looking at the TV over a slow connection
- **Remote pad** for testing the TV screen: `pad UP UP A` or `SITE PAD START:5000` presses controller keys (A B X Y Z START UP DOWN LEFT RIGHT L R, 150 ms by default, `:ms` up to 10000, at most 20 keys), like controller 1; off unless `[security] remote_pad = on` in config.ini
- **Game Boy Player** check (`gbp`)

## Transfer speeds

Measured on a PAL GameCube with a Broadband Adapter on a 100 Mbit network (4 MB files from a Linux PC). Times include
opening and closing the file.

Over the network the console and its network adapter are the limit, not the network, so the devices differ little.
The best speeds measured:

| Protocol | Download | Upload |
|----------|----------|--------|
| FTP | 2.2 MB/s | 1.4 MB/s |
| SMB | 2.1 MB/s | 1.1 MB/s |
| SFTP and SCP | 0.8 MB/s | 0.7 MB/s (the console encrypts everything) |

| Device | Reading on the console | Notes |
|--------|------------------------|-------|
| FlippyDrive | 8 MB/s | uploads are slower: SMB 1.0, FTP 0.8, SFTP and SCP 0.14 MB/s (`scp -O` 0.4 MB/s); use SMB or FTP for big files |
| SD2SP2 | 2.1 MB/s | downloads a little slower than the table (SMB 1.6, FTP 1.8 MB/s): the card is read at 2.1 MB/s |
| SD Gecko in slot A | 2.1 MB/s | uploads about 0.25 MB/s: slot A shares its bus with the network adapter |
| Disc | 2 MB/s (a 1.4 GB disc in about 12 minutes) | a copy to a card goes as fast as the card writes |
| Memory card | 190 blocks/s (1.5 MB/s; `card.raw` of a 59-block card in 0.3 s) | writing a save: about 2.3 blocks/s (19 KB/s; 7 blocks in 3 s), checked afterwards |
| GBA cartridge in the Game Boy Player | 160 KB/s (8 MB in 50 s) | the save is read when the cartridge goes in, so copying it is instant |
| Game Boy cartridge in the Game Boy Player | 7.3 KB/s (2 MB in 4 min 40 s) | a second copy comes from memory in seconds; the save is instant |
| GBA on the link cable | 14 KB/s (8 MB in 9.5 minutes) | the save is instant |

Copies on the console: FlippyDrive to an SD card 16 MB in 8 to 10 s. The first FlippyDrive access after the
disc drive had the bus waits about 4 s while the drive stops its motor and hands the bus over.

## Play from the console in Dolphin or mGBA

No extra software needed: point the emulator at the share.

- **Dolphin:** Options > Configuration > Paths > Add `\\gamecube\gamecube\flippy\Games` (or any card folder),
  then start games from the list. Dolphin reads only what the game needs; random reads take
  about 30 ms over the network, faster than a real disc drive seeks.
- **mGBA:** File > Load ROM from `\\gamecube\gamecube\sdcard-b\...`. The ROM is loaded once; the `.sav` is written
  next to it on the card.
- On Linux and macOS: mount `//gamecube/gamecube` (smb) and use the mounted folder.

## Install

Copy `apps/gcremote/` from the release zip to your SD card and start `default.dol` (`config-example.ini` in that folder lists every setting; to prepare your own, copy it to `.gcremote/config.ini` on the card first) from Swiss,
the FlippyDrive menu or any other loader. The screen shows how to connect (`\\gamecube\gamecube` and the IP address), the folders, and what happens. The D-pad or control stick scrolls the full log; left and right move a page. Y opens Setup; Status shows the version, SSH host-key fingerprint and full launch path.

Press START on the controller to quit gcremote and go back to the loader (`stop` in a shell, `SITE EXIT` in FTP do the same). With a FlippyDrive, quitting restarts it as at power-on, the same way Swiss does: it starts your `boot.dol` or Cubeboot; hold X on controller 1 for its bootloader menu, or Left on the D-pad to boot the disc in the drive (Disc Mode). If a transfer or save write is running, gcremote waits for it to finish before leaving. B goes back; hold START for 5 seconds to leave anyway. Releasing it resets the countdown. The warning identifies any save that may be damaged. Remote exit, reboot, restart and run commands refuse while work is active unless you add `FORCE`. Settings saves and TV updates also wait until transfers and saves are idle. Only transfers that moved data in the last 30 seconds count toward this wait.
`exit` in a shell only closes that session; gcremote keeps running.

## Settings

Settings, backups and caches live in the folder shown as `Storage` on the status page: one `.gcremote` folder, never
copied. gcremote uses the one on the card it was started from; if that card has none, the first card that has one (in
the order of the folder list), so the console keeps its name, password and SSH key whichever card it starts from.
Only when no card has one does it make a new one, on the start card (or the first writable card), with a new SSH key.
The log says which card it used and names any other card whose settings are not used.
With no writable card, gcremote uses defaults and refuses save changes that need a backup.

Edit `.gcremote/config.ini`, use `config section.key value` in the shell, or press Y on Home. A changes a setting;
Use Left/Right for choices and numbers. Select with the D-pad or the control stick. Time zone has an Auto mode and a
separate editor for the UTC offset and summer time. For text, move over the on-screen keyboard, type with A,
erase with B, and switch case or symbols with X. Y shows or hides a password. START accepts the draft and holding B
cancels it. START on the Setup page saves; settings other than the margin take effect after a restart.

| Section | Keys |
|---------|------|
| `[network]` | `name`, `dhcp` (on by default), `address` (`192.168.1.250` for static use), `netmask`, `gateway` (static default `192.168.1.1`), `dns` (blank uses the gateway) |
| `[security]` | `password`: one password for FTP, SSH, SFTP and SMB (also set with `passwd`); `remote_pad`: lets FTP `SITE PAD` and SSH `pad` press controller keys (off by default so only local controllers can act) |
| `[ftp]` `[ssh]` `[netbios]` | `enabled` |
| `[smb]` | `enabled`, `guest` |
| `[clock]` | `timezone` (`auto`: looked up online from the internet address, or hours from UTC: `+1`, `-5`, `+5:30`; add `eu` for European summer time), `sync` |
| `[backup]` | `autobackup_saves` (on: copy a save before it is replaced or deleted), `save_backups_kept` (per save, 0 keeps all), `cache_roms` (off: copying a cartridge ROM always reads the cartridge), `target` (`\\pc\share\folder`), `user`, `password`: copy every save backup to a PC or NAS |
| `[disc]` | `enabled`: look for the original disc drive |
| `[screen]` | `video`: `auto` (the default) is 480p when something is on the digital AV port (component cable, GCVideo HDMI adapters such as Carby or GCHD) and 240p otherwise, both 60 Hz; `240p`, `480i`, `480p` (60 Hz) and `288p`, `576i`, `576p` (50 Hz) are one mode each, after a restart. On an NTSC console the 50 Hz modes are for the digital AV port: the analog picture may lose its colour. If the TV shows nothing, set it back over the network (`config screen.video auto` and `restart` in SSH). `margin`: the empty border around the text. `auto` (the default) is 1 percent on each side in the progressive modes (480p, 576p) and 5 percent in the interlaced and 240p / 288p modes; a number from 0 to 15 is that many percent of the picture on each side in every mode. In Setup (Y) on "Screen margin": A cycles Auto, 0, 1, 5, 10, 15, Left and Right change it by one; it works at once, without a restart. X on "Screen margin" shows a test picture: the numbers on the rulers say how many percent the TV cuts off at that edge, the green frame is where the text goes; keep the smallest margin at which the whole green frame is visible (Left, Right and A change it, X or B go back) |
| `[cards]` | `sd_sectors`: `auto` tries 64 sectors per read with a fallback to 8; or choose 8, 16, 32, 64 or 128. `bench <file>` measures it. |
| `[update]` | `mode`: `off` (never looks by itself), `prompt` (the default: asks when a newer release exists, at an SSH login, and on the TV as a grey line on the home page: B hides it until the next start; to install it from the TV press Y, A on the first row `Install` and A again to confirm) or `auto` (installs without asking); `repo`: the GitHub repository it looks in. It looks about a minute after the start and then daily; the `update` command always works |

Also in `.gcremote/`: `config-example.ini` (every setting with its explanation, always the current one), the SSH host key and `backups/`.
When gcremote is updated, settings that are new are added to your `config.ini` with their explanation; your own values are kept.

The full TV log (X for status, then X for the log), shell `log` and FTP `SITE LOG` show the console's local time for each entry.
Home activity leaves out the time to save space. Device entries use folder names such as `gbplayer` and `sdcard-a`.
For `disc`, `gbplayer` and `gbalink-N`, grey means empty or not checked, blinking green means a read is in progress,
solid green means a game is detected, and orange means the device needs attention or can't be used right now.
Status distinguishes cartridge detection from an active ROM read (GBA or Game Boy) and shows its progress.
Resolved warnings stay in the log but no longer blink behind `X:status`. With a FlippyDrive, the original disc drive
and the FlippyDrive share one bus. The disc is checked once at startup, so its title shows at once. After that the drive
only works when the disc is used: listing or opening `/disc` (its ID is read again first if the FlippyDrive had the bus
in between, so a swapped disc is never copied under the old name), a copy from it, or a check on request (A in Status
or `rescan`). It never gets the bus just to watch the lid, because the drive spins the disc up every time it does. While
the drive has the bus (after the startup check or a disc access, until the next FlippyDrive file access), closing the lid
starts a check by itself, one second later. FlippyDrive gets the bus back for the next file access, not while a disc file is open.
The SSH `df` command reports memory cards in blocks.

At startup gcremote tries to index the FlippyDrive folder tree in RAM, without reading any file contents. The log reports
the number of folders, entries, elapsed time and memory used. The index is limited to 1 MiB; folders not indexed within
the startup budget are cached when browsed. Cached listings and metadata don't take the bus. Writes invalidate affected
folders, and `rescan` clears the cache if you've changed the storage outside gcremote.
In the interactive SSH shell, `status` and `devices` are aliases for `info` and `cards`. File commands also accept `copy`, `move`,
`rename` and `delete` alongside `cp`, `mv` and `rm`. The terminal uses the same slate and mint accents as the TV and hero artwork;
remote commands without an interactive shell still return plain text for scripts.

Every log line (TV, `SITE LOG`, `log` in the shell) reads `<subject>: <text>`, for example `Game Boy Player: Game Boy cartridge POKEMON RED found, 1 MB, save 32 KB` or `FTP: upload /sdcard-a/game.iso (1.4 GB in 3 min 12 s, 7.3 MB/s)`; a warning or an error is coloured, whatever its words. The version shows in the title bar of the TV, on the status page and in the first log line. A version with a plus (v0.1+) is a build that is newer than the release it is named after or has changes of its own; a plain v0.1 is the release.

## Not tested on real hardware yet

These work in the emulated test setup but have not run on a console yet:

- Writing a save to a Game Boy or Game Boy Color cartridge (reading is tested on a console)
- Clearing a save through the Game Boy Player (reading the ROM, the save and the BIOS, and writing a GBA save are tested)
- The timezone lookup (`timezone = auto`) and the config.ini upgrade
- GC Loader, MMCE memory card emulators; the disc drive without a FlippyDrive (with one it is tested)
- Uploading a whole `card.raw` to a real memory card (importing and deleting single saves, reading and `card.raw` download are tested)
- Switching SSH off (the Setup page, a fixed IP address and switching FTP, SMB and NetBIOS off are tested)
- Formatting the GC Loader or MMCE cards (refused for now: their drivers report no size)
- Windows 11 Explorer as SMB client (tested with smbclient and the Linux kernel client, signed)
- `unzip` and `update` on the console (`wget` over https works)
- Backups copied to a PC or NAS share (tested against gcremote's own SMB server)
- Network adapters other than the Broadband Adapter (W5500, W6100/W6300, ENC28J60): libogc2 looks for them, so they should work

## Developing

Build instructions, the tests and the developer tools are in [DEVELOPING.md](DEVELOPING.md).

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).

TV font: font8x8 by Daniel Hepper (public domain), based on the IBM VGA font.

The ethernet icon in the banner is from Bootstrap Icons (https://icons.getbootstrap.com), Copyright (c) 2019-2024 The Bootstrap Authors, used under the MIT License. The icon was modified to a square frame (square corners instead of rounded ones).

Uses code from [Swiss](https://github.com/emukidid/swiss-gc) (FlippyDrive file API, GPL-2.0-or-later),
[wolfSSL](https://github.com/wolfSSL/wolfssl) and [wolfSSH](https://github.com/wolfSSL/wolfssh) (GPL-3.0),
[libsmb2](https://github.com/sahlberg/libsmb2) (LGPL-2.1).
GBA link cable protocol and save code after [FIX94's GBA Link Cable Dumper](https://github.com/FIX94/gba-link-cable-dumper) (MIT)
and libSave from SendSave by Chishm.
Root certificates from the Mozilla CA list (`tools/make_cacerts.py`).
Game Boy Player register layout from [Dolphin](https://github.com/dolphin-emu/dolphin), the multiboot protocol from [GBATEK](https://problemkaputt.de/gbatek.htm).
