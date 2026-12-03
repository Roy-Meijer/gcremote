# gcremote

Network access to a GameCube's SD cards and memory cards, over the Broadband Adapter.
Start it on the console, then open it in Windows Explorer (SMB) or use any FTP, SFTP or SSH client.

![gcremote](package/hero.png)

## What it does

- **SMB** (Windows file sharing): open `\\gamecube` in Explorer (it shows the share `gc`) or map `\\gamecube\gc` as a network drive.
  Any user name; the password is `gamecube` until you set your own with `passwd`.
- **FTP** (port 21), **SFTP** and **SSH** (port 22), **telnet** (port 23). No password needed until you set one.
- Every card shows up as a folder:

  | Folder | Device |
  |--------|--------|
  | `/flippy` | FlippyDrive SD card |
  | `/sd-slot-a`, `/sd-slot-b` | SD Gecko (or compatible) in memory card slot A / B |
  | `/sd2sp2` | SD2SP2 (serial port 2) |
  | `/memcard-a`, `/memcard-b` | memory cards |
  | `/gcloader` | GC Loader SD card |
  | `/mmce-a`, `/mmce-b`, `/mmce-sp2` | the SD card inside an MMCE memory card emulator (such as the MemCard PRO GC); its current virtual card also shows as `/memcard-a` or `/memcard-b` |
  | `/disc` | the disc in the original drive, as `<title> [<ID>].iso` (read only) |
  | `/gba-player` | the GBA cartridge in a Game Boy Player (no cable, no Player disc), see below |
  | `/gba-link-2` to `/gba-link-4` | a GBA on the link cable in controller port 2 to 4 |

- Copy and move between cards, rename, delete, resume interrupted transfers
- **Rip discs:** download `/disc/<title> [<ID>].iso`, or copy it to an SD card on the console (`cp /disc/*.iso /sd-slot-b/`).
  Also with a FlippyDrive: the real drive is woken and read the way the FlippyDrive's own menu does it (`[disc] enabled`).
  The FlippyDrive and the disc share one bus: after one is used, the other is hidden for 20 seconds.
  With a FlippyDrive the drive is reached through its bypass mode, so it cannot be read while a file on the FlippyDrive card is open.
- **Memory cards:** every save is a `.gci` file (the format Dolphin, Swiss and GCMM use).
  Download to back up, upload to restore. `.gcs` (GameShark) and `.sav` (MaxDrive / Action Replay)
  are converted on upload. Uploading a save that is already on the card replaces it.
  `card.raw` is the whole card as one Dolphin image; uploading a `.raw` imports every save in it.
- **GBA cartridges:** in a Game Boy Player (`/gba-player`) or in a GBA on the link cable (`/gba-link-2` to `-4`).
  The folder shows the cartridge as `<title> [<ID>].gba`, its save as `.sav` and `gba_bios.bin`.
  The ROM is dumped once and then read from `.gcremote/gba`: 16 MB takes about 4 minutes in the Player
  and about 25 over the cable. Uploading a `.sav` of the right size writes it to the cartridge,
  deleting it clears it; the old save is backed up first.
  The Player's GBA is started by gcremote itself, with a small program sent over the Player's serial port.
  It is switched on only while it is needed (the first look at a cartridge takes about 8 seconds) and off
  again after 20 seconds, so cartridges can be swapped while gcremote runs.
- **Save backups:** before a save is deleted or replaced, a copy goes to
  `.gcremote/backups/memcard-a` (or `memcard-b`) on the card gcremote was started from.
  If that copy cannot be made, nothing is changed. To restore, copy the file back to `/memcard-a` or `/memcard-b`.
  With `[backup] target = \\\\pc\\share\\folder` in `config.ini` every backup is also copied to a PC or NAS
  (tried again every 10 minutes while the PC is off; `backup now` tries at once).
- **Shell** (SSH or telnet): `ls cd cp mv rm mkdir cat head tail hexdump md5sum crc32 vi df cards
  format date hostname passwd config restart run reboot man help` and more, with `;`, `&&`, history and tab completion
- **Format SD cards** as FAT32 (never the card gcremote was started from)
- **Remote restart and update:** upload a new `.dol` and start it with `run` or `SITE RUN`
- **Clock** set from the internet, **network name** (NetBIOS), so Windows finds it as `gamecube`
- **Internet:** `wget` (http and https, certificates checked), `zip`, `unzip`, `git clone`/`git pull` for GitHub repositories
  (fetches the files, no history or pushing), and `update`, which installs the newest gcremote release
  from GitHub: checksum checked, the new build started, and the old file replaced only after the new one has run a minute
- **Screenshots** of the TV picture as a 640x480 PNG (`screenshot`, or `SITE SCREENSHOT` over FTP)
- **Game Boy Player** detection (`gbp`)

