# Developing gcremote

## Build

Needs [devkitPPC](https://devkitpro.org) with [libogc2](https://github.com/extremscorner/libogc2), and devkitARM for the program sent to the Game Boy Advance.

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

## GitHub Actions

`.github/workflows/build.yml` runs on every push:

- **GameCube build** in a pinned toolchain (`.github/ci/Dockerfile`: libogc2's image and devkitARM by digest;
  `tools/ci-versions.txt` lists the package versions it must contain; libogc2 itself is built from the
  `lib/libogc2` submodule). `tools/check_build.sh` checks the result. The DOL and the zip are kept as an artifact,
  and the job summary shows their checksums.
- **Tests:** `tests/run.sh` (as root, so the Linux kernel SMB client test can mount the share).
- **Game Boy program:** `gb/gbdump.asm` assembled with RGBDS must give the committed `gb/gbdump.bin`, and
  `gb/emutest/run.sh` runs it in PyBoy.

Push and check the result there instead of running the whole suite locally. Updating the toolchain or libogc2 is a
deliberate change (new digests or submodule commit, `tools/ci-versions.txt`), followed by a test on a console.

## Releases

A release uses `v<VERSION>` as both its tag and GitHub title. The version is not written anywhere in the sources: it is the nearest git tag without the leading `v`,
decided in one place, `tools/version.sh` (`version`, `hash`, `mark`). The Makefile reads `GCREMOTE_VERSION`, `GIT_HASH` and `BUILD_MARK` from the environment when they are
given (`local/build.sh` and CI do, the chroot has no git) and asks the script otherwise; they reach the program through `build/buildinfo.h`, and `tests/run.sh` passes the version to the host build.
The mark is empty only when HEAD is exactly that tag and the tree is clean, else `+` (`v1.1+` is a build after the tag v1.1). Without git or a tag (a zip of the sources) the version is `0.0.0-unknown`,
which `update` counts as older than any release. So to make a release: tag the commit (`git tag v1.1`) and push the tag; nothing needs editing. The checkout in CI needs the tags (`fetch-tags`).
It carries the two files `make dist` makes:
`gcremote-<VERSION>.zip` and `gcremote.dol` (the one `update` downloads). Pushing the tag makes GitHub Actions build,
test and create a **draft** release with both files. Open the draft from the tag run's **Prepare release assets**
summary and publish that draft as a normal release, rather than creating a new one. Only a published release is
offered by `update`. If a release is published without either binary, Actions attaches the missing files from the
successful tag run without rebuilding.

## Start

The first look at the devices (`probe_devices_guarded` in `source/main.c`) must never stop the start, and never leave a bus half used:

- Before any device is touched, `exig_quiet_serial_port1` (`source/exiguard.c`) silences a Broadband Adapter in serial port 1: its interrupt line is shared with the memory card slot A, and an adapter that holds it made the console freeze.
- libogc2 waits without end in a few places (`__card_check` of the SD driver, the MMCE startup, `CARD_Mount`). The library is pinned and not changed, so gcremote looks first with a limit (`exig_wait_present`), SD in slot A is only looked for on device 0 (device 2 of that channel is the adapter), and the memory card mount is started and waited for with a limit (`mc_mount_bounded`); a mount that ran out of time leaves that slot alone until the next start (its callbacks may still run).
- The disc interface is asked with gcremote's own polled inquiry (`di_take_back`): a console with its own drive, a GC Loader and a FlippyDrive are told apart by the date it answers with, so libogc2's inquiry (10 s without a FlippyDrive) only runs when nothing answered.
- Every device is checked on its own thread with a time limit. A check that is given up is let go (its thread and stack stay), every device on the same bus is marked dead (also one found before it: it is let go without touching the bus), the rescan leaves that bus alone while it runs, and when it ends by itself it takes away what it mounted. If it holds the adapter's bus, the network waits (the TV says so).
- While the first look was not complete (a check was skipped, or B was held) no settings are made: an existing `config.ini` is used, else the defaults stay in memory.

## Device names

`source/devnames.h` is the single place with the device folder names (`disc`, `gcloader`, `flippy`, `memcard-a`, `sdcard-a`, ...),
their labels and the order they are listed in (TV screen, status, `devices`, `df`, the root folder over FTP/SFTP/SMB/SSH).
main.c, shell_impl.h, gba_impl.h, memcard_impl.h and `tests/test_tvscreen.c` include it; the Python tests read it through
`tests/devnames.py` (it parses the header, nothing is copied). There are no aliases: only the names in the header work in paths.
The Game Boy Advance is one device that is listed last, in the place of `gbplayer`: its folder is `gbplayer` (Game Boy Player) or `gbalink-2` to `gbalink-4` (`DEVN_GBALINK_FMT`, one per controller port; only the port that has a Game Boy Advance shows, and `gbalink-N` is shown everywhere the other folders are: the TV Devices row and status page, `devices`, `df`, the root of FTP/SFTP/SMB/SSH).
The array `devices[]` in main.c keeps its fixed indexes (some are used by number, see the comment there); the displayed order is
`dev_order[]`, built from `DEVN_ORDER`. A rename or a new device must be changed by hand in what cannot include the header:
`README.md` (the folder table and the examples), `package/config-example.ini` (comments), `local/TODO.md`, and
`tests/golden/tv-*.txt` (run `UPDATE_GOLDEN=1 tests/check_tvscreen.sh <dir>` and read the diff). Also the internal SD mount names
in `devices[]` ("sda", ...) and the host test directories named after them (`sda:`, `mcb.present`, ...) are not folder names and stay.

## Log style

`source/logfmt.h` (with `source/logfmt.c`) is the one place with the words of the log, the FTP replies and the shell texts, and the one way to
print sizes, speeds and times, like `devnames.h` is for the device folders. `local/LOG-STYLE.md` has the audit and the style guide.
Every log line is `<subject>: <text>`: the subject is a device folder from `devnames.h` (`gbplayer`, `gbalink-2`, `sdcard-a`, `memcard-b`),
a service tag (`FTP`, `SSH`, `SFTP`, `SCP`, `Shell`, `SMB`) or a subject word (`gcremote`, `Network`,
`Settings`, `Update`, `Backup`, ...). After the colon: one clause in lower case (names keep their capital), no ending period, no capitals for emphasis.
The 16 KiB RAM ring stores the console's local time at each entry. The full TV log, `SITE LOG` and shell `log` show it as `HH:MM:SS`;
Home activity omits it. Use `GB` / `GBA` for short labels and `Game Boy` / `Game Boy Color` / `Game Boy Advance` in long text.
The level is chosen at every call, never from the words: `log_info`, `log_warn` (something went wrong and gcremote recovered or fell back) or
`log_err` (what the user wanted did not happen, or data is at risk) in `main.c`, `log_c`, `log_c_warn`, `log_c_err` for a client's session.
Client actions use the same verbs on every protocol (`LV_DOWNLOAD`, `LV_UPLOAD`, `LV_DELETE`, `LV_RENAME`, `LV_COPY`, `LV_MOVE`, `LV_MKDIR`) and say why
a request failed from the one table `reason_text()`. Sizes, speeds and times only through `fmt_size`, `fmt_speed`, `fmt_time`, `fmt_hex`;
a cartridge is always named by `cart_name()` (also the name of its files in the folders). The Python tests read the words through
`tests/logfmt.py` (it parses the header). `tests/check_logstyle.sh` is a static check of the sources and the docs (run by `tests/run.sh`) and
`tests/test_logstyle.py` is the golden test (the host build prints the level in front of every line with `GCREMOTE_TEST_LOG_LEVELS=1`).
No em-dashes or en-dashes anywhere, `Game Boy` with a space, user name and host name `gamecube`. README.md and `package/config-example.ini`
cannot include the header: use the same words there by hand.

## Theme

The artwork in `package/hero.png` is the visual reference. `source/theme.h` supplies the mint accents to both the
TV renderer and the SSH prompt, with darker mint bars on TV. Keep warning/error colours and service markers distinct.
Do not send terminal colours in SSH exec output.

Regenerate the hero, Depot banner and launcher banner together with `python3 tools/make_banner.py package`.

## Adding a TV setting

Add its label, section/key, editor kind and help to `menu_items[]` in `source/main.c`. Start the help with
what the setting does; for a toggle add an `On: ... Off: ...` line. Use the recommended or advanced notice
where needed. Add the key and its default to `package/config-example.ini` and wire its runtime value into
`conf_load()` or the setting's existing config reader. The config test checks that every TV entry has a key.

## Tests

- `tests/run.sh <temp dir>`: the Linux build with emulated cards, a fake Game Boy Player and fake cartridges,
  and the protocol tests (FTP, SFTP, SSH, SMB, shell, memory cards, Game Boy and Game Boy Advance cartridges, clock, config).
- `gb/emutest/run.sh`: runs the Game Boy program (`gb/gbdump.asm`) in the PyBoy emulator: reads whole cartridges
  (ROM only, MBC1, 2, 3, 5) through the picture, writes saves through the keys and reads them back, and tries the
  failure cases. Needs [RGBDS](https://rgbds.gbdev.io), PyBoy and numpy.

## On a running console

- `tools/deploy.py <ip> gcremote.dol try <path>` starts a build next to the installed one; `promote` replaces it.
- In a shell: `run <file.dol>` (over FTP: `SITE RUN`) starts another program, `restart` starts gcremote again (these, `stop`, `reboot` and the FTP `SITE EXIT`, `REBOOT`, `RESTART`, `RUN` are refused while a transfer or a save write runs; add `force`, in FTP `FORCE`; `update install` and the SSH login answer y are refused the same way, `update install force` goes ahead; only a transfer that moved data in the last 30 seconds counts),
  `screenshot` (`SITE SCREENSHOT`) saves the TV picture as a PNG, `log` shows the console log, `gbp` shows the Game Boy Player registers.

## Game Boy Player

The Player's Game Boy Advance is reached through registers on the Hi-Speed Port, written with 32-byte ARAM DMAs (`source/gbplink.c`,
layout after Dolphin and the Player disc). A Game Boy Advance cartridge is handled by a small Game Boy Advance program sent over the Player's
serial port (`gba/sio.c`). A Game Boy cartridge cannot be reached that way: the Player's serial port is cut off as soon
as one is in the slot. So the Game Boy Advance switches to Game Boy Color mode with the slot empty and runs `gb/gbdump.asm`
(`gb/build.sh` makes the 2 KiB blob with RGBDS). Once a cartridge is put in, that program shows its save and then its ROM,
block by block, as a picture (2 bits per pixel, two running sums per 2 KiB block), which `source/gbdecode.c` reads from
the Player's video register. Buttons held by the GameCube say a block came in, so the next one comes at once, and a
write of no bytes asks for a missed block (`seek` in `gbdump.asm`, `gbpl_gb_seek_needed` in `gbplink.c`). A save is written the other way through the keys: the key register is a 4-bit data nibble plus a
clock, and each byte goes straight into the cartridge's RAM (`write_mode` in `gbdump.asm`, `gbpl_gb_save_write` in
`gbplink.c`). A write is only accepted after the whole save has been read back through the picture and compared.
