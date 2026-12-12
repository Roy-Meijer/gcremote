# gcremote user manual

## 1. What it is and what you need

gcremote turns your GameCube into a small file server. Start it on the console and your PC can open the GameCube's SD cards, memory cards, game disc and Game Boy cartridges like folders. You can copy files in both directions over your home network.

You need:

- A GameCube with a **Broadband Adapter** (the network adapter that goes in the serial port on the bottom). Other network adapters should also work but have not been tested.
- A network cable from the adapter to your router. The router should hand out IP addresses (DHCP, the default), or you can set a static IP address.
- A way to start homebrew.
- An SD card for gcremote's own files (settings, backups, copies of cartridge ROMs). The device that gcloader starts from is used for these files. Without such an SD card, gcremote still runs, but it cannot save settings or make backups.
- Any device running a SSH, SMB or FTP client which is connected to the same network. For example a Windows PC with File Explorer, a Linux PC, an Android phone with RS File Manager, ... There are many options

Not tested on a console yet: GC Loader, MMCE (MemCard PRO GC), the disc drive without a FlippyDrive, starting from a burned miniDVD, and the backup copy to a PC or NAS share.

## 2. Installing

### With Dolphin Depot

gcremote is in the Dolphin Depot catalog. Install it from the Depot app like any other app; it ends up in `apps/gcremote/` on the SD card.

### By hand

1. Download `gcremote-<version>.zip` from the releases page.
2. Unpack it on your PC. It holds a folder `apps/gcremote/` with three files:
  - `default.dol` is the program.
  - `opening.bnr` is the picture and name some loaders show.
  - `config-example.ini` is a list of all settings with their defaults. You do not have to use it.
3. Copy the whole `apps/gcremote/` folder to your SD card, so you have `apps/gcremote/default.dol` on your SD card.
4. Put the SD card in the console, plug in the network adapter and the network cable, and start `default.dol` from a loader such as Swiss.

## 3. First start

1. Switch on the GameCube and start gcremote. For a moment, it will show `Checking <device>` and a number of seconds. gcremote is searching for devices. This takes a few seconds.
2. Then the **Home** page appears. It shows:
  - `Host`: the name of the console (default is `gamecube`)
  - `SMB`, `FTP` and `SSH`: the addresses to use from your PC
  - `Devices`: every device which gcremote found
  - `Clients`: how many clients are connected
  - `Activity`: what happened recently
3. If the TV shows a network message instead of the addresses, the network is not up.

### Finding the IP address
Read the `SMB`, `FTP` and `SSH` lines on the TV. They show the current IP address. If you set a static IP address, or `\\gamecube` does not work, use the address itself (like `192.168.1.57`) instead.

### Connecting with Windows File Explorer
Click the address bar of an Explorer window, type `\\gamecube\gamecube` and press Enter. If Windows asks for a login, use the user name `gamecube` and the password `gamecube` (or your own password if you set one, see section 7). You will see one folder per device

## 4. What you can reach

Each device shows up as a folder. A folder only shows up when the device is there

| Folder | What it is | Read | Write |
|--------|------------|------|-------|
| `flippy` | The SD card in a FlippyDrive | yes | yes |
| `sdcard-a`, `sdcard-b` | An SD card adapter (such as an SD Gecko) in memory card slot A or B | yes | yes |
| `sdcard-sp2` | An SD card adapter (SD2SP2) in serial port 2 | yes | yes |
| `memcard-a`, `memcard-b` | A memory card in slot A or B | yes | yes |
| `disc` | The game disc in the drive | yes | no (read only) |
| `gbplayer` | A cartridge in a Game Boy Player | yes | saves only |
| `gbalink-2` to `gbalink-4` | A Game Boy Advance on a GameCube link cable in controller port 2, 3 or 4 | yes | saves only |
| `gcloader`, `mmce-a`, `mmce-b`, `mmce-sp2` | GC Loader and MMCE devices (not tested on a console) | - | - |

### SD cards and FlippyDrive

These are normal folders. Copy, rename and delete files like on any drive. Do not remove the card while something is copying (see section 11). If an SD card in slot A and the Broadband Adapter are both connected, they share the same connection. Uploads to that SD card are then slow.