## Play from the console in Dolphin or mGBA

No extra software needed: point the emulator at the share.

- **Dolphin:** Options > Configuration > Paths > Add `\\gamecube\gc\flippy\Games` (or any card folder),
  then start games from the list. Dolphin reads only what the game needs; random reads take
  about 30 ms over the network, faster than a real disc drive seeks.
- **mGBA:** File > Load ROM from `\\gamecube\gc\sd-slot-b\...`. The ROM is loaded once; the `.sav` is written
  next to it on the card.
- On Linux and macOS: mount `//gamecube/gc` (smb) and use the mounted folder.

## Install

Copy `apps/gcremote/` from the release zip to your SD card and start `default.dol` from Swiss,
the FlippyDrive menu or any other loader. The screen shows the console's IP address.

Press START on the controller to quit gcremote and go back to the loader (`stop` in a shell, `SITE EXIT` in FTP do the same), Y for the settings menu.
`exit` in a shell only closes that session; gcremote keeps running.

## Settings

Everything is in `.gcremote/config.ini` on the card gcremote was started from (a hidden folder),
made with explanations on the first start. Change it with any editor, with `config section.key value`
in the shell, or with the settings menu on the TV (Y). Changes take effect after `restart`.

| Section | Keys |
|---------|------|
| `[network]` | `name`, `dhcp` (on/off), `address`, `netmask`, `gateway`, `dns`, `fast_driver` (a faster driver for the Broadband Adapter, about 6-9% faster) |
| `[security]` | `password`: one password for FTP, telnet, SSH, SFTP and SMB (also set with `passwd`) |
| `[ftp]` `[telnet]` `[ssh]` `[netbios]` | `enabled` |
| `[smb]` | `enabled`, `guest` |
| `[clock]` | `timezone` (`+60 eu`), `sync` |
| `[memcard]` | `backup` (copy before delete or replace), `replace` (uploads may replace saves) |
| `[backup]` | `target` (`\\pc\share\folder`), `user`, `password`: copy every save backup to a PC or NAS |
| `[disc]` | `enabled`: look for the original disc drive |
| `[gba]` | `enabled`: look for a Game Boy Player and for a GBA on the link cable |
| `[cards]` | `sd_sectors`: SD card sectors per read (8 to 128; more is faster, some adapters fail at 64). `bench <file>` measures it |
| `[update]` | `repo`: the GitHub repository `update` looks in |

Also in `.gcremote/`: the SSH host key and `backups/`.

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

A release is tagged `v<VERSION>` (the `VERSION` in `source/main.c`) and carries the two files `make dist` makes:
`gcremote-<VERSION>.zip` and `gcremote.dol` (the one `update` downloads).

## Not tested on real hardware yet

These work in the emulated test setup but have not run on a console yet:

- GC Loader, MMCE memory card emulators; the disc drive without a FlippyDrive (with one it is tested)
- Writing to a real memory card (import, replace, delete, `card.raw` upload); reading and `card.raw` download are tested
- The settings menu on the TV, a fixed IP address, services switched off
- Formatting the GC Loader or MMCE cards (refused for now: their drivers report no size)
- Windows 11 Explorer as SMB client (tested with smbclient and the Linux kernel client, signed)
- `unzip`, `git` and `update` on the console (`wget` over https works)
- Backups copied to a PC or NAS share (tested against gcremote's own SMB server)
- Network adapters other than the Broadband Adapter (W5500, W6100/W6300, ENC28J60): libogc2 looks for them, so they should work
- The GBA link cable (`/gba-link-2` to `-4`, tested with an emulated GBA)
- Clearing a save through the Game Boy Player (reading the ROM, the save and the BIOS, and writing a save are tested)
- The new DOL loader behind `run`, `restart` and remote update (`source/dolrun.c`)
- Card reads and writes overlapping the network (faster transfers)

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).

Uses code from [Swiss](https://github.com/emukidid/swiss-gc) (FlippyDrive file API, GPL-2.0-or-later),
[wolfSSL](https://github.com/wolfSSL/wolfssl) and [wolfSSH](https://github.com/wolfSSL/wolfssh) (GPL-3.0),
[libsmb2](https://github.com/sahlberg/libsmb2) (LGPL-2.1).
GBA link cable protocol and save code after [FIX94's GBA Link Cable Dumper](https://github.com/FIX94/gba-link-cable-dumper) (MIT)
and libSave from SendSave by Chishm.
Root certificates from the Mozilla CA list (`tools/make_cacerts.py`).
Game Boy Player register layout from [Dolphin](https://github.com/dolphin-emu/dolphin), the multiboot protocol from [GBATEK](https://problemkaputt.de/gbatek.htm).
