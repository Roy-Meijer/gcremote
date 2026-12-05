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
- **Rip discs:** download `/disc/<title> [<ID>].iso`, or copy it to an SD card on the console (`cp /disc/*.iso /sdcard-b/`).
  Also with a FlippyDrive: the real drive is woken and read the way the FlippyDrive's own menu does it (`[disc] enabled`).
  The FlippyDrive and the disc share one bus: after one is used, the other is hidden for 20 seconds.
  With a FlippyDrive the drive is reached through its bypass mode, so it cannot be read while a file on the FlippyDrive card is open.
- **Memory cards:** every save is a `.gci` file (the format Dolphin, Swiss and GCMM use).
  Download to back up, upload to restore. `.gcs` (GameShark) and `.sav` (MaxDrive / Action Replay)
  are converted on upload. Uploading a save that is already on the card replaces it.
  `card.raw` is the whole card as one Dolphin image; uploading a `.raw` imports every save in it.
- **Cartridges:** a GBA, Game Boy or Game Boy Color cartridge in a Game Boy Player (`/gbplayer`), or a GBA on
  the link cable (`/gbalink-2` to `-4`). The folder shows the cartridge as `<title>.gb` or `<title> [<ID>].gba`
  and its save as `.sav`; a GBA also shows `gba_bios.bin`.
  - **The save** is read when the cartridge goes in and kept in memory, so copying it is instant.
    Copy a `.sav` into the folder, under any name, and it is written to the cartridge (the size must match);
    deleting it clears it. The old save is backed up first, the new one is read back from the cartridge and
    compared, and if that goes wrong the old one is put back. Writing a save to a Game Boy cartridge takes
    about a minute for 32 KB, so a copy may seem to hang at 100% for that long.
  - **The ROM** is read from the cartridge every time you copy it: 16 MB takes about 4 minutes in the Player
    and about 25 over the cable, a Game Boy game about 2 minutes per MB. While the cartridge stays in, the last ROM read may
    stay in memory for the next copy. With `cache_roms = on` it is kept on the card gcremote was started from,
    so the next copy is fast.
  - **Game Boy cartridges** need the Player in Game Boy mode before the cartridge goes in: start gcremote
    with the slot empty, then put the cartridge in (a cartridge that was already in is read after taking it out
    and putting it in again). `[gameboy] player = gba` leaves Game Boy cartridges alone.
  - **A GBA on the link cable** must be switched on with the cable in and no cartridge (the GBA only takes a
    program from the cable then). gcremote sends its program to the GBA, which shows `gcremote  Insert a
    cartridge` and waits for a cartridge at any time: about once a second it checks the slot, and a cartridge
    is used only after its header (logo and checksum) has been the same twice in a row, so one that is still
    being pushed in is never read. The GBA screen shows waiting, reading, cartridge found or removed, and the
    folder follows without restarting the link (the cartridge appears and goes). **Putting a cartridge into a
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
  format date hostname passwd config restart run reboot man help` and more, with `;`, `&&`, history and tab completion
- **Format SD cards** as FAT32 (never the card gcremote was started from)
- **Remote restart and update:** upload a new `.dol` and start it with `run` or `SITE RUN`
- **Clock** set from the internet, **network name** (NetBIOS), so Windows finds it as `gamecube`
- **Internet:** `wget` (http and https, certificates checked), `zip`, `unzip` and `update`, which installs the newest gcremote release
  from GitHub: checksum checked, the new build started, and the old file replaced only after the new one has run a minute
- **Screenshots** of the TV picture as a 640x480 PNG (`screenshot`, or `SITE SCREENSHOT` over FTP); `screenshot small` / `SITE SCREENSHOT SMALL` is the same picture in at most 16 colours (a few KB, the file name ends in `-small.png`), `tiny` is also halved to 320x240 (`-tiny.png`): for looking at the TV over a slow connection
- **Remote pad** for testing the TV screen: `pad UP UP A` or `SITE PAD START:5000` presses controller keys (A B X Y Z START UP DOWN LEFT RIGHT L R, 150 ms by default, `:ms` up to 10000, at most 20 keys), like controller 1; off unless `[security] remote_pad = on` in config.ini
- **Game Boy Player** check (`gbp`)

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
the FlippyDrive menu or any other loader. The screen shows how to connect (`\\gamecube\gamecube` and the IP address), the folders, and what happens. The D-pad or the C-stick scrolls back through the activity; Y opens the settings, which also show the SSH key.

Press START on the controller to quit gcremote and go back to the loader (`stop` in a shell, `SITE EXIT` in FTP do the same), Y for the settings menu. While a transfer or a save write is running START opens a "Leave gcremote?" box instead: hold START for 5 seconds to leave anyway, A to wait until everything is finished and then leave, any other button to go back. `SITE EXIT`, `SITE REBOOT`, `SITE RESTART`, `SITE RUN` and the shell commands `stop`, `reboot`, `restart` and `run` are refused (`450 busy: ...`) in that case; add `FORCE` (`SITE EXIT FORCE`, `stop force`) to do it anyway, which cuts the transfers. Installing an update (`update install`, the answer y at the SSH login) and Save and restart on the settings page do not leave while a transfer runs either: the shell asks for `update install force`, the TV shows "Transfers running, try again when they are done" for 5 seconds and does nothing. Only a transfer that moved data in the last 30 seconds counts (a client that vanished, or an Explorer window with a file open, does not block anything), and an update by itself waits for transfers too.
`exit` in a shell only closes that session; gcremote keeps running.

## Settings

Everything is in `.gcremote/config.ini` on the card gcremote was started from (a hidden folder),
made with explanations on the first start. Change it with any editor, with `config section.key value`
in the shell, or with the settings menu on the TV (Y). Changes take effect after `restart`.

| Section | Keys |
|---------|------|
| `[network]` | `name`, `dhcp` (on/off), `address`, `netmask`, `gateway`, `dns` |
| `[security]` | `password`: one password for FTP, SSH, SFTP and SMB (also set with `passwd`); `remote_pad`: on lets `SITE PAD` and the `pad` command press controller keys (default off, not shown on the TV) |
| `[ftp]` `[ssh]` `[netbios]` | `enabled` |
| `[smb]` | `enabled`, `guest` |
| `[clock]` | `timezone` (`auto`: looked up online from the internet address, or hours from UTC: `+1`, `-5`, `+5:30`; add `eu` for European summer time), `sync` |
| `[memcard]` | `replace` (uploads may replace saves) |
| `[backup]` | `autobackup_saves` (on: copy a save before it is replaced or deleted), `save_backups_kept` (per save, 0 keeps all), `cache_roms` (off: copying a cartridge ROM always reads the cartridge), `target` (`\\pc\share\folder`), `user`, `password`: copy every save backup to a PC or NAS |
| `[disc]` | `enabled`: look for the original disc drive |
| `[gba]` | `enabled`: look for a GBA on the link cable |
| `[screen]` | `margin`: the empty border around the text. `auto` (the default) is 1 percent on each side in the progressive modes (480p, 576p) and 5 percent in the interlaced and 240p / 288p modes; a number from 0 to 15 is that many percent of the picture on each side in every mode. In the settings menu (Y) on "Screen margin": A cycles auto, 0, 1, 5, 10, 15, Left and Right change it by one; it works at once, without a restart. X on "Screen margin" shows a test picture: the numbers on the rulers say how many percent the TV cuts off at that edge, the green frame is where the text goes; keep the smallest margin at which the whole green frame is visible (Left, Right and A change it, X or B go back) |
| `[gameboy]` | `player`: `gb` (GBA and Game Boy cartridges in a Game Boy Player), `gba` (GBA only) or `off` |
| `[cards]` | `sd_sectors`: SD card sectors per read (8 to 128; more is faster, some adapters fail at 64). `bench <file>` measures it |
| `[update]` | `mode`: `off` (never looks by itself), `prompt` (the default: asks when a newer release exists, at an SSH login, and on the TV as a grey line on the home page: B hides it until the next start; to install it from the TV press Y, A on the first row `Install` and A again to confirm) or `auto` (installs without asking); `repo`: the GitHub repository it looks in. It looks about a minute after the start and then daily; the `update` command always works |

Also in `.gcremote/`: `config-example.ini` (every setting with its explanation, always the current one), the SSH host key and `backups/`.
When gcremote is updated, settings that are new are added to your `config.ini` with their explanation; your own values are kept.

The full TV log (X for status, then X for the log), shell `log` and FTP `SITE LOG` show the console's local time for each entry.
Home activity leaves out the time to save space. Device entries use folder names such as `gbplayer` and `sdcard-a`.

Every log line (TV, `SITE LOG`, `log` in the shell) reads `<subject>: <text>`, for example `Game Boy Player: Game Boy cartridge POKEMON RED found, 1 MB, save 32 KB` or `FTP: upload /sdcard-a/game.iso (1.4 GB in 3 min 12 s, 7.3 MB/s)`; a warning or an error is coloured, whatever its words. The version shows in the title bar of the TV, on the status page and in the first log line. A version with a plus (v0.1+) is a build that is newer than the release it is named after or has changes of its own; a plain v0.1 is the release.

## Not tested on real hardware yet

These work in the emulated test setup but have not run on a console yet:

- Writing a save to a Game Boy or Game Boy Color cartridge (reading is tested on a console)
- Clearing a save through the Game Boy Player (reading the ROM, the save and the BIOS, and writing a GBA save are tested)
- `cache_roms` off (copying a ROM straight from the cartridge) and the saves kept in memory
- The timezone lookup (`timezone = auto`) and the config.ini upgrade
- GC Loader, MMCE memory card emulators; the disc drive without a FlippyDrive (with one it is tested)
- Writing to a real memory card (import, replace, delete, `card.raw` upload); reading and `card.raw` download are tested
- The settings menu on the TV, a fixed IP address, services switched off
- Formatting the GC Loader or MMCE cards (refused for now: their drivers report no size)
- Windows 11 Explorer as SMB client (tested with smbclient and the Linux kernel client, signed)
- `unzip` and `update` on the console (`wget` over https works)
- Backups copied to a PC or NAS share (tested against gcremote's own SMB server)
- Network adapters other than the Broadband Adapter (W5500, W6100/W6300, ENC28J60): libogc2 looks for them, so they should work
- The GBA link cable (`/gbalink-2` to `-4`, tested with an emulated GBA)
- The new DOL loader behind `run`, `restart` and remote update (`source/dolrun.c`)
- Card reads and writes overlapping the network (faster transfers)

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
