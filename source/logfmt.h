/*
 * logfmt.h - the one place with the words of the log, the replies and the TV screen, and the one way to print sizes, speeds and times,
 * so a rename is one edit here. Like devnames.h (the folders and device labels), which it includes.
 * main.c and the *_impl.h files, tvscreen.c and the tests take their nouns and number formats from here (tests/logfmt.py is made from
 * this file by tests/run.sh, nothing is copied). README.md and package/config-example.ini cannot include it: see DEVELOPING.md.
 *
 * The rules (local/LOG-STYLE.md, section 3):
 *  - every log line is "<subject>: <text>": subject = a device folder (devnames.h DEVN_*), a service tag (LS_*) or a subject word (LS_*)
 *  - after the colon lower case, one clause, no ending period, no capitals for emphasis
 *  - the level is always chosen at the call (log_info / log_warn / log_err), never from the words of the text
 *  - sizes, speeds and times only through fmt_size / fmt_speed / fmt_time, hex through fmt_hex, cartridge names through cart_name
 *  - no em-dashes or en-dashes anywhere, "Game Boy" with a space, user name and host name "gamecube"
 */
#ifndef LOGFMT_H
#define LOGFMT_H
#include <time.h>
#include "devnames.h"

/* things (the nouns of a sentence) */
#define LW_GB           "GB"
#define LW_GBA          "GBA"
#define LW_GB_FULL      "Game Boy"
#define LW_GBC_FULL     "Game Boy Color"
#define LW_GBA_FULL     "Game Boy Advance"
#define LW_GBP          "Game Boy Player"
#define LW_LINK         "Game Boy Advance cable"
#define LW_CART         "cartridge"
#define LW_GBA_CART     LW_GBA_FULL " " LW_CART
#define LW_GB_CART      LW_GB_FULL " " LW_CART
#define LW_GBC_CART     LW_GBC_FULL " " LW_CART
#define LW_MEMCARD      "memory card"
#define LW_SDCARD       "SD card"
#define LW_DISC         "disc"
#define LW_SAVE         "save"
#define LW_BACKUPS      "backups folder"
#define LW_HOSTNAME     "host name"

/* subjects: the word before ": " in a log line (a device line uses its DEVN_ folder instead) */
#define LS_GCREMOTE     "gcremote"
#define LS_NETWORK      "Network"
#define LS_NETBIOS      "NetBIOS"
#define LS_SETTINGS     "Settings"
#define LS_UPDATE       "Update"
#define LS_CLOCK        "Clock"
#define LS_TIMEZONE     "Timezone"
#define LS_HOSTNAME     "Host name"
#define LS_BACKUP       "Backup"
#define LS_PCBACKUP     "PC backup"
#define LS_SCREENSHOT   "Screenshot"
#define LS_HTTPS        "HTTPS"
#define LS_FTP          "FTP"
#define LS_SSH          "SSH"
#define LS_SFTP         "SFTP"
#define LS_SCP          "SCP"
#define LS_SHELL        "Shell"
#define LS_SMB          "SMB"
#define LS_REMOTE_PAD   "Remote pad"
#define LS_SERVICES     "Services"

/* client actions: the verb list, the same for every protocol */
#define LV_DOWNLOAD     "download"
#define LV_UPLOAD       "upload"
#define LV_DELETE       "delete"
#define LV_RENAME       "rename"
#define LV_COPY         "copy"
#define LV_MOVE         "move"
#define LV_MKDIR        "make folder"
#define LV_CREATE       "create"
#define LV_RUN          "run"

/* levels: always explicit at the call, the text never decides. subject is one of the above (a device folder or an LS_ word), the line is
 * "<subject>: <text>". Defined in main.c (the log ring is there); the host tests read the lines from stdout. */
void log_info(const char *subject, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void log_warn(const char *subject, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void log_err(const char *subject, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* numbers: the only way to print them. out must hold 24 bytes (12 for fmt_hex); every function returns out */
char *fmt_size(char out[24], unsigned long long bytes);                   /* 512 bytes, 32 KB, 1.5 MB, 16 MB, 1.4 GB (1024 steps, one decimal only when not whole) */
char *fmt_speed(char out[24], unsigned long long bytes, unsigned ms);     /* 850 KB/s, 1.2 MB/s */
char *fmt_time(char out[24], unsigned ms);                                /* 812 ms, 14 s, 6 min 30 s, 1 h 5 min */
char *fmt_hex(char out[12], unsigned v, int digits);                      /* 0x0F, 0x1A2B3C4D (upper case) */

#define LOG_STAMP_LEN 9
void fmt_log_stamp(char out[LOG_STAMP_LEN + 1], time_t when);             /* "14:02:03 ", from the console's local clock */

/* names of things: the ONE display name of a cartridge, "<title> [<code>]" (it is also the name of the file in the folders, without its
 * extension). hdr is the GBA header (title at 0xA0, code at 0xAC, maker at 0xB0) or, with gb, the Game Boy header from $0100. */
char *cart_name(char out[48], const unsigned char *hdr, int gb);
/* the two parts of it (title may be empty, code is empty for a Game Boy game without one): the cache key of a Game Boy cartridge is made from them */
void cart_parts(const unsigned char *hdr, int gb, char title[24], char code[8]);

#endif