### Memory cards

The folder shows each save as a `.gci` file. It also has one file called `card.raw`. This is an image of the whole card.

- Copy a `.gci` out to back up one save. Copy a `.gci` in to add a save
- Copy `card.raw` out to back up the whole card. You cannot delete `card.raw`
- Copy a `.raw` image in to import the saves in it. A save with the same name is replaced, after a backup
- If the card image is supported, its saves also show in a folder called `<name>.raw.contents`
- Memory cards are slow, especially when writing. A save takes a few seconds and a full card takes minutes

### The disc

Your game shows as `<title> [<ID>].iso`. Copy it to your PC to make an ISO. It is read only. It reads at about 2 MiB per second, so a full disc takes about 12 minutes. Press `A` on the Status page to make gcremote check the disc again.

The disc drive and the FlippyDrive share a bus. A copy from the disc to the FlippyDrive therefore goes through an SD card. gcremote reads the whole disc to a temporary file on an SD card (`/.gcremote/disc-copy-1.tmp`) and then moves it to the FlippyDrive. The file shows in the FlippyDrive folder during the whole copy. The SD card needs room for the whole disc. gcremote checks this before it starts. If there is no room, it tells you. The setting **Where disc copies wait** chooses the SD card (section 6). A temporary file from a copy that did not finish is deleted when gcremote starts.

The same happens when the PC copies the file itself. For example, the Mac Finder reads the disc file and writes it back. A new file written to the FlippyDrive over SMB or FTP while the disc is being read is kept on an SD card first. It is moved when the disc read ends. Until then it shows in its folder with the size written so far. This also needs room for a whole disc on the SD card. Writes with SFTP, SCP or the shell answer "busy" while the disc is being read. All writes do this when Where disc copies wait is Off.

If the PC disconnects during a copy, gcremote notices within a few seconds. The PC disconnects when the program is closed or the network drops. gcremote stops the copy and frees the disc, the SD card and the FlippyDrive. This works for copies started with FTP (SITE CPFR and CPTO), with `cp` in the shell and with an SMB copy (Windows File Explorer, the Mac Finder). It also works for an upload that breaks off (SMB, FTP, SCP, SFTP). gcremote deletes the temporary file and the unfinished target file. If the FlippyDrive is busy at that moment, the target is deleted as soon as it is free. If an SMB copy closes its connection cleanly in the middle (not reset), the copy stops at its next part, at most 16 MiB further.

### Game Boy Player

You can read a Game Boy, Game Boy Color or Game Boy Advance cartridge in a Game Boy Player. You do not need the Player disc.

- A Game Boy Advance cartridge shows as `<title> [<ID><maker>].gba` (the ROM) and `<title> [<ID><maker>].sav` (the save). It also shows `gba_bios.bin`, the BIOS of the console
- A Game Boy or Game Boy Color cartridge shows as `<title>.gb` and `<title>.sav`
- Insert the cartridge when the Status page says `Insert cartridge`
- The first time, gcremote reads the whole ROM and keeps a copy on your SD card (`.gcremote/gba` or `.gcremote/gb`). A Game Boy cartridge takes a few minutes. The next time, the ROM comes from the copy
- Copy a `.sav` back to write the save to the cartridge. gcremote checks it after writing. Some Game Boy cartridge types can only be read. You cannot write their save, and gcremote tells you

### GameCube Game Boy Advance Link Cable

This works the same as the Game Boy Player, but it is slower. Also it does not support Game Boy and Game Boy Color games.

- With the cable connected, switch on the Game Boy Advance with the cartridge slot empty
- Wait until the software has started, then insert the cartridge

For both, **leave the cartridge in until the save has finished writing.**

## 5. The TV pages

There are four pages. The top bar shows the page name on the left and the buttons you can press.

### Home

This is the first page. It shows the addresses, devices, clients and recent activity.

- **X** opens Status
- **Y** opens Setup (the settings)
- **START** leaves gcremote (see section 9)
- When a new version exists, a line `Update <version> available` appears under the title. **B** hides it
- When something went wrong, the `X:status` button blinks red (an error) or yellow (a warning)

