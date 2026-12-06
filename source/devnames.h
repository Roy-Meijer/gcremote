/*
 * devnames.h - the one place with the names of the card folders (the devices), so a rename is one edit here.
 * main.c, tvscreen.c, shell_impl.h, gba_impl.h, memcard_impl.h and the tests (tests/devnames.py is made from
 * this file by tests/run.sh) take the names from here. README.md, package/config-example.ini and local/TODO.md
 * cannot include it: see DEVELOPING.md for what to change by hand.
 *
 * There are no aliases: only these names work in paths (FTP, SFTP, SMB, the shell, SITE commands).
 */
#ifndef DEVNAMES_H
#define DEVNAMES_H

/* The folder names */
#define DEVN_DISC        "disc"
#define DEVN_GCLOADER    "gcloader"
#define DEVN_FLIPPY      "flippy"
#define DEVN_MEMCARD_A   "memcard-a"
#define DEVN_SDCARD_A    "sdcard-a"
#define DEVN_MMCE_A      "mmce-a"
#define DEVN_SDCARD_B    "sdcard-b"
#define DEVN_MEMCARD_B   "memcard-b"
#define DEVN_MMCE_B      "mmce-b"
#define DEVN_SDCARD_SP2  "sdcard-sp2"
#define DEVN_MMCE_SP2    "mmce-sp2"
#define DEVN_GBPLAYER    "gbplayer"
/* A GBA on the link cable: a folder per controller port (2 to 4), printf format with the port number */
#define DEVN_GBALINK_FMT "gbalink-%d"

/* The order the devices are listed in: the TV screen, the status output, `cards`, `df`, the root of FTP/SFTP/SMB */
#define DEVN_ORDER DEVN_DISC, DEVN_GCLOADER, DEVN_FLIPPY, DEVN_MEMCARD_A, DEVN_SDCARD_A, DEVN_MMCE_A, \
                   DEVN_SDCARD_B, DEVN_MEMCARD_B, DEVN_MMCE_B, DEVN_SDCARD_SP2, DEVN_MMCE_SP2, DEVN_GBPLAYER

/* The cards that SITE FORMAT / format accept (the SD cards), as text, in the order above */
#define DEVN_FORMAT_LIST DEVN_GCLOADER ", " DEVN_SDCARD_A ", " DEVN_MMCE_A ", " DEVN_SDCARD_B ", " DEVN_MMCE_B ", " \
                         DEVN_SDCARD_SP2 ", " DEVN_MMCE_SP2

/* Descriptive labels in card lists; log subjects and TV rows use the folder names above. */
#define DEVL_DISC        "Disc drive"
#define DEVL_GCLOADER    "GC Loader"
#define DEVL_FLIPPY      "FlippyDrive"
#define DEVL_MEMCARD_A   "Memory card A"
#define DEVL_SDCARD_A    "SD card in slot A"
#define DEVL_MMCE_A      "MMCE in slot A"
#define DEVL_SDCARD_B    "SD card in slot B"
#define DEVL_MEMCARD_B   "Memory card B"
#define DEVL_MMCE_B      "MMCE in slot B"
#define DEVL_SDCARD_SP2  "SD2SP2 (serial port 2)"
#define DEVL_MMCE_SP2    "MMCE (serial port 2)"
#define DEVL_GBPLAYER    "Game Boy Player"
/* A GBA on the link cable: printf format with the controller port number (2 to 4) */
#define DEVL_GBALINK_FMT "Game Boy Advance cable (controller port %d)"

#endif
