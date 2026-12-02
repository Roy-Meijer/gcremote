# gcremote

Network access to a GameCube's SD cards and memory cards, over the Broadband Adapter.
Start it on the console, then open it in Windows Explorer (SMB) or use any FTP, SFTP or SSH client.

![gcremote](package/hero.png)

## What it does

- **SMB** (Windows file sharing): open `\\gamecube` in Explorer (it shows the share `gc`) or map `\\gamecube\gc` as a network drive.
  Any user name; the password is `gamecube` until you set your own with `passwd`.
- **FTP** (port 21), **SFTP** and **SSH** (port 22), **telnet** (port 23). No password needed until you set one.
- Every card shows up as a folder:

  | Folder    | Device                                   |
  |-----------|------------------------------------------|
  | `/flippy` | FlippyDrive SD card                      |
  | `/sda`    | SD Gecko (or compatible) in slot A       |
  | `/sdb`    | SD Gecko (or compatible) in slot B       |
  | `/sd2`    | SD2SP2 (serial port 2)                   |
  | `/mca`    | memory card in slot A                    |
  | `/mcb`    | memory card in slot B                    |
  | `/gcl`    | GC Loader SD card                        |
  | `/mmca` `/mmcb` `/mmc2` | MMCE memory card emulators (SD card inside) |
  | `/dvd`    | the disc in the original drive, as `<title> [<ID>].iso` (read only) |

- Copy and move between cards, rename, delete, resume interrupted transfers
- **Rip discs:** download `/dvd/<title> [<ID>].iso`, or copy it to an SD card on the console (`cp /dvd/*.iso /sdb/`).
  With a FlippyDrive the drive is reached through its bypass mode, so it cannot be read while a file on the FlippyDrive card is open.
- **Memory cards:** every save is a `.gci` file (the format Dolphin, Swiss and GCMM use).
  Download to back up, upload to restore. `.gcs` (GameShark) and `.sav` (MaxDrive / Action Replay)
  are converted on upload. Uploading a save that is already on the card replaces it.
  `card.raw` is the whole card as one Dolphin image; uploading a `.raw` imports every save in it.
- **Save backups:** before a save is deleted or replaced, a copy goes to
  `.gcremote/backups/mca` (or `mcb`) on the card gcremote was started from.
  If that copy cannot be made, nothing is changed. To restore, copy the file back to `/mca` or `/mcb`.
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
- **mGBA:** File > Load ROM from `\\gamecube\gc\sdb\...`. The ROM is loaded once; the `.sav` is written
  next to it on the card.
- On Linux and macOS: mount `//gamecube/gc` (smb) and use the mounted folder.

Optional: `tools/gcplay.py play gamecube "/flippy/Games/Game.iso"` keeps a copy of everything read in a
cache on the PC (needs [rclone](https://rclone.org), on Windows also [WinFsp](https://winfsp.dev)), so a game
that was played once loads from the PC next time.

## Install

Copy `apps/gcremote/` from the release zip to your SD card and start `default.dol` from Swiss,
the FlippyDrive menu or any other loader. The screen shows the console's IP address.

Press START on the controller to leave, Y for the settings menu.

## Settings

Everything is in `.gcremote/config.ini` on the card gcremote was started from (a hidden folder),
made with explanations on the first start. Change it with any editor, with `config section.key value`
in the shell, or with the settings menu on the TV (Y). Changes take effect after `restart`.

| Section | Keys |
|---------|------|
| `[network]` | `name`, `dhcp` (on/off), `address`, `netmask`, `gateway`, `dns` |
| `[security]` | `password`: one password for FTP, telnet, SSH, SFTP and SMB (also set with `passwd`) |
| `[ftp]` `[telnet]` `[ssh]` `[netbios]` | `enabled` |
| `[smb]` | `enabled`, `guest` |
| `[clock]` | `timezone` (`+60 eu`), `sync` |
| `[memcard]` | `backup` (copy before delete or replace), `replace` (uploads may replace saves) |
| `[cards]` | `sd_sectors`: SD card sectors per read (8 to 128; more is faster, some adapters fail at 64). `bench <file>` measures it |
| `[update]` | `repo`: the GitHub repository `update` looks in |

Also in `.gcremote/`: the SSH host key and `backups/`.

## Build

Needs [devkitPPC](https://devkitpro.org) with [libogc2](https://github.com/extremscorner/libogc2).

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

- GC Loader, MMCE memory card emulators, SD2SP2, the disc drive (`/dvd`)
- Writing to a real memory card (import, replace, delete, `card.raw` upload); reading and `card.raw` download are tested
- The settings menu on the TV, a fixed IP address, services switched off
- Formatting the GC Loader or MMCE cards (refused for now: their drivers report no size)
- Windows 11 Explorer as SMB client (tested with smbclient and the Linux kernel client, signed)
- `wget`, `unzip`, `git` and `update` on the console (tested against local servers and real sites from the Linux build)
- `gcplay.py` on Windows (tested on Linux with Dolphin 2503 and mGBA 0.10.5)
- The new DOL loader behind `run`, `restart` and remote update (`source/dolrun.c`)
- Card reads and writes overlapping the network (faster transfers), and the real TV picture in `screenshot`

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).

Uses code from [Swiss](https://github.com/emukidid/swiss-gc) (FlippyDrive file API, GPL-2.0-or-later),
[wolfSSL](https://github.com/wolfSSL/wolfssl) and [wolfSSH](https://github.com/wolfSSL/wolfssh) (GPL-3.0),
[libsmb2](https://github.com/sahlberg/libsmb2) (LGPL-2.1).
Root certificates from the Mozilla CA list (`tools/make_cacerts.py`).
Game Boy Player register layout from [Dolphin](https://github.com/dolphin-emu/dolphin).