### Status

Press **X** on Home. It shows these lines, from top to bottom:

- `Problems`: how many errors and warnings there were since the start, and the last of each with the time. Press **Z** to clear them
- `Saves`: `none pending`, `writing now` or `unfinished` with a name
- `Devices`: each device with a bar of used space and the free space (memory cards count in blocks). A star (`*`) marks the card gcremote started from. `Reading ROM 42%` shows that a cartridge is being read
- `Services`: FTP, SSH, SMB and NetBIOS, on or off, with how many clients are connected
- `Update`: whether you are up to date
- `Version`, `Uptime`, `Storage` (where settings and backups are kept; `none` means there is no card for them), `SSH key` (the fingerprint of the console's SSH key) and `Started` (where gcremote was started from)

Scroll with the D-pad or the C-stick. **X** opens the log. **B** goes back to Home.

### Log

Press **X** on Status. It lists what gcremote did, with the time. The newest line is at the bottom. Scroll back with up and down (or the C-stick). Left and right move a page. Each line starts with the part it is about, like `FTP:`, `memcard-a:`, `gbplayer:` or `Network:`. **B** goes back.

The log is only kept in memory. It is gone after a restart or when you switch off. Only the newest part is kept (about 16 KB).

### Settings (Setup)

Press **Y** on Home. Move with up and down.

- **A** (or left and right) changes the row to on or off, or to the next choice
- On a number row, left and right change the number
- On a text row, **A** opens a keyboard. Move over the letters with the D-pad. **A** types the letter and **B** erases one. **X** switches between small letters, capitals and symbols, and **Y** shows or hides a password. **START** accepts, and holding **B** cancels
- On the screen margin rows, **X** shows a test picture for setting the margin
- **START** saves. The last row says `Save and restart` when the changes need a restart, and `Save` when they do not
- **B** goes back without saving
- If a new version is available, the first row is `Install <version> available`. Press **A** twice

You cannot save settings when there is no card for gcremote's files. The page then says `no card for settings`.

## 6. Settings

You can change settings on the TV (Y), in the SSH shell with `config`, or by editing the file `.gcremote/config.ini` on the card gcremote was started from. Lines starting with `;` are comments. Most changes work after a restart. Screen modes and margins work at once.

In the SSH shell, `config` shows the whole file, `config smb.enabled` shows one setting and `config smb.enabled off` changes it. The key is written as `section.key`, like in the tables.

The first column is the name on the TV. The key is the `section.key` in `config.ini`.

### Services and network

| Name | What it does | Default | Key |
|------|--------------|---------|-----|
| FTP | The FTP file server. | on | `ftp.enabled` |
| SSH | Remote terminal, and also SFTP and SCP file transfer. | on | `ssh.enabled` |
| SMB | Windows file sharing. Also works on Mac and Linux. | on | `smb.enabled` |
| SMB guests | Allow guests without a password. Only works while no password is set. | on | `smb.guest` |
| Dolphin GCI | Show memory cards as Dolphin GCI folders over SMB (for use with the Dolphin emulator). | off | `memcard.dolphin_gci` |
| NetBIOS | Answers to the console's name on the network, so `\\gamecube` works in Windows. If off, use the IP address. | on | `netbios.enabled` |
| Time sync | Sets the clock from the internet. If off, the console's own clock is used. | on | `clock.sync` |
| Time zone | `auto` looks it up on the internet. You can also enter hours from UTC, like `+1`, `-5` or `+5:30`. Add `eu` for European summer time, like `+1 eu`. | auto | `clock.timezone` |
| DHCP | If on, the router gives the console an IP address. If off, the static IP address below is used. | on | `network.dhcp` |
| Host name | The name of the console on the network. Use letters, digits and hyphens. | gamecube | `network.name` |
| IP address | The static IP address. Only used when DHCP is off. | 192.168.1.250 | `network.address` |
| Netmask | Only used when DHCP is off. | 255.255.255.0 | `network.netmask` |
| Gateway | The router address. Only used when DHCP is off. | 192.168.1.1 | `network.gateway` |
| DNS | The name server. If empty, the gateway is used. | empty | `network.dns` |
| Password | One password for FTP, SSH, SFTP and SMB (see section 7). | empty | `security.password` |
| Remote pad | Allows the SSH `pad` command and the FTP `SITE PAD` command to press controller buttons. If off, the buttons can only be pressed locally. Recommended: leave at default. | off | `security.remote_pad` |

### Backups

| Name | What it does | Default | Key |
|------|--------------|---------|-----|
| Auto backup saves | Copies the old save to `.gcremote/backups` before it is replaced or deleted (memory card, Game Boy, Game Boy Advance). A new save sent over SMB to a cartridge is also kept on the SD card until it is checked on the cartridge. Recommended: leave at default. | on | `backup.autobackup_saves` |
| Backups kept | How many backups are kept of each save. The oldest are deleted first. `0` or `all` keeps all of them. | 20 | `backup.save_backups_kept` |
| Backup share | Also copies each backup to a share on a PC or NAS, like `\\mypc\gamecube-backups`. If empty, this is off. (Not tested on a console.) | empty | `backup.target` |
| Backup user | Login name for the backup share. | empty | `backup.user` |
| Backup password | Password for the backup share. | empty | `backup.password` |
| ROM caching | Keeps a copy of cartridge ROMs on your SD card, so the next download is fast. If off, it uses less space and the cartridge is read again each time. | on | `backup.cache_roms` |

### Updates

| Name | What it does | Default | Key |
|------|--------------|---------|-----|
| Update | `Off`: you check by hand. `Ask`: gcremote tells you when there is a new version. `Auto`: gcremote installs it without asking. The check happens about a minute after start, and then once a day. | Ask (`prompt`) | `update.mode` |
| Update repo | The GitHub repository to check for new versions, as `owner/repo`. | Roy-Meijer/gcremote | `update.repo` |

### Screen

| Name | What it does | Default | Key |
|------|--------------|---------|-----|
| Analog AV | Picture mode for the normal AV cable. `Auto` is 240p on an NTSC console and 288p on a PAL console. The other choices are 240p, 288p, 480i and 576i. | Auto | `screen.analog` |
| Digital AV | Picture mode when a component cable or HDMI adapter is on the digital AV port. Choices: 240p, 288p, 480i, 576i, 480p, 576p. Not every TV shows 576p. gcremote switches automatically when you connect or disconnect it. | 480p | `screen.digital` |
| Margin analog | Empty border on each side, 0 to 15 percent, on the analog AV port. Raise it if the TV cuts off the edges. | 5 | `screen.analog_margin` |
| Margin digital | Margin for the digital AV port. | 1 | `screen.digital_margin` |

If there is no picture after you change the screen mode, change it back over the network. In SSH, type `config screen.analog auto`. You can also edit `.gcremote/config.ini` on the card.

### Advanced

Change these settings with caution

| Name | What it does | Default | Key |
|------|--------------|---------|-----|
| SD read size | How many sectors of an SD card are read at once. `Auto` starts at 64 and goes lower if there are errors. Other choices are 8, 16, 32, 64 and 128. | Auto | `sdcard.sectors` |
| Disc drive | Looks for the original disc drive. With a FlippyDrive, this uses its bypass mode. If off, gcremote does not touch the drive. | on | `disc.enabled` |
| Where disc copies wait | Copies from the disc to the FlippyDrive are first stored on this SD card. `Automatic` takes the first SD card with room for the disc. Other choices: SD card in slot A, SD card in slot B, SD card in SP2, Off (no copies from the disc to the FlippyDrive). | Automatic | `disc.copy_staging` |

## 7. Connecting with FTP, SFTP/SSH and SMB

### The login

By default **there is no password**. Anyone on your network can log in to FTP and SSH. They can read and change everything on every device, including your memory cards. SMB also allows guests.

This is fine on a home network where you trust everyone. It is not fine on a shared or public network. **To close it, set a password.** You can do this in three ways.

- On the TV, press Y and go to the `Password` row
- In the SSH shell, type `passwd` and enter the password twice. To remove it again, press Enter twice with nothing typed
- Write `password = ...` in the `[security]` part of `.gcremote/config.ini`

One password is used for FTP, SSH, SFTP, SCP and SMB, with the user name `gamecube`. A password can be up to 63 characters. It cannot start or end with a space and cannot contain `;` or a tab. When a password is set, SMB guests are not allowed. You can also switch off FTP, SSH or SMB separately in the settings.

FTP sends the password as plain text. SSH, SFTP and SCP are encrypted.

### What to type

| Protocol | Address | User | Password |
|----------|---------|------|----------|
| SMB (Windows File Explorer) | `\\gamecube\gamecube` | `gamecube` | `gamecube`, or your own |
| FTP | `ftp://gamecube` | any name | none, or your own |
| SSH, SFTP, SCP | `gamecube@gamecube` | `gamecube` | none, or your own |

If the name `gamecube` does not work, use the IP address from the TV.

### SMB (Windows File Explorer)

Type `\\gamecube` in the Explorer address bar. To make a drive letter, right click `This PC`, choose `Map network drive` and use the folder `\\gamecube\gamecube`. The only share name is `gamecube`.

### FTP

Use an FTP program such as FileZilla or WinSCP. Choose FTP, host `gamecube`, port 21 and no encryption. Explorer can also open `ftp://gamecube`. For big files, an FTP program is better.

### SFTP, SCP and SSH

SSH lets you type commands on the console. The connection is encrypted. You do not need SSH for normal copying.

- File copying: in WinSCP or FileZilla choose SFTP, host `gamecube`, user `gamecube`
- Command line: Windows 10 and 11 already have `ssh` and `scp`. Open PowerShell and type `ssh gamecube@gamecube`
- The first time, it shows a fingerprint and asks if you trust it. You can compare it with the `SSH key` row on the TV Status page. Then type `yes`
- In the shell, `help` lists the commands and `man <command>` explains one. Some commands are `ls`, `cd`, `cp`, `df` (free space), `devices`, `info`, `log`, `passwd`, `config`, `update` and `restart`
- `scp` example: `scp gamecube@gamecube:/memcard-a/card.raw .` copies a memory card image to the current folder on your PC

## 8. Typical jobs

### Back up a memory card

1. Put the card in slot A or B and wait until it shows in `Devices`.
2. In File Explorer, open `memcard-a`. Copy `card.raw` to your PC. This is the whole card with all saves.
3. To back up single games, copy the `.gci` files.
4. gcremote also makes backups by itself (section 11).

### Restore a save

1. Open the card's folder (`memcard-a` or `memcard-b`).
2. Copy the `.gci` file into it. If a save with the same name exists, the old one is backed up first and then replaced. Writing takes a few seconds per save.
3. To restore a whole card image, copy a `.raw` file in. Every save in the image is imported.
4. Do not touch the card or the console until the copy is done.

### Copy a disc to an ISO

1. Put the disc in the console. Wait until `disc` shows in `Devices` (press **A** on the Status page if it does not).
2. Open `disc` in File Explorer and copy `<title> [<ID>].iso` to your PC. It takes about 12 minutes for a full disc.
3. To copy it to an SD card, type `cp /disc/*.iso /sdcard-b/` in the SSH shell. A copy to the FlippyDrive goes through an SD card automatically (see section 4).

### Dump a cartridge and its save

1. Game Boy Player: insert the cartridge when the Status page says `Insert cartridge`. For the link cable, see section 4.
2. Open `gbplayer` (or `gbalink-2`, and so on).
3. Copy the `.gba` (or `.gb`) file for the ROM and the `.sav` file for the save to your PC.
4. The first ROM copy is slow because gcremote reads it from the cartridge. After that, it is kept on your SD card.
5. To restore a save, copy the `.sav` back into the same folder, from the same cartridge. It is backed up first and checked after writing. If the transfer to the cartridge fails, a copy may be left on the SD card. The TV then asks `Retry save?`. **A** retries, **B** asks later and **X** keeps the file and stops asking. Only retry with the original cartridge.

### Put games on an SD card

1. Put the SD card in the console (or in the FlippyDrive) and wait until it shows in `Devices`.
2. Open the folder (`sdcard-b`, `flippy` and so on) in File Explorer and copy the ISO files in. The manual of your loader (for example Swiss) says which folder it reads games from.
3. A GameCube SD card should be FAT32. The SSH command `format` formats an SD card. It erases everything. See its help.

## 9. If it freezes or something does not work

### At start

- **A device that does not answer** while the TV shows `Checking <device>`: gcremote gives up on it after a few seconds. It is not used again until the next start
- **START** goes back to your loader

### Leaving and switching off

- **START** on the Home page leaves gcremote. If transfers or save writes are running, a box asks you to wait
- **Hold START for 5 seconds** to leave anyway. A warning in the box says which save may be damaged. **B** closes the box
- When you leave, the loader that started gcremote gets control back

### Reading the log

- On the TV: Home, **X** for Status, **X** again for the Log
- Over FTP: connect to the console and send the command `SITE LOG`. In the Windows command line, type `ftp gamecube` and then `quote site log`. In FileZilla use `Server`, `Enter custom command`
- In the SSH shell: `log` (or `log 100` for 100 lines)
- The log is only in memory. Read it before you restart or switch off

### When you report a problem, send

1. The log (from `SITE LOG`, or the shell `log`, or photos of the TV log page).
2. The version. Use `SITE INFO` over FTP (`quote site info`), or `info` in the SSH shell. The first line looks like `gcremote v<version> (<commit>)`. The Status page also shows it next to `Version`.
3. A photo of the TV.
4. What you did, and what device you used (FlippyDrive, SD card, memory card, cartridge).

### Common problems

- **`\\gamecube` is not found.** Use the IP address from the TV. Check that NetBIOS is on and that you are on the same network. With a static IP address, the TV shows the address
- **No picture or bad picture.** Change the screen mode over SSH, see section 6
- **A card is not shown.** Wait a few seconds. gcremote checks again every few seconds. In SSH, `rescan` checks at once

## 10. Updating

- **Check:** in the SSH shell, `update` shows the newest version. With the setting `Update` on `Ask` or `Auto`, gcremote checks automatically about a minute after start, and then every day
- **From the TV:** when an update is offered, Home shows `Update <version> available`. Press **Y**, then press **A** twice on the top row `Install <version> available`. With `Auto` it installs without asking. gcremote downloads the new version, checks it and restarts. It replaces the old file once the new one has run for a minute
- **From the shell:** `update install`
- **By hand:** download the new zip and replace `default.dol` on the card. This always works

The update from the TV is new. During testing, one TV update froze at `Starting v1.0`. If that happens, switch the console off and on, and update by hand. Your settings and backups in `.gcremote` are not changed.

## 11. Safety notes

- **What can be overwritten.** Copying a file over an existing one replaces it. This is true for every device, including memory card saves and cartridge saves. A `.sav` you send to a cartridge replaces the save on the cartridge. Deleted files are gone. There is no recycle bin
- **Automatic backups.** With `Auto backup saves` on (the default), gcremote copies the old save to `.gcremote/backups` on the start card before it replaces or deletes a memory card save, Game Boy save or Game Boy Advance save. The last 20 copies per save are kept. If gcremote cannot make the backup, it does not change the save. This happens for example when there is no card for its files. gcremote does not make backups of ordinary files on SD cards or of ISO files. If gcremote's files are on the FlippyDrive and a disc is being read, the FlippyDrive is busy. New backups and copies of cartridge ROMs then go to the first SD card that has room. Older backups stay where they are. If there is no such card, the save is not changed, and the reply says that the FlippyDrive is busy reading the disc
- **Where the backups are.** The backups are on the SD card in `.gcremote/backups`. Copy important ones to your PC. You can also set a backup share (section 6)
- **Never remove a card or cartridge during a transfer.** This is true for memory cards, SD cards, the disc and cartridges. Wait until the copy has ended and the TV shows `Saves  none pending`. A cartridge save can take a minute or more to write. If you remove a card during a write, the save or the card can be damaged
- **Do not format by accident.** The `format` command and the FTP `SITE FORMAT` command erase a whole card
- **Other people on your network.** With no password, anyone on your network has the same access you have. Set a password (section 7) unless you trust everyone there
